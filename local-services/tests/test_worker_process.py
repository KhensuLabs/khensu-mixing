"""AUD-CONC-001: separation and renders run in a worker process."""
import logging
import os
import threading
import time
from pathlib import Path

import numpy as np
import pytest
import soundfile as sf

import _worker_process_target as target
from khensu_services.common import worker_process as wp


@pytest.fixture
def worker(monkeypatch):
    monkeypatch.setenv("KHENSU_WORKER_PROCESS", "1")
    monkeypatch.setenv("PYTHONPATH", str(Path(__file__).parent))
    lanes = {name: wp._Lane(name, size) for name, size in wp.LANES.items()}
    monkeypatch.setattr(wp, "_lanes", lanes)
    yield lanes
    wp.shutdown()


def _tone(path, seconds=1.0, sr=44100):
    t = np.arange(int(seconds * sr)) / sr
    y = 0.2 * np.sin(2 * np.pi * 220 * t) + 0.05 * np.sin(2 * np.pi * 3000 * t)
    sf.write(str(path), np.stack([y, y * 0.8], axis=1), sr, subtype="FLOAT")
    return str(path)


def test_runs_in_one_reused_process_that_is_not_this_one(worker):
    first, args, kwargs = wp.call("render", target.pid, 1, "two", three=3)
    assert first != os.getpid() and args == (1, "two") and kwargs == {"three": 3}
    assert wp.call("render", target.pid)[0] == first
    assert wp.call("separation", target.pid)[0] != first      # a lane of its own


def test_switched_off_it_runs_here(monkeypatch):
    monkeypatch.setenv("KHENSU_WORKER_PROCESS", "0")
    assert wp.call("render", target.pid)[0] == os.getpid()


def test_what_cannot_be_sent_runs_here(worker):
    assert wp.call("render", lambda: os.getpid()) == os.getpid()


def test_no_process_to_be_had_runs_here(worker, monkeypatch):
    def _no(*_a, **_k):
        raise OSError("no more processes")
    monkeypatch.setattr(wp.subprocess, "Popen", _no)
    assert wp.call("render", target.pid)[0] == os.getpid()


def test_progress_and_reasons_come_back_and_prints_do_not_break_it(worker, caplog):
    seen, reasons = [], []
    assert wp.call("separation", target.report, 4,
                   events={"progress_cb": seen.append, "on_error": reasons.append}) == 4
    assert seen == [0.0, 0.25, 0.5, 0.75] and reasons == ["a reason"]
    with caplog.at_level(logging.WARNING):
        assert wp.call("separation", target.noisy) == "ok"
    assert "from the child" in caplog.text


def test_a_cancel_reaches_the_child_and_does_not_leak_into_the_next_call(worker):
    started = time.monotonic()
    cancel = ("cancel_check", lambda: time.monotonic() - started > 0.5)
    assert wp.call("separation", target.until_cancelled, cancel=cancel) == "stopped"
    seen = []
    wp.call("separation", target.report, 1, events={"progress_cb": seen.append, "on_error": seen.append})
    asked = iter([False] * 5 + [True] * 1000)
    assert wp.call("separation", target.until_cancelled,
                   cancel=("cancel_check", lambda: next(asked))) == "stopped"


def test_exceptions_keep_their_type_and_their_facts(worker):
    from khensu_services.copilot.router_render import PostRenderGuardrailError, RenderBlocked
    with pytest.raises(ValueError, match="bad value"):
        wp.call("render", target.fail, "value")
    with pytest.raises(PostRenderGuardrailError) as rejected:
        wp.call("render", target.fail, "rejected")
    assert rejected.value.render_state == "rejected" and rejected.value.quarantine_path == "q.wav"
    assert rejected.value.measurements == {"ok": False}
    assert rejected.value.render_result == {"applied": ["gain"]}
    with pytest.raises(RenderBlocked) as blocked:
        wp.call("render", target.fail, "blocked")
    assert blocked.value.validation["blocks"] == ["too loud"]
    with pytest.raises(RuntimeError, match="Local: only here"):
        wp.call("render", target.fail, "local")


def test_a_crash_fails_that_call_and_the_next_gets_a_new_process(worker):
    with pytest.raises(wp.WorkerProcessDied):
        wp.call("render", target.die)
    assert wp.call("render", target.pid)[0] != os.getpid()


def test_a_callback_that_raises_ends_that_process(worker):
    def _stop(_):
        raise KeyError("cancelled by the caller")
    before = wp.call("separation", target.pid)[0]
    with pytest.raises(KeyError):
        wp.call("separation", target.report, 5, events={"progress_cb": _stop, "on_error": print})
    assert wp.call("separation", target.pid)[0] != before


def test_idle_processes_are_closed_and_shutdown_leaves_none(worker):
    wp.call("render", target.pid)
    proc = worker["render"]._idle[0].proc
    worker["render"].close_idle(older_than_s=0.0)
    assert proc.wait(timeout=10) is not None and worker["render"].pids() == []
    wp.call("render", target.pid)
    proc = worker["render"]._idle[0].proc
    wp.shutdown()
    assert proc.wait(timeout=10) is not None


def test_this_process_keeps_answering_while_the_child_holds_its_own_lock(worker):
    wp.call("render", target.pid)                 # started
    gaps, done = [], threading.Event()

    def _tick():
        last = time.perf_counter()
        while not done.is_set():
            time.sleep(0.01)
            now = time.perf_counter()
            gaps.append(now - last)
            last = now
    ticker = threading.Thread(target=_tick)
    ticker.start()
    wp.call("render", target.spin, 1.5)
    done.set()
    ticker.join()
    assert max(gaps) < 1.0


def test_a_fix_is_rendered_checked_and_promoted_in_the_child(worker, tmp_path):
    from khensu_services.copilot import router_render as rr
    src, out = _tone(tmp_path / "song.wav"), str(tmp_path / "fixed.wav")
    effects = [{"effect": "Gain", "parameters": {"gain_db": -3.0}}]
    result, guardrail, validation = rr.render_through_pipeline(
        src, out, rr._chain_render_fn(src, effects, None, False), effects=effects)
    assert worker["render"].pids(), "the render did not use the worker process"
    assert result["applied"] and guardrail["ok"] and validation["ok"]
    before, _ = sf.read(src)
    after, _ = sf.read(out)
    assert np.max(np.abs(after)) == pytest.approx(np.max(np.abs(before)) * 10 ** (-3 / 20), rel=0.02)
    assert not list(tmp_path.glob(".quarantine_*"))


def test_a_separation_job_runs_in_the_child(worker, tmp_path, client):
    src = _tone(tmp_path / "song.wav", seconds=2.0)
    out = tmp_path / "stems"
    start = client.post("/separate/start", json={"file_path": src, "method": "hpss", "output_dir": str(out)})
    job_id = start.json()["job_id"]
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        status = client.get(f"/separate/status/{job_id}").json()
        if status["status"] in ("completed", "failed"):
            break
        time.sleep(0.1)
    assert status["status"] == "completed", status
    assert worker["separation"].pids(), "the separation did not use the worker process"
    assert all((out / f"{s}.wav").is_file() for s in ("vocals", "drums", "bass", "other"))


def test_batches_have_a_lane_of_their_own():
    from khensu_services.common.executors import dsp_executor, long_job_executor
    assert dsp_executor.submit(wp.render_lane).result() == "render"
    assert long_job_executor.submit(wp.render_lane).result() == "render_long"
