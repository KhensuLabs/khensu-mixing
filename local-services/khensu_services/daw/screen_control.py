"""Screen control: the last resort for a plugin window with no parameters.

Clicks, drags, keys and screenshots in one named window of a DAW (or of its
plugin bridge); no other program's window is ever a target. A plan is checked
whole, then shown; it runs only with ``confirmed=True``, ``dry_run=False`` and
a project backup on disk, at every autopilot level.

While it runs, each action first checks that the window is still open, where
it was, in front and not covered at that point, and that the mouse is where
the last action left it. Anything else stops the run: either the plan no
longer fits the screen, or someone took the mouse.
"""
from __future__ import annotations

import contextlib
import os
import re
import struct
import sys
import tempfile
import threading
import time
import zlib
from typing import Any, Callable, ContextManager, Protocol

from khensu_services.common.local_paths import require_local_path

ALLOWED_ACTIONS = frozenset({"screenshot", "click", "drag", "key"})
MAX_ACTIONS = 100
PAUSE_SEC = 0.05
_DRAG_STEPS = 12
_MOUSE_SLACK_PX = 3
_BUTTONS = frozenset({"left", "right", "middle"})

# The programs whose windows may be driven. Typing into anything else (a
# terminal, a browser) would let a caller do far more than turn a knob.
_DAW_PROGRAMS = re.compile(
    r"(fl(64)?( \(scaled\))?|ilbridge|reaper(_host(32|64))?|(cubase|nuendo)\d*|ableton live [\w ]+"
    r"|studio one|bitwig studio|bitwigpluginhost[\w-]*|protools|reason|cakewalk)\.exe", re.IGNORECASE)

# Windows virtual-key codes. No Win or Alt: those reach beyond the window.
_MODIFIERS = {"ctrl": 0x11, "shift": 0x10}
_KEYS = {"enter": 0x0D, "tab": 0x09, "escape": 0x1B, "esc": 0x1B, "space": 0x20, "backspace": 0x08, "delete": 0x2E,
         "home": 0x24, "end": 0x23, "pageup": 0x21, "pagedown": 0x22, "left": 0x25, "up": 0x26, "right": 0x27,
         "down": 0x28, "-": 0xBD, ".": 0xBE, ",": 0xBC,
         **{c: ord(c.upper()) for c in "abcdefghijklmnopqrstuvwxyz0123456789"}}


class ScreenControlSafetyError(ValueError):
    """A plan that breaks a rule, or a screen it does not fit; nothing was done."""


class _Stopped(Exception):
    """The screen changed under a running plan."""


class Desktop(Protocol):
    """What running a plan needs from the window system (``win32_screen``)."""

    def session(self) -> ContextManager[None]: ...
    def find(self, title: str) -> list[tuple[int, str]]: ...
    def program(self, window: int) -> str: ...
    def rect(self, window: int) -> tuple[int, int, int, int] | None: ...
    def bring_to_front(self, window: int) -> None: ...
    def is_front(self, window: int) -> bool: ...
    def owns_point(self, window: int, x: int, y: int) -> bool: ...
    def cursor(self) -> tuple[int, int]: ...
    def move(self, x: int, y: int) -> None: ...
    def button(self, name: str, down: bool) -> None: ...
    def keys(self, codes: list[int]) -> None: ...
    def capture(self, left: int, top: int, width: int, height: int) -> bytes: ...


# ---------------------------------------------------------------------------
# Checking a plan
# ---------------------------------------------------------------------------
def _bounds(raw: dict[str, Any]) -> tuple[int, int, int, int]:
    try:
        left, top, width, height = (int(raw[k]) for k in ("left", "top", "width", "height"))
    except (KeyError, TypeError, ValueError) as exc:
        raise ScreenControlSafetyError("window_bounds needs left, top, width and height in pixels.") from exc
    if not (0 < width <= 16384 and 0 < height <= 16384):
        raise ScreenControlSafetyError("window_bounds must have positive width and height.")
    return left, top, width, height


def _point(raw: dict[str, Any], x_key: str, y_key: str, bounds: tuple[int, int, int, int]) -> tuple[int, int]:
    try:
        x, y = int(raw[x_key]), int(raw[y_key])
    except (KeyError, TypeError, ValueError) as exc:
        raise ScreenControlSafetyError(f"needs {x_key} and {y_key} in screen pixels.") from exc
    left, top, width, height = bounds
    if not (left <= x < left + width and top <= y < top + height):
        raise ScreenControlSafetyError(
            f"point ({x}, {y}) is outside the target window bounds ({left}, {top}, {width}x{height}).")
    return x, y


def key_codes(key: str) -> list[int]:
    """``"ctrl+a"`` as virtual-key codes, modifiers first."""
    *modifiers, last = [part.strip().lower() for part in key.split("+")]
    if last not in _KEYS or any(m not in _MODIFIERS for m in modifiers) or len(set(modifiers)) != len(modifiers):
        raise ScreenControlSafetyError(
            f"key {key!r} is not allowed; use a letter, digit or editing key, with ctrl or shift.")
    if modifiers and last in ("esc", "escape"):
        # Windows takes these itself: Ctrl+Esc opens Start, Ctrl+Shift+Esc Task Manager.
        raise ScreenControlSafetyError(f"key {key!r} is not allowed; Windows acts on it, not the window.")
    return [_MODIFIERS[m] for m in modifiers] + [_KEYS[last]]


def validate_actions(actions: list[dict[str, Any]], window_bounds: dict[str, Any]) -> list[dict[str, Any]]:
    """Every action, cleaned, or ``ScreenControlSafetyError`` for the first bad one."""
    bounds = _bounds(window_bounds)
    if len(actions) > MAX_ACTIONS:
        raise ScreenControlSafetyError(f"At most {MAX_ACTIONS} actions in one plan.")
    checked: list[dict[str, Any]] = []
    for number, raw in enumerate(actions, start=1):
        kind = str(raw.get("action") or "").lower().strip()
        clean: dict[str, Any] = {"action": kind}
        try:
            if kind not in ALLOWED_ACTIONS:
                raise ScreenControlSafetyError(f"{kind!r} is not one of {sorted(ALLOWED_ACTIONS)}.")
            if kind in ("click", "drag"):
                clean["x"], clean["y"] = _point(raw, "x", "y", bounds)
            if kind == "drag":
                clean["to_x"], clean["to_y"] = _point(raw, "to_x", "to_y", bounds)
            if kind == "click":
                clean["button"] = str(raw.get("button") or "left").lower()
                if clean["button"] not in _BUTTONS:
                    raise ScreenControlSafetyError(f"button must be one of {sorted(_BUTTONS)}.")
            if kind == "key":
                clean["key"] = str(raw.get("key") or "").strip()
                key_codes(clean["key"])
        except ScreenControlSafetyError as exc:
            raise ScreenControlSafetyError(f"Action {number}: {exc}") from None
        checked.append(clean)
    return checked


# ---------------------------------------------------------------------------
# Running one
# ---------------------------------------------------------------------------
def _png(pixels: bytes, width: int, height: int) -> bytes:
    """8-bit RGB PNG of top-down BGRX pixels."""
    rows = bytearray()
    for y in range(height):
        row = pixels[y * width * 4:(y + 1) * width * 4]
        rgb = bytearray(width * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = row[2::4], row[1::4], row[0::4]
        rows += b"\x00" + rgb

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b""))


class _Run:
    """One plan on one window."""

    def __init__(self, desktop: Desktop, window: int, bounds: tuple[int, int, int, int]) -> None:
        self.desktop, self.window, self.bounds = desktop, window, bounds
        self.rect = desktop.rect(window)
        self.pointer = desktop.cursor()

    def check(self, *points: tuple[int, int]) -> None:
        rect = self.desktop.rect(self.window)
        if rect is None:
            raise _Stopped("The window was closed.")
        if rect != self.rect:
            raise _Stopped("The window moved or changed size.")
        if not self.desktop.is_front(self.window):
            raise _Stopped("The window is no longer in front.")
        x, y = self.desktop.cursor()
        if max(abs(x - self.pointer[0]), abs(y - self.pointer[1])) > _MOUSE_SLACK_PX:
            raise _Stopped("Someone moved the mouse.")
        for point in points:
            if not self.desktop.owns_point(self.window, *point):
                raise _Stopped(f"Another window covers the point {point}.")

    def move(self, x: int, y: int) -> None:
        self.desktop.move(x, y)
        self.pointer = (x, y)

    def press(self, button: str, then: Callable[[], None] = lambda: None) -> None:
        """Hold ``button`` for ``then``; it is let go whatever happens."""
        self.desktop.button(button, True)
        try:
            time.sleep(PAUSE_SEC)
            then()
        finally:
            self.desktop.button(button, False)

    def perform(self, action: dict[str, Any]) -> dict[str, Any]:
        kind = action["action"]
        if kind == "screenshot":
            self.check()
            left, top, width, height = self.bounds
            data = _png(self.desktop.capture(left, top, width, height), width, height)
            handle, path = tempfile.mkstemp(prefix="khensu_screen_", suffix=".png")
            with os.fdopen(handle, "wb") as f:
                f.write(data)
            return {"image_path": path, "width": width, "height": height}
        if kind == "key":
            self.check()
            self.desktop.keys(key_codes(action["key"]))
            return {"ok": True}
        x, y = action["x"], action["y"]
        if kind == "click":
            self.check((x, y))
            self.move(x, y)
            self.press(action["button"])
            return {"ok": True}
        to_x, to_y = action["to_x"], action["to_y"]
        self.check((x, y), (to_x, to_y))
        self.move(x, y)

        def glide() -> None:
            for step in range(1, _DRAG_STEPS + 1):
                part = step / _DRAG_STEPS
                self.move(round(x + (to_x - x) * part), round(y + (to_y - y) * part))
                time.sleep(PAUSE_SEC / 4)
        self.press("left", glide)
        return {"ok": True}


def _open_desktop() -> Desktop:
    if sys.platform != "win32":
        raise RuntimeError("Screen control works on Windows only.")
    from khensu_services.daw.win32_screen import Win32Desktop
    return Win32Desktop()


_desktop_factory: Callable[[], Desktop] = _open_desktop
_one_run_at_a_time = threading.Lock()


def _target(desktop: Desktop, title: str) -> int:
    """The one open DAW window this title means; an exact title beats a partial one."""
    found = [w for w in desktop.find(title) if _DAW_PROGRAMS.fullmatch(desktop.program(w[0]))]
    exact = [w for w in found if w[1].strip().lower() == title.lower()]
    found = exact or found
    if not found:
        raise ScreenControlSafetyError(f"No open DAW window has {title!r} in its title.")
    if len(found) > 1:
        raise ScreenControlSafetyError(
            f"More than one window matches {title!r}: {', '.join(repr(t) for _w, t in found[:5])}.")
    return found[0][0]


def _describe(desktop: Desktop, title: str) -> dict[str, Any] | None:
    try:
        window = _target(desktop, title)
    except ScreenControlSafetyError:
        return None
    rect = desktop.rect(window)
    if rect is None:
        return None
    name = next((t for w, t in desktop.find(title) if w == window), title)
    return {"title": name, "left": rect[0], "top": rect[1], "width": rect[2] - rect[0], "height": rect[3] - rect[1]}


def _execute(desktop: Desktop, title: str, bounds: tuple[int, int, int, int], actions: list[dict[str, Any]],
             result: dict[str, Any]) -> None:
    window = _target(desktop, title)
    rect = desktop.rect(window)
    left, top, width, height = bounds
    if rect is None or not (rect[0] <= left and rect[1] <= top
                            and left + width <= rect[2] and top + height <= rect[3]):
        raise ScreenControlSafetyError(f"The window is not where window_bounds says; it is at {rect}.")
    desktop.bring_to_front(window)
    time.sleep(PAUSE_SEC)
    if not desktop.is_front(window):
        raise ScreenControlSafetyError("Windows did not let Khensu bring the window in front. Click it, then retry.")
    home = desktop.cursor()
    run = _Run(desktop, window, bounds)
    for number, action in enumerate(actions, start=1):
        try:
            done = run.perform(action)
        except (_Stopped, OSError) as exc:
            result["stopped_reason"] = f"Stopped at action {number}: {exc}"
            return                       # leave the mouse to whoever has it
        result["executed_actions"].append({"action": action, "result": done})
        time.sleep(PAUSE_SEC)
    with contextlib.suppress(OSError):
        desktop.move(*home)


def run_screen_control(
    *,
    window_title: str,
    window_bounds: dict[str, Any],
    actions: list[dict[str, Any]],
    backup_path: str = "",
    confirmed: bool = False,
    dry_run: bool = True,
    autopilot_level: int = 1,
) -> dict[str, Any]:
    """Check a plan, and carry it out when it is confirmed. Blocking."""
    title = window_title.strip()
    if not title:
        raise ScreenControlSafetyError("window_title is required.")
    planned = validate_actions(actions, window_bounds)
    live = confirmed and not dry_run
    backup = backup_path.strip()
    backup_verified = False
    if backup:
        require_local_path(backup, "Project backup")
        backup_verified = os.path.isfile(backup) and os.path.getsize(backup) > 0
    if live and not backup_verified:
        raise ScreenControlSafetyError("Screen control needs a project backup on disk (backup_path) before it acts.")

    result: dict[str, Any] = {
        "window_title": title,
        "window_bounds": dict(window_bounds),
        "window": None,
        "backup_path": backup,
        "backup_verified": backup_verified,
        "autopilot_level": int(autopilot_level),
        "dry_run": not live,
        "confirmation_required": not confirmed,
        "planned_actions": planned,
        "executed_actions": [],
        "stopped_reason": "",
    }
    try:
        desktop = _desktop_factory()
    except RuntimeError:
        if live:
            raise
        return result
    with desktop.session():
        result["window"] = _describe(desktop, title)
        if not live:
            return result
        if not _one_run_at_a_time.acquire(blocking=False):
            raise RuntimeError("Another screen-control plan is running.")
        try:
            _execute(desktop, title, _bounds(window_bounds), planned, result)
        finally:
            _one_run_at_a_time.release()
    return result

