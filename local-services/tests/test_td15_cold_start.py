"""TD-15: a deep job on a cold disk is not abandoned while its libraries load."""
from __future__ import annotations

import pathlib

from khensu_services.common import lifecycle


def test_prewarm_imports_each_module_and_survives_a_failure():
    seen: list[str] = []

    def fake_import(name: str):
        seen.append(name)
        if name == "bad":
            raise ImportError("boom")

    t = lifecycle.start_import_prewarm(("bad", "good"), delay_sec=0.0, import_fn=fake_import)
    t.join(timeout=5)
    assert not t.is_alive()
    assert t.daemon
    assert seen == ["bad", "good"]


def test_prewarm_covers_the_deep_analyzer_and_starts_from_launch_service():
    assert "khensu_services.analysis.advanced_analyzer" in lifecycle.PREWARM_MODULES
    launch = (pathlib.Path(__file__).resolve().parents[1] / "launch_service.py").read_text(encoding="utf-8")
    assert "lifecycle.start_import_prewarm()" in launch


def test_deep_job_reports_loading_analyzers_as_stage_zero():
    src = (pathlib.Path(__file__).resolve().parents[1] / "khensu_services" / "analysis"
           / "router_audio.py").read_text(encoding="utf-8")
    run = src[src.index("def _run():"):src.index("track_future(_analyze_futures")]
    assert 'cb("loading_analyzers", 0, total)' in run
    assert run.index('cb("loading_analyzers"') < run.index("compute_extended_result(")
