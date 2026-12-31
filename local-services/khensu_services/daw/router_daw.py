"""DAW control routes: FL Studio and Reaper bridges, the autopilot levels, the
optional second listener and screen control."""
from __future__ import annotations

from typing import Any

from fastapi import APIRouter
from pydantic import Field

from khensu_services.common.api_models import RequestModel, ResponseModel
from khensu_services.common.errors import (
    conflict,
    forbidden,
    invalid_input,
    online_disabled,
    require_decode_budget,
    require_file,
    timed_out,
    unavailable,
)
from khensu_services.common.executors import run_blocking, run_io_blocking, run_llm_blocking
from khensu_services.copilot.llm_provider import ProviderUnavailable
from khensu_services.copilot.router_agent import (
    AgentFinding,
    AgentFindingIn,
    AgentMixRequest,
    agent_mix_start,
    json_safe,
)
from khensu_services.copilot.second_listener import (
    SecondListenerDisabledError,
    listen_to_clip,
)
from khensu_services.daw import autopilot
from khensu_services.daw.cleanup import build_cleanup_plan
from khensu_services.daw.fl_bridge import (
    FLBridgeError,
    FLBridgeTimeoutError,
    FLBridgeUnavailableError,
    get_fl_bridge,
)
from khensu_services.daw.reaper_bridge import (
    ReaperBridgeError,
    ReaperBridgeUnavailableError,
    get_reaper_bridge,
)
from khensu_services.daw.screen_control import (
    ScreenControlSafetyError,
    run_screen_control,
)

router = APIRouter(prefix="/daw", tags=["daw"])


# ---------------------------------------------------------------------------
# Typed request & response models
# ---------------------------------------------------------------------------

class FLStatusResponse(ResponseModel):
    connected: bool
    ports: dict[str, Any]
    fl: dict[str, Any] | None = None
    error: str | None = None


class FLMixerListResponse(ResponseModel):
    tracks: list[dict[str, Any]]


class FLMixerSetRequest(RequestModel):
    track: int = Field(..., ge=0, le=512)
    name: str | None = None
    colour: int | None = Field(default=None, ge=0, le=0xFFFFFF)
    volume_db: float | None = Field(default=None, ge=-96.0, le=12.0)
    pan: float | None = Field(default=None, ge=-1.0, le=1.0)
    mute: bool | None = None
    solo: bool | None = None
    dry_run: bool = False


class FLRouteRequest(RequestModel):
    src: int = Field(..., ge=0, le=512)
    dst: int = Field(..., ge=0, le=512)
    on: bool = True
    dry_run: bool = False


class FLPluginParamsRequest(RequestModel):
    track: int = Field(..., ge=0, le=512)
    slot: int = Field(..., ge=0, le=64)
    grep: str = ""


class FLPluginSetRequest(RequestModel):
    track: int = Field(..., ge=0, le=512)
    slot: int = Field(..., ge=0, le=64)
    param: int | str
    value: float | None = Field(default=None, ge=0.0, le=1.0)
    display: str | None = None
    dry_run: bool = False


class FLTransportRequest(RequestModel):
    action: str = Field(..., description="play | stop | seek")
    position_sec: float | None = Field(default=None, ge=0.0)
    dry_run: bool = False


class FLUndoRequest(RequestModel):
    dry_run: bool = False


class FLCleanupPlanRequest(RequestModel):
    tracks: list[dict[str, Any]] | None = None
    findings: list[dict[str, Any]] | None = None


class FLActionResponse(ResponseModel):
    ok: bool = True
    result: Any = None


def _allowed(check, *args) -> None:
    """Turn an autopilot refusal into 403 (AUD-DAW-001)."""
    try:
        check(*args)
    except autopilot.NotAllowedError as exc:
        forbidden(str(exc), cause=exc)


def _live_write(dry_run: bool, what: str) -> None:
    """Every route that changes a DAW at once: a dry run is always allowed."""
    if not dry_run:
        _allowed(autopilot.require_live_write, what)


def _run_fl(fn, *args, **kwargs):
    try:
        return fn(*args, **kwargs)
    except autopilot.NotAllowedError as exc:
        forbidden(str(exc), cause=exc)
    except FLBridgeUnavailableError as exc:
        unavailable(str(exc), cause=exc)
    except FLBridgeTimeoutError as exc:
        timed_out(str(exc), cause=exc)
    except autopilot.PlanOutdatedError as exc:
        conflict(str(exc), cause=exc)
    except (FLBridgeError, ValueError) as exc:
        invalid_input(str(exc), cause=exc)


# ---------------------------------------------------------------------------
# Routes
# ---------------------------------------------------------------------------

@router.get("/fl/status", response_model=FLStatusResponse, response_model_exclude_unset=True)
async def fl_status():
    bridge = get_fl_bridge()
    return await run_io_blocking(bridge.status)


@router.get("/fl/mixer", response_model=FLMixerListResponse, response_model_exclude_unset=True)
async def fl_mixer():
    bridge = get_fl_bridge()
    tracks = await run_io_blocking(_run_fl, bridge.mixer_list)
    return {"tracks": tracks}


@router.post("/fl/mixer/set", response_model=FLActionResponse, response_model_exclude_unset=True)
async def fl_mixer_set(req: FLMixerSetRequest):
    _live_write(req.dry_run, "Changing an FL Studio mixer track")
    bridge = get_fl_bridge()
    res = await run_io_blocking(
        _run_fl,
        bridge.mixer_set,
        req.track,
        name=req.name,
        colour=req.colour,
        volume_db=req.volume_db,
        pan=req.pan,
        mute=req.mute,
        solo=req.solo,
        dry_run=req.dry_run,
    )
    return {"ok": True, "result": res}


@router.post("/fl/route", response_model=FLActionResponse, response_model_exclude_unset=True)
async def fl_route(req: FLRouteRequest):
    _live_write(req.dry_run, "Changing FL Studio mixer routing")
    bridge = get_fl_bridge()
    res = await run_io_blocking(_run_fl, bridge.mixer_route, req.src, req.dst, req.on, dry_run=req.dry_run)
    return {"ok": True, "result": res}


@router.post("/fl/plugin/params", response_model=FLActionResponse, response_model_exclude_unset=True)
async def fl_plugin_params(req: FLPluginParamsRequest):
    bridge = get_fl_bridge()
    res = await run_io_blocking(_run_fl, bridge.plugin_params, req.track, req.slot, req.grep)
    return {"ok": True, "result": res}


@router.post("/fl/plugin/set", response_model=FLActionResponse, response_model_exclude_unset=True)
async def fl_plugin_set(req: FLPluginSetRequest):
    _live_write(req.dry_run, "Changing an FL Studio plugin parameter")
    bridge = get_fl_bridge()
    res = await run_io_blocking(
        _run_fl,
        bridge.plugin_set,
        req.track,
        req.slot,
        req.param,
        value=req.value,
        display=req.display,
        dry_run=req.dry_run,
    )
    return {"ok": True, "result": res}


@router.post("/fl/transport", response_model=FLActionResponse, response_model_exclude_unset=True)
async def fl_transport(req: FLTransportRequest):
    _live_write(req.dry_run, "Controlling the FL Studio transport")
    bridge = get_fl_bridge()
    res = await run_io_blocking(
        _run_fl,
        bridge.transport,
        req.action,
        position_sec=req.position_sec,
        dry_run=req.dry_run,
    )
    return {"ok": True, "result": res}


@router.post("/fl/undo", response_model=FLActionResponse, response_model_exclude_unset=True)
async def fl_undo(req: FLUndoRequest):
    _live_write(req.dry_run, "Undoing in FL Studio")
    bridge = get_fl_bridge()
    res = await run_io_blocking(_run_fl, bridge.undo, dry_run=req.dry_run)
    return {"ok": True, "result": res}


@router.post("/fl/cleanup_plan", response_model=FLActionResponse, response_model_exclude_unset=True)
async def fl_cleanup_plan(req: FLCleanupPlanRequest):
    tracks = req.tracks
    if tracks is None:
        bridge = get_fl_bridge()
        tracks = await run_io_blocking(_run_fl, bridge.mixer_list)
    plan = build_cleanup_plan(tracks, req.findings)
    return {"ok": True, "result": plan}


# ---------------------------------------------------------------------------
# Phase 2: Optional Gemini second listener (short clip <= 30 s, advisory only)
# ---------------------------------------------------------------------------

class SecondListenerRequest(RequestModel):
    file_path: str
    start_sec: float = Field(default=0.0, ge=0.0)
    end_sec: float | None = Field(default=None, ge=0.0)
    finding_context: str = ""


class SecondListenerResponse(ResponseModel):
    kind: str
    advisory_only: bool
    generates_findings: bool
    generates_fixes: bool
    clip: dict[str, Any]
    summary: str
    notes: list[dict[str, Any]]


@router.post("/second_listener/notes",
             response_model=SecondListenerResponse, response_model_exclude_unset=True)
async def second_listener_notes(req: SecondListenerRequest):
    require_file(req.file_path, "Audio file")
    await require_decode_budget(req.file_path)

    def _run():
        try:
            return listen_to_clip(
                req.file_path,
                start_sec=req.start_sec,
                end_sec=req.end_sec,
                finding_context=req.finding_context,
            )
        except SecondListenerDisabledError as exc:
            online_disabled(str(exc), cause=exc)
        except ProviderUnavailable as exc:
            unavailable(str(exc), cause=exc)
        except ValueError as exc:
            invalid_input(str(exc), cause=exc)

    return await run_llm_blocking(_run)


# ---------------------------------------------------------------------------
# Phase 4: Autopilot levels (1..4)
# ---------------------------------------------------------------------------

class AutopilotDefaultRequest(RequestModel):
    level: int = Field(..., ge=1, le=4)


class AutopilotRunRequest(RequestModel):
    # Default: the level saved in Settings.
    level: int | None = Field(default=None, ge=1, le=4)
    # Levels 1 and 2: the version to start from.
    file_path: str = ""
    proposed_steps: list[AgentFindingIn] = Field(default_factory=list, max_length=24)
    target_lufs: float = Field(default=-14.0, ge=-40.0, le=-3.0)
    max_steps: int = Field(default=6, ge=1, le=12)
    session_id: str = ""
    # Levels 3 and 4.
    daw_writes: list[dict[str, Any]] | None = None
    tracks: list[dict[str, Any]] | None = None
    findings: list[dict[str, Any]] | None = None
    confirmed: bool = False
    plan_id: str = ""


class AutopilotWrite(ResponseModel):
    """One change to the FL mixer; the fields depend on ``kind``."""
    kind: str                     # mixer_set | mixer_route | plugin_set
    track: int | None = None
    name: str | None = None
    colour: int | None = None
    volume_db: float | None = None
    pan: float | None = None
    mute: bool | None = None
    solo: bool | None = None
    src: int | None = None
    dst: int | None = None
    on: bool | None = None
    slot: int | None = None
    param: int | str | None = None
    value: float | None = None
    display: str | None = None


class AutopilotTrackUpdate(ResponseModel):
    track: int
    current_name: str
    group: str | None = None
    set_name: str | None = None
    set_colour: int | None = None


class AutopilotBus(ResponseModel):
    bus: str
    bus_track: int | None = None
    source_tracks: list[int]
    action: str


class AutopilotGainStaging(ResponseModel):
    trim_db: float
    tracks: list[int]
    measured_peak_dbfs: float | None = None
    target_peak_dbfs: float


class AutopilotPlan(ResponseModel):
    dry_run: bool | None = None
    proposed_steps: list[AgentFinding] | None = None            # levels 1 and 2
    writes: list[AutopilotWrite] | None = None                  # levels 3 and 4
    track_updates: list[AutopilotTrackUpdate] | None = None
    routing_suggestions: list[AutopilotBus] | None = None
    gain_staging: AutopilotGainStaging | None = None
    finding_notes: list[str] | None = None
    notes: list[str] | None = None


class AutopilotApplied(ResponseModel):
    op: AutopilotWrite
    result: dict[str, Any]


class AutopilotDropped(ResponseModel):
    op: AutopilotWrite
    reason: str


class AutopilotRunResult(ResponseModel):
    autopilot_level: int
    autopilot_level_name: str
    previous_version: str
    current_version: str
    confirmation_required: bool
    # Confirm a plan made from the open project with this id.
    plan_id: str
    plan: AutopilotPlan
    applied_steps: list[AutopilotApplied]
    dropped_steps: list[AutopilotDropped]
    stopped_reason: str
    # Level 2: the render job to follow at /agent/mix/{job_id}.
    job_id: str


class AutopilotRunResponse(ResponseModel):
    ok: bool = True
    result: AutopilotRunResult


class AutopilotLevelsResponse(ResponseModel):
    default_level: int
    default_level_name: str
    # AUD-DAW-001: the Settings level, which nothing may exceed.
    ceiling: int | None = None
    ceiling_name: str | None = None
    levels: list[dict[str, Any]]


@router.get("/autopilot/levels", response_model=AutopilotLevelsResponse, response_model_exclude_unset=True)
async def autopilot_levels():
    return autopilot.describe_levels()


@router.post("/autopilot/default", response_model=AutopilotLevelsResponse, response_model_exclude_unset=True)
async def autopilot_set_default(req: AutopilotDefaultRequest):
    """Use the Settings level or a lower one until the user changes the one
    in Settings. A higher one is refused: only Settings raises it."""
    _allowed(autopilot.set_session_level, req.level)
    return autopilot.describe_levels()


@router.post("/autopilot/run", response_model=AutopilotRunResponse, response_model_exclude_unset=True)
async def autopilot_run(req: AutopilotRunRequest):
    """Run, preview or confirm one autopilot level (see daw/autopilot.py)."""
    level = req.level if req.level is not None else autopilot.default_level()
    _allowed(autopilot.require_level, level, "Running this autopilot level")
    if level == autopilot.AutopilotLevel.SUGGEST:
        if req.file_path:
            require_file(req.file_path, "Audio file")
            await require_decode_budget(req.file_path)
        res = await run_blocking(autopilot.suggest, req.file_path, [s.model_dump() for s in req.proposed_steps],
                                 target_lufs=req.target_lufs)
        return {"ok": True, "result": json_safe(res)}
    if level == autopilot.AutopilotLevel.AUTO_RENDER:
        if not req.file_path:
            invalid_input("Level 2 renders a file: give file_path.")
        job = await agent_mix_start(AgentMixRequest(
            file_path=req.file_path, session_id=req.session_id, findings=req.proposed_steps,
            target_lufs=req.target_lufs, max_steps=req.max_steps))
        return {"ok": True, "result": autopilot.result(
            level, previous_version=req.file_path, current_version=req.file_path, job_id=job["job_id"],
            plan={"proposed_steps": autopilot.named_steps([s.model_dump() for s in req.proposed_steps])})}
    res = await run_io_blocking(
        _run_fl, autopilot.run_in_daw, level, daw_writes=req.daw_writes, tracks=req.tracks,
        findings=req.findings, confirmed=req.confirmed, plan_id=req.plan_id)
    return {"ok": True, "result": res}


# ---------------------------------------------------------------------------
# Phase 1 second target: Reaper Web Interface bridge (/daw/reaper/*)
# ---------------------------------------------------------------------------

class ReaperStatusResponse(ResponseModel):
    connected: bool
    url: str
    transport: dict[str, Any] | None = None
    error: str | None = None


class ReaperMixerSetRequest(RequestModel):
    track: int = Field(..., ge=0, le=512)
    volume_db: float | None = Field(default=None, ge=-96.0, le=12.0)
    pan: float | None = Field(default=None, ge=-1.0, le=1.0)
    mute: bool | None = None
    solo: bool | None = None
    dry_run: bool = False


def _run_reaper(fn, *args, **kwargs):
    try:
        return fn(*args, **kwargs)
    except ReaperBridgeUnavailableError as exc:
        unavailable(str(exc), cause=exc)
    except (ReaperBridgeError, ValueError) as exc:
        invalid_input(str(exc), cause=exc)


@router.get("/reaper/status", response_model=ReaperStatusResponse, response_model_exclude_unset=True)
async def reaper_status():
    bridge = get_reaper_bridge()
    return await run_io_blocking(bridge.status)


@router.get("/reaper/mixer", response_model=FLMixerListResponse, response_model_exclude_unset=True)
async def reaper_mixer():
    bridge = get_reaper_bridge()
    tracks = await run_io_blocking(_run_reaper, bridge.mixer_list)
    return {"tracks": tracks}


@router.post("/reaper/mixer/set", response_model=FLActionResponse, response_model_exclude_unset=True)
async def reaper_mixer_set(req: ReaperMixerSetRequest):
    _live_write(req.dry_run, "Changing a Reaper mixer track")
    bridge = get_reaper_bridge()
    res = await run_io_blocking(
        _run_reaper,
        bridge.mixer_set,
        req.track,
        volume_db=req.volume_db,
        pan=req.pan,
        mute=req.mute,
        solo=req.solo,
        dry_run=req.dry_run,
    )
    return {"ok": True, "result": res}


@router.post("/reaper/transport", response_model=FLActionResponse, response_model_exclude_unset=True)
async def reaper_transport(req: FLTransportRequest):
    _live_write(req.dry_run, "Controlling the Reaper transport")
    bridge = get_reaper_bridge()
    res = await run_io_blocking(
        _run_reaper,
        bridge.transport,
        req.action,
        position_sec=req.position_sec,
        dry_run=req.dry_run,
    )
    return {"ok": True, "result": res}


@router.post("/reaper/undo", response_model=FLActionResponse, response_model_exclude_unset=True)
async def reaper_undo(req: FLUndoRequest):
    _live_write(req.dry_run, "Undoing in Reaper")
    bridge = get_reaper_bridge()
    res = await run_io_blocking(_run_reaper, bridge.undo, dry_run=req.dry_run)
    return {"ok": True, "result": res}


# ---------------------------------------------------------------------------
# Phase 3: Safety-gated screen-control fallback (/daw/screen_control/run)
# ---------------------------------------------------------------------------

class ScreenControlRequest(RequestModel):
    window_title: str
    window_bounds: dict[str, Any]
    actions: list[dict[str, Any]]
    backup_path: str = ""
    confirmed: bool = False
    dry_run: bool = True
    autopilot_level: int = Field(default=1, ge=1, le=4)


@router.post("/screen_control/run", response_model=FLActionResponse, response_model_exclude_unset=True)
async def screen_control_run(req: ScreenControlRequest):
    # AUD-DAW-001: the level in the request is a claim, not a permission.
    _allowed(autopilot.require_level, req.autopilot_level, "Screen control at this level")
    if req.confirmed and not req.dry_run:
        _allowed(autopilot.require_live_write, "Screen control")

    def _run():
        try:
            return run_screen_control(
                window_title=req.window_title,
                window_bounds=req.window_bounds,
                actions=req.actions,
                backup_path=req.backup_path,
                confirmed=req.confirmed,
                dry_run=req.dry_run,
                autopilot_level=req.autopilot_level,
            )
        except ScreenControlSafetyError as exc:
            invalid_input(str(exc), cause=exc)
        except (RuntimeError, OSError) as exc:
            unavailable(str(exc), cause=exc)

    res = await run_io_blocking(_run)
    return {"ok": True, "result": res}
