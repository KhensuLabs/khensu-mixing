"""scripts/generate_sbom.py, LOW-25: the C++ components carry purls, pinned
commits and SPDX licences (variables in the Fetch*.cmake files resolved), the
libraries bundled inside JUCE and the CLAP submodules are listed, Catch2 is
excluded, and a separate plugin-only SBOM is written."""
import importlib.util
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def _load():
    spec = importlib.util.spec_from_file_location("generate_sbom_low25", ROOT / "scripts/generate_sbom.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _by_ref(sbom):
    return {c["bom-ref"]: c for c in sbom["components"]}


def test_clap_and_ara_resolve_their_variables_to_purls_and_licences():
    comps = _by_ref(_load().build_sbom(ROOT))
    ara = comps["cmake:ara_sdk"]
    assert ara["version"] == "releases/2.3.0"
    assert ara["purl"] == "pkg:github/Celemony/ARA_SDK@releases%2F2.3.0"
    assert ara["licenses"] == [{"license": {"id": "Apache-2.0"}}]
    assert {"name": "khensu:pinned-commit", "value": "0005c532bb03eb210e7bb490329fc6d7ba1792c7"} in ara["properties"]
    clap = comps["cmake:clap_juce_extensions"]
    assert clap["purl"].startswith("pkg:github/free-audio/clap-juce-extensions@")
    assert "${" not in clap["purl"]
    assert clap["licenses"] == [{"license": {"id": "MIT"}}]


def test_every_cpp_component_has_a_licence_and_catch2_is_excluded():
    sbom = _load().build_sbom(ROOT)
    cpp = [c for c in sbom["components"] if not c["bom-ref"].startswith("pypi:")]
    assert cpp
    assert all(c.get("licenses") for c in cpp), [c["bom-ref"] for c in cpp if not c.get("licenses")]
    catch2 = _by_ref(sbom)["cmake:Catch2"]
    assert catch2["scope"] == "excluded"


def test_juce_bundled_libraries_and_clap_submodules_are_listed():
    refs = set(_by_ref(_load().build_sbom(ROOT)))
    for ref in ("bundled:juce:vst3-sdk", "bundled:juce:zlib", "bundled:juce:libpng", "bundled:juce:jpeglib-ijg",
                "bundled:juce:flac", "bundled:juce:libvorbis", "bundled:juce:harfbuzz", "bundled:juce:sheenbidi",
                "bundled:clap_juce_extensions:clap", "bundled:clap_juce_extensions:clap-helpers"):
        assert ref in refs, ref


def test_plugin_sbom_lists_only_what_the_plugins_compile(tmp_path):
    mod = _load()
    plugin = mod.build_plugin_sbom(ROOT)
    refs = set(_by_ref(plugin))
    assert plugin["metadata"]["component"]["bom-ref"] == "khensu-copilot"
    assert "cmake:JUCE" in refs and "cmake:ara_sdk" in refs and "bundled:juce:harfbuzz" in refs
    assert "cmake:Catch2" not in refs
    assert not any(r.startswith("pypi:") for r in refs)
    assert "bundled:juce:glew-mesa-khronos-headers" not in refs  # the desktop app's juce_opengl only

    out = tmp_path / "khensu.cdx.json"
    assert mod.main(["--out", str(out), "--deps-dir", str(tmp_path / "no-deps")]) == 0
    written = json.loads((tmp_path / "khensu-copilot.cdx.json").read_text(encoding="utf-8"))
    assert written["metadata"]["component"]["bom-ref"] == "khensu-copilot"


def test_resolved_commits_come_from_the_checkouts(tmp_path, monkeypatch):
    mod = _load()
    (tmp_path / "juce-src").mkdir()
    (tmp_path / "clap_juce_extensions-src").mkdir()

    def fake_git(args, cwd):
        if args == ["rev-parse", "HEAD"]:
            return "1" * 40 if cwd.name == "juce-src" else "2" * 40
        if args[:2] == ["submodule", "status"]:
            return " " + "3" * 40 + " " + args[-1] + " (1.2.7)"
        return None

    monkeypatch.setattr(mod, "_git", fake_git)
    comps = _by_ref(mod.build_plugin_sbom(ROOT, deps_dir=tmp_path))
    resolved = lambda c: [p["value"] for p in c["properties"] if p["name"] == "khensu:resolved-commit"]  # noqa: E731
    assert resolved(comps["cmake:JUCE"]) == ["1" * 40]
    assert resolved(comps["cmake:clap_juce_extensions"]) == ["2" * 40]
    assert resolved(comps["bundled:clap_juce_extensions:clap"]) == ["3" * 40]
    assert resolved(comps["cmake:SQLiteCpp"]) == []  # no checkout: left alone
