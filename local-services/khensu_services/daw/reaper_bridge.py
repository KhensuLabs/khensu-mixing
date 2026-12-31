"""Phase 1 second DAW target: Reaper bridge over Reaper's built-in Web Interface.

Reaper exposes a lightweight local HTTP control surface (Preferences -> Control/OSC/web
-> Add -> Web browser interface, default ``http://127.0.0.1:8080``). The bridge enforces
loopback-only URLs via ``is_loopback_http_url`` and mirrors the FL Studio bridge surface
(status, mixer_list, mixer_set, transport, undo, cleanup_plan) with ``dry_run`` on writes.
"""
from __future__ import annotations

import math
import os
from typing import Any, Callable

from khensu_services.common.online import is_loopback_http_url
from khensu_services.daw.cleanup import build_cleanup_plan

DEFAULT_REAPER_URL = "http://127.0.0.1:8080"
_TIMEOUT_SEC = 2.0

# Reaper built-in action IDs
_ACTION_PLAY = 1007
_ACTION_STOP = 1016
_ACTION_UNDO = 40029


class ReaperBridgeError(RuntimeError):
    """Base error for Reaper web-bridge failures."""


class ReaperBridgeUnavailableError(ReaperBridgeError):
    """Raised when Reaper's local Web Interface is unreachable or misconfigured."""


def _vol_linear_to_db(vol: float) -> float:
    if vol <= 1e-6:
        return -96.0
    return round(20.0 * math.log10(vol), 2)


def _db_to_vol_linear(db: float) -> float:
    if db <= -96.0:
        return 0.0
    return max(0.0, min(4.0, 10.0 ** (db / 20.0)))


HttpGetFn = Callable[[str, float], str]


def _default_http_get(url: str, timeout_sec: float) -> str:
    import httpx
    try:
        with httpx.Client(timeout=timeout_sec, follow_redirects=False) as client:
            res = client.get(url)
            res.raise_for_status()
            return res.text
    except httpx.HTTPError as exc:
        raise ReaperBridgeUnavailableError(
            f"Could not reach Reaper Web Interface at {url} ({type(exc).__name__})."
        ) from exc


class ReaperBridge:
    """Client for Reaper's local HTTP Web Interface (loopback-only)."""

    def __init__(self, base_url: str | None = None, *,
                 http_get: HttpGetFn | None = None,
                 timeout_sec: float = _TIMEOUT_SEC) -> None:
        raw_url = (base_url or os.environ.get("KHENSU_REAPER_URL", "") or DEFAULT_REAPER_URL).rstrip("/")
        if not is_loopback_http_url(raw_url):
            raise ReaperBridgeUnavailableError(f"Reaper bridge URL must be loopback: {raw_url!r}")
        self.base_url = raw_url
        self._http_get: HttpGetFn = http_get or _default_http_get
        self._timeout = timeout_sec

    def _call(self, command: str) -> str:
        return self._http_get(f"{self.base_url}/_/{command}", self._timeout)

    def transport_state(self) -> dict[str, Any]:
        body = self._call("TRANSPORT")
        for line in body.splitlines():
            parts = line.split("\t")
            if parts and parts[0] == "TRANSPORT" and len(parts) >= 4:
                playstate = int(parts[1])
                pos_sec = round(float(parts[2]), 3)
                repeat = bool(int(parts[3]))
                return {
                    "playing": bool(playstate & 1),
                    "paused": bool(playstate & 2),
                    "recording": bool(playstate & 4),
                    "position_sec": pos_sec,
                    "repeat": repeat,
                }
        raise ReaperBridgeUnavailableError("Unexpected TRANSPORT reply from Reaper.")

    def status(self) -> dict[str, Any]:
        try:
            tr = self.transport_state()
            return {"connected": True, "url": self.base_url, "transport": tr}
        except ReaperBridgeError as exc:
            return {"connected": False, "url": self.base_url, "transport": None, "error": str(exc)}

    def mixer_list(self) -> list[dict[str, Any]]:
        body = self._call("TRACK")
        tracks: list[dict[str, Any]] = []
        for line in body.splitlines():
            parts = line.split("\t")
            if not parts or parts[0] != "TRACK" or len(parts) < 6:
                continue
            idx = int(parts[1])
            name = parts[2]
            flags = int(parts[3])
            vol = float(parts[4])
            pan = float(parts[5])
            tracks.append({
                "index": idx,
                "name": name,
                "colour": 0,
                "volume_db": _vol_linear_to_db(vol),
                "pan": round(pan, 4),
                "mute": bool(flags & 8),
                "solo": bool(flags & 16),
                "routing": [],
                "plugins": [],
            })
        return tracks

    def mixer_set(self, track: int, *, volume_db: float | None = None, pan: float | None = None,
                  mute: bool | None = None, solo: bool | None = None,
                  dry_run: bool = False) -> dict[str, Any]:
        planned: dict[str, Any] = {"track": track}
        cmds: list[str] = []
        if volume_db is not None:
            planned["volume_db"] = float(volume_db)
            cmds.append(f"SET/TRACK/{track}/VOL/{_db_to_vol_linear(float(volume_db)):.6f}")
        if pan is not None:
            clamped_pan = max(-1.0, min(1.0, float(pan)))
            planned["pan"] = clamped_pan
            cmds.append(f"SET/TRACK/{track}/PAN/{clamped_pan:.4f}")
        if mute is not None:
            planned["mute"] = bool(mute)
            cmds.append(f"SET/TRACK/{track}/MUTE/{1 if mute else 0}")
        if solo is not None:
            planned["solo"] = bool(solo)
            cmds.append(f"SET/TRACK/{track}/SOLO/{1 if solo else 0}")
        if dry_run:
            return {"dry_run": True, "cmd": "reaper.mixer_set", "planned": planned}
        if cmds:
            self._call(";".join(cmds))
        return planned

    def transport(self, action: str, *, position_sec: float | None = None,
                  dry_run: bool = False) -> dict[str, Any]:
        act = action.lower().strip()
        if act not in ("play", "stop", "seek"):
            raise ValueError(f"Unsupported Reaper transport action: {action!r}")
        if act == "seek" and position_sec is None:
            raise ValueError("transport('seek') requires position_sec")
        if dry_run:
            return {"dry_run": True, "cmd": f"reaper.transport.{act}", "position_sec": position_sec}
        if act == "play":
            self._call(str(_ACTION_PLAY))
        elif act == "stop":
            self._call(str(_ACTION_STOP))
        else:
            self._call(f"SET/POS/{max(0.0, float(position_sec)):.3f}")
        return self.transport_state()

    def undo(self, *, dry_run: bool = False) -> dict[str, Any]:
        if dry_run:
            return {"dry_run": True, "cmd": "reaper.undo"}
        self._call(str(_ACTION_UNDO))
        return {"undone": True}

    def cleanup_plan(self, findings: list[dict[str, Any]] | None = None) -> dict[str, Any]:
        return build_cleanup_plan(self.mixer_list(), findings)


_reaper_factory: Callable[[], ReaperBridge] | None = None


def get_reaper_bridge() -> ReaperBridge:
    if _reaper_factory is not None:
        return _reaper_factory()
    return ReaperBridge()


def set_reaper_bridge_factory(factory: Callable[[], ReaperBridge] | None) -> None:
    global _reaper_factory
    _reaper_factory = factory
