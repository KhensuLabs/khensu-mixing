"""Reverb removal as a background job: /dereverb/start | status | cancel."""
from __future__ import annotations

import logging
import os
from concurrent.futures import Future
from pathlib import Path

from fastapi import APIRouter
from pydantic import Field

from khensu_services.common.api_models import RequestModel, ResponseModel
from khensu_services.common.errors import check_decode_budget, require_file, unavailable
from khensu_services.common.executors import io_route
from khensu_services.common.executors import separation_executor as _separation_executor
from khensu_services.common.job_models import JobCancelResponse
from khensu_services.common.job_status import JobStatus
from khensu_services.common.jobs import (
    JobStore, job_begin, job_cancel_requested, job_settle, job_update, make_job_routes,
    request_fingerprint, start_job,
)

_log = logging.getLogger(__name__)
router = APIRouter()

_jobs = JobStore(name="dereverb", max_active=2)
_job_futures: dict[str, Future] = {}


class DereverbRequest(RequestModel):
    file_path: str
    #: How much of the reverb to take out: 0 none, 1 all the model finds.
    amount: float = Field(1.0, ge=0.0, le=1.0)
    #: Default: ``<source>_dry.wav`` beside the source.
    output_path: str | None = None


class DereverbResult(ResponseModel):
    rendered_path: str
    amount: float
    model: str
    device: str
    #: The reverb's level against the dry sound.
    reverb_level_db: float


class DereverbStartResponse(ResponseModel):
    job_id: str
    status: JobStatus


class DereverbStatusResponse(ResponseModel):
    status: JobStatus
    result: DereverbResult | None = None
    error: str | None = None
    progress: float = 0.0


# Runs in the separation worker process (module-level: the child imports it).
def _render_step(file_path: str, output_path: str, amount: float, **callbacks) -> dict | None:
    from khensu_services.analysis import dereverb
    try:
        return dereverb.render(file_path, output_path, amount, **callbacks)
    except dereverb.DereverbCancelled:
        return None


def _run(job_id: str, file_path: str, output_path: str, amount: float) -> None:
    from khensu_services.common import worker_process
    if not job_begin(_jobs, job_id):
        return
    try:
        result = worker_process.call(
            "separation", _render_step, file_path, output_path, amount,
            events={"progress_cb": lambda frac: job_update(_jobs, job_id, progress=frac)},
            cancel=("cancel_check", lambda: job_cancel_requested(_jobs, job_id)), audio_path=file_path)
        if result is not None:
            job_settle(_jobs, job_id, status=JobStatus.COMPLETED.value, progress=1.0, result=result)
    except Exception as exc:
        _log.exception("Reverb removal failed for job %s", job_id)
        job_settle(_jobs, job_id, status=JobStatus.FAILED.value, error=str(exc))
    finally:
        if job_cancel_requested(_jobs, job_id):
            job_settle(_jobs, job_id)       # acknowledge the cancel


@router.post("/dereverb/start", response_model=DereverbStartResponse, response_model_exclude_unset=True)
@io_route
def dereverb_start(req: DereverbRequest):
    from khensu_services.analysis import dereverb
    from khensu_services.common.output_paths import resolve_render_output
    require_file(req.file_path)
    check_decode_budget(req.file_path)
    output = resolve_render_output(req.output_path, req.file_path, "dry", allowed_exts=(".wav",))
    reason = dereverb.unavailable_reason()
    if reason is not None:
        unavailable(reason)
    st = os.stat(req.file_path)
    job_id, _created = start_job(
        _jobs, _separation_executor, _run, req.file_path, output, req.amount,
        payload={"status": JobStatus.PENDING.value, "result": None, "error": None, "progress": 0.0},
        dedup_key=request_fingerprint(str(Path(req.file_path).resolve()), output, req.amount,
                                      st.st_mtime_ns, st.st_size),
        futures=_job_futures)
    return {"job_id": job_id, "status": JobStatus.PENDING.value}


dereverb_status, dereverb_cancel = make_job_routes(
    router, _jobs,
    status_path="/dereverb/status/{job_id}",
    cancel_path="/dereverb/{job_id}/cancel",
    status_model=DereverbStatusResponse,
    cancel_model=JobCancelResponse,
    futures=_job_futures)
