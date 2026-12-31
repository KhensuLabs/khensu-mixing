"""An FL Studio stand-in for the bridge tests.

Holds mixer / plugin / channel state behind the same module functions FL's
MIDI scripting API has (signatures checked against IL-Group's published API
stubs), loads the real ``packaging/fl/device_KhensuBridge.py`` against it, and
offers a MidiTransport wired straight to the script's ``OnSysEx``."""
from __future__ import annotations

import importlib.util
import math
from collections import deque
from pathlib import Path
from types import SimpleNamespace
from typing import Any, Callable

from khensu_services.daw import fl_bridge as fb

SCRIPT_PATH = Path(__file__).resolve().parents[2] / "packaging" / "fl" / "device_KhensuBridge.py"


def load_script():
    spec = importlib.util.spec_from_file_location("device_KhensuBridge", SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def fader_db(norm: float) -> float:
    """The simulated FL fader: 0.8 = 0 dB, 1.0 = +5.6 dB, silence at 0."""
    gain = (11.0 ** (1.25 * norm) - 1.0) / 10.0
    return 20.0 * math.log10(gain) if gain > 0 else -math.inf


class Param:
    """One plugin parameter: a normalised value and the text FL shows for it."""

    def __init__(self, name: str, value: float = 0.5,
                 show: Callable[[float], str] = lambda v: f"{v:.2f}") -> None:
        self.name, self.value, self.show = name, value, show


class FlSim:
    def __init__(self, names: list[str] | None = None, *, api_version: int = 45) -> None:
        names = names if names is not None else ["Master", "Lead Vox", "Kick", "Current"]
        self.api_version = api_version
        self.fader: Callable[[float], float] = fader_db
        self.tracks = [{"name": n, "colour": 0x111111, "vol": 0.8, "pan": 0.0, "mute": False,
                        "solo": False, "routes": set() if i == 0 else {0}, "peak": 0.0}
                       for i, n in enumerate(names)]
        self.plugins: dict[tuple[int, int], tuple[str, list[Param]]] = {}
        self.channels: list[tuple[str, int]] = []        # (name, mixer track)
        self.undos: list[str] = []
        self.playing = False
        self.value_sets: list[float] = []

    def install(self, script):
        t = self.tracks

        def set_route(s, d, on, _update=False):
            (t[s]["routes"].add if on else t[s]["routes"].discard)(d)

        def set_param(value, idx, track, slot=-1, *_):
            self.value_sets.append(value)
            self.plugins[(track, slot)][1][idx].value = value

        script.general = SimpleNamespace(
            getVersion=lambda: self.api_version,
            saveUndo=lambda name, flags, update=True: self.undos.append(name),
            undoUp=lambda: 0)
        script.ui = SimpleNamespace(getVersion=lambda mode=4: "Producer Edition v26.2.0")
        script.mixer = SimpleNamespace(
            trackCount=lambda: len(t),
            getTrackName=lambda i: t[i]["name"],
            setTrackName=lambda i, n: t[i].__setitem__("name", n),
            getTrackColor=lambda i: t[i]["colour"],
            setTrackColor=lambda i, c: t[i].__setitem__("colour", c),
            getTrackVolume=lambda i, mode=0: self.fader(t[i]["vol"]) if mode else t[i]["vol"],
            setTrackVolume=lambda i, v, _p=0: t[i].__setitem__("vol", v),
            getTrackPan=lambda i: t[i]["pan"],
            setTrackPan=lambda i, p, _p=0: t[i].__setitem__("pan", p),
            isTrackMuted=lambda i: t[i]["mute"],
            muteTrack=lambda i: t[i].__setitem__("mute", not t[i]["mute"]),
            isTrackSolo=lambda i: t[i]["solo"],
            soloTrack=lambda i: t[i].__setitem__("solo", not t[i]["solo"]),
            getRouteSendActive=lambda s, d: d in t[s]["routes"],
            setRouteTo=set_route,
            afterRoutingChanged=lambda: None,
            getTrackPeaks=lambda i, mode: t[i]["peak"],
            getCurrentTempo=lambda _m=0: 128000)
        script.plugins = SimpleNamespace(
            isValid=lambda track, slot=-1: (track, slot) in self.plugins,
            getPluginName=lambda track, slot=-1: self.plugins[(track, slot)][0],
            getParamCount=lambda track, slot=-1: len(self.plugins[(track, slot)][1]),
            getParamName=lambda i, track, slot=-1: self.plugins[(track, slot)][1][i].name,
            getParamValue=lambda i, track, slot=-1: self.plugins[(track, slot)][1][i].value,
            getParamValueString=lambda i, track, slot=-1: (
                lambda p: p.show(p.value))(self.plugins[(track, slot)][1][i]),
            setParamValue=set_param)
        script.channels = SimpleNamespace(
            channelCount=lambda globalCount=False: len(self.channels),
            getChannelName=lambda i, useGlobalIndex=False: self.channels[i][0],
            getTargetFxTrack=lambda i, useGlobalIndex=False: self.channels[i][1])
        script.transport = SimpleNamespace(
            isPlaying=lambda: self.playing, isRecording=lambda: False,
            getSongPos=lambda _m=2: 0, setSongPos=lambda ms, _m=2: None,
            start=lambda: setattr(self, "playing", True),
            stop=lambda: setattr(self, "playing", False))
        return script


class ScriptTransport:
    """In-memory MidiTransport. ``drop_request`` / ``drop_reply`` take the
    decoded frame and say whether the cable loses it."""

    def __init__(self, script, *, drop_request=None, drop_reply=None) -> None:
        self.script = script
        self.queue: deque[bytes] = deque()
        self.sent_count = 0
        self.drop_request = drop_request or (lambda _frame: False)
        self.drop_reply = drop_reply or (lambda _frame: False)
        self.attach()

    def attach(self) -> None:
        def capture(frame: bytes) -> None:
            assert all(b < 0x80 for b in frame[1:-1]), "not a legal SysEx frame"
            if not self.drop_reply(fb.decode_frame(frame)):
                self.queue.append(bytes(frame))
        self.script.device = SimpleNamespace(midiOutSysex=capture)

    def send_sysex(self, frame: bytes) -> None:
        self.sent_count += 1
        if not self.drop_request(fb.decode_frame(frame)):
            self.script.OnSysEx(SimpleNamespace(sysex=frame, handled=False))

    def recv_sysex(self, timeout_sec: float) -> bytes | None:
        return self.queue.popleft() if self.queue else None

    def port_info(self) -> dict[str, Any]:
        return {"midi_available": True, "out_port": "Khensu to FL", "in_port": "FL to Khensu"}

    def close(self) -> None:
        pass


def connect(sim: FlSim, **transport_args) -> tuple[fb.FLBridge, ScriptTransport]:
    transport = ScriptTransport(sim.install(load_script()), **transport_args)
    return fb.FLBridge(transport, timeout_sec=0.05), transport
