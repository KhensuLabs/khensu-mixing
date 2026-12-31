"""Build static HTTPS files for Khensu's shared reference-profile index.

Usage:
    python scripts/build_reference_profile_index.py exports/ public/profiles/ \
        --base-url https://example.org/khensu/profiles/

Input files are normal exports from /references/profiles/export. Output bundles
contain validated profile numbers only; optional free-text notes and timestamps
are removed before publishing.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path
from urllib.parse import quote, urlsplit

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "local-services"))

from khensu_services.collab import reference_profiles as rp


def _base_url(value: str) -> str:
    parsed = urlsplit(value)
    if parsed.scheme != "https" or not parsed.netloc or parsed.query or parsed.fragment:
        raise ValueError("--base-url must be an https URL without a query or fragment")
    return value.rstrip("/") + "/"


def build_index(exports_dir: Path, output_dir: Path, base_url: str) -> dict:
    base_url = _base_url(base_url)
    inputs = sorted(exports_dir.glob("*.json"))
    if not inputs:
        raise ValueError(f"no exported profile JSON files found in {exports_dir}")

    # Build every bundle before writing any: a run that fails (too many
    # bundles, nothing publishable) leaves the output folder untouched.
    bundles: list[tuple[str, bytes]] = []
    entries: list[dict] = []
    seen: set[str] = set()
    for source in inputs:
        profiles = rp.parse_profile_file(source.read_bytes())
        # Publish only explicitly shareable fields. Free-text notes can contain
        # private details, so omit notes and timestamps from the hosted bundle.
        clean = [{"name": p["name"], "genre": p["genre"], "metrics": p["metrics"],
                  "profile_sha256": rp.profile_hash(p)} for p in profiles]
        if not clean:
            continue
        bundle = {"format": rp.FILE_FORMAT, "version": rp.FORMAT_VERSION,
                  "profiles": clean, "sha256": rp.profiles_sha256(clean)}
        payload = (json.dumps(bundle, indent=1, ensure_ascii=True) + "\n").encode("utf-8")
        digest = hashlib.sha256(payload).hexdigest()
        if digest in seen:
            continue
        seen.add(digest)
        if len(entries) >= rp.MAX_INDEX_ENTRIES:
            raise ValueError(f"index holds at most {rp.MAX_INDEX_ENTRIES} profile bundles")
        stem = re.sub(r"[^a-z0-9]+", "-", source.stem.lower()).strip("-")[:40] or "profiles"
        filename = f"{stem}-{digest[:12]}.json"
        bundles.append((filename, payload))
        entry = {"name": source.stem[:80], "url": base_url + quote(filename),
                 "sha256": digest, "count": len(clean)}
        genres = sorted({p["genre"] for p in clean if p["genre"]})
        if len(genres) == 1:
            entry["genre"] = genres[0]
        entries.append(entry)

    if not entries:
        raise ValueError("no publishable profiles found")
    output_dir.mkdir(parents=True, exist_ok=True)
    for filename, payload in bundles:
        (output_dir / filename).write_bytes(payload)
    index = {"format": rp.INDEX_FORMAT, "version": rp.FORMAT_VERSION, "entries": entries}
    (output_dir / "index.json").write_text(json.dumps(index, indent=1) + "\n", encoding="utf-8")
    return index


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exports_dir", type=Path, help="folder of exported profile JSON files")
    parser.add_argument("output_dir", type=Path, help="static hosting output folder")
    parser.add_argument("--base-url", required=True, help="public HTTPS URL for output_dir")
    args = parser.parse_args()
    try:
        index = build_index(args.exports_dir, args.output_dir, args.base_url)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print(f"wrote {len(index['entries'])} profile bundles and {args.output_dir / 'index.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
