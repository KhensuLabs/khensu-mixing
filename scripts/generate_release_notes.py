"""Write a release's notes, grouped by kind of work, for GitHub and the app.

The app's update notice shows the body of each newer GitHub release. The
public repository only receives snapshots, so it has no useful commit history:
the notes have to bring that with them. They are made from

* the version's section in CHANGELOG.md (its bullets come first);
* the ``feat`` / ``fix`` / ``perf`` commits since the previous version, when
  no changelog bullet already says the same;
* the README's one-line description, when the changelog section has no
  opening paragraph of its own.

Headings are ``release_notes.GROUPS``, the groups the notice uses.

    python scripts/generate_release_notes.py 1.0.9 --out notes.md
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "local-services"))

from khensu_services.updates.release_notes import GROUPS, group_for, summarise  # noqa: E402

_COMMIT = re.compile(r"^(feat|fix|perf)(?:\(([^)]*)\))?!?:\s*(.+)$")
_TICKETS = re.compile(r"\s*\((?:[A-Z]{2,}[A-Z0-9-]*-?\d+[^)]*)\)\s*$")
# Work a user of the app never sees.
_INTERNAL_SCOPES = {"ci", "docs", "test", "tests", "build", "lint", "diagnostics", "audit", "i18n", "deps", "packaging"}
# ... and commits that describe the work, not the result.
_INTERNAL_WORDS = re.compile(r"\b(phase \d|audit findings?|todo|docs|harness|tests?|runner|trace|agent_rules|wip|"
                             r"refactor\w*|khensu\w*tests|unread|stale|td-\d+|import budget|[a-z_]+::\w+)\b", re.I)
_SCOPE_GROUPS = {"ui": "UX / UI", "onboarding": "UX / UI", "plugin": "Plug-in & DAW", "daw": "Plug-in & DAW",
                 "midi": "Plug-in & DAW", "updates": "Install & updates", "security": "Security & privacy"}
_WORD = re.compile(r"[a-z0-9]{4,}")
_OVERLAP = 0.5


def changelog_section(text: str, version: str) -> tuple[str, str]:
    """``(tagline, body)`` of ``## <version> - <date> - <tagline>``."""
    text = text.replace("\r\n", "\n")
    m = re.search(rf"^## {re.escape(version)}\b([^\n]*)\n(.*?)(?=^## \d|\Z)", text, re.M | re.S)
    if not m:
        raise SystemExit(f"CHANGELOG.md has no section for {version}")
    parts = [p.strip() for p in m.group(1).split(" - ") if p.strip()]
    return (parts[-1] if len(parts) > 1 else ""), m.group(2).strip()


def readme_description(text: str) -> str:
    """The README's bold one-liner under the title."""
    m = re.search(r"<strong>(.+?)</strong>", text, re.S)
    return " ".join(m.group(1).split()) if m else ""


def commit_item(subject: str) -> tuple[str, str] | None:
    """``(group, text)`` for a commit a user would notice, else None."""
    m = _COMMIT.match(subject.strip())
    if not m:
        return None
    kind, scope, text = m.group(1), (m.group(2) or "").lower(), _TICKETS.sub("", m.group(3)).strip()
    if scope in _INTERNAL_SCOPES or not text or _INTERNAL_WORDS.search(text):
        return None
    if kind == "perf":
        group = "Performance"
    elif kind == "fix":
        group = "Bug fixes"
    else:
        group = _SCOPE_GROUPS.get(scope) or group_for(text)
        if group in ("General", "Bug fixes"):
            group = "New features"
    return group, text[0].upper() + text[1:] + ("" if text.endswith(".") else ".")


def _words(text: str) -> set[str]:
    return set(_WORD.findall(text.lower()))


def _already_said(text: str, said: list[set[str]]) -> bool:
    words = _words(text)
    return bool(words) and any(len(words & other) / len(words) >= _OVERLAP for other in said)


def build_notes(version: str, changelog: str, readme: str, commits: list[str]) -> str:
    _, body = changelog_section(changelog, version)
    parsed = summarise(body)
    if parsed["more"]:
        raise SystemExit(f"the {version} changelog section has more bullets than the app shows")
    whole = summarise(body, max_text=10_000)
    cut = [i["text"] for s, w in zip(parsed["sections"], whole["sections"], strict=True)
           for i, full in zip(s["items"], w["items"], strict=True) if i != full]
    if cut:
        raise SystemExit("too long for the update notice, shorten in CHANGELOG.md:\n  " + "\n  ".join(cut))
    groups: dict[str, list[str]] = {}
    said: list[set[str]] = []
    for section in parsed["sections"]:
        for item in section["items"]:
            lead = f"**{item['lead']}:** " if item["lead"] else ""
            groups.setdefault(section["title"], []).append(lead + item["text"])
            said.append(_words(item["lead"] + " " + item["text"]))
    for subject in commits:
        found = commit_item(subject)
        if found is None or _already_said(found[1], said):
            continue
        groups.setdefault(found[0], []).append(found[1])
        said.append(_words(found[1]))

    order = {g: i for i, g in enumerate(GROUPS)}
    lines = [parsed["summary"] or readme_description(readme), ""]
    for title in sorted(groups, key=lambda t: order.get(t, len(order))):
        lines += [f"### {title}", "", *(f"- {text}" for text in groups[title]), ""]
    return "\n".join(lines).strip() + "\n"


def previous_version(changelog: str, version: str) -> str:
    versions = re.findall(r"^## (\d+\.\d+\.\d+)\b", changelog, re.M)
    later = versions[versions.index(version) + 1:] if version in versions else []
    if not later:
        raise SystemExit(f"no version before {version} in CHANGELOG.md; pass --since")
    return later[0]


def _git(*args: str) -> str:
    return subprocess.run(["git", *args], cwd=ROOT, check=True, capture_output=True, encoding="utf-8").stdout


def release_commit(version: str) -> str:
    """The newest commit that set the project to ``version`` (not every release is tagged here)."""
    found = _git("log", "--format=%H", f"-Sproject(KhensuMixingSuite VERSION {version}", "--", "CMakeLists.txt").split()
    if not found:
        raise SystemExit(f"cannot find the commit that released {version}; pass --since")
    return found[-1]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("version")
    ap.add_argument("--since", help="commit or tag of the previous release (default: found from CMakeLists.txt)")
    ap.add_argument("--out", type=Path, help="file to write (default: standard output)")
    args = ap.parse_args()
    changelog = (ROOT / "CHANGELOG.md").read_text(encoding="utf-8").replace("\r\n", "\n")
    since = args.since or release_commit(previous_version(changelog, args.version))
    commits = _git("log", "--no-merges", "--format=%s", f"{since}..HEAD").splitlines()
    notes = build_notes(args.version, changelog, (ROOT / "README.md").read_text(encoding="utf-8"), commits)
    if args.out:
        args.out.write_text(notes, encoding="utf-8", newline="\n")
        print(f"wrote {args.out} ({len(commits)} commits since {since[:8]})")
    else:
        sys.stdout.buffer.write(notes.encode("utf-8"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
