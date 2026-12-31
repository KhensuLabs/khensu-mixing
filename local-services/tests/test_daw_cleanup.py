"""The mixer clean-up plan: grouping by whole words, names, buses, headroom.

Plans are applied to the simulated FL (tests/_fl_sim.py) where the result is
what matters."""
from __future__ import annotations

import pytest

from _fl_sim import FlSim, connect, fader_db
from khensu_services.daw.cleanup import build_cleanup_plan, clean_track_name, stem_group


@pytest.mark.parametrize("name,group", [
    ("Kick", "Drums"), ("kick_01", "Drums"), ("Kick2", "Drums"), ("HiHat Closed", "Drums"), ("hi-hat", "Drums"),
    ("HATS", "Drums"), ("OH L", "Drums"), ("Bass Drum", "Drums"), ("Tom 1", "Drums"),
    ("Sub", "Bass"), ("808", "Bass"), ("808Bass", "Bass"), ("Synth Bass", "Bass"), ("Bass Guitar", "Bass"),
    ("Lead Vox", "Vocals"), ("BGVs", "Vocals"), ("Tom Vocals", "Vocals"), ("Ad-lib", "Vocals"), ("Rap dbl", "Vocals"),
    ("Acoustic Gtr", "Guitars"), ("Trap Keys", "Keys & Synth"), ("Warm Pad", "Keys & Synth"),
    ("That Pad", "Keys & Synth"), ("Lead", "Keys & Synth"), ("Subtle Strings", "Orchestral"),
    ("Riser", "FX"), ("Plate Verb", "FX")])
def test_a_track_is_grouped_by_the_words_of_its_name(name, group):
    assert stem_group(name) == group


@pytest.mark.parametrize("name", ["Chat", "Custom", "Bottom Mic", "That", "John", "Trap", "Shhh", "Insert 12", ""])
def test_a_keyword_inside_another_word_is_not_a_match(name):
    assert stem_group(name) is None


def test_john_verb_is_an_effect_and_not_drums():
    assert stem_group("John Verb") == "FX"


@pytest.mark.parametrize("raw,clean", [
    ("01_KICK_final.wav", "Kick"), ("lead_vox", "Lead Vox"), ("snare  (1)", "Snare"), ("BGV left", "BGV Left"),
    ("Drum copy", "Drum"), ("808", "808"), ("Lead Vox", "Lead Vox"), ("McGuitar DI", "McGuitar DI"),
    ("12 String", "12 String"), ("Verse v2", "Verse v2"), ("", "")])
def test_track_names_are_tidied_without_losing_meaning(raw, clean):
    assert clean_track_name(raw) == clean


def _apply(sim, plan):
    bridge, _ = connect(sim)
    outcomes = bridge.batch(plan["writes"])
    assert all(o["ok"] for o in outcomes), outcomes


def _tracks(sim):
    return connect(sim)[0].mixer_list()


def test_a_default_insert_takes_the_name_of_the_channel_that_plays_into_it():
    sim = FlSim(["Master", "Insert 1", "Insert 2", "Insert 3", "Current"])
    sim.channels = [("sub_bass", 1), ("Closed Hat", 2), ("Open Hat", 2)]
    _apply(sim, build_cleanup_plan(_tracks(sim)))
    assert [t["name"] for t in sim.tracks] == ["Master", "Sub Bass", "Drums", "Insert 3", "Current"]


def test_two_tracks_never_end_up_with_the_same_new_name():
    sim = FlSim(["Master", "Kick", "kick_final", "KICK (1)", "Current"])
    _apply(sim, build_cleanup_plan(_tracks(sim)))
    names = [t["name"] for t in sim.tracks[1:4]]
    assert names[0] == "Kick" and len(set(names)) == 3


def test_a_group_is_routed_through_a_bus_made_from_a_free_insert():
    sim = FlSim(["Master", "Kick", "Snare", "Lead Vox", "Insert 4", "Insert 5", "Current"])
    plan = build_cleanup_plan(_tracks(sim))
    _apply(sim, plan)
    assert sim.tracks[4]["name"] == "Drums Bus"
    assert sim.tracks[1]["routes"] == sim.tracks[2]["routes"] == {4}
    assert sim.tracks[4]["routes"] == {0}
    assert sim.tracks[3]["routes"] == {0}                 # a group of one needs no bus
    assert sim.tracks[6]["name"] == "Current"             # FL's own track is never used


def test_an_existing_bus_is_used_and_custom_routing_is_left_alone():
    sim = FlSim(["Master", "Kick", "Snare", "Hat", "Drum Bus", "Plate Verb", "Insert 6", "Current"])
    sim.tracks[2]["routes"] = {0, 5}                       # a send the user made
    sim.tracks[3]["routes"] = {4}                          # already on the bus
    plan = build_cleanup_plan(_tracks(sim))
    _apply(sim, plan)
    assert sim.tracks[1]["routes"] == {4} and sim.tracks[3]["routes"] == {4}
    assert sim.tracks[2]["routes"] == {0, 5}
    assert sim.tracks[6]["name"] == "Insert 6"
    assert any("Snare" in n for n in plan["notes"])


def test_without_a_free_insert_the_bus_stays_a_suggestion():
    sim = FlSim(["Master", "Kick", "Snare", "Current"])
    plan = build_cleanup_plan(_tracks(sim))
    assert not [w for w in plan["writes"] if w["kind"] == "mixer_route"]
    assert plan["routing_suggestions"][0]["bus_track"] is None
    assert any("free insert" in n for n in plan["notes"])


def test_an_already_clean_mixer_needs_no_writes():
    sim = FlSim(["Master", "Kick", "Snare", "Insert 3", "Current"])
    _apply(sim, build_cleanup_plan(_tracks(sim)))
    assert build_cleanup_plan(_tracks(sim))["writes"] == []


# -- Gain staging ----------------------------------------------------------------

def _with_peaks(sim, peaks_db):
    tracks = _tracks(sim)
    for track in tracks:
        track["peak_db"] = peaks_db.get(track["index"], -96.0)
    return tracks


def _volumes(sim):
    return [round(fader_db(t["vol"]), 1) for t in sim.tracks]


def test_gain_staging_lowers_every_source_by_the_same_amount():
    sim = FlSim(["Master", "Vox", "Guitar", "Insert 3", "Current"])
    sim.tracks[2]["vol"] = 0.7
    before = _volumes(sim)
    plan = build_cleanup_plan(_with_peaks(sim, {0: -1.0, 1: -2.0, 2: -9.0}))
    assert plan["gain_staging"]["trim_db"] == pytest.approx(-5.0)
    _apply(sim, plan)
    after = _volumes(sim)
    assert after[1] - before[1] == pytest.approx(-5.0, abs=0.1)
    assert after[2] - before[2] == pytest.approx(-5.0, abs=0.1)
    assert after[0] == before[0] and after[3] == before[3] and after[4] == before[4]


def test_a_bus_or_return_fed_by_lowered_tracks_is_not_lowered_again():
    sim = FlSim(["Master", "Vox", "Verb Return", "Current"])
    sim.tracks[1]["routes"] = {0, 2}
    plan = build_cleanup_plan(_with_peaks(sim, {0: 0.0, 1: -1.0, 2: -12.0}))
    assert [w["track"] for w in plan["writes"] if w.get("volume_db") is not None] == [1]


def test_a_return_that_also_plays_something_else_blocks_gain_staging():
    """No single trim keeps that balance, so none is proposed."""
    sim = FlSim(["Master", "Vox", "Verb Return", "Keys", "Current"])
    sim.tracks[1]["routes"] = {0, 2}
    sim.tracks[3]["routes"] = {2}                           # reaches the master only through the return
    plan = build_cleanup_plan(_with_peaks(sim, {0: 0.0, 1: -1.0, 2: -3.0, 3: -3.0}))
    assert plan["gain_staging"]["trim_db"] == 0.0
    assert any("Verb Return" in n for n in plan["notes"])


def test_a_master_with_plugins_is_judged_by_its_hottest_feeder():
    """Behind a limiter the master meter says nothing about the mix."""
    sim = FlSim(["Master", "Vox", "Guitar", "Current"])
    sim.plugins[(0, 0)] = ("Limiter", [])
    plan = build_cleanup_plan(_with_peaks(sim, {0: -0.1, 1: -2.0, 2: -9.0}))
    assert plan["gain_staging"]["trim_db"] == pytest.approx(-4.0)


def test_enough_headroom_or_no_meter_means_no_trim():
    sim = FlSim(["Master", "Vox", "Guitar", "Current"])
    assert build_cleanup_plan(_with_peaks(sim, {0: -8.0, 1: -9.0}))["gain_staging"]["trim_db"] == 0.0
    plan = build_cleanup_plan(_tracks(sim))
    assert plan["gain_staging"]["trim_db"] == 0.0 and any("play" in n.lower() for n in plan["notes"])


def test_the_steps_can_be_asked_for_separately():
    sim = FlSim(["Master", "kick_final", "snare", "Insert 3", "Current"])
    plan = build_cleanup_plan(_with_peaks(sim, {0: 0.0, 1: -1.0}), tidy=False)
    assert {w["kind"] for w in plan["writes"]} == {"mixer_set"}
    assert all(set(w) == {"kind", "track", "volume_db"} for w in plan["writes"])


def test_findings_come_back_as_review_notes():
    plan = build_cleanup_plan([], [{"code": "MUD", "title": "300 Hz buildup"}])
    assert plan["finding_notes"] == ["Review finding MUD: 300 Hz buildup"] and plan["writes"] == []
