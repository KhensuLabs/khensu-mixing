"""scripts/generate_release_notes.py: the notes the update notice shows."""
from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

import pytest

from khensu_services.updates.release_notes import GROUPS, summarise

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "generate_release_notes.py"
spec = importlib.util.spec_from_file_location("generate_release_notes", SCRIPT)
assert spec and spec.loader
notes = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = notes
spec.loader.exec_module(notes)

CHANGELOG = """# Changelog

## 1.0.9 - 2026-12-20 - a steadier engine

### UX / UI

- **Fix cards:** each fix shows its value before and after.

### ML models & analysis

- Separation runs in its own process.

## 1.0.8 - 2026-11-30 - the look

- Older.
"""
README = "<p><strong>A local-first mixing\nworkspace.</strong></p>"


def test_changelog_then_commits_under_the_notices_groups():
    out = notes.build_notes("1.0.9", CHANGELOG, README, [
        "feat(issues): each fix shows before and after value cards (AUD-UX-002)",   # the changelog says it
        "fix(plugin): the host no longer hangs on unload (AUD-PLUG-002)",
        "perf(service): results are ready sooner",
        "feat(daw): drive Reaper",
        "docs: refresh the manual", "feat(app): implement Phase 2 of the harness", "fix(ci): runner paths", "chore(deps): bump x", "refactor: split a file",
    ])
    assert out.startswith("A local-first mixing workspace.\n")
    assert "AUD-" not in out and "refresh" not in out and "runner" not in out and "Older" not in out
    assert out.count("before and after") == 1
    parsed = summarise(out)
    titles = [s["title"] for s in parsed["sections"]]
    assert titles == ["UX / UI", "ML models & analysis", "Plug-in & DAW", "Performance", "Bug fixes"]
    assert titles == [g for g in GROUPS if g in titles] and parsed["more"] == 0
    fixes = next(s for s in parsed["sections"] if s["title"] == "Bug fixes")
    assert fixes["items"] == [{"lead": "", "text": "The host no longer hangs on unload."}]


def test_a_version_without_a_section_is_an_error():
    with pytest.raises(SystemExit, match="2.0.0"):
        notes.build_notes("2.0.0", CHANGELOG, README, [])


def test_a_bullet_the_notice_would_cut_is_an_error():
    long = CHANGELOG.replace("Separation runs", "Separation " + "really " * 60 + "runs")
    with pytest.raises(SystemExit, match="too long"):
        notes.build_notes("1.0.9", long, README, [])


def test_previous_version_comes_from_the_changelog():
    assert notes.previous_version(CHANGELOG, "1.0.9") == "1.0.8"
    with pytest.raises(SystemExit):
        notes.previous_version(CHANGELOG, "1.0.8")
