"""DAW autopilot: how far Khensu goes on its own, in four levels.

1. ``SUGGEST`` measures the file and proposes steps. Nothing is rendered.
2. ``AUTO_RENDER`` is the verified auto-mix job (``/agent/mix``): each step is
   rendered, measured again and kept only when it helped, so this level has no
   renderer of its own. The route starts the job and returns its id.
3. ``WRITE_TO_DAW`` writes to FL Studio: the caller's ``daw_writes``, or gain
   staging planned from the mixer's meters.
4. ``FULL_DAW_CLEANUP`` adds track names, colours and group buses.

Levels 3 and 4 plan first. A plan made here is kept under a ``plan_id``; a
confirmed run applies exactly that plan, once, and only while the mixer still
is what the plan was made from. One run is one undo step in FL.

The level saved in the desktop's Settings (``daw.autopilot_level``) is a
ceiling, enforced here (AUD-DAW-001): no route runs a higher level, a level
picked over the API can only be that one or a lower one, and a route that
writes to a DAW at once (``/daw/fl/mixer/set``, ``/daw/reaper/...``, screen
control) needs the ceiling at ``WRITE_TO_DAW`` or above. Only the Settings
screen raises it; nothing in the API writes settings.json.

That saved level is the user's permission: at level 3 or 4 a live write needs
no further approval in the app (decided 2026-12-18). Previews stay the default
(``dry_run``), and a plan is applied only by a ``confirmed`` run.
"""
from __future__ import annotations

import math
import secrets
import threading
import time
from collections import OrderedDict
from enum import IntEnum
from typing import Any

from khensu_services.common.online import load_settings
from khensu_services.daw.cleanup import build_cleanup_plan
from khensu_services.daw.fl_bridge import FLBridge, get_fl_bridge


class AutopilotLevel(IntEnum):
    SUGGEST = 1
    AUTO_RENDER = 2
    WRITE_TO_DAW = 3
    FULL_DAW_CLEANUP = 4


LEVEL_DESCRIPTIONS: dict[int, dict[str, Any]] = {
    1: {"level": 1, "name": "Suggest", "requires_confirmation": False,
        "description": "Measures the mix and proposes fixes. Nothing is rendered or written."},
    2: {"level": 2, "name": "Auto-render in Khensu", "requires_confirmation": False,
        "description": "Renders each fix as a new version, measures it again and keeps it only when it "
                       "helped and passed the guardrail. Your file is not changed."},
    3: {"level": 3, "name": "Write to the DAW", "requires_confirmation": True,
        "description": "Writes mixer and plugin changes to FL Studio after you confirm the plan. With no "
                       "changes given, it plans gain staging from the mixer's meters."},
    4: {"level": 4, "name": "Full DAW clean-up", "requires_confirmation": True,
        "description": "Plans track names, colours, group buses and gain staging in FL Studio, and applies "
                       "them after you confirm the plan."},
}

# How long the mixer's meters are watched for a plan (FL must be playing).
METER_SECONDS = 3.0
_PLAN_LIFETIME_S = 15 * 60.0
_MAX_PLANS = 8


class AutopilotError(ValueError):
    """A request this level cannot carry out; nothing was written."""


class PlanOutdatedError(AutopilotError):
    """The mixer is no longer what the confirmed plan was made from."""


# ---------------------------------------------------------------------------
# The default level
# ---------------------------------------------------------------------------
# (level, Settings level at the time): a level picked over the API holds until
# the user picks another one in Settings.
_session_choice: tuple[int, int] | None = None


def _settings_level() -> int:
    """The saved level; anything unreadable means the one that only suggests."""
    section = load_settings().get("daw")
    level = section.get("autopilot_level") if isinstance(section, dict) else None
    return level if type(level) is int and level in LEVEL_DESCRIPTIONS else int(AutopilotLevel.SUGGEST)


def default_level() -> int:
    saved = _settings_level()
    if _session_choice is not None and _session_choice[1] == saved:
        return min(_session_choice[0], saved)
    return saved


def set_session_level(level: int) -> None:
    """Pick the level that runs by default: the Settings level or a lower one."""
    global _session_choice
    require_level(int(AutopilotLevel(level)), "Using this level by default")
    _session_choice = (int(AutopilotLevel(level)), _settings_level())


def describe_levels() -> dict[str, Any]:
    level = default_level()
    top = ceiling()
    return {
        "default_level": level,
        "default_level_name": LEVEL_DESCRIPTIONS[level]["name"],
        "ceiling": top,
        "ceiling_name": LEVEL_DESCRIPTIONS[top]["name"],
        "levels": [LEVEL_DESCRIPTIONS[i] for i in sorted(LEVEL_DESCRIPTIONS)],
    }


# ---------------------------------------------------------------------------
# The ceiling (AUD-DAW-001)
# ---------------------------------------------------------------------------
class NotAllowedError(PermissionError):
    """The user's autopilot level does not allow this; nothing was written."""


def ceiling() -> int:
    """The highest level anything may run: the one saved in Settings."""
    return _settings_level()


def require_level(level: int, what: str) -> None:
    """Raise ``NotAllowedError`` when ``level`` is above the ceiling."""
    top = ceiling()
    if level > top:
        raise NotAllowedError(
            f"{what} needs autopilot level {int(level)} ({LEVEL_DESCRIPTIONS[int(level)]['name']}); the level "
            f"set in Khensu Mixing is {top} ({LEVEL_DESCRIPTIONS[top]['name']}). It can only be raised in the "
            "app: Settings > Autopilot level.")


def require_live_write(what: str) -> None:
    """Gate for anything that changes a DAW now: the ceiling at ``WRITE_TO_DAW`` or above."""
    require_level(AutopilotLevel.WRITE_TO_DAW, what)


# ---------------------------------------------------------------------------
# Results
# ---------------------------------------------------------------------------
def result(level: int, **fields: Any) -> dict[str, Any]:
    """A run's reply with every field present."""
    return {
        "autopilot_level": level,
        "autopilot_level_name": LEVEL_DESCRIPTIONS[level]["name"],
        "previous_version": "",
        "current_version": "",
        "confirmation_required": False,
        "plan_id": "",
        "plan": {},
        "applied_steps": [],
        "dropped_steps": [],
        "stopped_reason": "",
        "job_id": "",
        **fields,
    }


def named_steps(steps: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """The caller's steps in the shape measured findings have."""
    from khensu_services.copilot import agent_loop
    return agent_loop.normalize_caller_findings(steps)


def suggest(file_path: str, proposed_steps: list[dict[str, Any]], *, target_lufs: float = -14.0) -> dict[str, Any]:
    """Level 1: the caller's steps, or the ones the file's measurements ask for."""
    if proposed_steps:
        proposed_steps = named_steps(proposed_steps)
    elif file_path:
        from khensu_services.copilot import agent_loop
        proposed_steps = agent_loop.derive_findings(agent_loop.measure(file_path), agent_loop.apply_targets(None),
                                                    target_lufs)
    return result(1, previous_version=file_path, current_version=file_path,
                  plan={"proposed_steps": proposed_steps})


# ---------------------------------------------------------------------------
# Levels 3 and 4: writes to FL Studio
# ---------------------------------------------------------------------------
_RANGES: dict[str, tuple[float, float]] = {
    "track": (0, 512), "src": (0, 512), "dst": (0, 512), "slot": (0, 64), "colour": (0, 0xFFFFFF),
    "volume_db": (-96.0, 5.6), "pan": (-1.0, 1.0), "value": (0.0, 1.0),
}
_WHOLE = frozenset({"track", "src", "dst", "slot", "colour"})
# kind -> (required fields, optional fields of which at least one is needed)
_WRITES: dict[str, tuple[tuple[str, ...], tuple[str, ...]]] = {
    "mixer_set": (("track",), ("name", "colour", "volume_db", "pan", "mute", "solo")),
    "mixer_route": (("src", "dst"), ("on",)),
    "plugin_set": (("track", "slot", "param"), ("value", "display")),
}


def _checked_field(name: str, value: Any) -> Any:
    if name in _RANGES:
        low, high = _RANGES[name]
        if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) \
                or not low <= value <= high or (name in _WHOLE and value != int(value)):
            raise AutopilotError(f"{name} must be a number from {low:g} to {high:g}, not {value!r}.")
        return int(value) if name in _WHOLE else float(value)
    if name in ("mute", "solo", "on"):
        if not isinstance(value, bool):
            raise AutopilotError(f"{name} must be true or false, not {value!r}.")
        return value
    if name == "param" and isinstance(value, int) and not isinstance(value, bool) and value >= 0:
        return value
    if not isinstance(value, str) or not value.strip() or len(value) > 200:
        raise AutopilotError(f"{name} must be text of 1 to 200 characters, not {value!r}.")
    return value


def check_writes(writes: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Every write, validated, or ``AutopilotError``: a plan with one bad write
    must not be half applied before that is noticed."""
    checked = []
    for number, op in enumerate(writes, start=1):
        kind = str(op.get("kind") or "")
        if kind not in _WRITES:
            raise AutopilotError(f"Write {number}: unsupported kind {kind!r}; use one of {sorted(_WRITES)}.")
        required, optional = _WRITES[kind]
        given = {k: v for k, v in op.items() if k != "kind" and v is not None}
        unknown = sorted(set(given) - set(required) - set(optional))
        missing = [k for k in required if k not in given]
        if unknown or missing:
            raise AutopilotError(f"Write {number} ({kind}): " + (
                f"missing {', '.join(missing)}." if missing else f"unknown field {', '.join(unknown)}."))
        if kind == "mixer_route":
            given.setdefault("on", True)
        if not any(k in given for k in optional):
            raise AutopilotError(f"Write {number} ({kind}) changes nothing; give one of {', '.join(optional)}.")
        try:
            clean = {k: _checked_field(k, v) for k, v in given.items()}
        except AutopilotError as exc:
            raise AutopilotError(f"Write {number} ({kind}): {exc}") from None
        if kind == "mixer_route" and clean["src"] == clean["dst"]:
            raise AutopilotError(f"Write {number}: a track cannot be routed to itself.")
        checked.append({"kind": kind, **clean})
    return checked


def _mixer_state(tracks: list[dict[str, Any]]) -> list[tuple]:
    """What a plan depends on: it is outdated once any of this changes."""
    return [(t.get("index"), t.get("name"), t.get("colour"), round(float(t.get("volume_db") or 0.0), 1),
             tuple(t.get("routing") or ())) for t in tracks]


_plans: OrderedDict[str, tuple[float, int, list[dict[str, Any]], list[tuple]]] = OrderedDict()
_plans_lock = threading.Lock()


def _keep_plan(level: int, writes: list[dict[str, Any]], state: list[tuple]) -> str:
    plan_id = secrets.token_hex(8)
    with _plans_lock:
        _plans[plan_id] = (time.monotonic(), level, writes, state)
        while len(_plans) > _MAX_PLANS:
            _plans.popitem(last=False)
    return plan_id


def _take_plan(plan_id: str, level: int) -> tuple[list[dict[str, Any]], list[tuple]]:
    """The plan shown under this id. It can be applied once."""
    with _plans_lock:
        made, plan_level, writes, state = _plans.pop(plan_id, (-math.inf, 0, [], []))
    if plan_level != level or time.monotonic() - made > _PLAN_LIFETIME_S:
        raise AutopilotError("Run this level without 'confirmed' first, then confirm the plan_id it returns.")
    return writes, state


def _measured_tracks(bridge: FLBridge) -> list[dict[str, Any]]:
    """The mixer with each track's peak, when FL is playing."""
    tracks = bridge.mixer_list()
    peaks = bridge.mixer_peaks(METER_SECONDS)
    if peaks is not None:
        for track in tracks:
            level = peaks[track["index"]] if track["index"] < len(peaks) else 0.0
            track["peak_db"] = round(20.0 * math.log10(level), 2) if level > 1e-5 else -96.0
    return tracks


def _apply(level: int, writes: list[dict[str, Any]], plan: dict[str, Any]) -> dict[str, Any]:
    outcomes = get_fl_bridge().batch(writes, label="autopilot") if writes else []
    failed = [{"op": op, "reason": o["error"]} for op, o in zip(writes, outcomes, strict=True) if not o["ok"]]
    return result(level, plan={**plan, "dry_run": False},
                  applied_steps=[{"op": op, "result": o["result"]}
                                 for op, o in zip(writes, outcomes, strict=True) if o["ok"]],
                  dropped_steps=failed, stopped_reason=failed[0]["reason"] if failed else "")


def run_in_daw(level: int, *, daw_writes: list[dict[str, Any]] | None = None,
               tracks: list[dict[str, Any]] | None = None, findings: list[dict[str, Any]] | None = None,
               confirmed: bool = False, plan_id: str = "") -> dict[str, Any]:
    """Levels 3 and 4: plan, or apply what was confirmed. Blocking.

    Planning writes nothing; applying (``confirmed``) is a live write
    (``require_live_write``)."""
    if confirmed:
        require_live_write("Applying this plan")
    if level == AutopilotLevel.WRITE_TO_DAW and daw_writes:
        writes = check_writes(daw_writes)            # the caller's own plan
        plan = {"dry_run": True, "writes": writes}
        if confirmed:
            return _apply(level, writes, plan)
        return result(level, confirmation_required=True, plan=plan)

    if confirmed:
        writes, state = _take_plan(plan_id, level)
        if _mixer_state(get_fl_bridge().mixer_list()) != state:
            raise PlanOutdatedError("The FL Studio mixer changed since this plan was made. Make a new plan.")
        return _apply(level, writes, {"writes": writes})

    live = tracks is None
    seen = _measured_tracks(get_fl_bridge()) if live else tracks
    plan = build_cleanup_plan(seen, findings, tidy=level == AutopilotLevel.FULL_DAW_CLEANUP)
    if not live or not plan["writes"]:
        # A plan for a list the caller sent may not fit the open project.
        return result(level, plan=plan)
    return result(level, plan=plan, confirmation_required=True,
                  plan_id=_keep_plan(level, plan["writes"], _mixer_state(seen)))
