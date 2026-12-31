"""FL Studio SysEx bridge over loopMIDI / Windows MIDI Services loopback.

Protocol v1 SysEx frame layout:
    F0 7D 4B 01 <type> <seq_hi> <seq_lo> <part> <parts> <payload...> F7

- ``0x7D``: non-commercial manufacturer ID
- ``0x4B``: 'K' (Khensu)
- ``0x01``: protocol version 1
- ``type``: 0x01 request, 0x02 reply, 0x03 event, 0x04 error
- ``seq``: 14-bit request id (2 seven-bit bytes), echoed by replies
- ``part`` / ``parts``: 0-based part index and total parts (each payload <= 256 bytes)
- ``payload``: UTF-8 JSON packed 8-to-7 bits (every 7 raw bytes -> 8 seven-bit bytes)

Requests carry ``sid``, an id drawn by each ``FLBridge``, and every reply echoes
it with the command it answers: request numbers start again with each service run,
so on their own they cannot tell this run's reply from an earlier one's.

Reads retry up to 3 times on timeout (2 s per request, 10 s for the slow ones).
Writes are NEVER retried blindly: on a lost reply, ``status`` asks FL what became
of that request of this session.

A reply too long for one message (127 parts) is announced as ``paged`` and
fetched page by page with ``reply.page``.
"""
from __future__ import annotations

import json
import secrets
import threading
import time
from dataclasses import dataclass
from typing import Any, Callable, NoReturn, Protocol

SYSEX_START = 0xF0
SYSEX_END = 0xF7
SYSEX_MANUF_ID = 0x7D
SYSEX_APP_ID = 0x4B  # 'K'
PROTOCOL_VERSION = 0x01

MSG_REQUEST = 0x01
MSG_REPLY = 0x02
MSG_EVENT = 0x03
MSG_ERROR = 0x04

MAX_FRAME_PAYLOAD = 256
MAX_SEQ = 0x3FFF  # 14-bit sequence number
DEFAULT_OUT_PORT = "Khensu to FL"
DEFAULT_IN_PORT = "FL to Khensu"
DEFAULT_TIMEOUT_SEC = 2.0
DEFAULT_READ_RETRIES = 3
# Commands that loop over every track or parameter inside FL's script engine.
_SLOW_COMMANDS = frozenset({"mixer.list", "plugin.params", "plugin.set", "batch"})
_SLOW_FACTOR = 5.0
# One batch must fit one message (127 parts of 256 packed bytes, about 28 KB).
_MAX_BATCH_BYTES = 20_000


class FLBridgeError(RuntimeError):
    """Base error for FL Studio bridge failures."""


class FLBridgeUnavailableError(FLBridgeError):
    """Raised when loopMIDI ports or mido/python-rtmidi are unavailable."""


class FLBridgeTimeoutError(FLBridgeError):
    """Raised when FL Studio does not answer within the request timeout."""


class FLBridgeCommandError(FLBridgeError):
    """Raised when FL Studio returns an error reply."""


class FLBridgeScriptError(FLBridgeUnavailableError):
    """Raised when FL Studio runs a Khensu script from before this protocol."""


# ---------------------------------------------------------------------------
# 8-to-7 bit SysEx payload packing
# ---------------------------------------------------------------------------

def pack_7bit(raw: bytes) -> bytes:
    """Pack arbitrary bytes into MIDI-safe 7-bit bytes (7 raw -> 8 packed)."""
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
    """Unpack 7-bit MIDI-safe bytes produced by ``pack_7bit`` back to raw bytes."""
    out = bytearray()
    n = len(packed)
    i = 0
    while i < n:
        flags = packed[i]
        if flags & 0x80:
            raise ValueError("Invalid 7-bit SysEx byte (MSB set in flags)")
        i += 1
        chunk = packed[i:i + 7]
        if not chunk:
            raise ValueError("Truncated 7-bit SysEx group")
        for bit, b in enumerate(chunk):
            if b & 0x80:
                raise ValueError("Invalid 7-bit SysEx byte (MSB set in data)")
            out.append(b | (0x80 if (flags & (1 << bit)) else 0))
        i += len(chunk)
    return bytes(out)


# ---------------------------------------------------------------------------
# SysEx frame encoding & reassembly
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class DecodedFrame:
    msg_type: int
    seq: int
    part: int
    parts: int
    payload: bytes


def encode_frames(msg_type: int, seq: int, payload: dict[str, Any],
                  *, max_payload: int = MAX_FRAME_PAYLOAD) -> list[bytes]:
    """Encode a JSON dict into one or more full SysEx frames (F0 ... F7)."""
    if not (0 <= seq <= MAX_SEQ):
        raise ValueError(f"seq out of 14-bit range: {seq}")
    raw = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    packed = pack_7bit(raw)
    chunks = [packed[i:i + max_payload] for i in range(0, len(packed), max_payload)] or [b""]
    parts = len(chunks)
    if parts > 127:
        raise ValueError(f"Message too large ({parts} SysEx parts > 127)")
    seq_hi = (seq >> 7) & 0x7F
    seq_lo = seq & 0x7F
    frames: list[bytes] = []
    for part, chunk in enumerate(chunks):
        frame = bytes([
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
        frames.append(frame)
    return frames


def decode_frame(frame: bytes) -> DecodedFrame | None:
    """Parse one SysEx frame (with or without F0/F7 framing), or return None if not ours."""
    data = bytes(frame)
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
    return DecodedFrame(msg_type=msg_type, seq=seq, part=part, parts=parts, payload=data[8:])


class FrameReassembler:
    """Reassembles multi-part SysEx v1 messages into decoded JSON dicts."""

    def __init__(self, *, max_pending: int = 32) -> None:
        self._pending: dict[tuple[int, int], tuple[int, dict[int, bytes]]] = {}
        self._max_pending = max_pending

    def feed(self, frame: bytes) -> tuple[int, int, dict[str, Any]] | None:
        """Feed one SysEx frame. Returns ``(msg_type, seq, payload_dict)`` when complete."""
        parsed = decode_frame(frame)
        if parsed is None:
            return None
        key = (parsed.msg_type, parsed.seq)
        if parsed.parts == 1:
            self._pending.pop(key, None)
            packed = parsed.payload
        else:
            entry = self._pending.get(key)
            if entry is None or entry[0] != parsed.parts:
                if len(self._pending) >= self._max_pending:
                    oldest = next(iter(self._pending))
                    self._pending.pop(oldest, None)
                entry = (parsed.parts, {})
                self._pending[key] = entry
            entry[1][parsed.part] = parsed.payload
            if len(entry[1]) < parsed.parts:
                return None
            packed = b"".join(entry[1][idx] for idx in range(parsed.parts))
            self._pending.pop(key, None)
        try:
            raw = unpack_7bit(packed)
            obj = json.loads(raw.decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            return None
        if not isinstance(obj, dict):
            return None
        return (parsed.msg_type, parsed.seq, obj)


# ---------------------------------------------------------------------------
# Transport abstraction & loopMIDI implementation
# ---------------------------------------------------------------------------

class MidiTransport(Protocol):
    """Minimal SysEx transport interface (real loopMIDI or in-memory test fake)."""

    def send_sysex(self, frame: bytes) -> None: ...
    def recv_sysex(self, timeout_sec: float) -> bytes | None: ...
    def port_info(self) -> dict[str, Any]: ...
    def close(self) -> None: ...


class MidoLoopMidiTransport:
    """loopMIDI / Windows MIDI Services loopback transport using mido + python-rtmidi."""

    def __init__(self, out_port_name: str = DEFAULT_OUT_PORT,
                 in_port_name: str = DEFAULT_IN_PORT) -> None:
        self.out_port_name = out_port_name
        self.in_port_name = in_port_name
        self._out = None
        self._in = None

    @staticmethod
    def _match_port(available: list[str], target: str) -> str | None:
        low = target.lower()
        for name in available:
            if name.lower() == low:
                return name
        for name in available:
            if low in name.lower():
                return name
        return None

    def _ensure_open(self) -> None:
        if self._out is not None and self._in is not None:
            return
        try:
            import mido
        except ImportError as exc:
            raise FLBridgeUnavailableError(
                "The FL Studio bridge needs mido + python-rtmidi (pip install -e '.[midi]')."
            ) from exc
        out_names = list(mido.get_output_names())
        in_names = list(mido.get_input_names())
        matched_out = self._match_port(out_names, self.out_port_name)
        matched_in = self._match_port(in_names, self.in_port_name)
        if not matched_out or not matched_in:
            raise FLBridgeUnavailableError(
                f"FL Studio is not connected: no loopback MIDI ports (need '{self.out_port_name}' and '{self.in_port_name}'; "
                f"outputs={out_names}, inputs={in_names})."
            )
        try:
            self._out = mido.open_output(matched_out)
            self._in = mido.open_input(matched_in)
        except Exception as exc:  # python-rtmidi has its own error classes
            self._port_failed(exc)

    def _port_failed(self, exc: Exception) -> NoReturn:
        """Close both ports, so the next request opens them afresh."""
        try:
            self.close()
        except Exception:
            self._out = self._in = None
        raise FLBridgeUnavailableError(f"The connection to FL Studio was lost: {exc}") from exc

    def send_sysex(self, frame: bytes) -> None:
        self._ensure_open()
        import mido
        body = frame[1:-1] if (frame and frame[0] == SYSEX_START and frame[-1] == SYSEX_END) else frame
        try:
            self._out.send(mido.Message("sysex", data=list(body)))
        except Exception as exc:
            self._port_failed(exc)

    def recv_sysex(self, timeout_sec: float) -> bytes | None:
        self._ensure_open()
        deadline = time.monotonic() + max(0.0, timeout_sec)
        while time.monotonic() < deadline:
            try:
                msg = self._in.poll()
            except Exception as exc:
                self._port_failed(exc)
            if msg is not None and msg.type == "sysex":
                return bytes([SYSEX_START, *msg.data, SYSEX_END])
            time.sleep(0.005)
        return None

    def port_info(self) -> dict[str, Any]:
        try:
            import mido
            out_names = list(mido.get_output_names())
            in_names = list(mido.get_input_names())
            return {
                "midi_available": True,
                "out_port": self._match_port(out_names, self.out_port_name),
                "in_port": self._match_port(in_names, self.in_port_name),
                "expected_out": self.out_port_name,
                "expected_in": self.in_port_name,
            }
        except ImportError:
            return {
                "midi_available": False,
                "out_port": None,
                "in_port": None,
                "expected_out": self.out_port_name,
                "expected_in": self.in_port_name,
            }

    def close(self) -> None:
        if self._out is not None:
            self._out.close()
            self._out = None
        if self._in is not None:
            self._in.close()
            self._in = None


# ---------------------------------------------------------------------------
# High-level FL Studio bridge client
# ---------------------------------------------------------------------------

class FLBridge:
    """Thread-safe request/reply client over the SysEx v1 FL Studio bridge."""

    def __init__(self, transport: MidiTransport | None = None, *,
                 timeout_sec: float = DEFAULT_TIMEOUT_SEC,
                 read_retries: int = DEFAULT_READ_RETRIES) -> None:
        self._transport: MidiTransport = transport or MidoLoopMidiTransport()
        self._timeout_sec = timeout_sec
        self._read_retries = max(1, read_retries)
        self._lock = threading.Lock()
        self._reassembler = FrameReassembler()
        self._seq = 0
        self._sid = secrets.token_hex(4)

    def _next_seq(self) -> int:
        self._seq = (self._seq % MAX_SEQ) + 1
        return self._seq

    def _send_and_wait(self, seq: int, cmd: str, args: dict[str, Any]) -> dict[str, Any] | None:
        """One request and its reply, or None when no reply came in time."""
        for frame in encode_frames(MSG_REQUEST, seq, {"cmd": cmd, "args": args, "sid": self._sid}):
            self._transport.send_sysex(frame)
        slow = _SLOW_FACTOR if cmd in _SLOW_COMMANDS else 1.0
        deadline = time.monotonic() + self._timeout_sec * slow
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            raw_frame = self._transport.recv_sysex(remaining)
            if raw_frame is None:
                return None
            decoded = self._reassembler.feed(raw_frame)
            if decoded is None:
                continue
            msg_type, r_seq, payload = decoded
            if r_seq != seq or msg_type not in (MSG_REPLY, MSG_ERROR):
                continue
            if "sid" not in payload:
                raise FLBridgeScriptError(
                    "FL Studio is running an older Khensu Bridge script. Copy the current "
                    "device_KhensuBridge.py into FL's Settings/Hardware/Khensu Bridge folder and reload it.")
            if payload["sid"] != self._sid or payload.get("cmd") != cmd:
                continue  # a late reply to an earlier run of the service
            return payload

    def _read(self, cmd: str, args: dict[str, Any]) -> dict[str, Any]:
        """A request that changes nothing, so it can simply be sent again."""
        for _ in range(self._read_retries):
            reply = self._send_and_wait(self._next_seq(), cmd, args)
            if reply is not None:
                return self._whole(reply)
        raise FLBridgeTimeoutError(f"FL Studio did not reply to '{cmd}' after {self._read_retries} attempts.")

    def _whole(self, reply: dict[str, Any]) -> dict[str, Any]:
        """``reply``, with its pages fetched when it was too long to send."""
        paged = reply.get("paged")
        if not isinstance(paged, dict):
            return reply
        parts: list[str] = []
        for page in range(int(paged["pages"])):
            answer = self._read("reply.page", {"seq": paged["seq"], "page": page})
            if not answer.get("ok"):
                raise FLBridgeCommandError(str(answer.get("error") or "FL Studio dropped a long reply"))
            parts.append(str(answer["result"]["data"]))
        return json.loads("".join(parts))

    def _write(self, cmd: str, args: dict[str, Any]) -> dict[str, Any]:
        """A request that changes the project: sent once, never again."""
        seq = self._next_seq()
        reply = self._send_and_wait(seq, cmd, args)
        if reply is not None:
            return self._whole(reply)
        try:
            status = self._read("status", {"seq": seq})
        except FLBridgeTimeoutError as exc:
            raise FLBridgeTimeoutError(
                f"FL Studio stopped answering after '{cmd}' was sent; check in FL whether it was applied.") from exc
        outcome = status.get("result") if status.get("ok") else None
        if isinstance(outcome, dict) and outcome.get("found") and isinstance(outcome.get("reply"), dict) \
                and outcome["reply"].get("cmd") == cmd:
            return outcome["reply"]
        raise FLBridgeTimeoutError(
            f"FL Studio has no record of '{cmd}': it did not arrive, and it was not sent again.")

    def request(self, cmd: str, args: dict[str, Any] | None = None, *,
                is_write: bool = False) -> Any:
        """Send a command and return its ``result`` (raising on timeout or error reply)."""
        with self._lock:
            reply = self._write(cmd, args or {}) if is_write else self._read(cmd, args or {})
        if not reply.get("ok"):
            raise FLBridgeCommandError(str(reply.get("error") or f"FL command '{cmd}' failed"))
        return reply.get("result")

    # ---- High-level reads ---------------------------------------------------

    def status(self) -> dict[str, Any]:
        ports = self._transport.port_info()
        try:
            hello = self.hello()
            return {"connected": True, "ports": ports, "fl": hello}
        except FLBridgeError as exc:
            return {"connected": False, "ports": ports, "fl": None, "error": str(exc)}

    def hello(self) -> dict[str, Any]:
        return self.request("hello", {}, is_write=False)

    def mixer_list(self) -> list[dict[str, Any]]:
        return self.request("mixer.list", {}, is_write=False)

    def plugin_params(self, track: int, slot: int, grep: str = "") -> list[dict[str, Any]]:
        args: dict[str, Any] = {"track": track, "slot": slot}
        if grep:
            args["grep"] = grep
        return self.request("plugin.params", args, is_write=False)

    def transport_state(self) -> dict[str, Any]:
        return self.request("transport.state", {}, is_write=False)

    def mixer_peaks(self, seconds: float = 3.0, *, interval_sec: float = 0.1) -> list[float] | None:
        """The highest meter reading of each track over ``seconds`` (linear,
        1.0 = 0 dB), or None when FL is not playing."""
        highest: list[float] = []
        deadline = time.monotonic() + seconds
        while True:
            now = self.request("mixer.peaks")
            if not now["playing"]:
                return None
            peaks = now["peaks"]
            highest = [max(a, b) for a, b in zip(highest, peaks, strict=True)] \
                if len(highest) == len(peaks) else list(peaks)
            if time.monotonic() >= deadline:
                return highest
            time.sleep(interval_sec)

    # ---- High-level writes (every write supports dry_run) -------------------

    def mixer_set(self, track: int, *, name: str | None = None, colour: int | None = None,
                  volume_db: float | None = None, pan: float | None = None,
                  mute: bool | None = None, solo: bool | None = None,
                  dry_run: bool = False) -> dict[str, Any]:
        args: dict[str, Any] = {"track": track}
        if name is not None:
            args["name"] = name
        if colour is not None:
            args["colour"] = colour
        if volume_db is not None:
            args["volume_db"] = volume_db
        if pan is not None:
            args["pan"] = pan
        if mute is not None:
            args["mute"] = mute
        if solo is not None:
            args["solo"] = solo
        if dry_run:
            return {"dry_run": True, "cmd": "mixer.set", "planned": args}
        return self.request("mixer.set", args, is_write=True)

    def mixer_route(self, src: int, dst: int, on: bool = True, *,
                    dry_run: bool = False) -> dict[str, Any]:
        args = {"src": src, "dst": dst, "on": bool(on)}
        if dry_run:
            return {"dry_run": True, "cmd": "mixer.route", "planned": args}
        return self.request("mixer.route", args, is_write=True)

    def plugin_set(self, track: int, slot: int, param: int | str, *,
                   value: float | None = None, display: str | None = None,
                   dry_run: bool = False) -> dict[str, Any]:
        if value is None and display is None:
            raise ValueError("plugin_set requires either 'value' or 'display'")
        args: dict[str, Any] = {"track": track, "slot": slot, "param": param}
        if value is not None:
            args["value"] = float(value)
        if display is not None:
            args["display"] = str(display)
        if dry_run:
            return {"dry_run": True, "cmd": "plugin.set", "planned": args}
        return self.request("plugin.set", args, is_write=True)

    def transport(self, action: str, *, position_sec: float | None = None,
                  dry_run: bool = False) -> dict[str, Any]:
        act = action.lower().strip()
        if act not in ("play", "stop", "seek"):
            raise ValueError(f"Unsupported transport action: {action!r}")
        cmd = f"transport.{act}"
        args: dict[str, Any] = {}
        if act == "seek":
            if position_sec is None:
                raise ValueError("transport('seek') requires position_sec")
            args["position_sec"] = float(position_sec)
        if dry_run:
            return {"dry_run": True, "cmd": cmd, "planned": args}
        return self.request(cmd, args, is_write=True)

    def batch(self, ops: list[dict[str, Any]], *, label: str = "batch") -> list[dict[str, Any]]:
        """Run ``mixer_set`` / ``mixer_route`` / ``plugin_set`` operations in
        order under one undo step (one per ~20 KB of them), stopping at the
        first failure. One ``{"ok", "result" | "error"}`` per operation."""
        wire = [{"cmd": str(op["kind"]).replace("_", "."),
                 "args": {k: v for k, v in op.items() if k != "kind" and v is not None}} for op in ops]
        outcomes: list[dict[str, Any]] = []
        start = 0
        while start < len(wire):
            end, size = start, 0
            while end < len(wire):
                size += len(json.dumps(wire[end], ensure_ascii=False).encode("utf-8")) + 1
                if end > start and size > _MAX_BATCH_BYTES:
                    break
                end += 1
            try:
                got = self.request("batch", {"ops": wire[start:end], "label": label}, is_write=True)["results"]
            except FLBridgeError as exc:
                # The whole batch is in doubt, not only its first change.
                got = [{"ok": False, "error": str(exc)} for _ in range(end - start)]
            outcomes += got
            start = end
            if not got or not got[-1]["ok"]:
                break
        outcomes += [{"ok": False, "error": "Not attempted: an earlier change failed."}
                     for _ in range(len(wire) - len(outcomes))]
        return outcomes

    def undo(self, *, dry_run: bool = False) -> dict[str, Any]:
        if dry_run:
            return {"dry_run": True, "cmd": "undo", "planned": {}}
        return self.request("undo", {}, is_write=True)

    def close(self) -> None:
        self._transport.close()


_default_bridge: FLBridge | None = None
_bridge_factory: Callable[[], FLBridge] | None = None


def get_fl_bridge() -> FLBridge:
    global _default_bridge
    if _bridge_factory is not None:
        return _bridge_factory()
    if _default_bridge is None:
        _default_bridge = FLBridge()
    return _default_bridge


def set_fl_bridge_factory(factory: Callable[[], FLBridge] | None) -> None:
    """Test hook to inject a fake FLBridge."""
    global _bridge_factory
    _bridge_factory = factory
