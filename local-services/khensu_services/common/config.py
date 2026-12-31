"""Shared config-directory resolution for the local service.

Single source of truth for the per-machine config dir that holds token.txt
and settings.json — kept in one place so auth.py and online.py agree.
"""
from __future__ import annotations

import os
import sys
from pathlib import Path


DATA_DIR_ENV = "KHENSU_DATA_DIR"


def default_config_dir() -> Path:
    """The per-user config dir with no override applied: where the installed
    app keeps its data. Code uses ``config_dir()``; this exists so a test can
    prove a run was redirected away from it."""
    if sys.platform == "win32":
        base = os.environ.get("APPDATA")
        if base:
            return Path(base) / "KhensuMixing"
    if sys.platform == "darwin":
        # JUCE's userApplicationDataDirectory on macOS is ~/Library, whatever
        # XDG_CONFIG_HOME says - the desktop app writes token.txt there, so
        # the service must look in the same place (CE-PLT-5).
        return Path.home() / "Library" / "KhensuMixing"
    base = os.environ.get("XDG_CONFIG_HOME")
    if base:
        return Path(base) / "KhensuMixing"
    return Path.home() / ".config" / "KhensuMixing"


GENERATED_DIR_ENV = "KHENSU_GENERATED_DIR"


def generated_files_roots() -> list[Path]:
    """Folders the desktop writes generated audio under (AUD-UI-001): stems,
    fix renders and previews go to one Khensu folder instead of beside each
    song. Two sources, both set by the desktop: ``files.generated_dir`` in
    settings.json (the user's choice, seen as soon as it is saved) and the
    ``KHENSU_GENERATED_DIR`` variable the engine inherits (the folder in
    effect when it started, including the default one a redirected profile
    uses). Only absolute local paths count."""
    found: list[Path] = []
    candidates: list[str] = []
    try:
        from khensu_services.common.online import load_settings
        files = load_settings().get("files")
        if isinstance(files, dict) and isinstance(files.get("generated_dir"), str):
            candidates.append(files["generated_dir"])
    except Exception:  # noqa: BLE001 - an unreadable settings file allows nothing extra
        pass
    candidates.append(os.environ.get(GENERATED_DIR_ENV, ""))
    for value in candidates:
        value = value.strip()
        if not value or not os.path.isabs(value):
            continue
        try:
            path = Path(value).resolve()
        except OSError:
            continue
        if path not in found:
            found.append(path)
    return found


def data_dir_override() -> Path | None:
    """``KHENSU_DATA_DIR`` (AUD-DB-001): one folder that replaces the per-user
    config dir for the app, the plugin and this service, so tests, the verify
    script, CI and the screenshot harness never touch the user's real
    khensu.db, caches or settings. ``khensu::AppPaths`` reads the same name."""
    raw = os.environ.get(DATA_DIR_ENV, "").strip()
    return Path(raw) if raw else None


def config_dir() -> Path:
    override = data_dir_override()
    return override if override is not None else default_config_dir()


def settings_path() -> Path:
    return config_dir() / "settings.json"
