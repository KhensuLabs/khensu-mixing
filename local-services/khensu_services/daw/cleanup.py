"""Mixer clean-up plans for a DAW project: names, colours, buses, headroom.

A plan is a description plus ``writes``, the exact ``mixer_set`` /
``mixer_route`` operations that carry it out, in order. Building one touches
nothing; ``autopilot`` applies the writes of a plan the user confirmed.

What keeps a plan from doing harm:

* a track is grouped by whole words of its name ("John Verb" holds no "hh",
  "Chat" no "hat"), and a word that is clear ("vocal") outranks one that is
  often something else ("tom", "lead", "pad");
* only tracks that go straight to the master are moved onto a bus, so sends
  and sidechains the user made stay as they are;
* a bus is an existing one, or a default-named insert nothing uses;
* gain staging lowers every source by the same amount, which keeps the
  balance, and proposes nothing when the routing makes that impossible.
"""
from __future__ import annotations

import re
from typing import Any

# (group, bus name, colour 0xRRGGBB, clear words, words that also mean other
# things). Two-word entries match two words in a row. Order breaks ties.
_GROUPS: tuple[tuple[str, str, int, tuple[str, ...], tuple[str, ...]], ...] = (
    ("Drums", "Drums Bus", 0xD9534F,
     ("kick", "snare", "drum", "bass drum", "hihat", "hi hat", "perc", "percussion", "clap", "cymbal", "overhead",
      "rimshot", "shaker", "tambourine"),
     ("hat", "hh", "tom", "cym", "oh", "rim", "ride", "crash", "break")),
    ("Bass", "Bass Bus", 0x9B59B6, ("bass", "808", "subbass"), ("sub",)),
    ("Vocals", "Vocal Bus", 0xF0AD4E,
     ("vox", "vocal", "bgv", "choir", "adlib", "ad lib", "singer"), ("rap", "hook", "backing", "verse")),
    ("Guitars", "Guitar Bus", 0x5CB85C, ("gtr", "guitar"), ("acoustic", "elec", "electric", "strum")),
    ("Orchestral", "Orchestral Bus", 0xC0A060,
     ("strings", "violin", "viola", "cello", "brass", "trumpet", "trombone", "sax", "flute", "orchestra"), ("horn",)),
    ("Keys & Synth", "Music Bus", 0x5BC0DE,
     ("piano", "keys", "rhodes", "organ", "synth", "wurli"), ("pad", "arp", "lead", "pluck", "chord", "key")),
    ("FX", "FX Bus", 0x7F8C8D,
     ("fx", "riser", "sfx", "reverb", "delay"), ("sweep", "impact", "noise", "amb", "verb", "echo")),
)
_BY_GROUP = {g[0]: g for g in _GROUPS}
_BUS_WORDS = frozenset({"bus", "buss", "group", "grp"})

_DEFAULT_NAME = re.compile(r"(insert|track)\s*\d+", re.IGNORECASE)
_AUDIO_EXT = re.compile(r"\.(wav|wave|aiff?|flac|mp3|ogg)$", re.IGNORECASE)
_COPY_SUFFIX = re.compile(r"\s*(\(\d+\)|\b(copy|final|bounced?|render(ed)?|consolidated))$", re.IGNORECASE)
_STEM_NUMBER = re.compile(r"^0\d[\s.\-]+(?=\D)")
_WORD = re.compile(r"[^\W\d_]+|\d+")
_CAMEL = re.compile(r"[A-Z]+(?![a-z])|[A-Z]?[a-z]+|[^\W\d_A-Za-z]+")

HEADROOM_DBFS = -6.0      # where the mix (or its hottest track) should peak
_MAX_TRIM_DB = -18.0
_MIN_TRIM_DB = -0.5       # a smaller trim is not worth touching every fader
_FADER_FLOOR_DB = -90.0


def _words(name: str) -> tuple[list[str], list[str]]:
    """The lower-case words of a name: as written, and with CamelCase split."""
    plain = [w.lower() for w in _WORD.findall(name)]
    split = [part.lower() for w in _WORD.findall(name) for part in (_CAMEL.findall(w) or [w])]
    return plain, split


def _has(words: list[str], keyword: str) -> bool:
    wanted = keyword.split()
    n = len(wanted)
    return any(all(have == want or have == want + "s" for have, want in zip(words[i:i + n], wanted, strict=True))
               for i in range(len(words) - n + 1))


def stem_group(name: str) -> str | None:
    """The instrument group a track name says it belongs to, or None."""
    spellings = _words(name)
    for strength in (3, 4):
        for group in _GROUPS:
            if any(_has(words, kw) for kw in group[strength] for words in spellings):
                return group[0]
    return None


def clean_track_name(raw: str) -> str:
    """``01_KICK_final.wav`` -> ``Kick``. Words written in mixed case, short
    capitals (BGV, DI) and numbers that may mean something are kept."""
    name = " ".join(_AUDIO_EXT.sub("", raw.strip()).replace("_", " ").split())
    name = _STEM_NUMBER.sub("", name)
    while True:
        shorter = _COPY_SUFFIX.sub("", name).strip()
        if not shorter or shorter == name:
            break
        name = shorter
    tidy = []
    for word in name.split(" "):
        if word.islower() and not re.fullmatch(r"v\d+", word) or (word.isupper() and len(word) > 3):
            word = word[:1].upper() + word[1:].lower()
        tidy.append(word)
    return " ".join(tidy)


def _is_default_name(name: str) -> bool:
    return not name.strip() or _DEFAULT_NAME.fullmatch(name.strip()) is not None


def _is_bus(name: str) -> bool:
    return any(w in _BUS_WORDS for w in _words(name)[0])


class _Mixer:
    """The track list with the lookups a plan needs. FL's last track is its
    own "Current" track, which follows the selection and is left out."""

    def __init__(self, tracks: list[dict[str, Any]]) -> None:
        self.by_index = {int(t.get("index", 0)): t for t in tracks}
        self.last = max(self.by_index, default=0)
        has_current = str(self.by_index.get(self.last, {}).get("name") or "").strip().lower() == "current"
        self.inserts = [i for i in sorted(self.by_index) if i > 0 and not (has_current and i == self.last)]
        self.knows_routing = all("routing" in self.by_index[i] for i in self.inserts)

    def name(self, index: int) -> str:
        return str(self.by_index[index].get("name") or "").strip()

    def routing(self, index: int) -> list[int]:
        return [int(d) for d in self.by_index[index].get("routing") or []]

    def inputs(self, index: int) -> list[int]:
        return [i for i in self.inserts if index in self.routing(i)]

    def is_unused(self, index: int) -> bool:
        """A default insert with nothing on it and nothing going into it. A
        track list that does not say (no plugins / channels) is not a yes."""
        track = self.by_index[index]
        return (_is_default_name(self.name(index)) and track.get("plugins") == [] and track.get("channels") == []
                and not self.inputs(index) and self.routing(index) in ([], [0]))


def _plan_names(mixer: _Mixer) -> tuple[dict[int, str], dict[int, str]]:
    """(new names, group) per insert."""
    names: dict[int, str] = {}
    groups: dict[int, str] = {}
    for idx in mixer.inserts:
        current = mixer.name(idx)
        channels = [clean_track_name(str(c)) for c in mixer.by_index[idx].get("channels") or []]
        channels = [c for c in channels if c]
        channel_groups = {stem_group(c) for c in channels}
        group = stem_group(current) or (channel_groups.pop() if len(channel_groups) == 1 else None)
        wanted = clean_track_name(current)
        if _is_default_name(current):
            wanted = channels[0] if len(channels) == 1 else (group or "") if channels else ""
        if group:
            groups[idx] = group
        if wanted and wanted != current:
            names[idx] = wanted
    taken = {mixer.name(i).lower() for i in mixer.by_index if i not in names}
    for idx, wanted in names.items():
        unique, n = wanted, 2
        while unique.lower() in taken:
            unique, n = f"{wanted} {n}", n + 1
        names[idx] = unique
        taken.add(unique.lower())
    return {i: n for i, n in names.items() if n != mixer.name(i)}, groups


def _plan_buses(mixer: _Mixer, groups: dict[int, str], notes: list[str],
                ) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    """(routing suggestions, writes that carry out the ones that can be)."""
    suggestions: list[dict[str, Any]] = []
    writes: list[dict[str, Any]] = []
    free = [i for i in mixer.inserts if mixer.knows_routing and mixer.is_unused(i)]
    for group, bus_name, colour, _clear, _weak in _GROUPS:
        members = [i for i in mixer.inserts if groups.get(i) == group and not _is_bus(mixer.name(i))]
        if len(members) < 2:
            continue
        bus = next((i for i in mixer.inserts if _is_bus(mixer.name(i)) and groups.get(i) == group), None)
        entry: dict[str, Any] = {"bus": bus_name, "bus_track": bus, "source_tracks": members,
                                 "action": "route_to_group_bus"}
        suggestions.append(entry)
        if not mixer.knows_routing:
            continue
        movable = [i for i in members if mixer.routing(i) == [0]]
        for i in members:
            if i not in movable and mixer.routing(i) != [bus]:
                notes.append(f"{mixer.name(i)} has its own routing, so it stays off the {bus_name}.")
        if not movable or (bus is None and len(movable) < 2):
            continue
        if bus is None:
            if not free:
                notes.append(f"No free insert for a {bus_name}; add one to route {len(movable)} tracks through it.")
                continue
            bus = entry["bus_track"] = free.pop(0)
            writes.append({"kind": "mixer_set", "track": bus, "name": bus_name, "colour": colour})
            if 0 not in mixer.routing(bus):
                writes.append({"kind": "mixer_route", "src": bus, "dst": 0, "on": True})
        for i in movable:
            writes += [{"kind": "mixer_route", "src": i, "dst": bus, "on": True},
                       {"kind": "mixer_route", "src": i, "dst": 0, "on": False}]
    return suggestions, writes


def _plan_gain(mixer: _Mixer, notes: list[str]) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    """One trim for every source, so the mix peaks at ``HEADROOM_DBFS``."""
    result: dict[str, Any] = {"trim_db": 0.0, "tracks": [], "measured_peak_dbfs": None,
                              "target_peak_dbfs": HEADROOM_DBFS}
    master = mixer.by_index.get(0, {})
    if not mixer.inserts or not mixer.knows_routing:
        return result, []
    if master.get("peak_db") is None:
        notes.append("No level was measured. Play the loudest part in the DAW while planning to include gain staging.")
        return result, []
    feeders = [i for i in mixer.inserts if 0 in mixer.routing(i) and not mixer.is_unused(i)]
    behind_plugins = bool(master.get("plugins"))
    peak = max((float(mixer.by_index[i].get("peak_db", -96.0)) for i in feeders), default=-96.0) \
        if behind_plugins else float(master["peak_db"])
    result["measured_peak_dbfs"] = round(peak, 1)
    trim = round(max(_MAX_TRIM_DB, HEADROOM_DBFS - peak), 1)
    if trim > _MIN_TRIM_DB:
        return result, []

    # A track fed by lowered tracks gets quieter with them. Lowering it too
    # would count twice; and if it also carries sound that is not lowered, no
    # single trim keeps the balance.
    feeding = set(feeders)
    lowered: list[int] = []
    for i in feeders:
        inputs = mixer.inputs(i)
        if not inputs or not any(j in feeding for j in _upstream(mixer, i)):
            lowered.append(i)
        elif mixer.by_index[i].get("channels") or not all(j in feeding for j in inputs):
            notes.append(f"Gain staging left out: {mixer.name(i) or f'track {i}'} mixes tracks that would be "
                         "lowered with sound that would not, so one trim cannot keep the balance.")
            return result, []
    writes = []
    for i in lowered:
        volume = mixer.by_index[i].get("volume_db")
        if volume is not None and float(volume) > _FADER_FLOOR_DB:
            writes.append({"kind": "mixer_set", "track": i, "volume_db": round(float(volume) + trim, 2)})
    result.update(trim_db=trim, tracks=[w["track"] for w in writes])
    return result, writes


def _upstream(mixer: _Mixer, index: int) -> set[int]:
    found: set[int] = set()
    queue = mixer.inputs(index)
    while queue:
        i = queue.pop()
        if i not in found:
            found.add(i)
            queue += mixer.inputs(i)
    return found


def build_cleanup_plan(tracks: list[dict[str, Any]], findings: list[dict[str, Any]] | None = None,
                       *, tidy: bool = True) -> dict[str, Any]:
    """The clean-up plan for a mixer (``FLBridge.mixer_list`` tracks, each with
    ``peak_db`` when a level was measured). ``tidy=False`` plans only the gain
    staging. Nothing is written here."""
    mixer = _Mixer(tracks)
    notes: list[str] = []
    updates: list[dict[str, Any]] = []
    suggestions: list[dict[str, Any]] = []
    writes: list[dict[str, Any]] = []
    if tidy:
        names, groups = _plan_names(mixer)
        for idx in mixer.inserts:
            update: dict[str, Any] = {}
            if idx in names:
                update["name"] = names[idx]
            if idx in groups:
                colour = _BY_GROUP[groups[idx]][2]
                # FL's reading can carry an alpha byte (a negative number).
                if int(mixer.by_index[idx].get("colour") or 0) & 0xFFFFFF != colour:
                    update["colour"] = colour
            if idx in groups or update:
                updates.append({"track": idx, "current_name": mixer.name(idx), "group": groups.get(idx),
                                **{f"set_{k}": v for k, v in update.items()}})
            if update:
                writes.append({"kind": "mixer_set", "track": idx, **update})
        suggestions, routing = _plan_buses(mixer, groups, notes)
        writes += routing
    gain, trims = _plan_gain(mixer, notes)
    writes += trims

    finding_notes = []
    for finding in findings or []:
        code, title = str(finding.get("code") or ""), str(finding.get("title") or "")
        if code or title:
            finding_notes.append(f"Review finding {code}: {title}".strip(": "))
    return {
        "dry_run": True,
        "track_updates": updates,
        "routing_suggestions": suggestions,
        "gain_staging": gain,
        "finding_notes": finding_notes,
        "notes": notes,
        "writes": writes,
    }
