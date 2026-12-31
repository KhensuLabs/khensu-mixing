#!/usr/bin/env python3
"""Generate a CycloneDX 1.5 SBOM for the suite (CE-ENG-2).

Components come from two places:
- every package in ``local-services/uv.lock`` (name, version, the sdist/wheel
  hashes it pins), as ``pkg:pypi`` purls;
- every ``FetchContent_Declare`` in ``cmake/*.cmake`` and the component
  ``CMakeLists.txt`` files (repository + pinned tag/commit, with ``${VAR}``
  references resolved from the file's ``set()`` calls), as ``pkg:github``
  purls when the repository is on GitHub, with the reviewed commit from
  ``khensu_verify_pin`` and the SPDX licence;
- (LOW-25) the libraries those checkouts carry inside them, which a
  FetchContent scan cannot see: what JUCE 8.0.14 compiles in (VST3 SDK, zlib,
  libpng, jpeglib, FLAC, Ogg Vorbis, HarfBuzz, SheenBidi, GLEW) and the CLAP
  submodules, hand-maintained in ``BUNDLED`` beside THIRD_PARTY_NOTICES.md.

Test-only components (Catch2) carry ``scope: excluded``.

A second SBOM, ``khensu-copilot.cdx.json``, lists only what is compiled into
the plugin binaries (VST3 / CLAP / ARA / AU). With ``--deps-dir`` (default:
``build/_deps`` when it exists) each checkout's resolved ``git rev-parse
HEAD`` and its submodules' commits are recorded too, so the SBOM describes
the build, not only the pins.

Stdlib only, deterministic output (sorted components, no timestamp unless
``--timestamp``), so the committed or released SBOM diffs cleanly.

    python scripts/generate_sbom.py --out .build-artifacts/sbom/khensu.cdx.json
    # also writes .build-artifacts/sbom/khensu-copilot.cdx.json (--plugin-out)
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import uuid
from datetime import datetime, timezone
from pathlib import Path

import tomllib

ROOT = Path(__file__).resolve().parent.parent
CMAKE_SOURCES = ("cmake", "CMakeLists.txt", "shared-core/CMakeLists.txt",
                 "desktop-app/CMakeLists.txt", "plugin-copilot/CMakeLists.txt",
                 "tests/CMakeLists.txt")

_DECLARE_RE = re.compile(r"FetchContent_Declare\s*\((.*?)\)", re.DOTALL | re.IGNORECASE)
_SET_RE = re.compile(r'\bset\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s+"([^"]*)"', re.IGNORECASE)
_PIN_RE = re.compile(r"khensu_verify_pin\s*\(\s*(\S+)\s+\S+\s+([0-9a-f]{40})\s*\)", re.IGNORECASE)
_VAR_RE = re.compile(r"\$\{([A-Za-z_][A-Za-z0-9_]*)\}")

# SPDX licence of each FetchContent dependency (by lower-cased declare name).
CMAKE_LICENSES = {
    "juce": "AGPL-3.0-only",
    "sqlitecpp": "MIT",
    "catch2": "BSL-1.0",
    "ara_sdk": "Apache-2.0",
    "clap_juce_extensions": "MIT",
}
# Build / test-only FetchContent dependencies: nothing of them ships.
CMAKE_EXCLUDED = {"catch2"}
# What is compiled into the plugin binaries (by lower-cased declare name).
PLUGIN_CMAKE = {"juce", "sqlitecpp", "ara_sdk", "clap_juce_extensions"}

# Libraries that ship INSIDE a FetchContent checkout and are compiled with it
# (keep in step with THIRD_PARTY_NOTICES.md and packaging/licenses/).
# "parent" is the declare name; "plugin" says whether the plugins compile it.
BUNDLED = (
    {"name": "VST3 SDK", "version": "3.8.0", "license": "MIT", "parent": "juce", "plugin": True,
     "purl": "pkg:github/steinbergmedia/vst3sdk@v3.8.0"},
    {"name": "zlib", "version": "1.3.1", "license": "Zlib", "parent": "juce", "plugin": True,
     "purl": "pkg:github/madler/zlib@v1.3.1"},
    {"name": "libpng", "version": "1.6.37", "license": "libpng-2.0", "parent": "juce", "plugin": True,
     "purl": "pkg:github/pnggroup/libpng@v1.6.37"},
    {"name": "jpeglib (IJG)", "version": "9f", "license": "IJG", "parent": "juce", "plugin": True},
    {"name": "FLAC", "version": "1.4.3", "license": "BSD-3-Clause", "parent": "juce", "plugin": True,
     "purl": "pkg:github/xiph/flac@1.4.3"},
    {"name": "libvorbis", "version": "1.3.7", "license": "BSD-3-Clause", "parent": "juce", "plugin": True,
     "purl": "pkg:github/xiph/vorbis@v1.3.7"},
    {"name": "libogg", "version": "bundled-with-juce-8.0.14", "license": "BSD-3-Clause", "parent": "juce",
     "plugin": True},
    {"name": "HarfBuzz", "version": "10.1.0", "license": "MIT-Modern-Variant", "parent": "juce", "plugin": True,
     "purl": "pkg:github/harfbuzz/harfbuzz@10.1.0"},
    {"name": "SheenBidi", "version": "bundled-with-juce-8.0.14", "license": "Apache-2.0", "parent": "juce",
     "plugin": True},
    {"name": "GLEW / Mesa / Khronos headers", "version": "bundled-with-juce-8.0.14",
     "license": "BSD-3-Clause AND MIT", "parent": "juce", "plugin": False},
    {"name": "AudioUnitSDK", "version": "bundled-with-juce-8.0.14", "license": "Apache-2.0", "parent": "juce",
     "plugin": True, "note": "macOS AU plugin only"},
    {"name": "SQLite", "version": "3.43.0", "license": "blessing", "parent": "sqlitecpp", "plugin": True},
    {"name": "CLAP", "version": "1.2.7", "license": "MIT", "parent": "clap_juce_extensions", "plugin": True,
     "purl": "pkg:github/free-audio/clap@1.2.7", "commit": "29ffcc273be7c7c651f6c9953b99e69700e2387a",
     "submodule": "clap-libs/clap"},
    {"name": "clap-helpers", "version": "a61bcdf0ecc2c8db1e80bfe8bf9cb7e8d9fd2bbc", "license": "MIT",
     "parent": "clap_juce_extensions", "plugin": True,
     "purl": "pkg:github/free-audio/clap-helpers@a61bcdf0ecc2c8db1e80bfe8bf9cb7e8d9fd2bbc",
     "commit": "a61bcdf0ecc2c8db1e80bfe8bf9cb7e8d9fd2bbc", "submodule": "clap-libs/clap-helpers"},
)


def _product_version(root: Path) -> str:
    header = root / "shared-core/include/khensu/common/Version.h"
    if header.exists():
        m = re.search(r'"(\d+\.\d+\.\d+)"', header.read_text(encoding="utf-8"))
        if m:
            return m.group(1)
    return "0.0.0"


def python_components(lock_path: Path) -> list[dict]:
    data = tomllib.loads(lock_path.read_text(encoding="utf-8"))
    out: list[dict] = []
    for pkg in data.get("package", []):
        name, version = pkg.get("name"), pkg.get("version")
        if not name or not version:
            continue
        source = pkg.get("source", {})
        if "editable" in source or "virtual" in source:
            continue  # the project itself
        comp = {
            "type": "library",
            "bom-ref": f"pypi:{name}@{version}",
            "name": name,
            "version": version,
            "purl": f"pkg:pypi/{name.lower()}@{version}",
        }
        hashes = []
        for art in ([pkg["sdist"]] if "sdist" in pkg else []) + pkg.get("wheels", []):
            h = art.get("hash", "")
            if h.startswith("sha256:"):
                hashes.append(h.split(":", 1)[1])
        if hashes:
            # One hash per component keeps the file small; all artifacts of
            # a release share a version, and the hashed requirement exports
            # carry the full set.
            comp["hashes"] = [{"alg": "SHA-256", "content": min(hashes)}]
        out.append(comp)
    return out


def _cmake_files(root: Path) -> list[Path]:
    files: list[Path] = []
    for rel in CMAKE_SOURCES:
        p = root / rel
        if p.is_dir():
            files.extend(sorted(p.glob("*.cmake")))
        elif p.exists():
            files.append(p)
    return files


def _resolve(value: str, variables: dict[str, str]) -> str:
    """Expands ``${VAR}`` from the file's own ``set()`` calls (one level is
    all the Fetch*.cmake files use); an unknown variable stays as written."""
    return _VAR_RE.sub(lambda m: variables.get(m.group(1), m.group(0)), value)


def _purl_version(version: str) -> str:
    # A purl version is percent-encoded: "releases/2.3.0" -> "releases%2F2.3.0".
    return version.replace("%", "%25").replace("/", "%2F")


def _license(spdx: str) -> list[dict]:
    if " AND " in spdx or " OR " in spdx:
        return [{"expression": spdx}]
    return [{"license": {"id": spdx}}]


def cmake_components(root: Path) -> list[dict]:
    out: dict[str, dict] = {}
    pins: dict[str, str] = {}
    for path in _cmake_files(root):
        text = re.sub(r"#[^\n]*", "", path.read_text(encoding="utf-8"))
        variables = {m.group(1): m.group(2) for m in _SET_RE.finditer(text)}
        for m in _PIN_RE.finditer(text):
            pins[m.group(1).lower()] = m.group(2)
        for block in _DECLARE_RE.findall(text):
            tokens = block.split()
            if not tokens:
                continue
            name = tokens[0]
            fields = {}
            for key in ("GIT_REPOSITORY", "GIT_TAG", "URL", "URL_HASH"):
                if key in tokens:
                    i = tokens.index(key)
                    if i + 1 < len(tokens):
                        fields[key] = _resolve(tokens[i + 1].strip('"'), variables)
            repo = fields.get("GIT_REPOSITORY") or fields.get("URL", "")
            version = fields.get("GIT_TAG", "")
            if "${" in version:
                version = ""  # a variable this file does not set: not pinned here
            comp = {"type": "library", "bom-ref": f"cmake:{name}", "name": name,
                    "version": version or "unpinned"}
            m = re.match(r"https://github\.com/([^/]+)/([^/]+?)(?:\.git)?/?$", repo)
            if m and version:
                comp["purl"] = f"pkg:github/{m.group(1)}/{m.group(2)}@{_purl_version(version)}"
            if repo:
                comp["externalReferences"] = [{"type": "vcs", "url": repo}]
            spdx = CMAKE_LICENSES.get(name.lower())
            if spdx:
                comp["licenses"] = _license(spdx)
            if name.lower() in CMAKE_EXCLUDED:
                comp["scope"] = "excluded"
            out[name] = comp
    # The reviewed commit each tag must resolve to (cmake/VerifyPin.cmake);
    # khensu_verify_pin names (JUCE, ARA_SDK, ...) match the declare names
    # case-insensitively. A dependency declared by commit is its own pin.
    for name, comp in out.items():
        sha = pins.get(name.lower())
        if sha is None and re.fullmatch(r"[0-9a-f]{40}", comp["version"]):
            sha = comp["version"]
        if sha:
            comp["properties"] = [{"name": "khensu:pinned-commit", "value": sha}]
    return [out[k] for k in sorted(out)]


def bundled_components(*, plugin_only: bool = False) -> list[dict]:
    """LOW-25: the libraries compiled from inside the FetchContent checkouts."""
    out: list[dict] = []
    for b in BUNDLED:
        if plugin_only and not b["plugin"]:
            continue
        slug = re.sub(r"[^a-z0-9]+", "-", b["name"].lower()).strip("-")
        comp: dict = {"type": "library", "bom-ref": f"bundled:{b['parent']}:{slug}", "name": b["name"],
                      "version": b["version"], "licenses": _license(b["license"])}
        if "purl" in b:
            comp["purl"] = b["purl"]
        props = [{"name": "khensu:bundled-in", "value": b["parent"]}]
        if "commit" in b:
            props.append({"name": "khensu:pinned-commit", "value": b["commit"]})
        if "note" in b:
            props.append({"name": "khensu:note", "value": b["note"]})
        comp["properties"] = props
        out.append(comp)
    return out


def _git(args: list[str], cwd: Path) -> str | None:
    try:
        r = subprocess.run(["git", "-C", str(cwd), *args], capture_output=True, text=True, timeout=30, check=False)
    except (OSError, subprocess.SubprocessError):
        return None
    return r.stdout.strip() if r.returncode == 0 else None


def resolve_checkouts(components: list[dict], deps_dir: Path) -> None:
    """Records the commit each ``<name>-src`` checkout in ``deps_dir`` is
    really at (and its submodules'), beside the pin. Leaves a component alone
    when its checkout is absent or git is unavailable."""
    sources: dict[str, Path] = {}
    for comp in components:
        ref = comp["bom-ref"]
        if not ref.startswith("cmake:"):
            continue
        name = ref.split(":", 1)[1].lower()
        src = deps_dir / f"{name}-src"
        head = _git(["rev-parse", "HEAD"], src) if src.is_dir() else None
        if head:
            comp.setdefault("properties", []).append({"name": "khensu:resolved-commit", "value": head})
            sources[name] = src
    for comp in components:
        props = {p["name"]: p["value"] for p in comp.get("properties", [])}
        parent = props.get("khensu:bundled-in")
        sub = next((b.get("submodule") for b in BUNDLED
                    if b["parent"] == parent and b["name"] == comp["name"]), None)
        if not parent or not sub or parent not in sources:
            continue
        status = _git(["submodule", "status", "--", sub], sources[parent])
        m = re.match(r"[ +\-U]?([0-9a-f]{40})", status or "")
        if m:
            comp["properties"].append({"name": "khensu:resolved-commit", "value": m.group(1)})


def _document(components: list[dict], top: dict, *, timestamp: bool) -> dict:
    components.sort(key=lambda c: c["bom-ref"])
    metadata: dict = {
        "component": top,
        "tools": {"components": [{"type": "application", "name": "generate_sbom.py"}]},
    }
    if timestamp:
        metadata["timestamp"] = datetime.now(timezone.utc).isoformat(timespec="seconds")
    # Deterministic serial: derived from the component set, so an unchanged
    # dependency tree yields a byte-identical SBOM.
    digest_src = json.dumps(components, sort_keys=True)
    serial = uuid.uuid5(uuid.NAMESPACE_URL, "khensu-sbom:" + digest_src)
    return {"bomFormat": "CycloneDX", "specVersion": "1.5",
            "serialNumber": f"urn:uuid:{serial}", "version": 1,
            "metadata": metadata, "components": components}


def build_sbom(root: Path, *, timestamp: bool = False, deps_dir: Path | None = None) -> dict:
    cpp = cmake_components(root) + bundled_components()
    if deps_dir is not None:
        resolve_checkouts(cpp, deps_dir)
    components = python_components(root / "local-services/uv.lock") + cpp
    top = {"type": "application", "bom-ref": "khensu-mixing",
           "name": "Khensu Mixing & Mastering Suite", "version": _product_version(root),
           "licenses": _license("AGPL-3.0-or-later")}
    return _document(components, top, timestamp=timestamp)


def build_plugin_sbom(root: Path, *, timestamp: bool = False, deps_dir: Path | None = None) -> dict:
    """LOW-25: only what is compiled into the Copilot plugin binaries."""
    cpp = [c for c in cmake_components(root) if c["name"].lower() in PLUGIN_CMAKE]
    cpp += bundled_components(plugin_only=True)
    if deps_dir is not None:
        resolve_checkouts(cpp, deps_dir)
    top = {"type": "application", "bom-ref": "khensu-copilot",
           "name": "Khensu Copilot (VST3 / CLAP / ARA / AU plugin)", "version": _product_version(root),
           "licenses": _license("AGPL-3.0-or-later")}
    return _document(cpp, top, timestamp=timestamp)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Generate a CycloneDX 1.5 SBOM for the suite.")
    ap.add_argument("--out", default=str(ROOT / ".build-artifacts/sbom/khensu.cdx.json"))
    ap.add_argument("--plugin-out", default=None,
                    help="the plugin-only SBOM (default: khensu-copilot.cdx.json beside --out)")
    ap.add_argument("--deps-dir", default=None,
                    help="FetchContent checkouts to read resolved commits from (default: build/_deps if present)")
    ap.add_argument("--timestamp", action="store_true", help="stamp metadata.timestamp")
    args = ap.parse_args(argv)
    deps = Path(args.deps_dir) if args.deps_dir else ROOT / "build" / "_deps"
    deps_dir = deps if deps.is_dir() else None
    out = Path(args.out)
    plugin_out = Path(args.plugin_out) if args.plugin_out else out.with_name("khensu-copilot.cdx.json")
    for path, sbom in ((out, build_sbom(ROOT, timestamp=args.timestamp, deps_dir=deps_dir)),
                       (plugin_out, build_plugin_sbom(ROOT, timestamp=args.timestamp, deps_dir=deps_dir))):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(sbom, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"wrote {path} ({len(sbom['components'])} components)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
