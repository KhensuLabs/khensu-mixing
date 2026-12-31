"""The warm-start gate: who waits for the first import of the heavy stacks.

The warm-start thread (server.py) imports numpy / scipy / librosa once, on one
thread, because two threads importing scipy for the first time at once can
trip CPython's import-deadlock guard. On a cold disk those imports took 5 to
31 s (measured 2026-12-16; ``librosa.beat`` alone 4 to 30 s).

Requests wait for them, bounded (server.py). A request that only registers,
polls or cancels a job does not: it imports nothing, and holding
``/analyze/start`` for the full wait met the desktop's own 30 s limit on that
call, so the first analysis after a launch was abandoned and run again
(AUD-FEAT-001). The job's worker waits here instead, at stage 0, where the
desktop allows minutes.
"""
from __future__ import annotations

import threading

#: Set once the warm-start thread has imported the heavy shared stacks.
heavy_imports_ready = threading.Event()
#: Set when the service lifespan has started the warm-start thread; until
#: then (tests, tools importing a router) nothing waits.
warm_start_started = threading.Event()

#: How long a job's worker waits before importing for itself.
WORKER_WAIT_S = 600.0


def wait_for_heavy_imports(timeout: float | None = None) -> bool:
    """Blocking, for worker threads: returns True once the heavy stacks are
    imported (at once when warm-start never ran), False on timeout."""
    if not warm_start_started.is_set() or heavy_imports_ready.is_set():
        return True
    return heavy_imports_ready.wait(WORKER_WAIT_S if timeout is None else timeout)
