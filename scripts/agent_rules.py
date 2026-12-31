"""Coding rules that used to live only as prose in the local CLAUDE.md, as code.

Each Rule names the files it applies to, the forbidden pattern, the files that
may still match (each with its reason), and a sample violation for the rule's
own self-test. ``check_doc_drift.py`` runs every rule; a failure message is the
rule's explanation, so the guidance reaches whoever breaks it.

The allowlists are a ratchet: an allowed file that no longer matches is itself
an error, so an exception is removed as soon as it is paid off and never quietly
outlives its reason. Entries marked "debt:" are pre-existing violations to fix,
not endorsements.

Run alone: python scripts/agent_rules.py
"""
from __future__ import annotations

import re
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

CPP = ("*.cpp", "*.h")
PY = ("*.py",)


@dataclass(frozen=True)
class Rule:
    rule_id: str
    roots: tuple[str, ...]            # repo-relative directories or files
    globs: tuple[str, ...]            # file-name patterns inside the roots
    pattern: str                      # regex matched per line (comments skipped)
    why: str                          # shown on failure
    bad: str                          # a line the rule must flag (self-test)
    allow: dict[str, str] = field(default_factory=dict)  # path -> reason
    allow_re: str = ""                # files allowed by role (no ratchet)
    skip_comments: bool = True

    def regex(self) -> re.Pattern[str]:
        return re.compile(self.pattern)


SVC = "local-services/khensu_services"
DESK = "desktop-app/Source"

RULES: tuple[Rule, ...] = (
    Rule(
        "ENG-1/appcontroller-include",
        (DESK, "plugin-copilot", "tests"), CPP,
        r'#include\s+"([^"]*/)?AppController\.h"',
        "Panels depend on the narrowest controller interface (IAppController / "
        "services/I*.h); only AppController*.cpp and MainWindow.cpp include AppController.h.",
        '#include "../../AppController.h"',
        allow_re=r"^desktop-app/Source/(AppController[^/]*\.cpp|MainWindow\.cpp|AppController\.h)$",
    ),
    Rule(
        "DESK/no-detached-threads",
        (DESK,), CPP,
        r"std::thread\s*(\w+\s*)?[({]|Thread::launch\s*\(",
        "No raw threads in desktop code: use controller_.runInBackground(job) or "
        "runLongInBackground(job), tagged with the session epoch.",
        "std::thread([this] { work(); }).detach();",
    ),
    Rule(
        "PERF-2/load-audio",
        (SVC,), PY,
        r"\blibrosa\.load\(",
        "Load user audio with analysis.context.load_audio(path, sr=None, mono=...) "
        "(process-wide decode cache); arrays are read-only, copy before changing in place.",
        "y, sr = librosa.load(path, sr=None)",
        allow={
            f"{SVC}/analysis/context.py": "implements the decode cache",
            f"{SVC}/analysis/learned/train.py": "offline training, not a request path",
            f"{SVC}/analysis/learned/real_artifact_corpus.py": "offline corpus build; offset/duration excerpt",
            f"{SVC}/analysis/learned/mood_tagger.py": "30 s offset excerpt that load_audio does not take",
            f"{SVC}/analysis/reference_scan.py": "m4a fallback excerpt with offset/duration",
        },
    ),
    Rule(
        "MEM/onset-envelope",
        (SVC,), PY,
        r"onset\.onset_strength\(\s*y=",
        "Whole-track onset_strength(y=...) costs ~1 GB; use dsp_metrics.onset_strength "
        "or pass onset_envelope=.",
        "env = librosa.onset.onset_strength(y=y, sr=sr)",
        allow={
            f"{SVC}/analysis/dsp_metrics.py": "the bounded implementation",
            f"{SVC}/analysis/take_alignment.py": "short takes with a custom n_fft",
        },
    ),
    Rule(
        "UI/no-sans-serif",
        (DESK, "shared-core", "plugin-copilot"), CPP,
        r'"Sans-Serif"',
        'The "Sans-Serif" placeholder renders UTF-8 as mojibake on some Windows setups; '
        "use KhensuTheme::uiFont()/bodyFont()/monoFont() or Palette::uiFont().",
        'juce::Font f(juce::FontOptions{"Sans-Serif", 14.0f, 0});',
    ),
    Rule(
        "MEM/gated-pools",
        (SVC,), PY,
        r"\bThreadPoolExecutor\(",
        "Create pools as common/memory_gate.GatedThreadPoolExecutor so jobs that load "
        "audio are charged against the RAM budget.",
        "pool = ThreadPoolExecutor(max_workers=2)",
        allow={
            f"{SVC}/copilot/llm_provider.py": "short provider probe, loads no audio",
        },
    ),
    Rule(
        "ERR/status-helpers",
        (SVC,), PY,
        r"\bHTTPException\(",
        "Raise service errors through common/errors.py helpers (require_file, "
        "invalid_input, conflict, forbidden_path, unavailable, ...) so each failure kind "
        "keeps one status code.",
        'raise HTTPException(status_code=400, detail="bad")',
        allow={
            f"{SVC}/common/errors.py": "defines the helpers",
            f"{SVC}/common/audio_limits.py": "decode-budget helpers (413/422)",
            f"{SVC}/common/local_paths.py": "path helper",
            f"{SVC}/server.py": "docstring mention only",
        },
    ),
    Rule(
        "UI/theme-listener-raii",
        (DESK,), CPP,
        r"\b(add|remove)ThemeListener\s*\(",
        "Hold a ThemeListener member (declared last) instead of add/removeThemeListener; "
        "a missed removal leaves a dangling this.",
        "KhensuTheme::addThemeListener(this);",
        allow={
            f"{DESK}/ui/shared/KhensuTheme.h": "defines ThemeListener",
            f"{DESK}/ui/shared/KhensuTheme.cpp": "defines ThemeListener",
        },
    ),
    Rule(
        "CON-1/issue-queue",
        (f"{DESK}/ui",), CPP,
        r"\b(recordActedOn|applyRecommendationChain)\s*\(",
        "Act on findings through controller_.issues() (Fix / Mark done / Dismiss / "
        "Reopen), not FeedbackManager::recordActedOn or applyRecommendationChain.",
        "controller_.renders().applyRecommendationChain(rec, cb);",
        allow={
            f"{DESK}/ui/Copilot/FeedbackDecoderPanel.cpp": "renders a feedback interpretation, not a finding",
        },
    ),
    Rule(
        "UI/no-accent-purple",
        (DESK, "plugin-copilot", "shared-core/src"), CPP,
        r"\baccentPurple",
        "accentPurple is deprecated: use accentBlue (category) or accentTeal (highlight).",
        "g.setColour(KhensuTheme::accentPurple);",
        allow={
            f"{DESK}/ui/shared/KhensuTheme.h": "keeps the token for source compatibility",
            f"{DESK}/ui/shared/KhensuTheme.cpp": "keeps the token for source compatibility",
            f"{DESK}/session/ReportBody.cpp": "exports the whole palette to the report schema",
        },
    ),
    Rule(
        "BLD-1/one-juce-copy",
        ("desktop-app/CMakeLists.txt", "shared-core/CMakeLists.txt"), ("CMakeLists.txt",),
        r"juce::juce_(?!recommended_)\w+",
        "Desktop-family targets get JUCE from KhensuJuceApp/KhensuJuceTest "
        "(cmake/KhensuJuce.cmake); linking juce:: modules compiles JUCE again.",
        "target_link_libraries(X PRIVATE juce::juce_gui_basics)",
    ),
    Rule(
        "ONLINE/hf-toggle",
        (SVC,), PY,
        r"\b(hf_hub_download|snapshot_download)\(",
        "Hugging Face fetches must check common/online.hf_downloads_allowed() first "
        "(HF_HUB_OFFLINE is read once at import). Files doing so are recognised automatically.",
        "p = hf_hub_download(repo_id=r, filename=f)",
        allow={
            f"{SVC}/analysis/artifacts/safe_weights.py": "gated by the caller's allow_download",
        },
    ),
)

# A file that matches ONLINE/hf-toggle but checks the toggle passes.
_FILE_LEVEL_EXEMPT = {"ONLINE/hf-toggle": re.compile(r"hf_downloads_allowed\s*\(")}

DOCS_ALLOWED = {"architecture.md", "frontend.md", "backend.md", "dsp-and-math.md",
                "ml-models.md", "manual.md"}


def _is_comment(line: str, path: Path) -> bool:
    s = line.lstrip()
    if path.suffix == ".py":
        return s.startswith("#")
    if path.name == "CMakeLists.txt":
        return s.startswith("#")
    return s.startswith(("//", "*", "/*"))


def _files(rule: Rule, root: Path) -> list[Path]:
    out: list[Path] = []
    for r in rule.roots:
        base = root / r
        if base.is_file():
            out.append(base)
            continue
        if not base.is_dir():
            continue
        for g in rule.globs:
            out.extend(p for p in base.rglob(g) if "__pycache__" not in p.parts)
    return sorted(set(out))


def violations(rule: Rule, root: Path = ROOT) -> dict[str, list[int]]:
    rx = rule.regex()
    exempt = _FILE_LEVEL_EXEMPT.get(rule.rule_id)
    found: dict[str, list[int]] = {}
    for path in _files(rule, root):
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        if exempt and exempt.search(text):
            continue
        lines = [n for n, line in enumerate(text.splitlines(), 1)
                 if rx.search(line) and not (rule.skip_comments and _is_comment(line, path))]
        if lines:
            found[path.relative_to(root).as_posix()] = lines
    return found


def check(errors: list[str], root: Path = ROOT) -> None:
    for rule in RULES:
        found = violations(rule, root)
        if rule.allow_re:
            role = re.compile(rule.allow_re)
            found = {k: v for k, v in found.items() if not role.search(k)}
        for rel, lines in found.items():
            if rel not in rule.allow:
                errors.append(f"{rel}:{lines[0]}: [{rule.rule_id}] {rule.why}")
        for rel in rule.allow:
            if rel not in found:
                errors.append(f"[{rule.rule_id}] allowlist entry {rel} no longer matches - "
                              "remove it from scripts/agent_rules.py.")
    docs = root / "docs"
    if docs.is_dir():
        extra = []
        # Ignored scratch files are fine, in a checkout: a folder inside one
        # (a test's tmp_path) would read as ignored whole.
        is_checkout = (root / ".git").exists()
        for p in sorted(docs.iterdir(), key=lambda x: x.name):
            if p.name in DOCS_ALLOWED:
                continue
            if is_checkout and subprocess.run(
                ["git", "check-ignore", "-q", f"docs/{p.name}"],
                cwd=root,
                check=False,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            ).returncode == 0:
                continue
            extra.append(p.name)
        if extra:
            errors.append(f"docs/ holds only the six evergreen files; unexpected: {extra}. "
                          "Record history in commit messages, not new docs.")
    # PanelCard subclasses that override resized() must call PanelCard::resized()
    # so the header '?' explainer button, shimmer skeleton, and finding row get bounds.
    ui_dir = root / "desktop-app" / "Source" / "ui"
    if ui_dir.is_dir():
        for hdr in sorted(ui_dir.rglob("*.h")):
            htxt = hdr.read_text(encoding="utf-8", errors="ignore")
            for m in re.finditer(r"class\s+(\w+)\s*(?:final\s*)?:\s*public\s+PanelCard\b", htxt):
                cls = m.group(1)
                cpp = hdr.with_suffix(".cpp")
                ctext = cpp.read_text(encoding="utf-8", errors="ignore") if cpp.exists() else ""
                rm = re.search(rf"void\s+{cls}::resized\s*\(\s*\)[^{{]*\{{", ctext)
                if rm:
                    start = rm.end()
                    body = ctext[start:start + 600]
                else:
                    rm_h = re.search(
                        rf"class\s+{cls}\b.*?void\s+resized\s*\(\s*\)\s*override\s*\{{([^}}]*)}}",
                        htxt,
                        re.DOTALL,
                    )
                    if not rm_h:
                        continue
                    body = rm_h.group(1)
                if "PanelCard::resized" not in body:
                    rel = hdr.relative_to(root).as_posix()
                    errors.append(
                        f"[panelcard-resized] {cls} ({rel}) overrides resized() without calling "
                        "PanelCard::resized() (breaks header '?' button, skeleton shimmer, and finding row)."
                    )


def main() -> int:
    errors: list[str] = []
    check(errors)
    for e in errors:
        print(f"  - {e}")
    print("agent rules: " + ("FAIL" if errors else f"OK ({len(RULES)} rules)"))
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
