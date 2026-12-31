"""The Windows desktop for ``screen_control``: find a window, look, click, type.

Plain user32 / gdi32 through ctypes. All coordinates are physical pixels:
``session()`` makes the calling thread per-monitor DPI aware, so they mean the
same on a scaled display. Windows only; imported by ``screen_control`` when a
plan needs the screen."""
from __future__ import annotations

import ctypes
import ntpath
from contextlib import contextmanager
from ctypes import wintypes
from typing import Iterator

_user32 = ctypes.WinDLL("user32", use_last_error=True)
_gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
_kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

_GA_ROOT = 2
_SW_RESTORE = 9
_PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
_PER_MONITOR_AWARE_V2 = ctypes.c_void_p(-4)
_INPUT_MOUSE, _INPUT_KEYBOARD = 0, 1
_KEYEVENTF_KEYUP = 0x0002
_BUTTON_FLAGS = {"left": (0x0002, 0x0004), "right": (0x0008, 0x0010), "middle": (0x0020, 0x0040)}
_SRCCOPY = 0x00CC0020
_CAPTUREBLT = 0x40000000


class _MouseInput(ctypes.Structure):
    _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG), ("mouseData", wintypes.DWORD),
                ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


class _KeyInput(ctypes.Structure):
    _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD),
                ("time", wintypes.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


class _InputUnion(ctypes.Union):
    _fields_ = [("mi", _MouseInput), ("ki", _KeyInput)]


class _Input(ctypes.Structure):
    _fields_ = [("type", wintypes.DWORD), ("u", _InputUnion)]


class _BitmapInfoHeader(ctypes.Structure):
    _fields_ = [("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG), ("biHeight", wintypes.LONG),
                ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", wintypes.LONG),
                ("biYPelsPerMeter", wintypes.LONG), ("biClrUsed", wintypes.DWORD),
                ("biClrImportant", wintypes.DWORD)]


_EnumProc = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


def _declare() -> None:
    """Argument types: a handle passed as a default C int loses its top half."""
    h, i, b = wintypes.HWND, ctypes.c_int, wintypes.BOOL
    for lib, name, returns, args in (
            (_user32, "EnumWindows", b, (_EnumProc, wintypes.LPARAM)),
            (_user32, "EnumChildWindows", b, (h, _EnumProc, wintypes.LPARAM)),
            (_user32, "IsWindowVisible", b, (h,)), (_user32, "IsWindow", b, (h,)), (_user32, "IsIconic", b, (h,)),
            (_user32, "IsChild", b, (h, h)),
            (_user32, "GetWindowTextLengthW", i, (h,)), (_user32, "GetWindowTextW", i, (h, wintypes.LPWSTR, i)),
            (_user32, "GetWindowRect", b, (h, ctypes.POINTER(wintypes.RECT))),
            (_user32, "GetAncestor", h, (h, wintypes.UINT)), (_user32, "GetForegroundWindow", h, ()),
            (_user32, "SetForegroundWindow", b, (h,)), (_user32, "BringWindowToTop", b, (h,)),
            (_user32, "ShowWindow", b, (h, i)), (_user32, "WindowFromPoint", h, (wintypes.POINT,)),
            (_user32, "GetWindowThreadProcessId", wintypes.DWORD, (h, ctypes.POINTER(wintypes.DWORD))),
            (_user32, "AttachThreadInput", b, (wintypes.DWORD, wintypes.DWORD, b)),
            (_user32, "GetCursorPos", b, (ctypes.POINTER(wintypes.POINT),)), (_user32, "SetCursorPos", b, (i, i)),
            (_user32, "SendInput", wintypes.UINT, (wintypes.UINT, ctypes.POINTER(_Input), i)),
            (_user32, "SetThreadDpiAwarenessContext", ctypes.c_void_p, (ctypes.c_void_p,)),
            (_user32, "GetDC", wintypes.HDC, (h,)), (_user32, "ReleaseDC", i, (h, wintypes.HDC)),
            (_gdi32, "CreateCompatibleDC", wintypes.HDC, (wintypes.HDC,)),
            (_gdi32, "CreateCompatibleBitmap", wintypes.HBITMAP, (wintypes.HDC, i, i)),
            (_gdi32, "SelectObject", wintypes.HGDIOBJ, (wintypes.HDC, wintypes.HGDIOBJ)),
            (_gdi32, "BitBlt", b, (wintypes.HDC, i, i, i, i, wintypes.HDC, i, i, wintypes.DWORD)),
            (_gdi32, "GetDIBits", i, (wintypes.HDC, wintypes.HBITMAP, wintypes.UINT, wintypes.UINT, ctypes.c_void_p,
                                      ctypes.POINTER(_BitmapInfoHeader), wintypes.UINT)),
            (_gdi32, "DeleteObject", b, (wintypes.HGDIOBJ,)), (_gdi32, "DeleteDC", b, (wintypes.HDC,)),
            (_kernel32, "OpenProcess", wintypes.HANDLE, (wintypes.DWORD, b, wintypes.DWORD)),
            (_kernel32, "QueryFullProcessImageNameW", b, (wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR,
                                                          ctypes.POINTER(wintypes.DWORD))),
            (_kernel32, "CloseHandle", b, (wintypes.HANDLE,)),
            (_kernel32, "GetCurrentThreadId", wintypes.DWORD, ())):
        fn = getattr(lib, name)
        fn.restype, fn.argtypes = returns, args


_declare()


def _title(window: int) -> str:
    text = ctypes.create_unicode_buffer(_user32.GetWindowTextLengthW(window) + 1)
    _user32.GetWindowTextW(window, text, len(text))
    return text.value


def _root(window: int | None) -> int | None:
    return _user32.GetAncestor(window, _GA_ROOT) if window else None


def _send(*inputs: _Input) -> None:
    batch = (_Input * len(inputs))(*inputs)
    if _user32.SendInput(len(inputs), batch, ctypes.sizeof(_Input)) != len(inputs):
        raise OSError("Windows blocked the input (a window running as administrator, or a locked screen).")


def _key(code: int, up: bool) -> _Input:
    return _Input(_INPUT_KEYBOARD, _InputUnion(ki=_KeyInput(code, 0, _KEYEVENTF_KEYUP if up else 0, 0, 0)))


class Win32Desktop:
    @contextmanager
    def session(self) -> Iterator[None]:
        before = _user32.SetThreadDpiAwarenessContext(_PER_MONITOR_AWARE_V2)
        try:
            yield
        finally:
            if before:
                _user32.SetThreadDpiAwarenessContext(before)

    def find(self, title: str) -> list[tuple[int, str]]:
        """Visible windows with ``title`` in their title: top-level ones, and
        the ones inside them (a DAW shows plugin windows as children)."""
        wanted = title.lower()
        found: dict[int, str] = {}

        def look(window: int, _param: int) -> bool:
            if _user32.IsWindowVisible(window):
                name = _title(window)
                if wanted in name.lower():
                    found[window] = name
            return True

        @_EnumProc
        def child(window: int, param: int) -> bool:
            return look(window, param)

        @_EnumProc
        def top(window: int, param: int) -> bool:
            look(window, param)
            if _user32.IsWindowVisible(window):
                _user32.EnumChildWindows(window, child, 0)
            return True

        _user32.EnumWindows(top, 0)
        return list(found.items())

    def program(self, window: int) -> str:
        """File name of the program that owns the window; empty when Windows won't say."""
        pid = wintypes.DWORD()
        if not _user32.GetWindowThreadProcessId(window, ctypes.byref(pid)):
            return ""
        process = _kernel32.OpenProcess(_PROCESS_QUERY_LIMITED_INFORMATION, False, pid.value)
        if not process:
            return ""
        try:
            path = ctypes.create_unicode_buffer(32768)
            size = wintypes.DWORD(len(path))
            known = _kernel32.QueryFullProcessImageNameW(process, 0, path, ctypes.byref(size))
            return ntpath.basename(path.value) if known else ""
        finally:
            _kernel32.CloseHandle(process)

    def rect(self, window: int) -> tuple[int, int, int, int] | None:
        area = wintypes.RECT()
        if not _user32.IsWindow(window) or not _user32.IsWindowVisible(window) or _user32.IsIconic(_root(window)) \
                or not _user32.GetWindowRect(window, ctypes.byref(area)):
            return None
        return area.left, area.top, area.right, area.bottom

    def bring_to_front(self, window: int) -> None:
        root = _root(window)
        if self.is_front(window):
            return
        if _user32.IsIconic(root):
            _user32.ShowWindow(root, _SW_RESTORE)
        # Windows lets only the thread with the input focus hand it on.
        me = _kernel32.GetCurrentThreadId()
        front = _user32.GetWindowThreadProcessId(_user32.GetForegroundWindow(), None)
        attached = bool(front) and front != me and bool(_user32.AttachThreadInput(me, front, True))
        try:
            _user32.BringWindowToTop(root)
            _user32.SetForegroundWindow(root)
        finally:
            if attached:
                _user32.AttachThreadInput(me, front, False)

    def is_front(self, window: int) -> bool:
        return _root(_user32.GetForegroundWindow()) == _root(window)

    def owns_point(self, window: int, x: int, y: int) -> bool:
        at = _user32.WindowFromPoint(wintypes.POINT(x, y))
        return bool(at) and (at == window or bool(_user32.IsChild(window, at)))

    def cursor(self) -> tuple[int, int]:
        at = wintypes.POINT()
        if not _user32.GetCursorPos(ctypes.byref(at)):
            raise OSError("Windows did not give the mouse position (a locked screen?).")
        return at.x, at.y

    def move(self, x: int, y: int) -> None:
        if not _user32.SetCursorPos(x, y):
            raise OSError("Windows did not let the mouse move.")

    def button(self, name: str, down: bool) -> None:
        flags = _BUTTON_FLAGS[name][0 if down else 1]
        _send(_Input(_INPUT_MOUSE, _InputUnion(mi=_MouseInput(0, 0, 0, flags, 0, 0))))

    def keys(self, codes: list[int]) -> None:
        _send(*[_key(c, False) for c in codes], *[_key(c, True) for c in reversed(codes)])

    def capture(self, left: int, top: int, width: int, height: int) -> bytes:
        """Top-down BGRX pixels of a screen area."""
        screen = _user32.GetDC(None)
        memory = _gdi32.CreateCompatibleDC(screen)
        bitmap = _gdi32.CreateCompatibleBitmap(screen, width, height)
        try:
            previous = _gdi32.SelectObject(memory, bitmap)
            copied = _gdi32.BitBlt(memory, 0, 0, width, height, screen, left, top, _SRCCOPY | _CAPTUREBLT)
            _gdi32.SelectObject(memory, previous)
            header = _BitmapInfoHeader(ctypes.sizeof(_BitmapInfoHeader), width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
            pixels = ctypes.create_string_buffer(width * height * 4)
            if not copied or _gdi32.GetDIBits(memory, bitmap, 0, height, pixels, ctypes.byref(header), 0) != height:
                raise OSError("Windows did not give a screenshot.")
            return pixels.raw
        finally:
            _gdi32.DeleteObject(bitmap)
            _gdi32.DeleteDC(memory)
            _user32.ReleaseDC(None, screen)
