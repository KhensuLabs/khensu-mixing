"""Tests for Phase 1 FL Studio SysEx bridge (framing, transport, script, router, MCP)."""
from __future__ import annotations

import importlib.util
from collections import deque
from pathlib import Path
from types import SimpleNamespace
from typing import Any

import pytest
from fastapi.testclient import TestClient

from khensu_services import mcp_server
from khensu_services.auth import verify_token
from khensu_services.daw import fl_bridge as fb
from khensu_services.server import app

_REPO_ROOT = Path(__file__).resolve().parents[2]
_FL_SCRIPT_PATH = _REPO_ROOT / "packaging" / "fl" / "device_KhensuBridge.py"


def _load_fl_script():
    spec = importlib.util.spec_from_file_location("device_KhensuBridge", _FL_SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# ---------------------------------------------------------------------------
# 1. 8-to-7 bit packing & SysEx v1 framing round trips
# ---------------------------------------------------------------------------

def test_pack_unpack_7bit_round_trip():
    assert fb.unpack_7bit(fb.pack_7bit(b"")) == b""
    all_bytes = bytes(range(256))
    packed = fb.pack_7bit(all_bytes)
    assert all(b < 0x80 for b in packed)
    assert fb.unpack_7bit(packed) == all_bytes

    for length in range(1, 20):
        sample = bytes((i * 37) & 0xFF for i in range(length))
        p = fb.pack_7bit(sample)
        assert all(b < 0x80 for b in p)
        assert fb.unpack_7bit(p) == sample

    with pytest.raises(ValueError):
        fb.unpack_7bit(bytes([0x80, 0x01]))
    with pytest.raises(ValueError):
        fb.unpack_7bit(bytes([0x00]))  # truncated group


def test_sysex_multipart_framing_and_reassembly():
    payload = {"cmd": "mixer.list", "args": {"note": "日本語🎵", "items": list(range(120))}}
    frames = fb.encode_frames(fb.MSG_REQUEST, 12345, payload)
    assert len(frames) >= 2
    for f in frames:
        assert f[0] == fb.SYSEX_START and f[-1] == fb.SYSEX_END
        assert all(b < 0x80 for b in f[1:-1])
        assert len(f) - 10 <= fb.MAX_FRAME_PAYLOAD

    reasm = fb.FrameReassembler()
    # Foreign SysEx and short garbage are ignored cleanly.
    assert reasm.feed(bytes([0xF0, 0x7E, 0x00, 0xF7])) is None
    assert reasm.feed(bytes([0xF0, 0x7D, 0x4B, 0x99, 0x01, 0x00, 0x01, 0x00, 0x01, 0xF7])) is None

    result = None
    for f in frames:
        result = reasm.feed(f)
    assert result == (fb.MSG_REQUEST, 12345, payload)


# ---------------------------------------------------------------------------
# 2. FL Studio controller script (tested outside FL with stub modules)
# ---------------------------------------------------------------------------

def _make_fl_stubs(api_version: int = 45):
    state = {
        "api_version": api_version,
        "undos": [],
        "after_routing": 0,
        "undo_calls": 0,
        "playing": False,
        "pos_ms": 12500,
        "bpm_milli": 128000,
        "tracks": {
            0: {"name": "Master", "colour": 0x444444, "vol": 0.8, "pan": 0.0, "mute": False, "solo": False, "routes": set()},
            1: {"name": "Lead Vox", "colour": 0x111111, "vol": 0.8, "pan": 0.0, "mute": False, "solo": False, "routes": {0}},
            2: {"name": "Kick", "colour": 0x222222, "vol": 0.8, "pan": 0.0, "mute": False, "solo": False, "routes": {0}},
        },
        "plugins": {
            (1, 0): {"name": "Fruity Parametric EQ 2", "params": [("Band 1 Gain", 0.5, "0.0 dB"), ("Band 1 Freq", 0.3, "300 Hz")]},
            (1, 15): {"name": "Slot 15 Limiter", "params": [("Ceiling", 0.9, "-0.3 dB")]},
        },
        "sent_sysex": [],
    }

    general = SimpleNamespace(
        getVersion=lambda: state["api_version"],
        saveUndo=lambda name, flags: state["undos"].append((name, flags)),
        undoUp=lambda: state.__setitem__("undo_calls", state["undo_calls"] + 1),
    )
    mixer = SimpleNamespace(
        trackCount=lambda: len(state["tracks"]),
        getTrackName=lambda i: state["tracks"][i]["name"],
        setTrackName=lambda i, n: state["tracks"][i].__setitem__("name", n),
        getTrackColor=lambda i: state["tracks"][i]["colour"],
        setTrackColor=lambda i, c: state["tracks"][i].__setitem__("colour", c),
        getTrackVolume=lambda i, mode=0: 0.0 if mode == 1 else state["tracks"][i]["vol"],
        setTrackVolume=lambda i, v: state["tracks"][i].__setitem__("vol", v),
        getTrackPan=lambda i: state["tracks"][i]["pan"],
        setTrackPan=lambda i, p: state["tracks"][i].__setitem__("pan", p),
        isTrackMuted=lambda i: state["tracks"][i]["mute"],
        muteTrack=lambda i: state["tracks"][i].__setitem__("mute", not state["tracks"][i]["mute"]),
        isTrackSolo=lambda i: state["tracks"][i]["solo"],
        soloTrack=lambda i: state["tracks"][i].__setitem__("solo", not state["tracks"][i]["solo"]),
        getRouteSendActive=lambda s, d: d in state["tracks"][s]["routes"],
        setRouteTo=lambda s, d, on: state["tracks"][s]["routes"].add(d) if on else state["tracks"][s]["routes"].discard(d),
        afterRoutingChanged=lambda: state.__setitem__("after_routing", state["after_routing"] + 1),
        getCurrentTempo=lambda _m=0: state["bpm_milli"],
    )
    plugins = SimpleNamespace(
        isValid=lambda t, s: (t, s) in state["plugins"],
        getPluginName=lambda t, s: state["plugins"][(t, s)]["name"],
        getParamCount=lambda t, s: len(state["plugins"][(t, s)]["params"]),
        getParamName=lambda idx, t, s: state["plugins"][(t, s)]["params"][idx][0],
        getParamValue=lambda idx, t, s: state["plugins"][(t, s)]["params"][idx][1],
        getParamValueString=lambda idx, t, s: state["plugins"][(t, s)]["params"][idx][2],
        setParamValue=lambda val, idx, t, s: state["plugins"][(t, s)]["params"].__setitem__(
            idx, (state["plugins"][(t, s)]["params"][idx][0], val, f"{val:.2f}")
        ),
    )
    transport = SimpleNamespace(
        isPlaying=lambda: state["playing"],
        isRecording=lambda: False,
        getSongPos=lambda _m=2: state["pos_ms"],
        setSongPos=lambda ms, _m=2: state.__setitem__("pos_ms", ms),
        start=lambda: state.__setitem__("playing", True),
        stop=lambda: state.__setitem__("playing", False),
    )
    device = SimpleNamespace(midiOutSysex=lambda frame: state["sent_sysex"].append(bytes(frame)))
    return state, general, mixer, plugins, transport, device


def test_fl_controller_script_commands_allowlist_undo_and_api_guard():
    script = _load_fl_script()
    state, general, mixer, plugins, transport, device = _make_fl_stubs(api_version=45)
    script.general = general
    script.mixer = mixer
    script.plugins = plugins
    script.transport = transport
    script.device = device

    # Round-trip through OnSysEx -> device.midiOutSysex -> FrameReassembler.
    def call_via_sysex(seq: int, cmd: str, args: dict[str, Any] | None = None):
        state["sent_sysex"].clear()
        for frame in fb.encode_frames(fb.MSG_REQUEST, seq, {"cmd": cmd, "args": args or {}}):
            ev = SimpleNamespace(sysex=frame, handled=False)
            script.OnSysEx(ev)
            assert ev.handled is True
        reasm = fb.FrameReassembler()
        reply = None
        for out_frame in state["sent_sysex"]:
            reply = reasm.feed(out_frame)
        assert reply is not None
        return reply[2]

    # hello & API 45 -> 25 slots (sees slot 15 plugin)
    hello = call_via_sysex(1, "hello")
    assert hello["ok"] is True
    assert hello["result"]["api_level"] == 45
    assert hello["result"]["max_slots"] == 25

    tracks = call_via_sysex(2, "mixer.list")["result"]
    assert len(tracks) == 3
    assert [p["slot"] for p in tracks[1]["plugins"]] == [0, 15]

    # Older FL API (40) -> 10 slots (slot 15 not queried)
    state["api_version"] = 40
    tracks_old = call_via_sysex(3, "mixer.list")["result"]
    assert [p["slot"] for p in tracks_old[1]["plugins"]] == [0]
    state["api_version"] = 45

    # Writes save undo step + mutate state
    r_set = call_via_sysex(4, "mixer.set", {"track": 1, "name": "Vocal Main", "pan": -0.25, "mute": True})
    assert r_set["ok"] is True
    assert r_set["result"]["name"] == "Vocal Main"
    assert r_set["result"]["mute"] is True
    assert state["undos"][-1][0] == "Khensu: mixer.set"

    r_route = call_via_sysex(5, "mixer.route", {"src": 2, "dst": 1, "on": True})
    assert r_route["ok"] is True
    assert state["after_routing"] == 1
    assert state["undos"][-1][0] == "Khensu: mixer.route"

    # Plugin params + set with read-back
    params = call_via_sysex(6, "plugin.params", {"track": 1, "slot": 0, "grep": "freq"})["result"]
    assert len(params) == 1 and params[0]["name"] == "Band 1 Freq"

    pset = call_via_sysex(7, "plugin.set", {"track": 1, "slot": 0, "param": "Band 1 Gain", "value": 0.75})
    assert pset["ok"] is True and pset["result"]["value"] == pytest.approx(0.75)

    # Transport & undo
    assert call_via_sysex(8, "transport.play")["result"]["playing"] is True
    assert call_via_sysex(9, "transport.seek", {"position_sec": 30.5})["result"]["position_sec"] == pytest.approx(30.5)
    assert call_via_sysex(10, "transport.stop")["result"]["playing"] is False
    assert call_via_sysex(11, "undo")["result"]["undone"] is True
    assert state["undo_calls"] == 1

    # status(seq) returns cached reply for lost write recovery
    st = call_via_sysex(12, "status", {"seq": 4})
    assert st["ok"] is True and st["result"]["found"] is True
    assert st["result"]["reply"]["result"]["name"] == "Vocal Main"

    # Allowlist rejects unknown / dangerous commands
    for bad in ("eval", "exec", "__import__", "os.system", "mixer.delete_everything"):
        err = call_via_sysex(20, bad, {"code": "1+1"})
        assert err["ok"] is False
        assert "not allowed" in err["error"].lower()


# ---------------------------------------------------------------------------
# 3. FLBridge transport retries, no-blind-write-retry + status(seq), dry_run
# ---------------------------------------------------------------------------

class _FakeScriptTransport:
    """In-memory MidiTransport wired directly to device_KhensuBridge.OnSysEx."""

    def __init__(self, script, *, drop_reply_seqs: set[int] | None = None) -> None:
        self._script = script
        self._queue: deque[bytes] = deque()
        self._drop = set(drop_reply_seqs or ())
        self.sent_count = 0

        def _capture(frame: bytes) -> None:
            parsed = fb.decode_frame(frame)
            if parsed is not None and parsed.seq in self._drop:
                self._drop.discard(parsed.seq)
                return  # simulate dropped reply
            self._queue.append(bytes(frame))

        self._script.device = SimpleNamespace(midiOutSysex=_capture)

    def send_sysex(self, frame: bytes) -> None:
        self.sent_count += 1
        ev = SimpleNamespace(sysex=frame, handled=False)
        self._script.OnSysEx(ev)

    def recv_sysex(self, timeout_sec: float) -> bytes | None:
        if self._queue:
            return self._queue.popleft()
        return None

    def port_info(self) -> dict[str, Any]:
        return {"midi_available": True, "out_port": "Khensu to FL", "in_port": "FL to Khensu"}

    def close(self) -> None:
        pass


def test_bridge_read_retry_write_status_recovery_and_dry_run():
    script = _load_fl_script()
    state, general, mixer, plugins, transport, _ = _make_fl_stubs(api_version=45)
    script.general = general
    script.mixer = mixer
    script.plugins = plugins
    script.transport = transport

    # Drop seq=1 (read -> retried on seq=2) and drop seq=3 (write -> recovered via status(seq=3), NOT re-executed)
    fake_t = _FakeScriptTransport(script, drop_reply_seqs={1, 3})
    bridge = fb.FLBridge(fake_t, timeout_sec=0.05, read_retries=3)

    # Read retries transparently
    info = bridge.hello()
    assert info["api_level"] == 45

    # Write reply dropped on seq=3 -> recovered via status(3), undo saved ONLY ONCE!
    res = bridge.mixer_set(1, name="Recovered Vox")
    assert res["name"] == "Recovered Vox"
    assert len(state["undos"]) == 1

    # dry_run never sends any SysEx
    before = fake_t.sent_count
    dry = bridge.mixer_set(1, name="Should Not Apply", dry_run=True)
    assert dry["dry_run"] is True
    assert fake_t.sent_count == before
    assert state["tracks"][1]["name"] == "Recovered Vox"


# ---------------------------------------------------------------------------
# 4. FastAPI router (/daw/fl/*) and MCP fl_* tools
# ---------------------------------------------------------------------------

def test_daw_router_and_mcp_fl_tools(monkeypatch):
    script = _load_fl_script()
    state, general, mixer, plugins, transport, _ = _make_fl_stubs(api_version=45)
    script.general = general
    script.mixer = mixer
    script.plugins = plugins
    script.transport = transport
    bridge = fb.FLBridge(_FakeScriptTransport(script), timeout_sec=0.2)

    fb.set_fl_bridge_factory(lambda: bridge)
    saved_overrides = dict(app.dependency_overrides)
    app.dependency_overrides[verify_token] = lambda: None
    try:
        http = TestClient(app)
        assert http.get("/daw/fl/status").json()["connected"] is True
        assert len(http.get("/daw/fl/mixer").json()["tracks"]) == 3
        assert http.post("/daw/fl/mixer/set", json={"track": 1, "name": "Vox", "dry_run": True}).json()["result"]["dry_run"] is True
        assert http.post("/daw/fl/route", json={"src": 2, "dst": 1, "on": True, "dry_run": True}).json()["result"]["dry_run"] is True
        assert http.post("/daw/fl/plugin/params", json={"track": 1, "slot": 0}).status_code == 200
        assert http.post("/daw/fl/plugin/set", json={"track": 1, "slot": 0, "param": 0, "value": 0.5, "dry_run": True}).status_code == 200
        assert http.post("/daw/fl/transport", json={"action": "play", "dry_run": True}).status_code == 200
        assert http.post("/daw/fl/undo", json={"dry_run": True}).status_code == 200

        plan = http.post("/daw/fl/cleanup_plan", json={"findings": [{"code": "MUD", "title": "300 Hz buildup"}]}).json()
        assert plan["result"]["dry_run"] is True
        assert len(plan["result"]["track_updates"]) >= 2

        # Exercise all 9 MCP fl_* tools via KhensuClient wired to TestClient
        def _transport(method: str, url: str, headers: dict, body: Any):
            path = url.replace("http://127.0.0.1:47239", "")
            r = http.request(method, path, json=body)
            return r.status_code, r.json()

        client = mcp_server.KhensuClient(token_reader=lambda: "tok", transport=_transport)
        assert mcp_server.tool_fl_status(client)["connected"] is True
        assert len(mcp_server.tool_fl_mixer(client)["tracks"]) == 3
        assert mcp_server.tool_fl_set_track(client, 1, name="Lead", dry_run=True)["result"]["dry_run"] is True
        assert mcp_server.tool_fl_route(client, 2, 1, True, dry_run=True)["result"]["dry_run"] is True
        assert mcp_server.tool_fl_plugin_params(client, 1, 0)["ok"] is True
        assert mcp_server.tool_fl_set_plugin_param(client, 1, 0, 0, value=0.6, dry_run=True)["result"]["dry_run"] is True
        assert mcp_server.tool_fl_transport(client, "play", dry_run=True)["result"]["dry_run"] is True
        assert mcp_server.tool_fl_undo(client, dry_run=True)["result"]["dry_run"] is True
        assert mcp_server.tool_fl_cleanup_plan(client)["result"]["dry_run"] is True
    finally:
        fb.set_fl_bridge_factory(None)
        app.dependency_overrides.clear()
        app.dependency_overrides.update(saved_overrides)
