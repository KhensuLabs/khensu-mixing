"""Requests wait for warm-start's heavy imports instead of racing them.

Two threads importing scipy for the first time at once tripped CPython's
import-deadlock guard: a cold /analyze/drums failed with "cannot import name
'PytestTester' from partially initialized module". The request gate now holds
a request (not /health) until the warm-start thread has imported the stacks.
"""
import asyncio
import threading

from khensu_services import server


def _with_flags(started: bool, ready: bool):
    s, r = threading.Event(), threading.Event()
    if started:
        s.set()
    if ready:
        r.set()
    return s, r


async def test_no_wait_when_warm_start_never_ran(monkeypatch):
    s, r = _with_flags(started=False, ready=False)
    monkeypatch.setattr(server, "_warm_start_started", s)
    monkeypatch.setattr(server, "_heavy_imports_ready", r)
    await asyncio.wait_for(server._await_heavy_imports(), timeout=0.5)


async def test_waits_until_the_imports_are_done(monkeypatch):
    s, r = _with_flags(started=True, ready=False)
    monkeypatch.setattr(server, "_warm_start_started", s)
    monkeypatch.setattr(server, "_heavy_imports_ready", r)
    task = asyncio.create_task(server._await_heavy_imports())
    await asyncio.sleep(0.2)
    assert not task.done()
    r.set()
    await asyncio.wait_for(task, timeout=1.0)


async def test_the_wait_is_bounded(monkeypatch):
    s, r = _with_flags(started=True, ready=False)
    monkeypatch.setattr(server, "_warm_start_started", s)
    monkeypatch.setattr(server, "_heavy_imports_ready", r)
    monkeypatch.setattr(server, "_HEAVY_IMPORT_WAIT_S", 0.2)
    await asyncio.wait_for(server._await_heavy_imports(), timeout=1.0)


def test_health_is_not_held(client, monkeypatch):
    s, r = _with_flags(started=True, ready=False)
    monkeypatch.setattr(server, "_warm_start_started", s)
    monkeypatch.setattr(server, "_heavy_imports_ready", r)
    monkeypatch.setattr(server, "_HEAVY_IMPORT_WAIT_S", 30.0)
    assert client.get("/health").status_code == 200


def test_job_control_routes_do_not_wait(monkeypatch):
    """AUD-FEAT-001: starting, polling and cancelling an analysis job answer
    during warm-start; everything else still waits."""
    for path in ("/analyze/start", "/analyze/status/abc-123", "/analyze/abc-123/cancel", "/health", "/shutdown"):
        assert not server._waits_for_heavy_imports(path), path
    for path in ("/analyze", "/analyze/extended", "/analyze/drums", "/analyze/start/x", "/render/start",
                 "/analyze/status", "/separate/start"):
        assert server._waits_for_heavy_imports(path), path


def test_analysis_start_answers_while_the_imports_are_running(client, monkeypatch, tmp_path):
    """The start request returns a job at once; the worker is the one that
    waits, at stage 0, and runs when the imports are done."""
    import time
    import wave

    from khensu_services.analysis import router_audio
    from khensu_services.common import warm_start

    s, r = _with_flags(started=True, ready=False)
    monkeypatch.setattr(server, "_warm_start_started", s)
    monkeypatch.setattr(server, "_heavy_imports_ready", r)
    monkeypatch.setattr(server, "_HEAVY_IMPORT_WAIT_S", 30.0)
    monkeypatch.setattr(warm_start, "warm_start_started", s)
    monkeypatch.setattr(warm_start, "heavy_imports_ready", r)
    ran = threading.Event()

    def fake_quick(path, *a, **k):
        assert r.is_set(), "the analysis ran before the heavy imports were ready"
        ran.set()
        return {"bpm": 120.0, "key": "C", "key_confidence": 0.5, "sections": []}

    import khensu_services.analysis.router as main_router
    monkeypatch.setattr(main_router, "analyze_quick", fake_quick)

    audio = tmp_path / "a.wav"
    with wave.open(str(audio), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(8000)
        w.writeframes(b"\x00\x00" * 8000)

    t0 = time.time()
    resp = client.post("/analyze/start", json={"file_path": str(audio), "mode": "quick"})
    assert resp.status_code == 200, resp.text
    assert time.time() - t0 < 5.0
    job = resp.json()["job_id"]
    # Polling answers too, and the job has not run.
    status = client.get(f"/analyze/status/{job}")
    assert status.status_code == 200
    assert status.json()["status"] in ("pending", "running")
    assert not ran.is_set()
    r.set()
    assert ran.wait(10.0)
    assert router_audio.wait_for_heavy_imports is warm_start.wait_for_heavy_imports
