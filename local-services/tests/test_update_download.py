"""Installer download (updates/downloader.py): it starts only when asked,
reports progress, needs a digest, verifies digest and size, follows only
GitHub redirects - and the routes the update notice drives it with."""
import hashlib
import json

import pytest

import khensu_services.common.online as online
from khensu_services.updates import checker, downloader

PAYLOAD = b"MZ fake installer bytes" * 1000
SHA = hashlib.sha256(PAYLOAD).hexdigest()
URL = "https://github.com/KhensuLabs/khensu-mixing/releases/download/v9.9.9/khensu-setup-9.9.9.exe"


@pytest.fixture
def env(tmp_path, monkeypatch):
    monkeypatch.setattr(online, "settings_path", lambda: tmp_path / "settings.json")
    monkeypatch.setattr(downloader, "updates_dir", lambda: tmp_path / "updates")
    monkeypatch.setattr(checker, "state_path", lambda: tmp_path / "update_check.json")
    # A stand-in feed (conftest leaves none); every check here stubs the fetch.
    monkeypatch.setattr(checker, "DEFAULT_RELEASES_URL", "https://api.github.com/repos/test/feed/releases")
    downloader._failure.clear()
    downloader._progress.clear()
    downloader._cancel.clear()
    online._invalidate_cache()

    def settings(obj):
        (tmp_path / "settings.json").write_text(json.dumps(obj), encoding="utf-8")
        online._invalidate_cache()

    yield settings
    online._invalidate_cache()


class _Stream:
    def __init__(self, status, body):
        self.status_code, self.body = status, body

    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False

    def iter_bytes(self, n):
        for i in range(0, len(self.body), n):
            yield self.body[i:i + n]


class _Client:
    def __init__(self, status=200, body=PAYLOAD):
        self.status, self.body = status, body

    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False

    def stream(self, method, url):
        return _Stream(self.status, self.body)


def test_verified_download_becomes_ready(env, monkeypatch):
    monkeypatch.setattr(downloader, "_client", lambda: _Client())
    downloader._download("9.9.9", URL, SHA, len(PAYLOAD))
    st = downloader.status("9.9.9")
    assert st["state"] == "ready"
    assert st["installer_path"].endswith("khensu-setup-9.9.9.exe")
    assert downloader.status("9.9.10")["state"] == "none"  # another version is not ready


@pytest.mark.parametrize(
    ("client", "sha", "size", "reason"),
    [
        (_Client(body=b"tampered"), SHA, None, "SHA-256"),
        (_Client(), SHA, len(PAYLOAD) + 1, "size"),
        (_Client(status=404), SHA, None, "HTTP 404"),
        (_Client(), None, None, "no SHA-256"),
        # AUD-SEC-001: a matching size alone used to be enough.
        (_Client(), None, len(PAYLOAD), "no SHA-256"),
    ],
)
def test_bad_downloads_are_refused_and_removed(env, monkeypatch, tmp_path, client, sha, size, reason):
    monkeypatch.setattr(downloader, "_client", lambda: client)
    downloader._download("9.9.9", URL, sha, size)
    st = downloader.status("9.9.9")
    assert st["state"] == "failed"
    assert reason in st["reason"]
    leftovers = [p.name for p in (tmp_path / "updates").glob("*")] if (tmp_path / "updates").exists() else []
    assert not any(n.endswith(".exe") or n.endswith(".part") for n in leftovers)


def test_a_replaced_file_is_no_longer_ready(env, monkeypatch):
    monkeypatch.setattr(downloader, "_client", lambda: _Client())
    downloader._download("9.9.9", URL, SHA, None)
    path = downloader.status("9.9.9")["installer_path"]
    with open(path, "ab") as f:
        f.write(b"!")
    assert downloader.status("9.9.9")["state"] != "ready"


def test_only_https_github_hosts(env):
    assert downloader._allowed_url(URL)
    assert downloader._allowed_url("https://release-assets.githubusercontent.com/x")
    assert not downloader._allowed_url("http://github.com/x")
    assert not downloader._allowed_url("https://evil.example/khensu-setup.exe")


def test_gating(env, monkeypatch):
    started = []
    monkeypatch.setattr(downloader, "_download", lambda *a: started.append(a))
    env({"online": {"enabled": False}})
    assert downloader.start("9.9.9", URL, SHA, None)["state"] == "failed"
    env({})
    assert downloader.start("9.9.9", "https://evil.example/x.exe", SHA, None)["state"] == "failed"
    refused = downloader.start("9.9.9", URL, None, len(PAYLOAD))
    assert refused["state"] == "failed" and "no SHA-256" in refused["reason"]
    assert started == []
    assert downloader.start("9.9.9", URL, SHA, None)["state"] == "downloading"
    downloader.wait(5)
    assert started and started[0][0] == "9.9.9"


def test_the_old_auto_download_setting_changes_nothing(env, monkeypatch):
    """Nothing downloads on its own any more, whatever ``updates.auto_download``
    says; a malformed value still fails the settings closed."""
    started = []
    monkeypatch.setattr(downloader, "_download", lambda *a: started.append(a))
    fetch = lambda url: {"version": "9.9.9", "url": "https://github.com/r", "download_url": URL,  # noqa: E731
                         "download_sha256": SHA, "download_size": len(PAYLOAD)}
    for setting in (True, False):
        env({"updates": {"auto_download": setting}})
        out = checker.check_for_update("1.0.0", fetch=fetch, force=True)
        assert out["status"] == "update_available" and out["download_state"] == "none"
    assert started == []
    env({"updates": {"auto_download": "yes"}})
    assert online.online_allowed("update_check") is False


class _SlowStream(_Stream):
    """Hands out the body in chunks and waits for the test between them."""

    def __init__(self, body, gate, reached):
        super().__init__(200, body)
        self.gate, self.reached = gate, reached

    def iter_bytes(self, n):
        half = len(self.body) // 2
        yield self.body[:half]
        self.reached.set()
        assert self.gate.wait(10)
        yield self.body[half:]


class _SlowClient(_Client):
    def __init__(self, gate, reached):
        super().__init__()
        self.gate, self.reached = gate, reached

    def stream(self, method, url):
        return _SlowStream(self.body, self.gate, self.reached)


def _check_found(tmp_path, sha=SHA):
    """Leave the record a check would: 9.9.9 with its installer."""
    fetch = lambda url: {"version": "9.9.9", "url": "https://github.com/r", "download_url": URL,  # noqa: E731
                         "download_sha256": sha, "download_size": len(PAYLOAD)}
    return checker.check_for_update("1.0.0", fetch=fetch, force=True)


def test_download_route_starts_reports_progress_and_ends_ready(env, monkeypatch, tmp_path, client):
    import threading
    gate, reached = threading.Event(), threading.Event()
    monkeypatch.setattr(downloader, "_client", lambda: _SlowClient(gate, reached))
    assert _check_found(tmp_path)["download_state"] == "none"

    started = client.post("/updates/download", json={"version": "9.9.9"})
    assert started.status_code == 200, started.text
    assert started.json()["state"] == "downloading" and started.json()["total_bytes"] == len(PAYLOAD)
    assert reached.wait(10)
    mid = client.get("/updates/download", params={"version": "9.9.9"}).json()
    assert mid["state"] == "downloading"
    assert mid["downloaded_bytes"] == len(PAYLOAD) // 2 and mid["total_bytes"] == len(PAYLOAD)
    # The check reports the same numbers while it runs.
    during = checker.check_for_update("1.0.0")
    assert during["download_state"] == "downloading" and during["downloaded_bytes"] == len(PAYLOAD) // 2
    gate.set()
    downloader.wait(10)
    done = client.get("/updates/download", params={"version": "9.9.9"}).json()
    assert done["state"] == "ready" and done["installer_path"].endswith("khensu-setup-9.9.9.exe")
    assert done["downloaded_bytes"] == done["total_bytes"] == len(PAYLOAD)
    # Asking again starts nothing new.
    assert client.post("/updates/download", json={"version": "9.9.9"}).json()["state"] == "ready"


def test_download_route_refuses_a_version_the_check_did_not_find(env, tmp_path, client):
    assert client.post("/updates/download", json={"version": "9.9.9"}).status_code == 409   # no check yet
    _check_found(tmp_path)
    assert client.post("/updates/download", json={"version": "9.9.8"}).status_code == 409
    assert client.get("/updates/download", params={"version": "../x"}).status_code == 422


def test_download_route_refuses_a_release_without_a_digest(env, monkeypatch, tmp_path, client):
    monkeypatch.setattr(downloader, "_client", lambda: pytest.fail("a socket was opened"))
    assert _check_found(tmp_path, sha=None)["download_verifiable"] is False
    reply = client.post("/updates/download", json={"version": "9.9.9"}).json()
    assert reply["state"] == "failed" and "no SHA-256" in reply["reason"]
    assert not list((tmp_path / "updates").glob("*")) if (tmp_path / "updates").exists() else True


def test_cancel_stops_the_download_and_removes_the_partial_file(env, monkeypatch, tmp_path, client):
    import threading
    gate, reached = threading.Event(), threading.Event()
    monkeypatch.setattr(downloader, "_client", lambda: _SlowClient(gate, reached))
    _check_found(tmp_path)
    assert client.post("/updates/download", json={"version": "9.9.9"}).json()["state"] == "downloading"
    assert reached.wait(10)
    downloader.cancel()
    gate.set()
    stopped = client.post("/updates/download/cancel", json={"version": "9.9.9"}).json()
    assert stopped["state"] == "none"                     # stopped by the user is not a failure
    assert not [p for p in (tmp_path / "updates").glob("*") if p.suffix in (".part", ".exe")]


def test_platform_picks_pkg_on_macos():
    body = {"assets": [
        {"name": "khensu-setup-2.0.0.exe", "browser_download_url": "https://g/a.exe", "size": 5},
        {"name": "khensu-2.0.0.pkg", "browser_download_url": "https://g/b.pkg", "size": 6,
         "digest": "sha256:" + "cd" * 32},
    ]}
    assert checker._installer_asset(body, platform="win32")["url"] == "https://g/a.exe"
    mac = checker._installer_asset(body, platform="darwin")
    assert mac == {"url": "https://g/b.pkg", "sha256": "cd" * 32, "size": 6}
