# name=Khensu Bridge
# url=https://github.com/KhensuLabs/Khensunian-Mixing
"""FL Studio MIDI Controller Script for the Khensu Mixing SysEx v1 bridge.

Install into:
    <FL Studio user data>\\Settings\\Hardware\\Khensu Bridge\\device_KhensuBridge.py

Enable both loopMIDI ports ("Khensu to FL" and "FL to Khensu") in FL Studio
MIDI Settings with "Khensu Bridge" as controller type and matching port numbers.

Security:
    All incoming SysEx commands are dispatched strictly through ALLOWED_COMMANDS.
    No eval(), exec(), or dynamic attribute resolution is ever performed.
"""
from __future__ import annotations

import json
import math
import re
from typing import Any

# FL Studio built-in modules (injected as stubs when unit-tested outside FL).
try:
    import channels  # type: ignore[import-not-found]
    import device  # type: ignore[import-not-found]
    import general  # type: ignore[import-not-found]
    import mixer  # type: ignore[import-not-found]
    import plugins  # type: ignore[import-not-found]
    import transport  # type: ignore[import-not-found]
    import ui  # type: ignore[import-not-found]
except ImportError:  # pragma: no cover - outside FL Studio before stub injection
    channels = None
    device = None
    general = None
    mixer = None
    plugins = None
    transport = None
    ui = None

SCRIPT_VERSION = "1.1.0"
PROTOCOL_VERSION = 0x01
SYSEX_START = 0xF0
SYSEX_END = 0xF7
SYSEX_MANUF_ID = 0x7D
SYSEX_APP_ID = 0x4B  # 'K'

MSG_REQUEST = 0x01
MSG_REPLY = 0x02
MSG_EVENT = 0x03
MSG_ERROR = 0x04
MAX_FRAME_PAYLOAD = 256
MAX_PARTS = 127  # the part count is one 7-bit byte
_MAX_REPLY_CACHE = 64

# A reply longer than this goes out in pages the caller asks for one by one
# (reply.page). A page is at most 4 bytes a character (UTF-8, or an escaped
# quote) and 8 packed bytes per 7, so it always fits one message's 127 parts.
_PAGE_CHARS = 6000
_MAX_PAGED_REPLIES = 4

# FL Studio API 45 (FL 2026.2+) supports 25 mixer effect slots; older builds support 10.
_API_25_SLOTS = 45
_API_GLOBAL_CHANNELS = 33  # channel calls take useGlobalIndex
_DEFAULT_UNDO_FLAGS = 32  # UF_KNOB: changes to an automated control
_SILENCE_DB = -96.0


def pack_7bit(raw: bytes) -> bytes:
    out = bytearray()
    for i in range(0, len(raw), 7):
        chunk = raw[i:i + 7]
        flags = 0
        for bit, b in enumerate(chunk):
            if b & 0x80:
                flags |= 1 << bit
        out.append(flags)
        for b in chunk:
            out.append(b & 0x7F)
    return bytes(out)


def unpack_7bit(packed: bytes) -> bytes:
    out = bytearray()
    n = len(packed)
    i = 0
    while i < n:
        flags = packed[i]
        if flags & 0x80:
            raise ValueError("MSB set in 7-bit flags")
        i += 1
        chunk = packed[i:i + 7]
        if not chunk:
            raise ValueError("Truncated 7-bit group")
        for bit, b in enumerate(chunk):
            if b & 0x80:
                raise ValueError("MSB set in 7-bit data")
            out.append(b | (0x80 if (flags & (1 << bit)) else 0))
        i += len(chunk)
    return bytes(out)


def encode_frames(msg_type: int, seq: int, payload: dict[str, Any]) -> list[bytes]:
    raw = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    packed = pack_7bit(raw)
    chunks = [packed[i:i + MAX_FRAME_PAYLOAD] for i in range(0, len(packed), MAX_FRAME_PAYLOAD)] or [b""]
    parts = len(chunks)
    if parts > MAX_PARTS:
        raise ValueError(f"Message too large ({parts} SysEx parts > {MAX_PARTS})")
    seq_hi = (seq >> 7) & 0x7F
    seq_lo = seq & 0x7F
    return [
        bytes([
            SYSEX_START,
            SYSEX_MANUF_ID,
            SYSEX_APP_ID,
            PROTOCOL_VERSION,
            msg_type & 0x7F,
            seq_hi,
            seq_lo,
            part & 0x7F,
            parts & 0x7F,
        ]) + chunk + bytes([SYSEX_END])
        for part, chunk in enumerate(chunks)
    ]


class _Reassembler:
    def __init__(self) -> None:
        self._pending: dict[tuple[int, int], tuple[int, dict[int, bytes]]] = {}

    def feed(self, raw_sysex: bytes) -> tuple[int, int, dict[str, Any]] | None:
        data = bytes(raw_sysex)
        if data and data[0] == SYSEX_START:
            data = data[1:]
        if data and data[-1] == SYSEX_END:
            data = data[:-1]
        if len(data) < 8:
            return None
        if data[0] != SYSEX_MANUF_ID or data[1] != SYSEX_APP_ID or data[2] != PROTOCOL_VERSION:
            return None
        msg_type = data[3]
        seq = ((data[4] & 0x7F) << 7) | (data[5] & 0x7F)
        part = data[6]
        parts = data[7]
        if parts < 1 or part >= parts:
            return None
        key = (msg_type, seq)
        if parts == 1:
            self._pending.pop(key, None)
            packed = data[8:]
        else:
            entry = self._pending.get(key)
            if entry is None or entry[0] != parts:
                entry = (parts, {})
                self._pending[key] = entry
            entry[1][part] = data[8:]
            if len(entry[1]) < parts:
                return None
            packed = b"".join(entry[1][idx] for idx in range(parts))
            self._pending.pop(key, None)
        try:
            obj = json.loads(unpack_7bit(packed).decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            return None
        if not isinstance(obj, dict):
            return None
        return (msg_type, seq, obj)


_reassembler = _Reassembler()
# Replies to writes, by (session, request number), so a caller that lost one can
# ask what became of it. Request numbers start again with every service run;
# the session id keeps one run's replies from answering for another's.
_reply_cache: dict[tuple[str, int], dict[str, Any]] = {}
_paged_replies: dict[tuple[str, int], list[str]] = {}
_undo_held = False  # inside a batch, which saved its one undo step already


def _remember(store: dict, key: tuple[str, int], value: Any, limit: int) -> None:
    store.pop(key, None)
    store[key] = value
    while len(store) > limit:
        store.pop(next(iter(store)))


def _api_version() -> int:
    if general is not None and hasattr(general, "getVersion"):
        return int(general.getVersion())
    return 0


def _max_mixer_slots() -> int:
    return 25 if _api_version() >= _API_25_SLOTS else 10


def _save_undo(cmd: str) -> None:
    if _undo_held:
        return
    if general is not None and hasattr(general, "saveUndo"):
        general.saveUndo(f"Khensu: {cmd}", _DEFAULT_UNDO_FLAGS)


# The mixer fader: silence at 0, 0 dB at 0.8 and +5.6 dB at 1.0, i.e.
# gain = (11 ^ (1.25 * position) - 1) / 10. FL does not document it, so a
# volume write checks itself against FL's own dB reading (_set_track_db).
def _vol_norm_to_db(norm: float) -> float:
    gain = (11.0 ** (1.25 * norm) - 1.0) / 10.0
    return max(_SILENCE_DB, 20.0 * math.log10(gain)) if gain > 0.0 else _SILENCE_DB


def _db_to_vol_norm(db: float) -> float:
    if db <= _SILENCE_DB:
        return 0.0
    return max(0.0, min(1.0, math.log(10.0 * 10.0 ** (db / 20.0) + 1.0, 11.0) / 1.25))


def _track_db(track: int) -> float:
    """The track's volume in dB as FL reads it (silence as a finite number)."""
    db = float(mixer.getTrackVolume(track, 1))
    return max(_SILENCE_DB, db) if math.isfinite(db) else _SILENCE_DB


def _set_track_db(track: int, db: float) -> None:
    """Move the fader to ``db``, steering by FL's reading where it disagrees
    with the formula. A reading that does not follow the fader is not trusted."""
    start = _db_to_vol_norm(db)
    mixer.setTrackVolume(track, start)
    if start in (0.0, 1.0):
        return
    norm, error = start, db - _track_db(track)
    for _ in range(8):
        if abs(error) <= 0.02:
            return
        norm = _db_to_vol_norm(_vol_norm_to_db(norm) + error)
        mixer.setTrackVolume(track, norm)
        now = db - _track_db(track)
        if abs(now) >= abs(error):
            break
        error = now
    else:
        return
    mixer.setTrackVolume(track, start)


# -- Display text ("-3.5 dB", "2.5 kHz", "Low shelf") ---------------------------

_NUMBER = re.compile(r"[-+]?\d+(?:\.\d+)?")
_UNIT_SCALES = {"k": (1000.0, ""), "khz": (1000.0, "hz"), "s": (1000.0, "ms"), "sec": (1000.0, "ms")}


def _plain(text: str) -> str:
    return "".join(str(text).lower().replace("\u2212", "-").split())


def _read_number(text: str) -> tuple[float, str, float] | None:
    """(value, unit, half its last digit) of a display text, or None."""
    plain = _plain(text).replace(",", ".")
    found = _NUMBER.search(plain)
    if found is None:
        return None
    digits = found.group(0)
    unit = plain[:found.start()] + plain[found.end():]
    scale, unit = _UNIT_SCALES.get(unit, (1.0, unit))
    decimals = len(digits.partition(".")[2])
    return float(digits) * scale, unit, 0.5 * 10.0 ** -decimals * scale


def _same_display(wanted: str, shown: str) -> bool:
    if _plain(wanted) == _plain(shown):
        return True
    a, b = _read_number(wanted), _read_number(shown)
    if a is None or b is None or a[1] not in ("", b[1]):
        return False
    return abs(a[0] - b[0]) <= max(a[2], b[2]) * 1.0001


def _set_param_by_display(param: int, track: int, slot: int, wanted: str) -> None:
    """Find the value whose display text is ``wanted`` by moving the parameter
    and reading what the plugin shows. It is put back when there is none."""
    original = float(plugins.getParamValue(param, track, slot))

    def show(value: float) -> str:
        plugins.setParamValue(value, param, track, slot)
        return str(plugins.getParamValueString(param, track, slot))

    ends = [show(0.0), show(1.0)]
    if _same_display(wanted, ends[1]):
        return
    if _same_display(wanted, ends[0]):
        show(0.0)
        return
    target, at_low, at_high = _read_number(wanted), _read_number(ends[0]), _read_number(ends[1])
    if target and at_low and at_high and target[1] in ("", at_low[1], at_high[1]):
        low, high, rising = 0.0, 1.0, at_high[0] > at_low[0]
        for _ in range(30):
            middle = (low + high) / 2.0
            shown = show(middle)
            if _same_display(wanted, shown):
                return
            reading = _read_number(shown)
            if reading is None:
                break
            if (reading[0] < target[0]) == rising:
                low = middle
            else:
                high = middle
    if any(ends):  # a list of choices, or a knob that does not run one way
        for step in range(1, 128):
            if _same_display(wanted, show(step / 128.0)):
                return
    plugins.setParamValue(original, param, track, slot)
    if not any(ends):
        raise ValueError("This plugin does not tell FL its display text; send 'value' (0..1) instead")
    raise ValueError(f"The parameter never shows {wanted!r} (it runs from {ends[0]!r} to {ends[1]!r})")


# ---------------------------------------------------------------------------
# Allowlisted command handlers
# ---------------------------------------------------------------------------

def _cmd_hello(_args: dict[str, Any]) -> dict[str, Any]:
    api = _api_version()
    return {
        "fl_version": str(ui.getVersion()) if ui is not None else "",
        "api_level": api,
        "script_version": SCRIPT_VERSION,
        "protocol_version": PROTOCOL_VERSION,
        "max_slots": _max_mixer_slots(),
    }


def _cmd_status(args: dict[str, Any], sid: str) -> dict[str, Any]:
    """What became of this session's request ``seq``."""
    seq = int(args.get("seq", -1))
    reply = _reply_cache.get((sid, seq))
    return {"seq": seq, "found": reply is not None, "reply": reply}


def _cmd_reply_page(args: dict[str, Any], sid: str) -> dict[str, Any]:
    seq, page = int(args["seq"]), int(args["page"])
    pages = _paged_replies.get((sid, seq))
    if pages is None or not 0 <= page < len(pages):
        raise ValueError(f"No page {page} of reply {seq}")
    return {"page": page, "data": pages[page]}


def _channels_by_track() -> dict[int, list[str]]:
    """Names of the channel-rack channels that play into each mixer track."""
    found: dict[int, list[str]] = {}
    if channels is None:
        return found
    whole_rack = (True,) if _api_version() >= _API_GLOBAL_CHANNELS else ()
    for idx in range(int(channels.channelCount(*whole_rack))):
        track = int(channels.getTargetFxTrack(idx, *whole_rack))
        found.setdefault(track, []).append(str(channels.getChannelName(idx, *whole_rack)))
    return found


def _cmd_mixer_list(_args: dict[str, Any]) -> list[dict[str, Any]]:
    count = int(mixer.trackCount())
    max_slots = _max_mixer_slots()
    feeding = _channels_by_track()
    tracks: list[dict[str, Any]] = []
    for idx in range(count):
        slot_plugins: list[dict[str, Any]] = []
        if plugins is not None:
            for slot in range(max_slots):
                if plugins.isValid(idx, slot):
                    slot_plugins.append({"slot": slot, "name": str(plugins.getPluginName(idx, slot))})
        routes: list[int] = []
        if hasattr(mixer, "getRouteSendActive"):
            for dst in range(count):
                if dst != idx and mixer.getRouteSendActive(idx, dst):
                    routes.append(dst)
        tracks.append({
            "index": idx,
            "name": str(mixer.getTrackName(idx)),
            "colour": int(mixer.getTrackColor(idx)),
            "volume_db": round(_track_db(idx), 2),
            "pan": round(float(mixer.getTrackPan(idx)), 4),
            "mute": bool(mixer.isTrackMuted(idx)),
            "solo": bool(mixer.isTrackSolo(idx)),
            "routing": routes,
            "plugins": slot_plugins,
            "channels": feeding.get(idx, []),
        })
    return tracks


def _cmd_mixer_peaks(_args: dict[str, Any]) -> dict[str, Any]:
    """Each track's meter right now (linear, 1.0 = 0 dB), after its fader."""
    count = int(mixer.trackCount())
    return {"playing": bool(transport.isPlaying()),
            "peaks": [round(float(mixer.getTrackPeaks(idx, 2)), 5) for idx in range(count)]}


def _cmd_mixer_set(args: dict[str, Any]) -> dict[str, Any]:
    track = int(args["track"])
    _save_undo("mixer.set")
    if "name" in args and args["name"] is not None:
        mixer.setTrackName(track, str(args["name"]))
    if "colour" in args and args["colour"] is not None:
        mixer.setTrackColor(track, int(args["colour"]))
    if "volume_db" in args and args["volume_db"] is not None:
        _set_track_db(track, float(args["volume_db"]))
    if "pan" in args and args["pan"] is not None:
        mixer.setTrackPan(track, max(-1.0, min(1.0, float(args["pan"]))))
    if "mute" in args and args["mute"] is not None:
        target_mute = bool(args["mute"])
        if bool(mixer.isTrackMuted(track)) != target_mute:
            mixer.muteTrack(track)
    if "solo" in args and args["solo"] is not None:
        target_solo = bool(args["solo"])
        if bool(mixer.isTrackSolo(track)) != target_solo:
            mixer.soloTrack(track)
    return {
        "track": track,
        "name": str(mixer.getTrackName(track)),
        "colour": int(mixer.getTrackColor(track)),
        "volume_db": round(_track_db(track), 2),
        "pan": round(float(mixer.getTrackPan(track)), 4),
        "mute": bool(mixer.isTrackMuted(track)),
        "solo": bool(mixer.isTrackSolo(track)),
    }


def _cmd_mixer_route(args: dict[str, Any]) -> dict[str, Any]:
    src = int(args["src"])
    dst = int(args["dst"])
    on = bool(args.get("on", True))
    _save_undo("mixer.route")
    mixer.setRouteTo(src, dst, 1 if on else 0)
    if hasattr(mixer, "afterRoutingChanged"):
        mixer.afterRoutingChanged()
    return {"src": src, "dst": dst, "on": on}


def _cmd_plugin_params(args: dict[str, Any]) -> list[dict[str, Any]]:
    track = int(args["track"])
    slot = int(args["slot"])
    if not plugins.isValid(track, slot):
        raise ValueError(f"No plugin at track {track} slot {slot}")
    needle = str(args.get("grep") or "").lower()
    count = int(plugins.getParamCount(track, slot))
    out: list[dict[str, Any]] = []
    for idx in range(count):
        name = str(plugins.getParamName(idx, track, slot))
        if not name.strip():
            continue  # FL lists 4240 parameters for every VST; unused ones have no name
        if needle and needle not in name.lower():
            continue
        val = float(plugins.getParamValue(idx, track, slot))
        disp = str(plugins.getParamValueString(idx, track, slot)) if hasattr(plugins, "getParamValueString") else ""
        out.append({"index": idx, "name": name, "value": round(val, 6), "display": disp})
    return out


def _cmd_plugin_set(args: dict[str, Any]) -> dict[str, Any]:
    track = int(args["track"])
    slot = int(args["slot"])
    if not plugins.isValid(track, slot):
        raise ValueError(f"No plugin at track {track} slot {slot}")
    param_ref = args["param"]
    if isinstance(param_ref, int):
        param_idx = param_ref
    else:
        needle = str(param_ref).lower()
        count = int(plugins.getParamCount(track, slot))
        param_idx = -1
        for idx in range(count):
            if str(plugins.getParamName(idx, track, slot)).lower() == needle:
                param_idx = idx
                break
        if param_idx < 0:
            raise ValueError(f"Plugin parameter not found: {param_ref!r}")
    value, display = args.get("value"), args.get("display")
    if value is None and not str(display or "").strip():
        raise ValueError("plugin.set needs 'value' (0..1) or 'display' (the text the plugin shows)")
    _save_undo("plugin.set")
    if value is not None:
        plugins.setParamValue(max(0.0, min(1.0, float(value))), param_idx, track, slot)
    else:
        _set_param_by_display(param_idx, track, slot, str(display))
    read_back = float(plugins.getParamValue(param_idx, track, slot))
    disp = str(plugins.getParamValueString(param_idx, track, slot)) if hasattr(plugins, "getParamValueString") else ""
    return {
        "track": track,
        "slot": slot,
        "index": param_idx,
        "name": str(plugins.getParamName(param_idx, track, slot)),
        "value": round(read_back, 6),
        "display": disp,
    }


def _cmd_transport_state(_args: dict[str, Any]) -> dict[str, Any]:
    return {
        "playing": bool(transport.isPlaying()),
        "recording": bool(transport.isRecording()) if hasattr(transport, "isRecording") else False,
        "position_sec": round(float(transport.getSongPos(2)) / 1000.0, 3) if hasattr(transport, "getSongPos") else 0.0,
        "bpm": float(mixer.getCurrentTempo(0)) / 1000.0 if (mixer is not None and hasattr(mixer, "getCurrentTempo")) else 120.0,
    }


def _cmd_transport_play(_args: dict[str, Any]) -> dict[str, Any]:
    if not transport.isPlaying():
        transport.start()
    return _cmd_transport_state({})


def _cmd_transport_stop(_args: dict[str, Any]) -> dict[str, Any]:
    transport.stop()
    return _cmd_transport_state({})


def _cmd_transport_seek(args: dict[str, Any]) -> dict[str, Any]:
    pos_ms = max(0, round(float(args["position_sec"]) * 1000.0))
    transport.setSongPos(pos_ms, 2)
    return _cmd_transport_state({})


def _cmd_undo(_args: dict[str, Any]) -> dict[str, Any]:
    general.undoUp()
    return {"undone": True}


_BATCH_COMMANDS: dict[str, Any] = {
    "mixer.set": _cmd_mixer_set,
    "mixer.route": _cmd_mixer_route,
    "plugin.set": _cmd_plugin_set,
}


def _cmd_batch(args: dict[str, Any]) -> dict[str, Any]:
    """Run several writes under one undo step, stopping at the first failure."""
    global _undo_held
    ops = args["ops"]
    for op in ops:
        if op.get("cmd") not in _BATCH_COMMANDS:
            raise ValueError(f"Not a batch command: {op.get('cmd')!r}")
    _save_undo(str(args.get("label") or "batch"))
    results: list[dict[str, Any]] = []
    _undo_held = True
    try:
        for op in ops:
            try:
                results.append({"ok": True, "result": _BATCH_COMMANDS[op["cmd"]](op.get("args") or {})})
            except Exception as exc:  # noqa: BLE001 - report FL API errors cleanly over SysEx
                results.append({"ok": False, "error": str(exc)})
                break
    finally:
        _undo_held = False
    return {"results": results}


# Commands that answer for the caller's own session.
SESSION_COMMANDS: dict[str, Any] = {
    "status": _cmd_status,
    "reply.page": _cmd_reply_page,
}

ALLOWED_COMMANDS: dict[str, Any] = {
    "hello": _cmd_hello,
    "mixer.list": _cmd_mixer_list,
    "mixer.peaks": _cmd_mixer_peaks,
    "mixer.set": _cmd_mixer_set,
    "mixer.route": _cmd_mixer_route,
    "plugin.params": _cmd_plugin_params,
    "plugin.set": _cmd_plugin_set,
    "transport.state": _cmd_transport_state,
    "transport.play": _cmd_transport_play,
    "transport.stop": _cmd_transport_stop,
    "transport.seek": _cmd_transport_seek,
    "undo": _cmd_undo,
    "batch": _cmd_batch,
}
_READ_COMMANDS = frozenset({"hello", "mixer.list", "mixer.peaks", "plugin.params", "transport.state"})


def dispatch_request(seq: int, payload: dict[str, Any]) -> dict[str, Any]:
    """Execute one allowlisted command and return its reply dict."""
    cmd = payload.get("cmd")
    args = payload.get("args") or {}
    sid = str(payload.get("sid") or "")
    reply: dict[str, Any]
    if not isinstance(cmd, str) or (cmd not in ALLOWED_COMMANDS and cmd not in SESSION_COMMANDS):
        reply = {"ok": False, "error": f"Command not allowed: {cmd!r}"}
    elif not isinstance(args, dict):
        reply = {"ok": False, "error": "args must be a JSON object"}
    else:
        try:
            if cmd in SESSION_COMMANDS:
                reply = {"ok": True, "result": SESSION_COMMANDS[cmd](args, sid)}
            else:
                reply = {"ok": True, "result": ALLOWED_COMMANDS[cmd](args)}
        except Exception as exc:  # noqa: BLE001 - report FL API errors cleanly over SysEx
            reply = {"ok": False, "error": str(exc)}
    reply["sid"], reply["cmd"] = sid, cmd
    if cmd in ALLOWED_COMMANDS and cmd not in _READ_COMMANDS:
        _remember(_reply_cache, (sid, seq), reply, _MAX_REPLY_CACHE)
    return reply


def _send_reply(seq: int, reply: dict[str, Any]) -> None:
    text = json.dumps(reply, separators=(",", ":"), ensure_ascii=False)
    if len(text) > _PAGE_CHARS and reply.get("cmd") != "reply.page":
        pages = [text[i:i + _PAGE_CHARS] for i in range(0, len(text), _PAGE_CHARS)]
        _remember(_paged_replies, (str(reply.get("sid") or ""), seq), pages, _MAX_PAGED_REPLIES)
        reply = {"ok": reply.get("ok"), "sid": reply.get("sid"), "cmd": reply.get("cmd"),
                 "paged": {"seq": seq, "pages": len(pages)}}
    msg_type = MSG_REPLY if reply.get("ok") else MSG_ERROR
    for frame in encode_frames(msg_type, seq, reply):
        if device is not None:
            device.midiOutSysex(frame)


def OnSysEx(event: Any) -> None:
    """FL Studio SysEx callback."""
    sysex = getattr(event, "sysex", None)
    if not sysex:
        return
    decoded = _reassembler.feed(bytes(sysex))
    if decoded is None:
        return
    msg_type, seq, payload = decoded
    if msg_type != MSG_REQUEST:
        return
    event.handled = True
    reply = dispatch_request(seq, payload)
    _send_reply(seq, reply)
