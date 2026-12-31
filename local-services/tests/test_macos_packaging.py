"""Automated contract tests for macOS universal (arm64 + x86_64) packaging & venv bootstrap."""
from __future__ import annotations

import importlib.util
import plistlib
import subprocess
import sys
from pathlib import Path

_REPO = Path(__file__).resolve().parents[2]


def _load_launch_service():
    spec = importlib.util.spec_from_file_location("launch_service_test", _REPO / "local-services" / "launch_service.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_launch_service_venv_stamp_includes_architecture(monkeypatch):
    """Universal app switching between arm64 and Rosetta x86_64 must trigger a venv rebuild."""
    import platform

    ls = _load_launch_service()
    monkeypatch.setattr(platform, "machine", lambda: "arm64")
    arm_stamp = ls.venv_stamp()
    monkeypatch.setattr(platform, "machine", lambda: "x86_64")
    x86_stamp = ls.venv_stamp()

    assert "arm64" in arm_stamp
    assert "x86_64" in x86_stamp
    assert arm_stamp != x86_stamp


def test_macos_entitlements_plist_is_valid_and_minimal():
    plist_path = _REPO / "packaging" / "macos" / "entitlements.plist"
    with plist_path.open("rb") as fh:
        data = plistlib.load(fh)
    assert data["com.apple.security.cs.disable-library-validation"] is True
    assert data["com.apple.security.cs.allow-unsigned-executable-memory"] is False
    assert data["com.apple.security.device.audio-input"] is True


def test_macos_scripts_and_workflow_wire_all_signing_verification_and_checksums():
    build_sh = (_REPO / "packaging" / "macos" / "build_and_package.sh").read_text(encoding="utf-8")
    verify_sh = (_REPO / "packaging" / "macos" / "verify_macos_release.sh").read_text(encoding="utf-8")
    workflow = (_REPO / ".github" / "workflows" / "release-macos.yml").read_text(encoding="utf-8")

    # Universal architectures + lipo + codesign + notarytool + stapler + spctl
    for token in (
        'arm64;x86_64',
        'lipo -archs',
        'KHENSU_REQUIRE_SIGNED',
        'codesign --verify --deep --strict',
        'notarytool submit',
        'stapler staple',
        'spctl --assess',
        'pkgutil --check-signature',
    ):
        assert token in build_sh, f"build_and_package.sh missing {token!r}"

    for token in (
        'lipo -archs',
        'codesign --verify --deep --strict',
        'spctl --assess',
        'auval -strict',
        'pluginval',
        'arch -x86_64',
    ):
        assert token in verify_sh, f"verify_macos_release.sh missing {token!r}"

    # All 7 signing/notary secrets + wheel check + verify script + SHA256SUMS.txt upload
    for secret in (
        "MACOS_CODESIGN_IDENTITY",
        "MACOS_INSTALLER_IDENTITY",
        "MACOS_CERTS_P12",
        "MACOS_CERTS_PASSWORD",
        "APPLE_ID",
        "APPLE_TEAM_ID",
        "APPLE_APP_PASSWORD",
    ):
        assert secret in workflow, f"release-macos.yml missing secret {secret!r}"
    assert "check_platform_wheels.py --platform macos-arm64" in workflow
    assert "check_platform_wheels.py --platform macos-x86_64" in workflow
    assert "verify_macos_release.sh" in workflow
    assert "SHA256SUMS.txt" in workflow


def test_platform_wheels_cover_macos_arm64_and_x86_64():
    for plat in ("macos-arm64", "macos-x86_64"):
        res = subprocess.run(
            [sys.executable, str(_REPO / "scripts" / "check_platform_wheels.py"), "--platform", plat],
            cwd=_REPO,
            capture_output=True,
            text=True,
            check=False,
        )
        assert res.returncode == 0, f"{plat} wheel check failed:\n{res.stdout}\n{res.stderr}"
