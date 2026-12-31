"""DAW autopilot: each level does what it says, on real files and through the
real controller script on a simulated FL (tests/_fl_sim.py)."""
from __future__ import annotations

import json
import os
import time
from typing import Any

import numpy as np
import pytest
import soundfile as sf
from fastapi.testclient import TestClient

from _fl_sim import FlSim, connect, fader_db
from khensu_services import mcp_server
from khensu_services.auth import verify_token
from khensu_services.common import online as online_mod
from khensu_services.daw import autopilot as ap
from khensu_services.daw import fl_bridge as fb
from khensu_services.server import app


@pytest.fixture
def http():
    saved = dict(app.dependency_overrides)
    app.dependency_overrides[verify_token] = lambda: None
    yield TestClient(app)
    app.dependency_overrides.clear()
    app.dependency_overrides.update(saved)


_real_ceiling = ap.ceiling


@pytest.fixture(autouse=True)
def user_allows_everything(monkeypatch):
    """Most cases here are about what a level does once the user allows it:
    Settings at level 4. The cases about
    the limit itself (AUD-DAW-001, below) take this back."""
    monkeypatch.setattr(ap, "ceiling", lambda: 4)


@pytest.fixture
def limits(monkeypatch):
    """The real ceiling, as on a fresh engine."""
    monkeypatch.setattr(ap, "ceiling", _real_ceiling)


@pytest.fixture
def settings(tmp_path, monkeypatch):
    """A settings.json the test writes, as the desktop's Settings screen does."""
    path = tmp_path / "cfg" / "settings.json"
    path.parent.mkdir()
    monkeypatch.setattr(online_mod, "settings_path", lambda: path)
    monkeypatch.setattr(ap, "_session_choice", None)
    online_mod._invalidate_cache()

    def write(data: dict[str, Any]) -> None:
        path.write_text(json.dumps(data), encoding="utf-8")
        online_mod._invalidate_cache()
    yield write
    online_mod._invalidate_cache()


@pytest.fixture
def muddy_wav(tmp_path) -> str:
    """Pink-ish noise with a build-up around 300 Hz and a low level."""
    from scipy.signal import butter, sosfilt
    sr = 44100
    rng = np.random.default_rng(7)
    noise = np.cumsum(rng.standard_normal((sr * 6, 2)), axis=0)
    noise = sosfilt(butter(1, 40, "hp", fs=sr, output="sos"), noise, axis=0)
    noise /= np.max(np.abs(noise))
    mud = sosfilt(butter(2, (220, 420), "bp", fs=sr, output="sos"), rng.standard_normal((sr * 6, 2)), axis=0)
    y = 0.12 * noise + 0.35 * mud / np.max(np.abs(mud))
    path = tmp_path / "muddy.wav"
    sf.write(str(path), 0.4 * y / np.max(np.abs(y)), sr, subtype="PCM_24")
    return str(path)


def _use_sim(sim: FlSim, monkeypatch) -> fb.FLBridge:
    bridge, _ = connect(sim)
    monkeypatch.setattr(ap, "METER_SECONDS", 0.0)
    monkeypatch.setattr(fb, "_bridge_factory", lambda: bridge)
    return bridge


def _run(http, **body) -> dict[str, Any]:
    r = http.post("/daw/autopilot/run", json=body)
    assert r.status_code == 200, r.text
    return r.json()["result"]


# -- The default level comes from Settings ------------------------------------------

def test_the_level_saved_in_settings_is_the_level_that_runs(http, settings):
    assert http.get("/daw/autopilot/levels").json()["default_level"] == 1
    settings({"daw": {"autopilot_level": 4}})
    levels = http.get("/daw/autopilot/levels").json()
    assert levels["default_level"] == 4 and levels["default_level_name"] == "Full DAW clean-up"


@pytest.mark.parametrize("bad", [{"daw": {"autopilot_level": "4"}}, {"daw": {"autopilot_level": True}},
                                 {"daw": {"autopilot_level": 9}}, {"daw": []}, {}])
def test_an_unusable_saved_level_falls_back_to_suggest(settings, bad):
    settings(bad)
    assert ap.default_level() == 1


def test_a_lower_level_chosen_over_the_api_lasts_until_settings_changes(http, settings, limits):
    # AUD-DAW-001: this used to assert that the API could pick level 3 over a
    # saved level 1. The saved level is the limit; the API can only go lower.
    settings({"daw": {"autopilot_level": 3}})
    assert http.post("/daw/autopilot/default", json={"level": 1}).json()["default_level"] == 1
    assert ap.default_level() == 1
    settings({"daw": {"autopilot_level": 2}})
    assert ap.default_level() == 2


# -- Level 1 -----------------------------------------------------------------------

def test_level_1_suggests_from_what_it_measures_and_renders_nothing(http, muddy_wav):
    before = set(os.listdir(os.path.dirname(muddy_wav)))
    res = _run(http, level=1, file_path=muddy_wav)
    steps = res["plan"]["proposed_steps"]
    assert any(s["metric"] == "mud_rel_db" and s["suggested_parameters"] for s in steps)
    assert res["applied_steps"] == [] and res["current_version"] == muddy_wav
    assert set(os.listdir(os.path.dirname(muddy_wav))) == before


# -- Level 2 -----------------------------------------------------------------------

def test_level_2_refuses_a_file_that_does_not_exist(http, tmp_path):
    """It used to answer 200 with every step "applied" to a made-up version."""
    r = http.post("/daw/autopilot/run", json={"level": 2, "file_path": str(tmp_path / "gone.wav")})
    assert r.status_code == 404
    assert http.post("/daw/autopilot/run", json={"level": 2}).status_code == 422


def test_level_2_renders_real_files_through_the_verified_job(http, muddy_wav):
    res = _run(http, level=2, file_path=muddy_wav, max_steps=2)
    assert res["applied_steps"] == []                     # nothing is done yet, and it says so
    assert res["current_version"] == muddy_wav
    url = f"/agent/mix/{res['job_id']}"
    deadline = time.monotonic() + 120
    while (status := http.get(url).json())["status"] not in ("completed", "failed", "cancelled"):
        assert time.monotonic() < deadline
        time.sleep(0.2)
    assert status["status"] == "completed", status
    result = status["result"]
    assert result["kept_count"] >= 1
    assert all(os.path.getsize(p) > 1000 for p in result["kept_paths"])
    assert result["final_path"] == result["kept_paths"][-1] != muddy_wav


def test_level_2_refuses_steps_it_cannot_render(http, muddy_wav):
    r = http.post("/daw/autopilot/run", json={"level": 2, "file_path": muddy_wav, "proposed_steps": [{"id": "s1"}]})
    assert r.status_code == 422


# -- Level 4 -----------------------------------------------------------------------

def _messy() -> FlSim:
    sim = FlSim(["Master", "kick_final", "Snare", "Insert 3", "Insert 4", "Current"])
    sim.channels = [("lead_vox", 3)]
    sim.playing = True
    sim.tracks[0]["peak"], sim.tracks[1]["peak"] = 1.0, 0.8
    return sim


def test_level_4_names_colours_routes_and_stages_gain_after_confirmation(http, monkeypatch):
    sim = _messy()
    _use_sim(sim, monkeypatch)
    plan = _run(http, level=4)
    assert plan["confirmation_required"] is True and plan["plan_id"]
    assert sim.undos == [] and sim.tracks[1]["name"] == "kick_final"     # nothing written yet

    done = _run(http, level=4, confirmed=True, plan_id=plan["plan_id"])
    assert done["confirmation_required"] is False and done["dropped_steps"] == []
    assert [t["name"] for t in sim.tracks[:5]] == ["Master", "Kick", "Snare", "Lead Vox", "Drums Bus"]
    assert sim.tracks[1]["routes"] == sim.tracks[2]["routes"] == {4}
    assert sim.tracks[1]["colour"] == sim.tracks[2]["colour"] != 0x111111
    assert fader_db(sim.tracks[3]["vol"]) == pytest.approx(-6.0, abs=0.1)    # 0 dBFS -> -6 dBFS
    assert sim.undos == ["Khensu: autopilot"]                # one Ctrl+Z
    assert len(done["applied_steps"]) == len(plan["plan"]["writes"])


def test_level_4_applies_only_the_plan_that_was_shown(http, monkeypatch):
    sim = _messy()
    _use_sim(sim, monkeypatch)
    assert http.post("/daw/autopilot/run", json={"level": 4, "confirmed": True}).status_code == 422
    plan_id = _run(http, level=4)["plan_id"]
    sim.tracks[2]["name"] = "Vocal"                           # the project moved on
    r = http.post("/daw/autopilot/run", json={"level": 4, "confirmed": True, "plan_id": plan_id})
    assert r.status_code == 409 and "changed" in r.text
    assert sim.undos == []

    plan_id = _run(http, level=4)["plan_id"]
    _run(http, level=4, confirmed=True, plan_id=plan_id)
    again = http.post("/daw/autopilot/run", json={"level": 4, "confirmed": True, "plan_id": plan_id})
    assert again.status_code == 422                           # a plan is used once


def test_a_plan_for_a_track_list_the_caller_sent_is_a_preview_only(http):
    res = _run(http, level=4, tracks=[{"index": 1, "name": "kick_final", "colour": 0}])
    assert res["plan"]["track_updates"][0]["set_name"] == "Kick"
    assert res["plan_id"] == "" and res["confirmation_required"] is False


# -- Level 3 -----------------------------------------------------------------------

def test_level_3_proposes_gain_staging_when_given_no_writes(http, monkeypatch):
    sim = _messy()
    _use_sim(sim, monkeypatch)
    plan = _run(http, level=3)
    assert {w["kind"] for w in plan["plan"]["writes"]} == {"mixer_set"}
    _run(http, level=3, confirmed=True, plan_id=plan["plan_id"])
    assert sim.tracks[1]["name"] == "kick_final"              # names belong to level 4
    assert fader_db(sim.tracks[1]["vol"]) == pytest.approx(-6.0, abs=0.1)


def test_level_3_applies_the_callers_writes_once_confirmed(http, monkeypatch):
    sim = _messy()
    _use_sim(sim, monkeypatch)
    writes = [{"kind": "mixer_set", "track": 1, "volume_db": -3.0},
              {"kind": "mixer_route", "src": 1, "dst": 4, "on": True}]
    assert _run(http, level=3, daw_writes=writes)["confirmation_required"] is True
    assert sim.undos == []
    done = _run(http, level=3, daw_writes=writes, confirmed=True)
    assert len(done["applied_steps"]) == 2 and sim.undos == ["Khensu: autopilot"]


@pytest.mark.parametrize("bad", [
    {"kind": "shell", "cmd": "x"}, {"kind": "mixer_set"}, {"kind": "mixer_set", "track": None},
    {"kind": "mixer_set", "track": 1, "volume_db": 90}, {"kind": "mixer_set", "track": -1, "name": "x"},
    {"kind": "mixer_set", "track": 1}, {"kind": "plugin_set", "track": 1, "slot": 0, "param": 0},
    {"kind": "mixer_route", "src": 1, "dst": 1}])
def test_one_bad_write_stops_the_run_before_fl_is_touched(http, monkeypatch, bad):
    sim = _messy()
    _use_sim(sim, monkeypatch)
    good = {"kind": "mixer_set", "track": 1, "name": "Applied?"}
    r = http.post("/daw/autopilot/run", json={"level": 3, "daw_writes": [good, bad], "confirmed": True})
    assert r.status_code == 422
    assert sim.tracks[1]["name"] == "kick_final"


def test_a_write_fl_refuses_is_reported_with_the_ones_not_attempted(http, monkeypatch):
    sim = _messy()
    _use_sim(sim, monkeypatch)
    done = _run(http, level=3, confirmed=True, daw_writes=[
        {"kind": "mixer_set", "track": 1, "name": "One"},
        {"kind": "plugin_set", "track": 1, "slot": 3, "param": "Gain", "value": 0.5},
        {"kind": "mixer_set", "track": 2, "name": "Three"}])
    assert len(done["applied_steps"]) == 1 and len(done["dropped_steps"]) == 2
    assert "No plugin" in done["stopped_reason"] and sim.tracks[2]["name"] == "Snare"


def test_mcp_tools_reach_every_level(http, muddy_wav, monkeypatch):
    sim = _messy()
    _use_sim(sim, monkeypatch)

    def transport(method: str, url: str, headers: dict, body: Any):
        r = http.request(method, url.replace("http://127.0.0.1:47239", ""), json=body)
        return r.status_code, r.json()

    client = mcp_server.KhensuClient(token_reader=lambda: "tok", transport=transport)
    assert mcp_server.tool_autopilot_run(client, level=1, file_path=muddy_wav)["result"]["plan"]["proposed_steps"]
    rendered = mcp_server.tool_autopilot_run(client, level=2, file_path=muddy_wav)
    assert rendered["render"]["status"] == "completed" and rendered["render"]["result"]["kept_count"] >= 1
    plan = mcp_server.tool_autopilot_run(client, level=4)["result"]
    done = mcp_server.tool_autopilot_run(client, level=4, confirmed=True, plan_id=plan["plan_id"])["result"]
    assert done["applied_steps"] and sim.tracks[1]["name"] == "Kick"


def test_level_1_returns_the_callers_own_steps_with_the_metric_they_move(http):
    res = _run(http, level=1, proposed_steps=[
        {"id": "r1", "what": "Cut the mud", "suggested_parameters": {"eq_freq_hz": 300.0, "eq_gain_db": -2.0}}])
    step = res["plan"]["proposed_steps"][0]
    assert step["id"] == "r1" and step["title"] == "Cut the mud" and step["metric"] == "mud_rel_db"


# ---------------------------------------------------------------------------
# AUD-DAW-001: the Settings level is a limit, and a live write needs the user
# ---------------------------------------------------------------------------
LIVE_WRITE_ROUTES = [
    ("/daw/fl/mixer/set", {"track": 1, "volume_db": -3.0}),
    ("/daw/fl/route", {"src": 1, "dst": 2}),
    ("/daw/fl/plugin/set", {"track": 1, "slot": 0, "param": 0, "value": 0.5}),
    ("/daw/fl/transport", {"action": "play"}),
    ("/daw/fl/undo", {}),
    ("/daw/reaper/mixer/set", {"track": 1, "volume_db": -3.0}),
    ("/daw/reaper/transport", {"action": "play"}),
    ("/daw/reaper/undo", {}),
]


@pytest.mark.parametrize("saved", [1, 2])
@pytest.mark.parametrize("route,body", LIVE_WRITE_ROUTES)
def test_every_daw_write_route_is_refused_above_the_saved_level(http, settings, limits, monkeypatch, saved, route, body):
    settings({"daw": {"autopilot_level": saved}})
    touched = []
    monkeypatch.setattr(fb, "_bridge_factory", lambda: touched.append("fl"))
    reply = http.post(route, json={**body, "dry_run": False})
    assert reply.status_code == 403, reply.text
    assert "Settings" in reply.json()["detail"]
    assert touched == []


@pytest.mark.parametrize("level,allowed", [(1, False), (2, False), (3, True), (4, True)])
def test_the_saved_level_alone_decides_a_live_write(settings, limits, level, allowed):
    settings({"daw": {"autopilot_level": level}})
    if allowed:
        ap.require_live_write("This change")
    else:
        with pytest.raises(ap.NotAllowedError, match="Settings"):
            ap.require_live_write("This change")


def test_no_route_runs_a_level_above_the_saved_one(http, settings, limits):
    settings({"daw": {"autopilot_level": 2}})
    for level in (3, 4):
        reply = http.post("/daw/autopilot/run", json={"level": level})
        assert reply.status_code == 403, reply.text
    assert http.post("/daw/autopilot/run", json={"level": 1}).status_code == 200
    # Screen control's level is a claim in the request: it is checked too.
    reply = http.post("/daw/screen_control/run", json={
        "window_title": "FL Studio", "window_bounds": {"x": 0, "y": 0, "width": 800, "height": 600},
        "actions": [], "autopilot_level": 4})
    assert reply.status_code == 403, reply.text


def test_the_api_can_lower_the_level_but_never_raise_it(http, settings, limits):
    settings({"daw": {"autopilot_level": 2}})
    for level in (3, 4):
        reply = http.post("/daw/autopilot/default", json={"level": level})
        assert reply.status_code == 403, reply.text
    assert ap.default_level() == 2
    lowered = http.post("/daw/autopilot/default", json={"level": 1}).json()
    assert lowered["default_level"] == 1 and lowered["ceiling"] == 2
    # The user lowers Settings under a level picked earlier: the pick does not outlive it.
    settings({"daw": {"autopilot_level": 4}})
    assert http.post("/daw/autopilot/default", json={"level": 4}).status_code == 200
    settings({"daw": {"autopilot_level": 1}})
    assert ap.default_level() == 1
    assert http.post("/daw/autopilot/run", json={"level": 4}).status_code == 403


def test_a_plan_is_applied_only_by_a_confirmed_run(http, settings, limits, monkeypatch):
    settings({"daw": {"autopilot_level": 3}})
    sim = FlSim()
    _use_sim(sim, monkeypatch)
    writes = [{"kind": "mixer_set", "track": 1, "volume_db": -6.0}]
    plan = http.post("/daw/autopilot/run", json={"level": 3, "daw_writes": writes})
    assert plan.status_code == 200 and plan.json()["result"]["confirmation_required"] is True
    assert not plan.json()["result"]["applied_steps"]
    # The Settings level is the permission: no approval in the app on top of it.
    applied = http.post("/daw/autopilot/run", json={"level": 3, "daw_writes": writes, "confirmed": True})
    assert applied.status_code == 200, applied.text
    assert applied.json()["result"]["applied_steps"]


def test_a_dry_run_is_always_allowed(http, settings, limits, monkeypatch):
    settings({"daw": {"autopilot_level": 1}})
    sim = FlSim()
    _use_sim(sim, monkeypatch)
    reply = http.post("/daw/fl/mixer/set", json={"track": 1, "volume_db": -3.0, "dry_run": True})
    assert reply.status_code == 200, reply.text


def test_mcp_write_tools_preview_unless_told_to_write():
    import inspect
    for name in ("tool_fl_set_track", "tool_fl_route", "tool_fl_set_plugin_param", "tool_fl_transport",
                 "tool_fl_undo", "tool_reaper_set_track", "tool_reaper_transport", "tool_reaper_undo"):
        default = inspect.signature(getattr(mcp_server, name)).parameters["dry_run"].default
        assert default is True, name
