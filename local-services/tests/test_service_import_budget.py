"""PERF-4: the service's start-up import must not pull in the heavy ML stacks.

`server.py` imported torch at start-up only to cap its threads - ~1.4 s of a
3.5 s import, plus hundreds of MB resident, on every launch. The cap now runs
where torch is first used (common/torch_runtime.ensure_threads). This guards
the import graph rather than a wall-clock time, which would flake on a busy
machine: any of these at start-up is a regression.
"""
import json
import os
import subprocess
import sys

import pytest

HEAVY = ["torch", "torchaudio", "tensorflow", "basic_pitch", "demucs", "onnxruntime", "transformers",
         "sklearn", "numba", "faster_whisper", "audioseal", "wavmark",
         "scipy.signal", "scipy.stats", "reportlab"]
# KHENSU_IMPORT_BUDGET_SEC raises it on a shared CI runner (Nightly's 3.13
# job measured 1.66 s with every core busy); the local gate stays at 1.5 s.
IMPORT_BUDGET_SEC = float(os.environ.get("KHENSU_IMPORT_BUDGET_SEC", "1.5"))


def test_server_import_leaves_heavy_ml_stacks_unloaded():
    probe = (
        "import json, sys\n"
        "import khensu_services.server\n"
        f"print(json.dumps(sorted(m for m in {HEAVY!r} if m in sys.modules)))\n"
    )
    out = subprocess.run([sys.executable, "-c", probe], capture_output=True, text=True, timeout=120, check=True)
    loaded = json.loads(out.stdout.strip().splitlines()[-1])
    assert loaded == [], f"imported at service start-up: {loaded}"


#: OA-NOTE (2026-11-30): on a slow or busy machine the absolute budget measures
#: the machine. The service's import stays ~2.4x the bare third-party stack it
#: stands on (1.35 s vs ~0.55 s when the budget was set; 2.2 s vs 0.9 s on
#: 2026-11-30 with nothing heavy imported), and torch at start-up alone took it
#: past 4x. So the import also passes within this multiple of that baseline,
#: measured in the same run.
BASELINE_MULTIPLE = 3.0


def _import_seconds(module: str) -> float:
    probe = f"import time; t = time.perf_counter(); import {module}; print(time.perf_counter() - t)"
    out = subprocess.run([sys.executable, "-c", probe], capture_output=True, text=True, timeout=120, check=True)
    return float(out.stdout.strip().splitlines()[-1])


def _fits(server: float, baseline: float) -> bool:
    return server <= IMPORT_BUDGET_SEC or server <= BASELINE_MULTIPLE * baseline


def _interleaved_minimums(runs: int = 3) -> tuple[float, float]:
    """Best-of-`runs` import times of the server and of its baseline stack.

    One untimed import first writes the bytecode (the self-hosted runner's
    checkout is fresh every run), then the two are timed alternately, so a
    burst of load from a build or the other pytest workers slows both. Timed
    one after the other, the server once measured 10.24 s under load and its
    baseline 0.66 s after the load had gone (2026-12-03). It stops at the
    first pair that fits: on a loaded runner eight imports took over the
    300 s test limit, which kills the xdist worker (2026-12-18).
    """
    _import_seconds("khensu_services.server")
    server, baseline = [], []
    for _ in range(runs):
        baseline.append(_import_seconds("fastapi, pydantic, numpy"))
        server.append(_import_seconds("khensu_services.server"))
        if _fits(min(server), min(baseline)):
            break
    return min(server), min(baseline)


@pytest.mark.timeout(1000)  # up to eight imports of at most 120 s each
def test_server_import_fits_the_start_up_budget():
    server, baseline = _interleaved_minimums()
    assert _fits(server, baseline), (
        f"import khensu_services.server took {server:.2f} s: over the {IMPORT_BUDGET_SEC} s budget and "
        f"{server / baseline:.1f}x the {baseline:.2f} s fastapi + pydantic + numpy baseline (limit {BASELINE_MULTIPLE}x)")


def test_torch_thread_cap_is_bounded_and_idempotent(monkeypatch):
    from khensu_services.common import torch_runtime

    for cores, expected in [(None, 2), (1, 1), (4, 2), (6, 4), (64, 4)]:
        monkeypatch.setattr(torch_runtime.os, "cpu_count", lambda c=cores: c)
        assert torch_runtime.thread_cap() == expected
    first = torch_runtime.ensure_threads()
    assert torch_runtime.ensure_threads() == first  # a second call changes nothing
