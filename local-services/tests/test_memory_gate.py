"""common/memory_gate: admission by memory for pool jobs (2026-11-18)."""
from __future__ import annotations

import threading
import time

from khensu_services.common import memory_gate as mg

MB = 2**20


def _gate(budget_mb: float) -> mg.MemoryGate:
    return mg.MemoryGate(budget_bytes=int(budget_mb * MB), enabled=True)


def test_outside_a_pool_job_nothing_is_charged():
    g = _gate(1)
    g.charge("a", 100 * MB)            # the calling thread is not in a job
    assert g.stats()["in_use_bytes"] == 0


def test_a_job_is_charged_once_per_file_and_released_at_its_end():
    g = _gate(10_000)
    g.begin_job()
    g.charge("a", 10 * MB)
    g.charge("a", 10 * MB)             # the same audio again: no second charge
    assert g.stats()["in_use_bytes"] == int(10 * MB * mg.WEIGHT_PER_DECODED_BYTE)
    g.charge("a", 20 * MB)             # a larger load of it: only the difference
    assert g.stats()["in_use_bytes"] == int(20 * MB * mg.WEIGHT_PER_DECODED_BYTE)
    g.end_job()
    assert g.stats()["in_use_bytes"] == 0


def test_a_second_job_waits_until_the_first_releases():
    g = _gate(150)                     # room for one 100 MB charge (10 MB decoded)
    order: list[str] = []
    first_in = threading.Event()
    release_first = threading.Event()

    def first():
        g.begin_job()
        g.charge("a", 10 * MB)
        order.append("first in")
        first_in.set()
        release_first.wait(5)
        order.append("first out")
        g.end_job()

    def second():
        first_in.wait(5)
        g.begin_job()
        g.charge("b", 10 * MB)
        order.append("second in")
        g.end_job()

    t1, t2 = threading.Thread(target=first), threading.Thread(target=second)
    t1.start()
    t2.start()
    time.sleep(0.3)
    assert order == ["first in"]       # the second is waiting
    release_first.set()
    t1.join(5)
    t2.join(5)
    assert order == ["first in", "first out", "second in"]
    assert g.stats()["waits"] == 1 and g.stats()["in_use_bytes"] == 0


def test_a_job_already_holding_memory_never_waits():
    """No hold-and-wait: two jobs each holding a charge and each wanting more
    would otherwise deadlock."""
    g = _gate(150)
    g.begin_job()
    g.charge("a", 10 * MB)             # 100 MB of 150
    t0 = time.monotonic()
    g.charge("b", 10 * MB)             # over budget, but this job holds: no wait
    assert time.monotonic() - t0 < 0.5
    assert g.stats()["overcommits"] == 1
    g.end_job()
    assert g.stats()["in_use_bytes"] == 0


def test_a_job_bigger_than_the_budget_runs_when_nothing_else_does():
    g = _gate(50)
    g.begin_job()
    t0 = time.monotonic()
    g.charge("huge", 100 * MB)         # 1 GB charge, 50 MB budget, nothing running
    assert time.monotonic() - t0 < 0.5
    g.end_job()


def test_the_pool_wrapper_releases_even_when_the_job_raises(monkeypatch):
    g = _gate(10_000)
    monkeypatch.setattr(mg, "gate", g)
    pool = mg.GatedThreadPoolExecutor(max_workers=1)

    def job():
        g.charge("a", 10 * MB)
        raise RuntimeError("boom")

    fut = pool.submit(job)
    try:
        fut.result(5)
    except RuntimeError:
        pass
    pool.shutdown(wait=True)
    assert g.stats()["in_use_bytes"] == 0


def test_switched_off():
    g = mg.MemoryGate(budget_bytes=1, enabled=False)
    g.begin_job()
    g.charge("a", 100 * MB)
    assert g.stats()["in_use_bytes"] == 0
    g.end_job()


def test_a_stage_of_a_job_does_not_wait_for_audio_its_own_job_holds(monkeypatch):
    """The intake job holds the mix's charge while it waits for its stages,
    which read the same shared decode. On a small budget each stage used to
    wait MAX_WAIT_S for a release only its own waiting parent could make."""
    monkeypatch.setattr(mg, "gate", _gate(150))
    monkeypatch.setattr(mg, "MAX_WAIT_S", 3.0)
    jobs = mg.GatedThreadPoolExecutor(max_workers=1)
    stages = mg.GatedThreadPoolExecutor(max_workers=4)
    in_use: list[int] = []

    def stage():
        mg.gate.charge("mix", 10 * MB)
        in_use.append(mg.gate.stats()["in_use_bytes"])

    def job():
        mg.gate.charge("mix", 10 * MB)
        for f in [stages.submit(stage) for _ in range(5)]:
            f.result()
        return mg.gate.stats()["in_use_bytes"]

    t0 = time.monotonic()
    one_charge = int(10 * MB * mg.WEIGHT_PER_DECODED_BYTE)
    assert jobs.submit(job).result() == one_charge        # the parent still holds its own
    assert time.monotonic() - t0 < 1.0
    assert in_use == [one_charge] * 5                     # the same audio is counted once
    jobs.shutdown(wait=True)
    stages.shutdown(wait=True)
    assert mg.gate.stats()["in_use_bytes"] == 0 and mg.gate.stats()["waits"] == 0


def test_a_stage_that_loads_other_audio_is_charged_for_it_without_waiting(monkeypatch):
    """Holding through its parent counts as holding: no hold-and-wait."""
    monkeypatch.setattr(mg, "gate", _gate(150))
    monkeypatch.setattr(mg, "MAX_WAIT_S", 3.0)
    jobs = mg.GatedThreadPoolExecutor(max_workers=1)
    stages = mg.GatedThreadPoolExecutor(max_workers=1)

    def job():
        mg.gate.charge("mix", 10 * MB)
        return stages.submit(lambda: (mg.gate.charge("reference", 10 * MB),
                                      mg.gate.stats()["in_use_bytes"])[1]).result()

    t0 = time.monotonic()
    assert jobs.submit(job).result() == int(20 * MB * mg.WEIGHT_PER_DECODED_BYTE)
    assert time.monotonic() - t0 < 1.0
    jobs.shutdown(wait=True)
    stages.shutdown(wait=True)
    assert mg.gate.stats()["in_use_bytes"] == 0


def test_a_job_submitted_by_a_finished_job_is_admitted_like_any_other(monkeypatch):
    """Only a parent that still holds its charge lends it: work that outlives
    the submitting job must be charged itself."""
    monkeypatch.setattr(mg, "gate", _gate(10_000))
    pool = mg.GatedThreadPoolExecutor(max_workers=1)
    release = threading.Event()

    def late():
        release.wait(5)
        mg.gate.charge("mix", 10 * MB)
        return mg.gate.stats()["in_use_bytes"]

    other = mg.GatedThreadPoolExecutor(max_workers=1)

    def parent():
        mg.gate.charge("mix", 10 * MB)
        return other.submit(late)

    child = pool.submit(parent).result()
    pool.shutdown(wait=True)                              # the parent has released
    release.set()
    assert child.result() == int(10 * MB * mg.WEIGHT_PER_DECODED_BYTE)
    other.shutdown(wait=True)
    assert mg.gate.stats()["in_use_bytes"] == 0


def test_a_task_label_unwraps_partials_only():
    """Anything with a ``.func`` used to be followed: a MagicMock has one at
    every level, so a mocked analyzer never ran."""
    import functools
    from unittest.mock import MagicMock

    def scan():
        return 7

    assert mg._task_name(functools.partial(functools.partial(scan))).endswith("scan")
    pool = mg.GatedThreadPoolExecutor(max_workers=1)
    assert pool.submit(MagicMock(return_value=7)).result(timeout=10) == 7
    pool.shutdown(wait=True)
