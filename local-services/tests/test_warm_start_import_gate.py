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
