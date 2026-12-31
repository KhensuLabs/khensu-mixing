"""A GitHub release's notes as a short, structured list of changes.

The update notice shows, for every release newer than the running version,
what changed - grouped, in bullets, and brief. Release notes are Markdown
written for the release page: an optional opening paragraph, bullets (often
with a bold lead-in and wrapped lines), sometimes headings, and install
boilerplate at the end (SmartScreen, checksums, SBOMs). ``summarise`` keeps
the changes and drops the rest.

Pure text handling: nothing here opens a socket or a file.
"""
from __future__ import annotations

import re
from typing import Any

MAX_ITEMS = 40          # per release (the notice scrolls)
MAX_TEXT = 220          # per bullet
MAX_SUMMARY = 200
MAX_SECTIONS = 10

# The kinds of work a change is filed under, in the order the notice shows
# them. Notes without headings are grouped by ``group_for``;
# scripts/generate_release_notes.py writes new notes under the same headings.
GROUPS = ("New features", "UX / UI", "ML models & analysis", "Plug-in & DAW", "Performance",
          "Bug fixes", "Security & privacy", "Install & updates", "General")
# First match wins: the subject of a change is more telling than its verb, so
# "fixed"/"crash" come after the areas and only catch what names no area.
_GROUP_RULES: tuple[tuple[str, re.Pattern[str]], ...] = tuple((g, re.compile(p, re.I)) for g, p in (
    ("Install & updates", r"\b(installers?|updat(?:e|es|er) (?:check|notice|box|panel)|updates?:|licen[cs]e texts?|"
                          r"auto-?updat\w*|smartscreen|dependency updates?)"),
    ("Security & privacy", r"\b(security|privacy|credentials?|hostile|malicious|encrypt\w*|sha-?256|api keys?|tokens?)\b"),
    ("Performance", r"\b(faster|speed(?:s|ed)?(?: up)?|quicker|sooner|latency|performance|memory use|cold start)\b"),
    ("Plug-in & DAW", r"\b(plug-?ins?|vst3?|clap|ara2?|daws?|hosts?|fl studio|reaper|autopilot|mix hub|presets? and a/b)\b"),
    ("ML models & analysis", r"\b(models?|ml|ai|neural|demucs|clap model|whisper|transcri\w+|probes?|genre|stems?|"
                             r"separat\w+|analy[sz]\w+|findings?|resonances?|harshness|masking|loudness (?:targets?|history)|"
                             r"tempo|tuning|measured?|corpus|detect\w*|k-weighted)\b"),
    ("UX / UI", r"\b(ui|ux|look|screens?|panels?|cards?|dialogs?|buttons?|themes?|glass|layouts?|sidebar|charts?|"
                r"meters?|knobs?|timeline|waveform|spectro\w+|visuali[sz]\w+|drag|click|hover|tooltips?|keyboard|window)\b"),
    ("Bug fixes", r"\b(fix(?:e[sd])?|bugs?|crash\w*|no longer|deadlock|hang\w*|stall\w*|errors?|wrong\w*)\b"),
    ("New features", r"\b(new|adds?|added|now (?:has|shows|supports)|introduc\w+)\b"),
))


def group_for(text: str) -> str:
    """The kind of work (one of ``GROUPS``) a change is about, from its words."""
    for group, pattern in _GROUP_RULES:
        if pattern.search(text):
            return group
    return "General"


def _grouped(sections: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Bullets that sit under no heading, filed by kind of work. Headings the
    author wrote are kept, in their order; a group that already exists under
    that name takes the bullets."""
    out = [s for s in sections if s["title"]]
    loose = [i for s in sections if not s["title"] for i in s["items"]]
    for group in GROUPS:
        items = [i for i in loose if group_for(f"{i['lead']}: {i['text']}") == group]
        if not items:
            continue
        home = next((s for s in out if s["title"].lower() == group.lower()), None)
        if home is not None:
            home["items"].extend(items)
        else:
            out.append({"title": group, "items": items})
    return out

_HEADING = re.compile(r"^\s{0,3}(#{1,6})\s+(.*?)\s*#*\s*$")
_BULLET = re.compile(r"^(\s*)(?:[-*+]|\d{1,2}[.)])\s+(.*\S)\s*$")
_BOLD_LINE = re.compile(r"^\s*(?:\*\*|__)([^*_]{2,60}?)(?:\*\*|__):?\s*$")
_LEAD = re.compile(r"^(?:\*\*|__)(.{2,60}?)(?:\*\*|__)\s*[:.-]?\s*(.*)$", re.S)
_VERSION_HEADING = re.compile(r"^v?\d+\.\d+\.\d+\b")
_HEX_LINE = re.compile(r"^`?[0-9a-fA-F]{40,}\b")
# Paragraphs that are about getting the installer, not about what changed.
_BOILERPLATE = re.compile(
    r"^(?:\*\*|__)?(?:install|installation|download|downloads|checksums?|sboms?|sha-?256|verify)\b[^a-z]*:"
    r"|\bsmartscreen\b|\bsha256sums\b|\binstaller is unsigned\b|^full changelog\b|^sboms?\b",
    re.I)
_TYPOGRAPHY = str.maketrans({
    "‘": "'", "’": "'", "“": '"', "”": '"', "–": "-", "—": "-",
    "…": "...", " ": " ", "•": "-", "→": "->", "×": "x", "±": "+/-",
})


def _plain(text: str) -> str:
    """Markdown inline syntax removed, whitespace collapsed, typographic
    punctuation as ASCII (the desktop's fonts and width maths expect it)."""
    text = re.sub(r"!\[[^\]]*\]\([^)]*\)", "", text)                # images
    text = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", text)            # links -> their text
    text = re.sub(r"<[^>]{1,200}>", "", text)                       # html tags, autolinks
    text = re.sub(r"(\*\*|__)(.+?)\1", r"\2", text, flags=re.S)     # bold
    text = re.sub(r"(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])", r"\1", text, flags=re.S)  # *emphasis*
    text = text.replace("`", "")
    text = text.translate(_TYPOGRAPHY)
    return re.sub(r"\s+", " ", text).strip()


def _clip(text: str, limit: int) -> str:
    """At most ``limit`` characters, cut at a sentence end or a word."""
    if len(text) <= limit:
        return text
    head = text[:limit]
    stop = max(head.rfind(". "), head.rfind("; "), head.rfind(": "))
    if stop >= limit // 2:
        return head[:stop + 1].rstrip(";:")
    space = head.rfind(" ")
    return (head[:space] if space >= limit // 2 else head).rstrip(" ,;:-") + "..."


def _item(raw: str, limit: int) -> dict[str, str] | None:
    raw = raw.strip()
    if not raw or _BOILERPLATE.search(raw) or _HEX_LINE.match(raw):
        return None
    lead = ""
    m = _LEAD.match(raw)
    if m:
        lead, raw = _plain(m.group(1)).rstrip(".:"), m.group(2)
    text = _clip(_plain(raw), limit)
    if not text and not lead:
        return None
    if not text:                       # a bullet that was only a bold phrase
        lead, text = "", lead
    return {"lead": lead, "text": text}


def summarise(body: Any, max_text: int = MAX_TEXT) -> dict[str, Any]:
    """``{"summary", "sections": [{"title", "items": [{"lead", "text"}]}], "more"}``.

    ``summary`` is the opening paragraph, if the notes have one. Bullets under
    a heading (or a bold line of its own) form a section with that title;
    bullets under none are filed by kind of work (``GROUPS``). ``more`` counts
    the bullets left out by the ``MAX_ITEMS`` cap. Anything that is not text
    gives an empty result.
    """
    empty: dict[str, Any] = {"summary": "", "sections": [], "more": 0}
    if not isinstance(body, str) or not body.strip():
        return empty

    sections: list[dict[str, Any]] = []
    paragraphs: list[str] = []
    title = ""
    bullet: list[str] | None = None     # the lines of the bullet being read
    para: list[str] = []
    seen_bullet = False
    in_code = False

    def section() -> dict[str, Any]:
        if not sections or sections[-1]["title"] != title:
            sections.append({"title": title, "items": []})
        return sections[-1]

    def end_bullet() -> None:
        nonlocal bullet
        if bullet is not None:
            item = _item(" ".join(bullet), max_text)
            if item:
                section()["items"].append(item)
            bullet = None

    def end_para() -> None:
        nonlocal para
        if para:
            text = " ".join(para)
            if not seen_bullet and not sections and not _BOILERPLATE.search(text) and not _HEX_LINE.match(text):
                paragraphs.append(_plain(text))
            para = []

    for line in body.replace("\r\n", "\n").replace("\r", "\n").split("\n"):
        if line.lstrip().startswith("```"):
            in_code = not in_code
            end_bullet()
            end_para()
            continue
        if in_code:
            continue
        if not line.strip():
            end_bullet()
            end_para()
            continue
        heading = _HEADING.match(line)
        bold = _BOLD_LINE.match(line) if bullet is None and not para else None
        named = heading.group(2) if heading else bold.group(1) if bold else None
        if named is not None:
            end_bullet()
            end_para()
            text = _plain(named).rstrip(":")
            if _BOILERPLATE.search(text + ":"):
                title = "\0skip"       # everything under an "Install" heading is dropped
            elif heading and _VERSION_HEADING.match(text):
                title = ""             # "## 1.0.8 - the studio look" names the release, not a group
            else:
                title = _clip(text, 60)
            continue
        m = _BULLET.match(line)
        if m and (bullet is None or len(m.group(1)) < 2):
            end_bullet()
            end_para()
            seen_bullet = True
            bullet = [m.group(2)]
            continue
        if bullet is not None:
            # A wrapped line of the bullet; a nested bullet joins its parent.
            bullet.append(m.group(2) if m else line.strip())
            continue
        para.append(line.strip())
    end_bullet()
    end_para()

    kept: list[dict[str, Any]] = []
    total = shown = 0
    for sec in _grouped([s for s in sections if s["title"] != "\0skip" and s["items"]]):
        total += len(sec["items"])
        room = MAX_ITEMS - shown
        if room <= 0 or len(kept) >= MAX_SECTIONS:
            continue
        items = sec["items"][:room]
        shown += len(items)
        kept.append({"title": sec["title"], "items": items})
    if not kept and len(paragraphs) > 1:
        # Notes written as plain paragraphs: each one after the first is a change.
        items = [{"lead": "", "text": _clip(p, max_text)} for p in paragraphs[1:MAX_ITEMS + 1] if p]
        total = len(paragraphs) - 1
        shown = len(items)
        kept = _grouped([{"title": "", "items": items}]) if items else []
    summary = _clip(paragraphs[0], MAX_SUMMARY) if paragraphs else ""
    return {"summary": summary, "sections": kept, "more": max(0, total - shown)}
