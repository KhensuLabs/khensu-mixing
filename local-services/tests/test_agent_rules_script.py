"""Tests for scripts/agent_rules.py: every rule flags its sample violation,
skips comments, and the allowlist ratchet reports paid-off exceptions."""
from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "agent_rules.py"

spec = importlib.util.spec_from_file_location("agent_rules", SCRIPT)
assert spec and spec.loader
rules = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = rules
spec.loader.exec_module(rules)


def _plant(tmp: Path, rule, line: str) -> str:
    root = rule.roots[0]
    if rule.globs == ("CMakeLists.txt",):
        rel = root
    else:
        ext = rule.globs[0].lstrip("*")
        rel = f"{root}/planted/Planted{ext}"
    path = tmp / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(line + "\n", encoding="utf-8")
    return rel


@pytest.mark.parametrize("rule", rules.RULES, ids=lambda r: r.rule_id)
def test_rule_flags_its_sample(tmp_path: Path, rule) -> None:
    rel = _plant(tmp_path, rule, rule.bad)
    assert rel in rules.violations(rule, tmp_path)


@pytest.mark.parametrize("rule", rules.RULES, ids=lambda r: r.rule_id)
def test_rule_skips_comments(tmp_path: Path, rule) -> None:
    marker = "#" if rule.globs[0] in ("*.py", "CMakeLists.txt") else "//"
    _plant(tmp_path, rule, f"{marker} {rule.bad}")
    assert rules.violations(rule, tmp_path) == {}


def test_stale_allowlist_entry_is_an_error(tmp_path: Path) -> None:
    errors: list[str] = []
    rules.check(errors, tmp_path)  # empty tree: every allowlist entry is stale
    assert any("no longer matches" in e for e in errors)


def test_unexpected_doc_is_an_error(tmp_path: Path) -> None:
    (tmp_path / "docs").mkdir()
    (tmp_path / "docs" / "2026-12-06-audit.md").write_text("x", encoding="utf-8")
    errors: list[str] = []
    rules.check(errors, tmp_path)
    assert any("six evergreen" in e for e in errors)


def test_repository_is_clean() -> None:
    errors: list[str] = []
    rules.check(errors)
    assert errors == []
