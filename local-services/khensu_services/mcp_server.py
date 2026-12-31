# local-services/khensu_services/mcp_server.py
"""Khensu as an MCP server (CE-AG-3).

A stdio Model Context Protocol server that lets an MCP client (Claude
Desktop, Claude Code, any other MCP host) drive the running Khensu service:
analyse a mix, list sessions, read findings, explain a moment, fit and render
a chain, A/B two renders, run the verified auto-mix agent, fix a file's
findings in one guarded render, master it (the mastering agent, in a style),
render platform masters and the delivery package, master an album (WAV / cue
/ DDP) and separate stems.

It is a thin client: every tool calls the local service over HTTP
(``http://127.0.0.1:47239`` by default, ``KHENSU_SERVICE_URL`` to override)
with the per-machine bearer token from ``auth.get_token_path()``. It never
imports the FastAPI app, so the desktop app stays the one owner of the
service process, its version handshake and its lifecycle. The service has to
be running (start Khensu Mixing) for the tools to work; a tool called while it
is not answers with a plain error message instead of crashing the server.

Install: ``pip install -e .[mcp]``; run: ``khensu-mcp`` (stdio). See
``docs/mcp-server.md`` for client registration.
"""
from __future__ import annotations

import json
import os
import time
from typing import Any, Callable
from khensu_services.common.job_status import is_terminal

DEFAULT_SERVICE_URL = "http://127.0.0.1:47239"
_DEFAULT_TIMEOUT_SEC = 120.0
_POLL_INTERVAL_SEC = 2.0


class ServiceError(Exception):
    """A non-2xx reply (or no reply) from the Khensu service."""

    def __init__(self, status: int, detail: str, path: str = ""):
        super().__init__(f"HTTP {status} from {path}: {detail}" if status else detail)
        self.status = status
        self.detail = detail
        self.path = path


class RouteMissing(ServiceError):
    """404 for the route itself (an older service, or a feature not built)."""


def _read_token() -> str:
    from khensu_services.auth import get_token_path
    try:
        return get_token_path().read_text(encoding="utf-8").strip()
    except OSError:
        return ""


class KhensuClient:
    """Minimal JSON client for the local service.

    ``transport`` is ``(method, url, headers, json_body) -> (status, payload)``;
    the default uses httpx. Tests inject a fake one."""

    def __init__(self, base_url: str | None = None,
                 token_reader: Callable[[], str] = _read_token,
                 transport: Callable[[str, str, dict, Any], tuple[int, Any]] | None = None,
                 timeout_sec: float = _DEFAULT_TIMEOUT_SEC):
        self.base_url = (base_url or os.environ.get("KHENSU_SERVICE_URL", "") or DEFAULT_SERVICE_URL).rstrip("/")
        self._token_reader = token_reader
        self._transport = transport or self._httpx_transport
        self._timeout = timeout_sec

    def _httpx_transport(self, method: str, url: str, headers: dict, body: Any) -> tuple[int, Any]:
        import httpx
        try:
            with httpx.Client(timeout=self._timeout, follow_redirects=False) as client:
                res = client.request(method, url, headers=headers, json=body)
        except httpx.HTTPError as exc:
            raise ServiceError(0, f"Could not reach the Khensu service at {self.base_url} "
                                  f"({type(exc).__name__}). Is Khensu Mixing running?") from exc
        try:
            payload = res.json()
        except ValueError:
            payload = {"detail": res.text[:500]}
        return res.status_code, payload

    def request(self, method: str, path: str, body: Any = None, *, retry_auth: bool = True) -> Any:
        headers = {"Authorization": f"Bearer {self._token_reader()}", "Accept": "application/json"}
        status, payload = self._transport(method, self.base_url + path, headers, body)
        if status == 401 and retry_auth:          # the desktop rewrote token.txt on restart
            return self.request(method, path, body, retry_auth=False)
        if 200 <= status < 300:
            return payload
        detail = payload.get("detail") if isinstance(payload, dict) else payload
        detail_text = detail if isinstance(detail, str) else json.dumps(detail)
        if status == 404 and (detail_text in ("Not Found", "") or detail is None):
            raise RouteMissing(status, detail_text or "Not Found", path)
        raise ServiceError(status, detail_text, path)

    def get(self, path: str) -> Any:
        return self.request("GET", path)

    def post(self, path: str, body: Any = None) -> Any:
        return self.request("POST", path, body if body is not None else {})

    def wait_job(self, status_path: str, *, timeout_sec: float = 1800.0,
                 sleep: Callable[[float], None] = time.sleep) -> dict:
        """Poll a job status route until it is terminal (or the deadline)."""
        deadline = time.monotonic() + timeout_sec
        while True:
            status = self.get(status_path)
            if not isinstance(status, dict) or is_terminal(str(status.get("status"))):
                return status
            if time.monotonic() > deadline:
                return {**status, "error": f"Still running after {timeout_sec:.0f} s - "
                                           "poll agent_status with the job id."}
            sleep(_POLL_INTERVAL_SEC)


# ---------------------------------------------------------------------------
# Tools (plain functions over a client, so they are testable without MCP)
# ---------------------------------------------------------------------------
def _missing(feature: str, exc: RouteMissing) -> dict:
    return {"ok": False, "error": f"{feature} is not available in this Khensu service "
                                  f"({exc.path} returned 404). Update Khensu Mixing.",
            "route_missing": True}


def _wrap(fn: Callable[[], Any], feature: str) -> Any:
    try:
        return fn()
    except RouteMissing as exc:
        return _missing(feature, exc)
    except ServiceError as exc:
        return {"ok": False, "error": str(exc), "status": exc.status}


def tool_analyze(client: KhensuClient, file_path: str, mode: str = "quick") -> Any:
    """Analyse an audio file: loudness, dynamics, tonal balance, tempo, key, sections."""
    if mode not in ("quick", "advanced"):
        return {"ok": False, "error": "mode must be 'quick' or 'advanced'"}

    def run():
        job = client.post("/analyze/start", {"file_path": file_path, "mode": mode})
        status = client.wait_job(f"/analyze/status/{job['job_id']}", timeout_sec=900)
        if status.get("status") != "completed":
            return {"ok": False, "status": status.get("status"), "error": status.get("error")}
        return status.get("result")
    return _wrap(run, "Analysis")


def tool_list_sessions(client: KhensuClient, limit: int = 50) -> Any:
    """The sessions saved in Khensu (id, name, audio files)."""
    return _wrap(lambda: client.get(f"/agent/sessions?limit={int(limit)}"), "Session listing")


def tool_get_findings(client: KhensuClient, file_path: str = "", session_id: str = "",
                      target_lufs: float = -14.0) -> Any:
    """Measured findings (what is out of range, by how much, and the fix)."""
    return _wrap(lambda: client.post("/agent/findings", {
        "file_path": file_path, "session_id": session_id, "target_lufs": target_lufs}), "Findings")


def tool_explain_moment(client: KhensuClient, file_path: str, start_s: float, end_s: float,
                        genre_id: str = "") -> Any:
    """Explain what stands out in a time range of the track, grounded in measurements."""
    body: dict[str, Any] = {"file_path": file_path, "start_s": start_s, "end_s": end_s}
    if genre_id:
        body["genre_id"] = genre_id
    return _wrap(lambda: client.post("/explain/moment", body), "Explain this moment")


def tool_fit_chain(client: KhensuClient, file_path: str, reference_path: str = "",
                   genre: str = "", amount: float = 1.0, render: bool = False) -> Any:
    """Fit a readable EQ/compressor chain toward a reference track or a genre target
    (render=True also writes the processed file)."""
    body: dict[str, Any] = {"file_path": file_path, "amount": amount, "render": render}
    if reference_path:
        body["reference_path"] = reference_path
    if genre:
        body["genre"] = genre
    return _wrap(lambda: client.post("/render/fit_chain", body), "Chain fitting")


def tool_render_chain(client: KhensuClient, file_path: str, effects: list[dict], output_path: str = "",
                      session_id: str = "") -> Any:
    """Render an effect chain ([{effect, parameters}]) through the guarded pipeline."""
    if not output_path:
        base, _ext = os.path.splitext(file_path)
        output_path = f"{base}_mcp_{int(time.time())}.wav"

    def run():
        job = client.post("/copilot/apply_chain/start", {
            "file_path": file_path, "output_path": output_path, "effects": effects,
            "session_id": session_id})
        status = client.wait_job(f"/copilot/apply_chain/status/{job['job_id']}", timeout_sec=900)
        return status.get("result") or {"ok": False, "status": status.get("status"),
                                        "error": status.get("error")}
    return _wrap(run, "Rendering")


def tool_ab_compare(client: KhensuClient, original_path: str, processed_path: str) -> Any:
    """Compare two versions at matched loudness and say which metrics changed."""
    return _wrap(lambda: client.post("/copilot/ab_critique", {
        "path_a": original_path, "path_b": processed_path,
        "label_a": "original", "label_b": "processed"}), "A/B comparison")


def tool_agent_mix(client: KhensuClient, file_path: str, session_id: str = "", max_steps: int = 6,
                   target_lufs: float = -14.0, wait: bool = True) -> Any:
    """Run the verified auto-mix agent; each step is kept only if it measurably helped."""
    def run():
        job = client.post("/agent/mix", {"file_path": file_path, "session_id": session_id,
                                         "max_steps": max_steps, "target_lufs": target_lufs})
        if not wait:
            return {"ok": True, "job_id": job["job_id"],
                    "note": "Poll agent_status with this job_id."}
        status = client.wait_job(f"/agent/mix/{job['job_id']}", timeout_sec=1800)
        status["job_id"] = job["job_id"]
        return status
    return _wrap(run, "Auto-mix agent")


def tool_agent_status(client: KhensuClient, job_id: str) -> Any:
    """Status and step log of an auto-mix job."""
    return _wrap(lambda: client.get(f"/agent/mix/{job_id}"), "Auto-mix agent")


def _job_outcome(status: Any, job_id: str) -> Any:
    if isinstance(status, dict):
        status = {**status, "job_id": job_id}
    return status


def _default_output(file_path: str, suffix: str) -> str:
    base, _ext = os.path.splitext(file_path)
    return f"{base}{suffix}.wav"


def tool_fix(client: KhensuClient, file_path: str, output_path: str = "", top: bool = False,
             include_denoise: bool = False, include_loudness: bool = False,
             target_lufs: float = -14.0) -> Any:
    """Fix a file's findings in one render: every open finding with a one-click fix (advice-only
    findings and denoise skipped unless include_denoise; top=True only the most severe), rendered
    through the guarded pipeline, then the output is measured again (resolved / remaining / new)."""
    from khensu_services.cli import compare_findings, select_fixes
    out = output_path or _default_output(file_path, "_fix")

    def run():
        body = {"file_path": file_path, "target_lufs": target_lufs, "include_loudness": include_loudness}
        before = client.post("/agent/findings", body)
        plan = select_fixes(before.get("findings", []), top=top, include_denoise=include_denoise)
        result: dict[str, Any] = {"ok": True, "file_path": file_path, "output_path": "",
                                  "fixed": plan["selected"], "skipped": plan["skipped"], "chain": plan["chain"]}
        if not plan["chain"]:
            result["note"] = "Nothing to fix: no open finding has a safe one-click fix."
            return result
        job = client.post("/copilot/apply_chain/start", {
            "file_path": file_path, "output_path": out, "effects": plan["chain"]})
        status = client.wait_job(f"/copilot/apply_chain/status/{job['job_id']}", timeout_sec=900)
        render = status.get("result") or {}
        if status.get("status") != "completed" or render.get("status") != "success":
            return {"ok": False, "status": status.get("status"), "error": status.get("error"),
                    "render": render, "chain": plan["chain"]}
        after = client.post("/agent/findings", {**body, "file_path": out})
        result.update(output_path=out, guardrail=render.get("guardrail"),
                      comparison=compare_findings(before.get("findings", []), after.get("findings", [])),
                      metrics_before=before.get("metrics"), metrics_after=after.get("metrics"))
        return result
    return _wrap(run, "Fix")


def tool_master(client: KhensuClient, file_path: str, genre_id: str = "", style: str = "balanced",
                strength: float = 0.5, max_iterations: int = 5) -> Any:
    """Run the mastering agent (render, measure, critique) toward a genre in a style
    (warm | balanced | open | loud, strength 0..1). Returns the best candidate that passed the
    safety guardrail (best_safe_output_path) - audition it against the mix before using it."""
    def run():
        job = client.post("/mastering_agent/start", {
            "file_path": file_path, "genre_id": genre_id, "genre_action_allowed": bool(genre_id),
            "max_iterations": max_iterations, "style": style, "strength": strength})
        return _job_outcome(client.wait_job(f"/mastering_agent/status/{job['job_id']}", timeout_sec=1800),
                            job["job_id"])
    return _wrap(run, "Mastering agent")


def tool_platform_masters(client: KhensuClient, file_path: str, platforms: list[str] | None = None,
                          output_dir: str = "", match_loudness: bool = False) -> Any:
    """Render platform masters (Spotify, Apple, club, YouTube, ...), each true-peak safe for its
    platform and through the post-render guardrail. match_loudness also normalises each to the
    platform's loudness target."""
    def run():
        job = client.post("/platform_masters/start", {
            "file_path": file_path, "output_dir": output_dir, "platforms": list(platforms or []),
            "match_loudness": match_loudness})
        return _job_outcome(client.wait_job(f"/platform_masters/status/{job['job_id']}", timeout_sec=1800),
                            job["job_id"])
    return _wrap(run, "Platform masters")


def tool_delivery_package(client: KhensuClient, file_path: str, profile_id: str = "streaming_distributor",
                          output_dir: str = "", name: str = "", stems_dir: str = "",
                          ddp: bool | None = None, title: str = "", performer: str = "",
                          isrc: str = "") -> Any:
    """Build a distributor delivery package: the master at the profile's spec, optional DDP,
    stems from a separation folder, and a manifest with hashes and per-file checks."""
    def run():
        body: dict[str, Any] = {"file_path": file_path, "profile_id": profile_id, "output_dir": output_dir,
                                "name": name, "stems_dir": stems_dir, "title": title,
                                "performer": performer, "isrc": isrc}
        if ddp is not None:
            body["ddp"] = ddp
        job = client.post("/delivery/package", body)
        return _job_outcome(client.wait_job(f"/delivery/package/status/{job['job_id']}", timeout_sec=1800),
                            job["job_id"])
    return _wrap(run, "Delivery package")


def tool_album_master(client: KhensuClient, track_paths: list[str], render: bool = True,
                      output_dir: str = "", name: str = "album", title: str = "", performer: str = "",
                      catalog: str = "", gap_sec: float = 2.0, apply_consistency: bool = False,
                      wav: bool = True, cue: bool = True, ddp: bool = True) -> Any:
    """Album master for tracks in order: loudness consistency (album-mode trims), the CD plan
    (index points, ISRC / CD-Text checks) and, with render=True, the WAV / cue / DDP 2.0 export.
    apply_consistency uses the trims as each track's gain."""
    def run():
        consistency = client.post("/analyze/album/consistency", {"track_paths": list(track_paths)})
        gains = [float(t.get("gain_db") or 0.0) for t in consistency.get("tracks", [])]
        tracks = [{"path": p, "title": os.path.splitext(os.path.basename(p))[0][:80], "gap_sec": gap_sec,
                   "gain_db": gains[i] if apply_consistency and i < len(gains) else 0.0}
                  for i, p in enumerate(track_paths)]
        spec = {"tracks": tracks, "title": title, "performer": performer, "catalog": catalog}
        out: dict[str, Any] = {"consistency": consistency, "plan": client.post("/album/master/plan", spec)}
        if render:
            job = client.post("/album/master/start", {**spec, "output_dir": output_dir, "name": name,
                                                      "wav": wav, "cue": cue, "ddp": ddp})
            out["master"] = _job_outcome(
                client.wait_job(f"/album/master/status/{job['job_id']}", timeout_sec=3600), job["job_id"])
        return out
    return _wrap(run, "Album master")


def tool_separate(client: KhensuClient, file_path: str, method: str = "hpss", output_dir: str = "") -> Any:
    """Separate a mix into vocals / drums / bass / other stems (method hpss | demucs | roformer |
    auto; the learned methods fall back when their model is not installed - see method_used)."""
    if method not in ("hpss", "demucs", "roformer", "auto"):
        return {"ok": False, "error": "method must be hpss, demucs, roformer or auto"}

    def run():
        body: dict[str, Any] = {"file_path": file_path, "method": method}
        if output_dir:
            body["output_dir"] = output_dir
        job = client.post("/separate/start", body)
        return _job_outcome(client.wait_job(f"/separate/status/{job['job_id']}", timeout_sec=3600),
                            job["job_id"])
    return _wrap(run, "Stem separation")


def tool_fl_status(client: KhensuClient) -> dict[str, Any]:
    """Check FL Studio bridge connection, loopMIDI ports, and FL API version."""
    return _wrap(lambda: client.request("GET", "/daw/fl/status"), "FL Studio status")


def tool_fl_mixer(client: KhensuClient) -> dict[str, Any]:
    """List FL Studio mixer tracks (index, name, colour, volume dB, pan, mute, solo, routing, plugins)."""
    return _wrap(lambda: client.request("GET", "/daw/fl/mixer"), "FL Studio mixer list")


def tool_fl_set_track(client: KhensuClient, track: int, name: str | None = None,
                      colour: int | None = None, volume_db: float | None = None,
                      pan: float | None = None, mute: bool | None = None,
                      solo: bool | None = None, dry_run: bool = True) -> dict[str, Any]:
    """Update an FL Studio mixer track's name, colour, volume, pan, mute, or solo. Previews by default (dry_run=True); dry_run=False writes, which needs autopilot level 3 or higher, set by the user in the Khensu Mixing app."""
    body: dict[str, Any] = {"track": track, "dry_run": dry_run}
    for k, v in (("name", name), ("colour", colour), ("volume_db", volume_db),
                 ("pan", pan), ("mute", mute), ("solo", solo)):
        if v is not None:
            body[k] = v
    return _wrap(lambda: client.request("POST", "/daw/fl/mixer/set", body), "FL Studio track update")


def tool_fl_route(client: KhensuClient, src: int, dst: int, on: bool = True,
                  dry_run: bool = True) -> dict[str, Any]:
    """Enable or disable routing from FL Studio mixer track src to dst. Previews by default (dry_run=True); dry_run=False writes, which needs autopilot level 3 or higher, set by the user in the Khensu Mixing app."""
    body = {"src": src, "dst": dst, "on": on, "dry_run": dry_run}
    return _wrap(lambda: client.request("POST", "/daw/fl/route", body), "FL Studio routing")


def tool_fl_plugin_params(client: KhensuClient, track: int, slot: int,
                          grep: str = "") -> dict[str, Any]:
    """List parameters (index, name, normalised value, display text) of an FL Studio mixer slot plugin."""
    body = {"track": track, "slot": slot, "grep": grep}
    return _wrap(lambda: client.request("POST", "/daw/fl/plugin/params", body), "FL Studio plugin params")


def tool_fl_set_plugin_param(client: KhensuClient, track: int, slot: int, param: int | str,
                             value: float | None = None, display: str | None = None,
                             dry_run: bool = True) -> dict[str, Any]:
    """Set an FL Studio plugin parameter (with read-back). Previews by default (dry_run=True); dry_run=False writes, which needs autopilot level 3 or higher, set by the user in the Khensu Mixing app."""
    body: dict[str, Any] = {"track": track, "slot": slot, "param": param, "dry_run": dry_run}
    if value is not None:
        body["value"] = value
    if display is not None:
        body["display"] = display
    return _wrap(lambda: client.request("POST", "/daw/fl/plugin/set", body), "FL Studio plugin set")


def tool_fl_transport(client: KhensuClient, action: str, position_sec: float | None = None,
                      dry_run: bool = True) -> dict[str, Any]:
    """Control FL Studio transport (play, stop, or seek). Previews by default (dry_run=True); dry_run=False writes, which needs autopilot level 3 or higher, set by the user in the Khensu Mixing app."""
    body: dict[str, Any] = {"action": action, "dry_run": dry_run}
    if position_sec is not None:
        body["position_sec"] = position_sec
    return _wrap(lambda: client.request("POST", "/daw/fl/transport", body), "FL Studio transport")


def tool_fl_undo(client: KhensuClient, dry_run: bool = True) -> dict[str, Any]:
    """Undo the last Khensu change in FL Studio. Previews by default (dry_run=True); dry_run=False writes, which needs autopilot level 3 or higher, set by the user in the Khensu Mixing app."""
    return _wrap(lambda: client.request("POST", "/daw/fl/undo", {"dry_run": dry_run}), "FL Studio undo")


def tool_fl_cleanup_plan(client: KhensuClient, tracks: list[dict[str, Any]] | None = None,
                         findings: list[dict[str, Any]] | None = None) -> dict[str, Any]:
    """Propose non-destructive mixer track names, colours, and bus routing; applying is a separate call."""
    body: dict[str, Any] = {}
    if tracks is not None:
        body["tracks"] = tracks
    if findings is not None:
        body["findings"] = findings
    return _wrap(lambda: client.request("POST", "/daw/fl/cleanup_plan", body), "FL Studio cleanup plan")


def tool_second_listener_notes(client: KhensuClient, file_path: str, start_sec: float = 0.0,
                               end_sec: float | None = None,
                               finding_context: str = "") -> dict[str, Any]:
    """Send a <=30 s clip to Gemini for advisory qualitative listening notes (requires opt-in toggle)."""
    body: dict[str, Any] = {"file_path": file_path, "start_sec": start_sec, "finding_context": finding_context}
    if end_sec is not None:
        body["end_sec"] = end_sec
    return _wrap(lambda: client.request("POST", "/daw/second_listener/notes", body), "Second listener notes")


def tool_autopilot_levels(client: KhensuClient) -> dict[str, Any]:
    """List the 4 autopilot levels (Suggest, Auto-render, Write to DAW, Full DAW clean-up) and current default."""
    return _wrap(lambda: client.request("GET", "/daw/autopilot/levels"), "Autopilot levels")


def tool_autopilot_set_default(client: KhensuClient, level: int) -> dict[str, Any]:
    """Use a lower autopilot level (1=Suggest, 2=Auto-render, 3=Write to DAW, 4=Full DAW clean-up) until
    the user changes the one in Khensu's Settings. The Settings level is the limit: a higher one is
    refused, and only the user can raise it, in the app."""
    return _wrap(lambda: client.request("POST", "/daw/autopilot/default", {"level": level}), "Autopilot default level")


def tool_autopilot_run(client: KhensuClient, level: int | None = None, file_path: str = "",
                       proposed_steps: list[dict[str, Any]] | None = None,
                       daw_writes: list[dict[str, Any]] | None = None,
                       tracks: list[dict[str, Any]] | None = None,
                       findings: list[dict[str, Any]] | None = None,
                       confirmed: bool = False, plan_id: str = "") -> dict[str, Any]:
    """Run one autopilot level (default: the one in Khensu's Settings). 1 suggests fixes for file_path.
    2 renders them as new versions, keeping only what measurably helped (waits for the render).
    3 writes daw_writes, or planned gain staging, to FL Studio. 4 cleans up the FL mixer (names, colors,
    buses, gain staging; play the loudest part while planning). No level above the one in Settings runs.
    Levels 3-4 return a plan first: show it to the user, then call again with confirmed=True and its
    plan_id - which writes only once the user has turned on "Allow agents to write to the DAW" in the
    app's Settings (or applies the plan there themselves)."""
    def run():
        body: dict[str, Any] = {"file_path": file_path, "confirmed": confirmed, "plan_id": plan_id}
        for key, value in (("level", level), ("proposed_steps", proposed_steps), ("daw_writes", daw_writes),
                           ("tracks", tracks), ("findings", findings)):
            if value is not None:
                body[key] = value
        reply = client.request("POST", "/daw/autopilot/run", body)
        job_id = reply["result"].get("job_id")
        if job_id:
            reply["render"] = client.wait_job(f"/agent/mix/{job_id}", timeout_sec=1800)
        return reply
    return _wrap(run, "Autopilot run")


def tool_reaper_status(client: KhensuClient) -> dict[str, Any]:
    """Check Reaper Web Interface connection and transport state."""
    return _wrap(lambda: client.request("GET", "/daw/reaper/status"), "Reaper status")


def tool_reaper_mixer(client: KhensuClient) -> dict[str, Any]:
    """List Reaper mixer tracks (index, name, volume dB, pan, mute, solo)."""
    return _wrap(lambda: client.request("GET", "/daw/reaper/mixer"), "Reaper mixer list")


def tool_reaper_set_track(client: KhensuClient, track: int, volume_db: float | None = None,
                          pan: float | None = None, mute: bool | None = None,
                          solo: bool | None = None, dry_run: bool = True) -> dict[str, Any]:
    """Update a Reaper mixer track's volume, pan, mute, or solo. Previews by default (dry_run=True); dry_run=False writes, which needs autopilot level 3 or higher, set by the user in the Khensu Mixing app."""
    body: dict[str, Any] = {"track": track, "dry_run": dry_run}
    for k, v in (("volume_db", volume_db), ("pan", pan), ("mute", mute), ("solo", solo)):
        if v is not None:
            body[k] = v
    return _wrap(lambda: client.request("POST", "/daw/reaper/mixer/set", body), "Reaper track update")


def tool_reaper_transport(client: KhensuClient, action: str, position_sec: float | None = None,
                          dry_run: bool = True) -> dict[str, Any]:
    """Control Reaper transport (play, stop, seek). Previews by default (dry_run=True); dry_run=False writes, which needs autopilot level 3 or higher, set by the user in the Khensu Mixing app."""
    body: dict[str, Any] = {"action": action, "dry_run": dry_run}
    if position_sec is not None:
        body["position_sec"] = position_sec
    return _wrap(lambda: client.request("POST", "/daw/reaper/transport", body), "Reaper transport")


def tool_reaper_undo(client: KhensuClient, dry_run: bool = True) -> dict[str, Any]:
    """Undo the last action in Reaper. Previews by default (dry_run=True); dry_run=False writes, which needs autopilot level 3 or higher, set by the user in the Khensu Mixing app."""
    return _wrap(lambda: client.request("POST", "/daw/reaper/undo", {"dry_run": dry_run}), "Reaper undo")


def tool_daw_screen_control(client: KhensuClient, window_title: str, window_bounds: dict[str, Any],
                            actions: list[dict[str, Any]], backup_path: str = "",
                            confirmed: bool = False, dry_run: bool = True,
                            autopilot_level: int = 1) -> dict[str, Any]:
    """Last resort for a DAW's plugin window without parameters (Windows; other programs are refused). actions, in screen pixels inside
    window_bounds (left, top, width, height): {"action": "screenshot"}, {"action": "click", "x", "y", "button"},
    {"action": "drag", "x", "y", "to_x", "to_y"}, {"action": "key", "key": "ctrl+a"}. The default dry run
    returns the window's real position; show the user the plan, then run it with confirmed=True, dry_run=False
    and backup_path (a saved copy of the DAW project)."""
    body = {
        "window_title": window_title,
        "window_bounds": window_bounds,
        "actions": actions,
        "backup_path": backup_path,
        "confirmed": confirmed,
        "dry_run": dry_run,
        "autopilot_level": autopilot_level,
    }
    return _wrap(lambda: client.request("POST", "/daw/screen_control/run", body), "DAW screen control")


TOOLS: dict[str, Callable[..., Any]] = {
    "analyze": tool_analyze,
    "list_sessions": tool_list_sessions,
    "get_findings": tool_get_findings,
    "explain_moment": tool_explain_moment,
    "fit_chain": tool_fit_chain,
    "render_chain": tool_render_chain,
    "ab_compare": tool_ab_compare,
    "agent_mix": tool_agent_mix,
    "agent_status": tool_agent_status,
    "fix": tool_fix,
    "master": tool_master,
    "platform_masters": tool_platform_masters,
    "delivery_package": tool_delivery_package,
    "album_master": tool_album_master,
    "separate_stems": tool_separate,
    "fl_status": tool_fl_status,
    "fl_mixer": tool_fl_mixer,
    "fl_set_track": tool_fl_set_track,
    "fl_route": tool_fl_route,
    "fl_plugin_params": tool_fl_plugin_params,
    "fl_set_plugin_param": tool_fl_set_plugin_param,
    "fl_transport": tool_fl_transport,
    "fl_undo": tool_fl_undo,
    "fl_cleanup_plan": tool_fl_cleanup_plan,
    "second_listener_notes": tool_second_listener_notes,
    "autopilot_levels": tool_autopilot_levels,
    "autopilot_set_default": tool_autopilot_set_default,
    "autopilot_run": tool_autopilot_run,
    "reaper_status": tool_reaper_status,
    "reaper_mixer": tool_reaper_mixer,
    "reaper_set_track": tool_reaper_set_track,
    "reaper_transport": tool_reaper_transport,
    "reaper_undo": tool_reaper_undo,
    "daw_screen_control": tool_daw_screen_control,
}


def _fastmcp_class():
    """FastMCP from the installed ``mcp`` SDK (1.x ``fastmcp``, 2.x ``mcpserver``)."""
    try:
        from mcp.server.fastmcp import FastMCP
        return FastMCP
    except ImportError:
        from mcp.server.mcpserver import MCPServer
        return MCPServer


def build_server(client: KhensuClient | None = None):
    """The MCP server with every Khensu tool registered. Raises ImportError
    without the ``[mcp]`` extra."""
    server_cls = _fastmcp_class()
    client = client or KhensuClient()
    server = server_cls("khensu", instructions=(
        "Khensu Mixing & Mastering: local, explainable mix analysis and processing. Paths are "
        "absolute paths on this machine. Renders never overwrite the source; every render "
        "passes a safety guardrail. Start with get_findings or analyze."))

    @server.tool(name="analyze", description=tool_analyze.__doc__)
    def analyze(file_path: str, mode: str = "quick") -> Any:
        return tool_analyze(client, file_path, mode)

    @server.tool(name="list_sessions", description=tool_list_sessions.__doc__)
    def list_sessions(limit: int = 50) -> Any:
        return tool_list_sessions(client, limit)

    @server.tool(name="get_findings", description=tool_get_findings.__doc__)
    def get_findings(file_path: str = "", session_id: str = "", target_lufs: float = -14.0) -> Any:
        return tool_get_findings(client, file_path, session_id, target_lufs)

    @server.tool(name="explain_moment", description=tool_explain_moment.__doc__)
    def explain_moment(file_path: str, start_s: float, end_s: float, genre_id: str = "") -> Any:
        return tool_explain_moment(client, file_path, start_s, end_s, genre_id)

    @server.tool(name="fit_chain", description=tool_fit_chain.__doc__)
    def fit_chain(file_path: str, reference_path: str = "", genre: str = "", amount: float = 1.0,
                  render: bool = False) -> Any:
        return tool_fit_chain(client, file_path, reference_path, genre, amount, render)

    @server.tool(name="render_chain", description=tool_render_chain.__doc__)
    def render_chain(file_path: str, effects: list[dict], output_path: str = "",
                     session_id: str = "") -> Any:
        return tool_render_chain(client, file_path, effects, output_path, session_id)

    @server.tool(name="ab_compare", description=tool_ab_compare.__doc__)
    def ab_compare(original_path: str, processed_path: str) -> Any:
        return tool_ab_compare(client, original_path, processed_path)

    @server.tool(name="agent_mix", description=tool_agent_mix.__doc__)
    def agent_mix(file_path: str, session_id: str = "", max_steps: int = 6,
                  target_lufs: float = -14.0, wait: bool = True) -> Any:
        return tool_agent_mix(client, file_path, session_id, max_steps, target_lufs, wait)

    @server.tool(name="agent_status", description=tool_agent_status.__doc__)
    def agent_status(job_id: str) -> Any:
        return tool_agent_status(client, job_id)

    @server.tool(name="fix", description=tool_fix.__doc__)
    def fix(file_path: str, output_path: str = "", top: bool = False, include_denoise: bool = False,
            include_loudness: bool = False, target_lufs: float = -14.0) -> Any:
        return tool_fix(client, file_path, output_path, top, include_denoise, include_loudness, target_lufs)

    @server.tool(name="master", description=tool_master.__doc__)
    def master(file_path: str, genre_id: str = "", style: str = "balanced", strength: float = 0.5,
               max_iterations: int = 5) -> Any:
        return tool_master(client, file_path, genre_id, style, strength, max_iterations)

    @server.tool(name="platform_masters", description=tool_platform_masters.__doc__)
    def platform_masters(file_path: str, platforms: list[str] | None = None, output_dir: str = "",
                         match_loudness: bool = False) -> Any:
        return tool_platform_masters(client, file_path, platforms, output_dir, match_loudness)

    @server.tool(name="delivery_package", description=tool_delivery_package.__doc__)
    def delivery_package(file_path: str, profile_id: str = "streaming_distributor", output_dir: str = "",
                         name: str = "", stems_dir: str = "", ddp: bool | None = None, title: str = "",
                         performer: str = "", isrc: str = "") -> Any:
        return tool_delivery_package(client, file_path, profile_id, output_dir, name, stems_dir, ddp,
                                     title, performer, isrc)

    @server.tool(name="album_master", description=tool_album_master.__doc__)
    def album_master(track_paths: list[str], render: bool = True, output_dir: str = "", name: str = "album",
                     title: str = "", performer: str = "", catalog: str = "", gap_sec: float = 2.0,
                     apply_consistency: bool = False, wav: bool = True, cue: bool = True,
                     ddp: bool = True) -> Any:
        return tool_album_master(client, track_paths, render, output_dir, name, title, performer, catalog,
                                 gap_sec, apply_consistency, wav, cue, ddp)

    @server.tool(name="separate_stems", description=tool_separate.__doc__)
    def separate_stems(file_path: str, method: str = "hpss", output_dir: str = "") -> Any:
        return tool_separate(client, file_path, method, output_dir)

    @server.tool(name="fl_status", description=tool_fl_status.__doc__)
    def fl_status() -> Any:
        return tool_fl_status(client)

    @server.tool(name="fl_mixer", description=tool_fl_mixer.__doc__)
    def fl_mixer() -> Any:
        return tool_fl_mixer(client)

    @server.tool(name="fl_set_track", description=tool_fl_set_track.__doc__)
    def fl_set_track(track: int, name: str | None = None, colour: int | None = None,
                     volume_db: float | None = None, pan: float | None = None,
                     mute: bool | None = None, solo: bool | None = None,
                     dry_run: bool = True) -> Any:
        return tool_fl_set_track(client, track, name, colour, volume_db, pan, mute, solo, dry_run)

    @server.tool(name="fl_route", description=tool_fl_route.__doc__)
    def fl_route(src: int, dst: int, on: bool = True, dry_run: bool = True) -> Any:
        return tool_fl_route(client, src, dst, on, dry_run)

    @server.tool(name="fl_plugin_params", description=tool_fl_plugin_params.__doc__)
    def fl_plugin_params(track: int, slot: int, grep: str = "") -> Any:
        return tool_fl_plugin_params(client, track, slot, grep)

    @server.tool(name="fl_set_plugin_param", description=tool_fl_set_plugin_param.__doc__)
    def fl_set_plugin_param(track: int, slot: int, param: int | str,
                            value: float | None = None, display: str | None = None,
                            dry_run: bool = True) -> Any:
        return tool_fl_set_plugin_param(client, track, slot, param, value, display, dry_run)

    @server.tool(name="fl_transport", description=tool_fl_transport.__doc__)
    def fl_transport(action: str, position_sec: float | None = None,
                     dry_run: bool = True) -> Any:
        return tool_fl_transport(client, action, position_sec, dry_run)

    @server.tool(name="fl_undo", description=tool_fl_undo.__doc__)
    def fl_undo(dry_run: bool = True) -> Any:
        return tool_fl_undo(client, dry_run)

    @server.tool(name="fl_cleanup_plan", description=tool_fl_cleanup_plan.__doc__)
    def fl_cleanup_plan(tracks: list[dict[str, Any]] | None = None,
                        findings: list[dict[str, Any]] | None = None) -> Any:
        return tool_fl_cleanup_plan(client, tracks, findings)

    @server.tool(name="second_listener_notes", description=tool_second_listener_notes.__doc__)
    def second_listener_notes(file_path: str, start_sec: float = 0.0, end_sec: float | None = None,
                              finding_context: str = "") -> Any:
        return tool_second_listener_notes(client, file_path, start_sec, end_sec, finding_context)

    @server.tool(name="autopilot_levels", description=tool_autopilot_levels.__doc__)
    def autopilot_levels() -> Any:
        return tool_autopilot_levels(client)

    @server.tool(name="autopilot_set_default", description=tool_autopilot_set_default.__doc__)
    def autopilot_set_default(level: int) -> Any:
        return tool_autopilot_set_default(client, level)

    @server.tool(name="autopilot_run", description=tool_autopilot_run.__doc__)
    def autopilot_run(level: int | None = None, file_path: str = "",
                      proposed_steps: list[dict[str, Any]] | None = None,
                      daw_writes: list[dict[str, Any]] | None = None,
                      tracks: list[dict[str, Any]] | None = None,
                      findings: list[dict[str, Any]] | None = None,
                      confirmed: bool = False, plan_id: str = "") -> Any:
        return tool_autopilot_run(client, level, file_path, proposed_steps, daw_writes,
                                  tracks, findings, confirmed, plan_id)

    @server.tool(name="reaper_status", description=tool_reaper_status.__doc__)
    def reaper_status() -> Any:
        return tool_reaper_status(client)

    @server.tool(name="reaper_mixer", description=tool_reaper_mixer.__doc__)
    def reaper_mixer() -> Any:
        return tool_reaper_mixer(client)

    @server.tool(name="reaper_set_track", description=tool_reaper_set_track.__doc__)
    def reaper_set_track(track: int, volume_db: float | None = None, pan: float | None = None,
                         mute: bool | None = None, solo: bool | None = None,
                         dry_run: bool = True) -> Any:
        return tool_reaper_set_track(client, track, volume_db, pan, mute, solo, dry_run)

    @server.tool(name="reaper_transport", description=tool_reaper_transport.__doc__)
    def reaper_transport(action: str, position_sec: float | None = None,
                         dry_run: bool = True) -> Any:
        return tool_reaper_transport(client, action, position_sec, dry_run)

    @server.tool(name="reaper_undo", description=tool_reaper_undo.__doc__)
    def reaper_undo(dry_run: bool = True) -> Any:
        return tool_reaper_undo(client, dry_run)

    @server.tool(name="daw_screen_control", description=tool_daw_screen_control.__doc__)
    def daw_screen_control(window_title: str, window_bounds: dict[str, Any],
                           actions: list[dict[str, Any]], backup_path: str = "",
                           confirmed: bool = False, dry_run: bool = True,
                           autopilot_level: int = 1) -> Any:
        return tool_daw_screen_control(client, window_title, window_bounds, actions,
                                       backup_path, confirmed, dry_run, autopilot_level)

    return server


def main() -> None:
    """Console entry point ``khensu-mcp``: serve over stdio."""
    try:
        server = build_server()
    except ImportError:
        import sys
        sys.stderr.write("khensu-mcp needs the MCP SDK: pip install -e \".[mcp]\" "
                         "(inside local-services).\n")
        raise SystemExit(2)
    server.run("stdio")


if __name__ == "__main__":
    main()
