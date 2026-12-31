"""Static shared-reference-index publishing helper."""
from __future__ import annotations

import hashlib
import importlib.util
import json
from pathlib import Path

import pytest

from khensu_services.collab import reference_profiles as rp

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "build_reference_profile_index.py"
spec = importlib.util.spec_from_file_location("build_reference_profile_index", SCRIPT)
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)


def test_builds_valid_numbers_only_static_index(tmp_path):
    source, output = tmp_path / "exports", tmp_path / "public"
    source.mkdir()
    profiles = [rp.validate_profile({
        "name": "Warm Pop", "genre": "pop", "notes": "private note to omit",
        "metrics": {"lufs_integrated": -9, "lra": 6,
                    "spectral_tilt_db_per_octave": -1.2, "crest_factor_db": 9},
    })]
    body = {"format": rp.FILE_FORMAT, "version": rp.FORMAT_VERSION, "profiles": profiles,
            "sha256": rp.profiles_sha256(profiles)}
    (source / "warm-pop.json").write_text(json.dumps(body), encoding="utf-8")

    index = builder.build_index(source, output, "https://profiles.example/khensu")
    assert index["format"] == rp.INDEX_FORMAT and len(index["entries"]) == 1
    entry = index["entries"][0]
    assert entry["url"].startswith("https://profiles.example/khensu/")
    payload = (output / Path(entry["url"]).name).read_bytes()
    assert hashlib.sha256(payload).hexdigest() == entry["sha256"]
    assert "private note" not in payload.decode()
    assert rp.parse_profile_file(payload)[0]["name"] == "Warm Pop"
    assert rp.browse_index("https://profiles.example/khensu/index.json",
                           fetch=lambda _url: (output / "index.json").read_bytes()) == [entry]


@pytest.mark.parametrize("url", ["http://profiles.example/", "https://", "https://x/i?q=1",
                                  "https://x/i#frag"])
def test_rejects_non_https_or_ambiguous_base_url(tmp_path, url):
    with pytest.raises(ValueError, match="base-url"):
        builder._base_url(url)


def test_too_many_bundles_writes_nothing(tmp_path, monkeypatch):
    source, output = tmp_path / "exports", tmp_path / "public"
    source.mkdir()
    for i in range(2):
        profiles = [rp.validate_profile({
            "name": f"Profile {i}", "genre": "pop",
            "metrics": {"lufs_integrated": -9 - i, "lra": 6,
                        "spectral_tilt_db_per_octave": -1.2, "crest_factor_db": 9},
        })]
        body = {"format": rp.FILE_FORMAT, "version": rp.FORMAT_VERSION, "profiles": profiles,
                "sha256": rp.profiles_sha256(profiles)}
        (source / f"p{i}.json").write_text(json.dumps(body), encoding="utf-8")
    monkeypatch.setattr(rp, "MAX_INDEX_ENTRIES", 1)
    with pytest.raises(ValueError, match="at most 1"):
        builder.build_index(source, output, "https://profiles.example/khensu")
    assert not output.exists()
