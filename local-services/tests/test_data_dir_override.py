"""AUD-DB-001: one override moves everything the service keeps per user."""
from pathlib import Path

import pytest

from khensu_services.common import config, crash_log


def test_the_suite_does_not_run_in_the_real_profile():
    resolved = config.config_dir().resolve()
    real = config.default_config_dir().resolve()
    assert resolved != real
    assert real not in resolved.parents


def test_override_moves_config_and_diagnostics(monkeypatch, tmp_path):
    monkeypatch.setenv("KHENSU_DATA_DIR", str(tmp_path / "data"))
    monkeypatch.delenv("KHENSU_DIAGNOSTICS_DIR", raising=False)
    assert config.config_dir() == tmp_path / "data"
    assert config.settings_path() == tmp_path / "data" / "settings.json"
    assert crash_log.crashes_dir() == tmp_path / "data" / "crashes"


def test_no_override_means_the_per_user_folder(monkeypatch):
    monkeypatch.delenv("KHENSU_DATA_DIR", raising=False)
    assert config.config_dir() == config.default_config_dir()
    assert config.config_dir().name == "KhensuMixing"


def test_everything_derived_from_the_config_dir_follows(monkeypatch, tmp_path):
    monkeypatch.setenv("KHENSU_DATA_DIR", str(tmp_path))
    from khensu_services.auth import get_token_path
    from khensu_services.updates import checker, downloader

    for path in (get_token_path(), checker.state_path(), downloader.updates_dir()):
        assert Path(path).resolve().is_relative_to(tmp_path.resolve())


# ---- AUD-UI-001: the desktop's generated-files folder is an allowed output root ----

def test_generated_files_folder_is_an_allowed_output_root(tmp_path, monkeypatch):
    from fastapi import HTTPException

    from khensu_services.common import config, output_paths

    elsewhere = tmp_path / "other-drive" / "Khensu files"
    elsewhere.mkdir(parents=True)
    # Only the roots under test: pretend home and temp are somewhere else.
    monkeypatch.setattr(output_paths.Path, "home", classmethod(lambda cls: tmp_path / "home"))
    monkeypatch.setattr(output_paths.tempfile, "gettempdir", lambda: str(tmp_path / "temp"))
    monkeypatch.delenv(config.GENERATED_DIR_ENV, raising=False)

    target = elsewhere / "song_ab12cd" / "song_fix_20260101-000000-0.wav"
    with pytest.raises(HTTPException) as refused:
        output_paths.validate_output_path(str(target))
    assert refused.value.status_code == 403

    monkeypatch.setenv(config.GENERATED_DIR_ENV, str(elsewhere))
    assert output_paths.validate_output_path(str(target)) == target.resolve()
    assert output_paths.validate_output_dir(str(elsewhere / "song_ab12cd" / "stems")) \
        == (elsewhere / "song_ab12cd" / "stems").resolve()

    # A relative value is ignored, and the configuration folder stays closed.
    monkeypatch.setenv(config.GENERATED_DIR_ENV, "relative/folder")
    assert config.generated_files_roots() == [] or all(p.is_absolute() for p in config.generated_files_roots())
    monkeypatch.setenv(config.GENERATED_DIR_ENV, str(config.config_dir()))
    with pytest.raises(HTTPException) as closed:
        output_paths.validate_output_dir(str(config.config_dir() / "stems"))
    assert closed.value.status_code == 403


def test_generated_files_folder_from_settings(tmp_path, monkeypatch):
    import json

    from khensu_services.common import config, online

    chosen = tmp_path / "chosen"
    chosen.mkdir()
    settings = tmp_path / "settings.json"
    settings.write_text(json.dumps({"files": {"generated_dir": str(chosen)}}), encoding="utf-8")
    monkeypatch.setattr(online, "settings_path", lambda: settings)
    online._invalidate_cache()
    monkeypatch.delenv(config.GENERATED_DIR_ENV, raising=False)
    try:
        assert config.generated_files_roots() == [chosen.resolve()]
    finally:
        online._invalidate_cache()
