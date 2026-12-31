"""Screen control: the gates before it acts, and what it does once it may.

The desktop here is a fake (``_Desktop``), so the suite never moves the real
mouse; ``win32_screen.Win32Desktop`` is the same interface over user32."""
from __future__ import annotations

import contextlib
import os
import struct
import sys
import zlib

import pytest
from fastapi.testclient import TestClient

from khensu_services import mcp_server
from khensu_services.auth import verify_token
from khensu_services.daw import screen_control as sc
from khensu_services.server import app

from khensu_services.daw import autopilot as _autopilot


@pytest.fixture(autouse=True)
def user_allows_screen_control(monkeypatch):
    """These cases are about screen control's own safety rules. The autopilot
    ceiling (AUD-DAW-001, tests/test_autopilot.py) is set to the top so it is
    not what refuses."""
    monkeypatch.setattr(_autopilot, "ceiling", lambda: 4)


BOUNDS = {"left": 100, "top": 100, "width": 400, "height": 300}


class _Desktop:
    """One plugin window (id 7) at 90,90 .. 510,410, with room for mishaps."""

    def __init__(self) -> None:
        self.windows = {7: ("OldSynth (Master)", (90, 90, 510, 410))}
        self.programs = {7: "FL64.exe"}
        self.front = 1
        self.can_focus = True
        self.covered = False
        self.pointer = (5, 5)
        self.log: list[tuple] = []
        self.after_press = lambda: None

    def session(self):
        return contextlib.nullcontext()

    def find(self, title):
        return [(i, t) for i, (t, _r) in self.windows.items() if title.lower() in t.lower()]

    def program(self, window):
        return self.programs.get(window, "FL64.exe")

    def rect(self, window):
        return self.windows[window][1] if window in self.windows else None

    def bring_to_front(self, window):
        if self.can_focus:
            self.front = window

    def is_front(self, window):
        return self.front == window

    def owns_point(self, window, x, y):
        return not self.covered

    def cursor(self):
        return self.pointer

    def move(self, x, y):
        self.pointer = (x, y)
        self.log.append(("move", x, y))

    def button(self, name, down):
        self.log.append(("down" if down else "up", name))
        if not down:
            self.after_press()

    def keys(self, codes):
        self.log.append(("keys", tuple(codes)))

    def capture(self, left, top, width, height):
        self.log.append(("capture", left, top, width, height))
        return bytes([10, 20, 30, 0]) * (width * height)


@pytest.fixture
def desktop(monkeypatch):
    fake = _Desktop()
    monkeypatch.setattr(sc, "_desktop_factory", lambda: fake)
    monkeypatch.setattr(sc, "PAUSE_SEC", 0.0)
    return fake


@pytest.fixture
def backup(tmp_path):
    path = tmp_path / "project.flp"
    path.write_bytes(b"FLhd")
    return str(path)


def _live(actions, backup, **over):
    return sc.run_screen_control(**{"window_title": "OldSynth", "window_bounds": BOUNDS, "actions": actions,
                                    "backup_path": backup, "confirmed": True, "dry_run": False, **over})


# -- Gates -------------------------------------------------------------------------

@pytest.mark.parametrize("action", [
    {"action": "click", "x": 999, "y": 150}, {"action": "drag", "x": 150, "y": 150, "to_x": 150, "to_y": 900},
    {"action": "shell", "cmd": "whoami"}, {"action": "click"}, {"action": "click", "x": 150, "y": 150, "button": "x2"},
    {"action": "key", "key": "win+r"}, {"action": "key", "key": "alt+f4"}, {"action": "key", "key": "notakey"},
    {"action": "key", "key": ""},
    {"action": "key", "key": "ctrl+esc"}, {"action": "key", "key": "ctrl+shift+escape"}, {"action": "key", "key": "shift+esc"}])
def test_an_unsafe_action_is_refused_even_as_a_preview(desktop, action):
    with pytest.raises(sc.ScreenControlSafetyError):
        sc.run_screen_control(window_title="OldSynth", window_bounds=BOUNDS, actions=[action])
    assert desktop.log == []


@pytest.mark.parametrize("over", [{"confirmed": False}, {"dry_run": True}, {"confirmed": False, "autopilot_level": 4}])
def test_without_confirmation_it_only_describes_what_it_would_do(desktop, backup, over):
    res = _live([{"action": "click", "x": 150, "y": 150}], backup, **over)
    assert res["dry_run"] is True and res["executed_actions"] == [] and desktop.log == []
    assert res["window"] == {"title": "OldSynth (Master)", "left": 90, "top": 90, "width": 420, "height": 320}


def test_a_live_run_needs_a_backup_that_holds_something(desktop, tmp_path):
    empty = tmp_path / "empty.flp"
    empty.write_bytes(b"")
    for path in ("", str(tmp_path / "missing.flp"), str(empty)):
        with pytest.raises(sc.ScreenControlSafetyError, match="backup"):
            _live([{"action": "screenshot"}], path)
    assert desktop.log == []


@pytest.mark.parametrize("setup,message", [
    (lambda d: d.windows.clear(), "No open DAW window"),
    (lambda d: d.windows.update({8: ("OldSynth (Insert 2)", (0, 0, 900, 900))}), "More than one"),
    (lambda d: d.windows.update({7: ("OldSynth (Master)", (300, 300, 700, 700))}), "not where"),
    (lambda d: setattr(d, "can_focus", False), "in front")])
def test_it_does_not_start_on_the_wrong_window(desktop, backup, setup, message):
    setup(desktop)
    with pytest.raises(sc.ScreenControlSafetyError, match=message):
        _live([{"action": "click", "x": 150, "y": 150}], backup)
    assert desktop.log == []


@pytest.mark.parametrize("program", ["WindowsTerminal.exe", "cmd.exe", "chrome.exe", "explorer.exe", "Khensu Mixing.exe",
                                     "notreaper.exe", "FL64.exe.exe", "reaper-notes.exe", ""])
def test_only_a_daw_window_can_be_driven(desktop, backup, program):
    desktop.programs[7] = program
    with pytest.raises(sc.ScreenControlSafetyError, match="No open DAW window"):
        _live([{"action": "key", "key": "enter"}], backup)
    assert desktop.log == [] and desktop.front == 1
    # A preview does not say where another program's window is, either.
    assert _live([{"action": "screenshot"}], backup, dry_run=True)["window"] is None


@pytest.mark.parametrize("program", ["FL64.exe", "fl.exe", "FL64 (scaled).exe", "ilbridge.exe", "reaper.exe",
                                     "reaper_host64.exe", "Nuendo15.exe", "Cubase14.exe", "Ableton Live 12 Suite.exe",
                                     "Studio One.exe", "Bitwig Studio.exe", "ProTools.exe"])
def test_daws_and_their_plugin_bridges_can_be_driven(desktop, backup, program):
    desktop.programs[7] = program
    assert len(_live([{"action": "click", "x": 150, "y": 150}], backup)["executed_actions"]) == 1


def test_another_program_with_the_same_title_does_not_count(desktop, backup):
    desktop.windows[8] = ("OldSynth", (0, 0, 900, 900))
    desktop.programs[8] = "chrome.exe"
    _live([{"action": "click", "x": 150, "y": 150}], backup)
    assert desktop.front == 7


@pytest.mark.skipif(sys.platform != "win32", reason="Windows only")
def test_windows_names_the_program_behind_a_window():
    import ctypes
    from khensu_services.daw.win32_screen import Win32Desktop
    shell = ctypes.WinDLL("user32").GetShellWindow()
    if not shell:
        pytest.skip("no desktop session")
    assert Win32Desktop().program(shell).lower() == "explorer.exe"
    assert Win32Desktop().program(0) == ""


def test_an_exact_title_wins_over_longer_ones(desktop, backup):
    desktop.windows[8] = ("OldSynth", (0, 0, 900, 900))
    _live([{"action": "click", "x": 150, "y": 150}], backup)
    assert desktop.front == 8


# -- Acting ------------------------------------------------------------------------

def test_clicks_drags_and_keys_reach_the_window_in_order(desktop, backup):
    res = _live([{"action": "click", "x": 150, "y": 160, "button": "right"},
                 {"action": "drag", "x": 200, "y": 200, "to_x": 200, "to_y": 140},
                 {"action": "key", "key": "Ctrl+A"}, {"action": "key", "key": "enter"}], backup)
    assert len(res["executed_actions"]) == 4 and res["stopped_reason"] == ""
    log = [e for e in desktop.log if e[0] != "move" or e[1:] in ((150, 160), (200, 200), (200, 140))]
    assert log[:7] == [("move", 150, 160), ("down", "right"), ("up", "right"), ("move", 200, 200), ("down", "left"),
                       ("move", 200, 140), ("up", "left")]
    assert log[7:9] == [("keys", (0x11, ord("A"))), ("keys", (0x0D,))]
    assert desktop.pointer == (5, 5)                      # the mouse is handed back


def test_a_screenshot_is_a_png_of_the_declared_bounds(desktop, backup):
    res = _live([{"action": "screenshot"}], backup)
    path = res["executed_actions"][0]["result"]["image_path"]
    try:
        with open(path, "rb") as f:
            data = f.read()
        assert data[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", data[16:24]) == (400, 300)
        start = data.index(b"IDAT") + 4
        rows = zlib.decompress(data[start:start + struct.unpack(">I", data[start - 8:start - 4])[0]])
        assert len(rows) == 300 * (1 + 400 * 3) and rows[:4] == bytes([0, 30, 20, 10])      # BGR -> RGB
    finally:
        os.unlink(path)


@pytest.mark.parametrize("mishap,message", [
    (lambda d: setattr(d, "front", 1), "in front"),
    (lambda d: setattr(d, "covered", True), "covers"),
    (lambda d: d.windows.update({7: ("OldSynth (Master)", (0, 0, 420, 320))}), "moved"),
    (lambda d: d.windows.clear(), "closed"),
    (lambda d: setattr(d, "pointer", (800, 20)), "mouse")])
def test_it_stops_when_something_changes_between_two_actions(desktop, backup, mishap, message):
    desktop.after_press = lambda: mishap(desktop)
    res = _live([{"action": "click", "x": 150, "y": 150}, {"action": "click", "x": 160, "y": 160}], backup)
    assert len(res["executed_actions"]) == 1 and message in res["stopped_reason"]
    assert [e for e in desktop.log if e[0] == "down"] == [("down", "left")]


def test_a_drag_that_fails_halfway_lets_go_of_the_button(desktop, backup):
    def move(x, y):
        if y < 180:
            raise OSError("input blocked")
        desktop.pointer = (x, y)
    desktop.move = move
    res = _live([{"action": "drag", "x": 200, "y": 200, "to_x": 200, "to_y": 140}], backup)
    assert "input blocked" in res["stopped_reason"] and desktop.log[-1] == ("up", "left")


def test_route_and_mcp_tool(desktop, backup):
    saved = dict(app.dependency_overrides)
    app.dependency_overrides[verify_token] = lambda: None
    try:
        http = TestClient(app)

        def transport(method, url, headers, body):
            r = http.request(method, url.replace("http://127.0.0.1:47239", ""), json=body)
            return r.status_code, r.json()

        client = mcp_server.KhensuClient(token_reader=lambda: "tok", transport=transport)
        click = [{"action": "click", "x": 150, "y": 150}]
        assert mcp_server.tool_daw_screen_control(client, "OldSynth", BOUNDS, click)["result"]["dry_run"] is True
        done = mcp_server.tool_daw_screen_control(client, "OldSynth", BOUNDS, click, backup_path=backup,
                                                  confirmed=True, dry_run=False)
        assert len(done["result"]["executed_actions"]) == 1
    finally:
        app.dependency_overrides.clear()
        app.dependency_overrides.update(saved)


@pytest.mark.skipif(sys.platform == "win32", reason="Windows has a desktop driver")
def test_other_systems_say_that_it_is_windows_only(backup):
    with pytest.raises(RuntimeError, match="Windows"):
        _live([{"action": "screenshot"}], backup)


@pytest.mark.skipif(sys.platform != "win32", reason="user32")
def test_the_windows_driver_reads_the_real_desktop_without_touching_it():
    from khensu_services.daw.win32_screen import Win32Desktop
    real = Win32Desktop()
    with real.session():
        assert real.find("no window is called this 8c1f") == []
        x, y = real.cursor()
        assert isinstance(x, int) and isinstance(y, int)


def test_a_locked_screen_is_a_reason_and_not_a_crash(desktop, backup):
    def locked():
        raise OSError("Windows did not give the mouse position (a locked screen?).")
    desktop.cursor = locked
    saved = dict(app.dependency_overrides)
    app.dependency_overrides[verify_token] = lambda: None
    try:
        reply = TestClient(app).post("/daw/screen_control/run", json={
            "window_title": "OldSynth", "window_bounds": BOUNDS, "backup_path": backup, "confirmed": True,
            "dry_run": False, "actions": [{"action": "click", "x": 150, "y": 150}]})
        assert reply.status_code == 503 and "locked screen" in reply.json()["detail"]
    finally:
        app.dependency_overrides.clear()
        app.dependency_overrides.update(saved)


def test_a_finished_run_is_reported_when_the_mouse_cannot_be_put_back(desktop, backup):
    def move(x, y):
        if (x, y) == (5, 5):
            raise OSError("locked")
        desktop.pointer = (x, y)
    desktop.move = move
    res = _live([{"action": "click", "x": 150, "y": 150}], backup)
    assert len(res["executed_actions"]) == 1 and res["stopped_reason"] == ""
