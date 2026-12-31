"""Stem separation and renders run in a worker process (AUD-CONC-001).

They used to run on the service's own thread pools, where Python code holds
the interpreter lock the event loop needs: during a separation or a render
``/health`` missed its 2.5 s deadline and the app called a busy engine
"starting". ``call`` runs one function in a child process and blocks the
calling pool thread until it answers, so the pools still bound how much runs
at once, and jobs, dedup and status are unchanged.

* One *lane* per kind of work (``LANES``), each with its own processes, so a
  fix never queues behind a separation. A process starts on first use, is
  kept for the next call, and is closed after ``IDLE_CLOSE_S`` without one.
* The child is ``python -m khensu_services.common.worker_process``; calls,
  progress, log records and results are pickles on its stdin / stdout, a
  private pipe pair. It exits when its stdin closes, so it cannot outlive the
  service, however the service ended.
* ``events`` names keyword arguments the function calls back with (progress,
  errors); they run in the service. ``cancel`` names the one it polls.
* An exception comes back as itself when it can be pickled. A child that dies
  raises ``WorkerProcessDied``: that job fails, the service does not.
* If no process can be started the work runs in this one, as it always did.
  ``KHENSU_WORKER_PROCESS=0`` chooses that.
"""
from __future__ import annotations

import importlib
import logging
import os
import pickle
import queue
import struct
import subprocess
import sys
import threading
import time
from collections.abc import Callable
from pathlib import Path
from typing import Any, BinaryIO

_log = logging.getLogger(__name__)

#: Processes each lane may run at once.
LANES = {"separation": 1, "render": 2, "render_long": 2}
IDLE_CLOSE_S = 300.0
CANCEL_POLL_S = 0.2
_CHILD_ENV = "KHENSU_WORKER_CHILD"
_HEADER = struct.Struct("<Q")


class WorkerProcessDied(RuntimeError):
    """The worker process ended in the middle of a call."""


class _StartFailed(RuntimeError):
    pass


def enabled() -> bool:
    """Off in the child itself, and with ``KHENSU_WORKER_PROCESS=0``."""
    return (os.environ.get(_CHILD_ENV) != "1"
            and os.environ.get("KHENSU_WORKER_PROCESS", "1").strip() != "0")


def _write(stream: BinaryIO, message: Any) -> None:
    blob = pickle.dumps(message, protocol=pickle.HIGHEST_PROTOCOL)
    stream.write(_HEADER.pack(len(blob)))
    stream.write(blob)
    stream.flush()


def _read(stream: BinaryIO) -> Any:
    head = stream.read(_HEADER.size)
    if len(head) < _HEADER.size:
        raise EOFError
    size = _HEADER.unpack(head)[0]
    blob = stream.read(size)
    if len(blob) < size:
        raise EOFError
    return pickle.loads(blob)  # noqa: S301 - our own child, over a private pipe


# ---------------------------------------------------------------------------
# Service side
# ---------------------------------------------------------------------------
def _numba_cache(lane: str, slot: int) -> str:
    """A compile cache of its own: numba's is not safe for two processes
    writing at once, and one left half written crashes every later load."""
    root = os.environ.get("NUMBA_CACHE_DIR", "").strip()
    if not root:
        from khensu_services.common.config import config_dir
        root = str(config_dir() / "numba-cache")
    return str(Path(root) / f"worker-{lane}-{slot}")


class _Worker:
    def __init__(self, lane: str, slot: int) -> None:
        self.slot = slot
        root = str(Path(__file__).resolve().parents[2])
        env = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUTF8="1")
        env[_CHILD_ENV] = "1"
        env["PYTHONPATH"] = os.pathsep.join(p for p in (root, env.get("PYTHONPATH", "")) if p)
        # The calling thread holds the job's memory charge (see ``call``), and
        # the service writes the trace file.
        env["KHENSU_MEMORY_GATE"] = "0"
        env["KHENSU_PERF_TRACES"] = "0"
        env["NUMBA_CACHE_DIR"] = _numba_cache(lane, slot)
        flags = 0
        if sys.platform == "win32":
            # Separation takes every core it is given for minutes: below the
            # service, the app and the sound coming out of it.
            flags = subprocess.CREATE_NO_WINDOW
            if lane == "separation":
                flags |= subprocess.BELOW_NORMAL_PRIORITY_CLASS
        try:
            self.proc = subprocess.Popen(
                [sys.executable, "-m", "khensu_services.common.worker_process"],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                env=env, cwd=root, creationflags=flags)
        except OSError as exc:
            raise _StartFailed(str(exc)) from exc
        self.messages: queue.Queue[Any] = queue.Queue()
        self.settled = True         # the last call was answered: can be reused
        self.idle_since = time.monotonic()
        threading.Thread(target=self._pump, name=f"khensu-{lane}-reader", daemon=True).start()

    def _pump(self) -> None:
        assert self.proc.stdout is not None
        try:
            while True:
                self.messages.put(_read(self.proc.stdout))
        except Exception:  # noqa: BLE001 - closed, killed or garbage: the worker is gone
            self.messages.put(None)

    def alive(self) -> bool:
        return self.proc.poll() is None

    def send(self, message: Any) -> None:
        assert self.proc.stdin is not None
        _write(self.proc.stdin, message)

    def close(self) -> None:
        """Closing stdin ends it; kill it if it is stuck in a call."""
        try:
            if self.proc.stdin is not None:
                self.proc.stdin.close()
        except OSError:
            pass
        try:
            self.proc.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            self.proc.kill()

    def run(self, request: bytes, events: dict[str, Callable[..., Any]],
            cancelled: Callable[[], bool] | None) -> Any:
        self.settled = False
        try:
            self.send(("call", request))
        except (OSError, ValueError) as exc:
            raise WorkerProcessDied("the worker process is not answering") from exc
        asked_to_stop = False
        while True:
            if cancelled is not None and not asked_to_stop and cancelled():
                asked_to_stop = True
                try:
                    self.send(("cancel", None))
                except (OSError, ValueError):
                    pass                    # gone: the reader says so next
            try:
                message = self.messages.get(timeout=CANCEL_POLL_S)
            except queue.Empty:
                continue
            if message is None:
                raise WorkerProcessDied(
                    f"the worker process stopped unexpectedly (exit code {self.proc.poll()})")
            kind, body = message
            if kind == "event":
                name, args = body
                events[name](*args)
            elif kind == "log":
                name, level, text = body
                logging.getLogger(name).log(level, "%s", text)
            elif kind == "result":
                self.settled = True
                return body
            elif kind == "error":
                self.settled = True
                exc, trace = body
                if trace:
                    _log.debug("worker process traceback:\n%s", trace)
                raise exc


class _Lane:
    def __init__(self, name: str, size: int) -> None:
        self.name = name
        self._slots = threading.BoundedSemaphore(size)
        self._lock = threading.Lock()
        self._idle: list[_Worker] = []
        self._busy: set[_Worker] = set()

    def run(self, request: bytes, events: dict[str, Callable[..., Any]],
            cancelled: Callable[[], bool] | None) -> Any:
        with self._slots:
            worker = self._take()
            try:
                return worker.run(request, events, cancelled)
            finally:
                self._give_back(worker)

    def _take(self) -> _Worker:
        with self._lock:
            self._idle = [w for w in self._idle if w.alive()]
            if self._idle:
                worker = self._idle.pop()
            else:
                taken = {w.slot for w in self._busy}
                worker = _Worker(self.name, min(set(range(len(taken) + 1)) - taken))
            self._busy.add(worker)
            return worker

    def _give_back(self, worker: _Worker) -> None:
        with self._lock:
            self._busy.discard(worker)
            # A call left half way (a callback raised) is still running in
            # there: that process is not reused.
            if worker.alive() and worker.settled:
                worker.idle_since = time.monotonic()
                self._idle.append(worker)
                timer = threading.Timer(IDLE_CLOSE_S + 1.0, self.close_idle)
                timer.daemon = True
                timer.start()
                return
        worker.close()

    def close_idle(self, older_than_s: float | None = None) -> None:
        limit = IDLE_CLOSE_S if older_than_s is None else older_than_s
        now = time.monotonic()
        with self._lock:
            stale = [w for w in self._idle if now - w.idle_since >= limit]
            self._idle = [w for w in self._idle if w not in stale]
        for worker in stale:
            worker.close()

    def kill_all(self) -> None:
        with self._lock:
            workers = [*self._idle, *self._busy]
            self._idle = []
        for worker in workers:
            if worker.alive():
                worker.proc.kill()

    def pids(self) -> list[int]:
        with self._lock:
            return [w.proc.pid for w in (*self._idle, *self._busy) if w.alive()]


_lanes = {name: _Lane(name, size) for name, size in LANES.items()}


def _charge(path: str) -> None:
    """Hold the job's memory in the service's gate, which the child's decode
    does not go through (common/memory_gate)."""
    from khensu_services.common.memory_gate import gate

    if gate.current_scope() is None:
        return
    try:
        import soundfile as sf
        info = sf.info(path)
        gate.charge(path, int(info.frames) * int(info.channels) * 4)
    except Exception:  # noqa: BLE001 - unreadable here: the call itself reports it
        return


def call(lane: str, fn: Callable[..., Any], *args: Any,
         events: dict[str, Callable[..., Any] | None] | None = None,
         cancel: tuple[str, Callable[[], bool] | None] | None = None,
         audio_path: str | None = None, **kwargs: Any) -> Any:
    """``fn(*args, **kwargs)`` in the lane's worker process; blocking.

    ``fn`` is a module-level function. ``events`` and ``cancel`` are passed to
    it under their names as ordinary callables, here or in the child.
    ``audio_path`` is the file whose decode the calling job is charged for.
    """
    here = {name: cb for name, cb in (events or {}).items() if cb is not None}
    cancel_name, cancelled = cancel if cancel is not None else ("", None)

    def in_process() -> Any:
        extra = dict(here)
        if cancelled is not None:
            extra[cancel_name] = cancelled
        return fn(*args, **kwargs, **extra)

    if not enabled():
        return in_process()
    request = {"fn": fn, "args": args, "kwargs": kwargs, "events": list(here),
               "cancel": cancel_name if cancelled is not None else ""}
    try:
        blob = pickle.dumps(request, protocol=pickle.HIGHEST_PROTOCOL)
    except Exception:  # noqa: BLE001 - a closure or a patched function: run it here
        _log.debug("not picklable, running in the service: %r", fn)
        return in_process()
    if audio_path:
        _charge(audio_path)
    try:
        return _lanes[lane].run(blob, here, cancelled)
    except _StartFailed as exc:
        _log.warning("no worker process (%s); running in the service", exc)
        return in_process()


def render_lane() -> str:
    """Batches and agents (the long-job pool) do not hold up a single fix."""
    return "render_long" if threading.current_thread().name.startswith("khensu-long") else "render"


def pids() -> dict[str, list[int]]:
    return {name: lane.pids() for name, lane in _lanes.items()}


def shutdown() -> None:
    """Service exit: the jobs are already marked interrupted."""
    for lane in _lanes.values():
        lane.kill_all()


# ---------------------------------------------------------------------------
# Child side
# ---------------------------------------------------------------------------
class _ForwardLogs(logging.Handler):
    def __init__(self, send: Callable[[Any], None]) -> None:
        super().__init__(logging.INFO)
        self._send = send

    def emit(self, record: logging.LogRecord) -> None:
        try:
            text = record.getMessage()
            if record.exc_info:
                text += "\n" + logging.Formatter().formatException(record.exc_info)
            self._send(("log", (record.name, record.levelno, text)))
        except Exception:  # noqa: BLE001 - logging never breaks the work
            pass


def _portable(exc: BaseException) -> BaseException:
    """``exc`` if the service can unpickle it, else its type and text."""
    try:
        pickle.loads(pickle.dumps(exc))  # noqa: S301 - the bytes just made
        return exc
    except Exception:  # noqa: BLE001
        return RuntimeError(f"{type(exc).__name__}: {exc}")


def _serve(inp: BinaryIO, out: BinaryIO) -> None:
    import traceback

    write_lock = threading.Lock()
    calls: queue.Queue[bytes] = queue.Queue()
    stop = threading.Event()

    def send(message: Any) -> None:
        with write_lock:
            _write(out, message)

    def listen() -> None:
        while True:
            try:
                kind, body = _read(inp)
            except Exception:  # noqa: BLE001 - the service is gone
                os._exit(0)
            if kind == "cancel":
                stop.set()
            else:
                stop.clear()
                calls.put(body)

    logging.getLogger().addHandler(_ForwardLogs(send))
    threading.Thread(target=listen, name="khensu-worker-listen", daemon=True).start()
    while True:
        blob = calls.get()
        try:
            request = pickle.loads(blob)  # noqa: S301 - from the service; imports the function
            extra: dict[str, Any] = {
                name: (lambda *a, _name=name: send(("event", (_name, a)))) for name in request["events"]}
            if request["cancel"]:
                extra[request["cancel"]] = stop.is_set
            result = request["fn"](*request["args"], **request["kwargs"], **extra)
            message: Any = ("result", result)
            pickle.dumps(message)
        except BaseException as exc:  # noqa: BLE001 - every outcome is the service's to judge
            message = ("error", (_portable(exc), traceback.format_exc()))
        send(message)


def main() -> None:
    # Anything a library prints must not land in the message stream.
    out = os.fdopen(os.dup(sys.stdout.fileno()), "wb")
    inp = os.fdopen(os.dup(sys.stdin.fileno()), "rb")
    devnull = os.open(os.devnull, os.O_RDWR)
    os.dup2(devnull, 0)
    os.dup2(devnull, 1)
    # Under its import name, so pickled classes are the same classes.
    importlib.import_module("khensu_services.common.worker_process")._serve(inp, out)


if __name__ == "__main__":
    main()
