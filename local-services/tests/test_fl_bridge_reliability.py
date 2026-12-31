"""FL Studio bridge: what it tells the caller must be what FL did.

Fader law, lost-write recovery across a service restart, replies larger than
one SysEx message, and parameters set by their display text - all through the
real controller script on a simulated FL (tests/_fl_sim.py)."""
from __future__ import annotations

import math

import pytest

from _fl_sim import FlSim, Param, ScriptTransport, connect, fader_db, load_script
from khensu_services.daw import fl_bridge as fb


# -- Fader law -----------------------------------------------------------------

@pytest.mark.parametrize("db", [-60.0, -24.0, -12.0, -6.0, -3.0, 0.0, 3.0, 5.5])
def test_a_volume_in_db_lands_on_that_db_in_fl(db):
    sim = FlSim()
    bridge, _ = connect(sim)
    res = bridge.mixer_set(1, volume_db=db)
    assert fader_db(sim.tracks[1]["vol"]) == pytest.approx(db, abs=0.06)
    assert res["volume_db"] == pytest.approx(db, abs=0.06)


def test_a_volume_above_the_fader_reports_what_fl_could_do():
    sim = FlSim()
    bridge, _ = connect(sim)
    assert bridge.mixer_set(1, volume_db=9.0)["volume_db"] == pytest.approx(5.6, abs=0.05)
    assert sim.tracks[1]["vol"] == 1.0


def test_fls_own_db_reading_overrules_the_formula():
    """The fader curve is undocumented; if a build's differs, the script steers
    by FL's own dB reading."""
    sim = FlSim()
    sim.fader = lambda n: 60.0 * math.log10(n / 0.8) if n > 0 else -math.inf
    bridge, _ = connect(sim)
    res = bridge.mixer_set(1, volume_db=-6.0)
    assert sim.fader(sim.tracks[1]["vol"]) == pytest.approx(-6.0, abs=0.1)
    assert res["volume_db"] == pytest.approx(-6.0, abs=0.1)


def test_a_db_reading_that_lags_does_not_drag_the_fader_away():
    sim = FlSim()
    sim.fader = lambda _n: 0.0                        # never catches up
    bridge, _ = connect(sim)
    bridge.mixer_set(1, volume_db=-6.0)
    assert fader_db(sim.tracks[1]["vol"]) == pytest.approx(-6.0, abs=0.06)


def test_a_silent_fader_is_a_finite_number_on_the_wire():
    sim = FlSim()
    sim.tracks[1]["vol"] = 0.0
    bridge, _ = connect(sim)
    assert bridge.mixer_list()[1]["volume_db"] == -96.0


# -- Lost writes ---------------------------------------------------------------

def test_a_lost_reply_is_recovered_without_writing_twice():
    sim = FlSim()
    dropped: list[int] = []

    def drop_first_reply(frame):
        if not dropped:
            dropped.append(frame.seq)
            return True
        return False

    bridge, _ = connect(sim, drop_reply=drop_first_reply)
    assert bridge.mixer_set(1, name="Recovered")["name"] == "Recovered"
    assert len(sim.undos) == 1


def test_a_write_lost_after_a_service_restart_is_not_reported_as_done():
    """Request numbers start again with each service run. FL still held run 1's
    reply under the same number and it was returned as this write's success."""
    sim = FlSim()
    first, transport = connect(sim)
    first.mixer_set(1, name="From run one")

    lossy = ScriptTransport(transport.script, drop_request=lambda f: f.seq == 1)
    restarted = fb.FLBridge(lossy, timeout_sec=0.05)
    with pytest.raises(fb.FLBridgeTimeoutError, match="no record"):
        restarted.mixer_set(2, name="Never arrived")
    assert sim.tracks[2]["name"] == "Kick"


def test_a_late_reply_to_the_previous_run_is_ignored():
    sim = FlSim()
    first, transport = connect(sim)
    first.mixer_set(1, name="Old run")                # seq 1, reply consumed
    late = ScriptTransport(transport.script)
    transport.script.dispatch_request(1, {"cmd": "mixer.set", "args": {"track": 1}, "sid": "old"})
    transport.script._send_reply(1, {"ok": True, "result": {"name": "stale"}, "sid": "old", "cmd": "mixer.set"})
    assert len(late.queue) == 1
    assert fb.FLBridge(late, timeout_sec=0.05).mixer_set(2, name="New run")["name"] == "New run"


def test_a_script_from_before_this_protocol_is_named_as_the_problem():
    sim = FlSim()
    bridge, transport = connect(sim)
    inner = transport.script.dispatch_request
    transport.script.dispatch_request = lambda seq, payload: {
        k: v for k, v in inner(seq, payload).items() if k in ("ok", "result", "error")}
    with pytest.raises(fb.FLBridgeError, match="device_KhensuBridge.py"):
        bridge.mixer_set(1, name="X")


# -- Large replies -------------------------------------------------------------

@pytest.mark.parametrize("count", [300, 500, 4240])
def test_every_parameter_of_a_big_plugin_arrives(count):
    sim = FlSim()
    sim.plugins[(1, 0)] = ("Big VST", [Param(f"Parameter number {i}", i / count) for i in range(count)])
    bridge, _ = connect(sim)
    params = bridge.plugin_params(1, 0)
    assert [p["index"] for p in params] == list(range(count))
    assert params[-1]["name"] == f"Parameter number {count - 1}"


def test_a_big_reply_survives_losing_one_of_its_pages():
    sim = FlSim()
    sim.plugins[(1, 0)] = ("Big VST", [Param(f"Parameter number {i}") for i in range(2000)])
    lost: list[int] = []

    def drop_third_message(frame):
        if frame.seq == 3 and frame.part == 0 and not lost:
            lost.append(frame.seq)
            return True
        return False

    bridge, _ = connect(sim, drop_reply=drop_third_message)
    assert len(bridge.plugin_params(1, 0)) == 2000
    assert lost


def test_a_500_track_mixer_with_non_ascii_names_arrives():
    sim = FlSim(["Master"] + [f"トラック {i} 🎵" for i in range(1, 500)] + ["Current"])
    bridge, _ = connect(sim)
    tracks = bridge.mixer_list()
    assert len(tracks) == 501 and tracks[499]["name"] == "トラック 499 🎵"


def test_unnamed_vst_parameters_are_left_out():
    """FL lists 4240 parameters for every VST; the unused ones have no name."""
    sim = FlSim()
    sim.plugins[(1, 0)] = ("VST", [Param("Cutoff")] + [Param("") for _ in range(50)] + [Param("Mix")])
    bridge, _ = connect(sim)
    assert [(p["index"], p["name"]) for p in bridge.plugin_params(1, 0)] == [(0, "Cutoff"), (51, "Mix")]


# -- Parameters by display text --------------------------------------------------

def _hz(v: float) -> str:
    f = 20.0 * 1000.0 ** v
    return f"{f / 1000:.2f} kHz" if f >= 1000 else f"{f:.0f} Hz"


_TYPES = ("Low cut", "Peaking", "High shelf", "Notch")


def _eq_sim() -> FlSim:
    sim = FlSim()
    sim.plugins[(1, 0)] = ("EQ", [
        Param("Gain", 0.5, lambda v: f"{-18 + 36 * v:.1f} dB"),
        Param("Freq", 0.2, _hz),
        Param("Type", 0.0, lambda v: _TYPES[min(3, int(v * 4))]),
        Param("Release", 0.1, lambda v: f"{1000 - 990 * v:.0f} ms"),       # falls as the knob rises
        Param("Silent", 0.3, lambda v: "")])
    return sim


@pytest.mark.parametrize("param,text,shown", [
    ("Gain", "-3.5 dB", "-3.5 dB"), ("Gain", "-3.5", "-3.5 dB"), ("Freq", "300 Hz", "300 Hz"),
    ("Freq", "2.5 kHz", "2.50 kHz"), ("Freq", "2500 Hz", "2.50 kHz"), ("Type", "high shelf", "High shelf"),
    ("Release", "250 ms", "250 ms"), ("Release", "0.25 s", "250 ms")])
def test_a_parameter_can_be_set_by_its_display_text(param, text, shown):
    sim = _eq_sim()
    bridge, _ = connect(sim)
    res = bridge.plugin_set(1, 0, param, display=text)
    assert res["display"] == shown
    p = next(p for p in sim.plugins[(1, 0)][1] if p.name == param)
    assert p.show(p.value) == shown and res["value"] == pytest.approx(p.value, abs=1e-6)
    assert len(sim.undos) == 1


@pytest.mark.parametrize("param,text", [("Gain", "+40 dB"), ("Gain", "300 Hz"), ("Type", "Comb"), ("Silent", "5 dB")])
def test_display_text_the_plugin_cannot_show_leaves_the_parameter_alone(param, text):
    sim = _eq_sim()
    bridge, _ = connect(sim)
    p = next(p for p in sim.plugins[(1, 0)][1] if p.name == param)
    before = p.value
    with pytest.raises(fb.FLBridgeCommandError):
        bridge.plugin_set(1, 0, param, display=text)
    assert p.value == before


# -- Batches and status ---------------------------------------------------------

def test_a_batch_is_one_undo_step():
    sim = FlSim()
    bridge, _ = connect(sim)
    out = bridge.batch([{"kind": "mixer_set", "track": 1, "name": "Lead"},
                        {"kind": "mixer_route", "src": 2, "dst": 1, "on": True}], label="clean-up")
    assert [r["ok"] for r in out] == [True, True]
    assert sim.tracks[1]["name"] == "Lead" and 1 in sim.tracks[2]["routes"]
    assert sim.undos == ["Khensu: clean-up"]


def test_a_batch_stops_at_the_first_failure_and_says_which():
    sim = FlSim()
    bridge, _ = connect(sim)
    out = bridge.batch([{"kind": "mixer_set", "track": 1, "name": "Lead"},
                        {"kind": "plugin_set", "track": 1, "slot": 9, "param": 0, "value": 0.5},
                        {"kind": "mixer_set", "track": 2, "name": "Not reached"}])
    assert [r["ok"] for r in out] == [True, False, False]
    assert "No plugin" in out[1]["error"] and "Not attempted" in out[2]["error"]
    assert sim.tracks[2]["name"] == "Kick"


def test_a_batch_accepts_only_the_write_operations():
    script = FlSim().install(load_script())
    reply = script.dispatch_request(1, {"cmd": "batch", "args": {"ops": [{"cmd": "transport.play", "args": {}}]}})
    assert reply["ok"] is False


def test_hello_reports_fl_and_not_the_script_api_as_its_version():
    bridge, _ = connect(FlSim())
    hello = bridge.hello()
    assert hello["fl_version"] == "Producer Edition v26.2.0" and hello["api_level"] == 45


# -- The real MIDI port wrapper ---------------------------------------------------

def test_a_port_that_fails_is_reported_and_reopened(monkeypatch):
    import mido
    opened: list[str] = []
    closed: list[str] = []

    class Port:
        def __init__(self, name, fail=False):
            self.name, self.fail = name, fail
            opened.append(name)

        def send(self, _msg):
            if self.fail:
                raise OSError("device unplugged")

        def poll(self):
            return None

        def close(self):
            closed.append(self.name)

    monkeypatch.setattr(mido, "get_output_names", lambda: ["Khensu to FL 1"], raising=False)
    monkeypatch.setattr(mido, "get_input_names", lambda: ["FL to Khensu 0"], raising=False)
    monkeypatch.setattr(mido, "open_output", lambda n: Port(n, fail=len(opened) < 2), raising=False)
    monkeypatch.setattr(mido, "open_input", lambda n: Port(n), raising=False)
    transport = fb.MidoLoopMidiTransport()
    frame = fb.encode_frames(fb.MSG_REQUEST, 1, {"cmd": "hello"})[0]
    with pytest.raises(fb.FLBridgeUnavailableError):
        transport.send_sysex(frame)
    assert sorted(closed) == ["FL to Khensu 0", "Khensu to FL 1"]
    transport.send_sysex(frame)                        # opened afresh
    assert len(opened) == 4

    # An input that cannot be opened must not leave the output port held.
    closed.clear()

    def refuse(_name):
        raise OSError("in use")

    monkeypatch.setattr(mido, "open_input", refuse, raising=False)
    with pytest.raises(fb.FLBridgeUnavailableError):
        fb.MidoLoopMidiTransport().send_sysex(frame)
    assert closed == ["Khensu to FL 1"]
