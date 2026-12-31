"""Download of a newer release's installer, when the user asks for it.

The release check only reports. When the user chooses "Install now"
in the update notice, the desktop posts ``/updates/download`` and this module
downloads the installer for this OS (``khensu-setup-<v>.exe`` on Windows, a
``.pkg`` on macOS) to ``<config dir>/updates/``, reporting bytes as it goes so
the notice can show a progress bar. The file is kept only if it matches the
SHA-256 digest GitHub publishes for the asset (and its size). A release that
publishes no digest is not downloaded at all (AUD-SEC-001: size alone proves
nothing). Nothing here runs the installer, and nothing downloads on its own:
the older ``updates.auto_download`` setting is no longer read.

Gating: the same toggles as the check (master + ``update_check``). Redirects
are followed only over https and only between GitHub's own hosts: the asset
URL on github.com answers with a redirect to its storage host.
"""
from __future__ import annotations

import hashlib
import json
import threading
from pathlib import Path
from typing import Any
from urllib.parse import urlparse

from khensu_services.common.config import config_dir
from khensu_services.common.online import online_allowed

ALLOWED_HOSTS = {
    "github.com",
    "api.github.com",
    "objects.githubusercontent.com",
    "release-assets.githubusercontent.com",
    "github-releases.githubusercontent.com",
}
MAX_BYTES = 1024 * 1024 * 1024  # an installer is ~100 MB; refuse anything absurd
TIMEOUT_S = 60.0
PENDING = "pending.json"
CHUNK_BYTES = 256 * 1024       # small enough that a progress bar moves smoothly
NO_DIGEST = "This release publishes no SHA-256 for its installer, so it cannot be checked. Get it from the release page."

_lock = threading.Lock()
_thread: threading.Thread | None = None
_failure: dict[str, str] = {}  # version -> reason of the last failed attempt
_progress: dict[str, Any] = {}  # {"version", "downloaded", "total"} of the running download
_cancel = threading.Event()


class _Cancelled(Exception):
    pass


def updates_dir() -> Path:  # indirection so tests can monkeypatch
    return config_dir() / "updates"


def download_allowed() -> bool:
    """The online toggles the check obeys (master + ``update_check``)."""
    return online_allowed("update_check")


def _allowed_url(url: str) -> bool:
    p = urlparse(url)
    return p.scheme == "https" and (p.hostname or "").lower() in ALLOWED_HOSTS


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def _read_pending() -> dict[str, Any] | None:
    try:
        data = json.loads((updates_dir() / PENDING).read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else None
    except (OSError, ValueError):
        return None


def status(version: str) -> dict[str, Any]:
    """``{"state": none|downloading|ready|failed, "installer_path", "reason",
    "downloaded_bytes", "total_bytes"}`` for the given release version."""
    with _lock:
        if _thread is not None and _thread.is_alive() and _progress.get("version") == version:
            return {"state": "downloading", "installer_path": None, "reason": None,
                    "downloaded_bytes": int(_progress.get("downloaded") or 0),
                    "total_bytes": _progress.get("total")}
    pending = _read_pending()
    if pending and pending.get("version") == version:
        path = Path(str(pending.get("path", "")))
        # The recorded digest was checked at download; re-check that the file
        # is still the one we verified (it may have been replaced since).
        if path.is_file() and path.parent == updates_dir() and _sha256(path) == pending.get("sha256"):
            size = path.stat().st_size
            return {"state": "ready", "installer_path": str(path), "reason": None,
                    "downloaded_bytes": size, "total_bytes": size}
    with _lock:
        if version in _failure:
            return {"state": "failed", "installer_path": None, "reason": _failure[version],
                    "downloaded_bytes": 0, "total_bytes": None}
    return {"state": "none", "installer_path": None, "reason": None, "downloaded_bytes": 0, "total_bytes": None}


def _client():
    import httpx

    def only_github(response):
        if response.is_redirect:
            target = response.headers.get("location", "")
            target = str(response.request.url.join(target))
            if not _allowed_url(target):
                raise httpx.HTTPError(f"refused redirect to {urlparse(target).hostname}")

    return httpx.Client(timeout=TIMEOUT_S, follow_redirects=True, event_hooks={"response": [only_github]})


def _download(version: str, url: str, sha256: str | None, size: int | None) -> None:
    out_dir = updates_dir()
    name = Path(urlparse(url).path).name
    try:
        if not sha256:
            raise ValueError(NO_DIGEST)
        out_dir.mkdir(parents=True, exist_ok=True)
        part = out_dir / (name + ".part")
        final = out_dir / name
        total = 0
        with _client() as client, client.stream("GET", url) as resp:
            if resp.status_code != 200:
                raise ValueError(f"HTTP {resp.status_code}")
            with part.open("wb") as f:
                for chunk in resp.iter_bytes(CHUNK_BYTES):
                    if _cancel.is_set():
                        raise _Cancelled()
                    total += len(chunk)
                    if total > MAX_BYTES:
                        raise ValueError("installer larger than 1 GB")
                    f.write(chunk)
                    with _lock:
                        _progress["downloaded"] = total
        if size and total != size:
            raise ValueError(f"size {total} != published {size}")
        digest = _sha256(part)
        if sha256 and digest != sha256.lower():
            raise ValueError("SHA-256 does not match the published digest")
        part.replace(final)
        # Older installers are of no use once a newer one is verified.
        for old in out_dir.iterdir():
            if old.is_file() and old != final and old.name != PENDING:
                old.unlink(missing_ok=True)
        tmp = out_dir / (PENDING + ".tmp")
        tmp.write_text(json.dumps({"version": version, "path": str(final), "sha256": digest}), encoding="utf-8")
        tmp.replace(out_dir / PENDING)
        with _lock:
            _failure.pop(version, None)
    except _Cancelled:
        _remove_part(out_dir, name)        # the user stopped it: not a failure
    except Exception as exc:  # network, disk, verification - recorded; the user may try again
        with _lock:
            _failure[version] = str(exc)[:200]
        _remove_part(out_dir, name)


def _remove_part(out_dir: Path, name: str) -> None:
    try:
        (out_dir / (name + ".part")).unlink(missing_ok=True)
    except OSError:
        pass


def start(version: str, url: str, sha256: str | None, size: int | None) -> dict[str, Any]:
    """Start the download the user asked for, unless it is ready or running;
    returns ``status``. Refused (``failed`` with a reason) when the online
    toggles are off, the URL is not GitHub's, or the release has no digest."""
    global _thread
    current = status(version)
    if current["state"] in ("ready", "downloading"):
        return current
    refusal = None
    if not download_allowed():
        refusal = "Update checks are turned off in Settings."
    elif not _allowed_url(url):
        refusal = "The installer is not hosted on GitHub."
    elif not sha256:
        refusal = NO_DIGEST
    with _lock:
        if refusal is not None:
            _failure[version] = refusal
            return {"state": "failed", "installer_path": None, "reason": refusal,
                    "downloaded_bytes": 0, "total_bytes": None}
        if _thread is not None and _thread.is_alive():
            # One download at a time; it is for another version.
            return {"state": "downloading", "installer_path": None, "reason": None,
                    "downloaded_bytes": int(_progress.get("downloaded") or 0), "total_bytes": _progress.get("total")}
        _failure.pop(version, None)
        _cancel.clear()
        _progress.clear()
        _progress.update({"version": version, "downloaded": 0, "total": size})
        _thread = threading.Thread(target=_download, args=(version, url, sha256, size),
                                   name="khensu-update-download", daemon=True)
        _thread.start()
    return {"state": "downloading", "installer_path": None, "reason": None, "downloaded_bytes": 0, "total_bytes": size}


def cancel() -> None:
    """Stop the running download, if any; its partial file is removed."""
    _cancel.set()


def wait(timeout: float | None = None) -> None:
    """Block until the running download ends (tests)."""
    thread = _thread
    if thread is not None:
        thread.join(timeout)
