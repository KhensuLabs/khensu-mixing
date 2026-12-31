"""Functions tests/test_worker_process.py runs in a real worker process."""
import logging
import os
import sys
import time


def pid(*args, **kwargs):
    return os.getpid(), args, kwargs


def noisy():
    print("printed by a library")
    os.write(1, b"written to fd 1\n")
    logging.getLogger("khensu.test.worker").warning("from %s", "the child")
    return "ok"


def report(n, *, progress_cb, on_error):
    for i in range(n):
        progress_cb(i / n)
    on_error("a reason")
    return n


def until_cancelled(*, cancel_check):
    for _ in range(400):
        if cancel_check():
            return "stopped"
        time.sleep(0.05)
    return "ran out"


def fail(kind):
    if kind == "value":
        raise ValueError("bad value")
    if kind == "rejected":
        from khensu_services.copilot.router_render import PostRenderGuardrailError
        exc = PostRenderGuardrailError("no", kind="rejected", quarantine_path="q.wav",
                                       measurements={"ok": False})
        exc.render_result = {"applied": ["gain"]}
        raise exc
    if kind == "blocked":
        from khensu_services.copilot.router_render import RenderBlocked
        raise RenderBlocked({"ok": False, "blocks": ["too loud"]})

    class Local(Exception):
        pass
    raise Local("only here")


def die():
    os._exit(7)


def spin(seconds):
    """Holds the interpreter lock: what a render's Python code does."""
    old = sys.getswitchinterval()
    sys.setswitchinterval(10.0)
    try:
        end = time.perf_counter() + seconds
        while time.perf_counter() < end:
            pass
    finally:
        sys.setswitchinterval(old)
    return seconds
