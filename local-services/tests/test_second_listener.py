"""The optional Gemini second listener (the opt-in, the clip it uploads, the route)."""
from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import numpy as np
import pytest
import soundfile as sf
from fastapi.testclient import TestClient

from khensu_services.auth import verify_token
from khensu_services.common import online as online_mod
from khensu_services.copilot import second_listener as sl
from khensu_services.server import app


def _make_wav(path: Path, seconds: float = 40.0, sr: int = 44100) -> str:
    t = np.arange(int(seconds * sr), dtype=np.float32) / sr
    y = 0.25 * np.sin(2.0 * np.pi * 440.0 * t)
    sf.write(str(path), np.column_stack([y, y]), sr, subtype="PCM_16")
    return str(path)


def _reset_online_cache() -> None:
    online_mod._cache = None
    online_mod._cache_mtime = None
    online_mod._corrupt = False


def test_second_listener_opt_in_default_off_and_master_switch(tmp_path, monkeypatch):
    cfg = tmp_path / "settings.json"
    monkeypatch.setattr(online_mod, "settings_path", lambda: cfg)
    _reset_online_cache()

    # Default (no settings.json): audio_second_listener is OFF by default.
    assert online_mod.online_allowed("audio_second_listener") is False

    # Master switch off blocks it even if audio_second_listener is True.
    cfg.write_text(json.dumps({"online": {"enabled": False, "audio_second_listener": True}}), encoding="utf-8")
    _reset_online_cache()
    assert online_mod.online_allowed("audio_second_listener") is False

    # Both enabled -> allowed.
    cfg.write_text(json.dumps({"online": {"enabled": True, "audio_second_listener": True}}), encoding="utf-8")
    _reset_online_cache()
    assert online_mod.online_allowed("audio_second_listener") is True


def test_second_listener_caps_clip_at_30s_and_labels_advisory_only(tmp_path, monkeypatch):
    wav_path = _make_wav(tmp_path / "long_mix.wav", seconds=45.0)
    monkeypatch.setattr(sl, "online_allowed", lambda feature: feature == "audio_second_listener")

    seen: list[dict[str, Any]] = []

    def fake_gemini(wav_bytes: bytes, clip_meta: dict[str, Any], ctx: str) -> dict[str, Any]:
        seen.append({"bytes": len(wav_bytes), "meta": clip_meta, "ctx": ctx})
        return {
            "summary": "Vocal sits slightly boxy in the chorus.",
            "notes": [
                {"timestamp_sec": 12.5, "end_sec": 18.0, "aspect": "vocals", "observation": "Boxy around 300 Hz"},
                {"timestamp_sec": 999.0, "aspect": "tone", "observation": "Bright hi-hat"},  # clamped to clip end
            ],
        }

    sl.set_second_listener_for_testing(fake_gemini)
    try:
        res = sl.listen_to_clip(wav_path, start_sec=5.0, end_sec=45.0, finding_context="Check chorus vocal")
    finally:
        sl.set_second_listener_for_testing(None)

    assert res["kind"] == "listening_notes"
    assert res["advisory_only"] is True
    assert res["generates_findings"] is False
    assert res["generates_fixes"] is False
    assert res["clip"]["start_sec"] == 5.0
    assert res["clip"]["duration_sec"] == 30.0
    assert res["clip"]["end_sec"] == 35.0
    assert len(res["notes"]) == 2
    assert res["notes"][1]["timestamp_sec"] == 35.0
    assert seen[0]["bytes"] > 1000


def test_second_listener_route_returns_403_when_disabled_and_200_when_enabled(tmp_path, monkeypatch):
    wav_path = _make_wav(tmp_path / "clip.wav", seconds=5.0)
    saved_overrides = dict(app.dependency_overrides)
    app.dependency_overrides[verify_token] = lambda: None
    try:
        http = TestClient(app)
        monkeypatch.setattr(sl, "online_allowed", lambda _f: False)
        r_off = http.post("/daw/second_listener/notes", json={"file_path": wav_path, "start_sec": 0.0, "end_sec": 4.0})
        assert r_off.status_code == 403

        monkeypatch.setattr(sl, "online_allowed", lambda _f: True)
        sl.set_second_listener_for_testing(lambda _b, _m, _c: {"summary": "Clean balance.", "notes": []})
        r_on = http.post("/daw/second_listener/notes", json={"file_path": wav_path, "start_sec": 0.0, "end_sec": 4.0})
        assert r_on.status_code == 200
        body = r_on.json()
        assert body["kind"] == "listening_notes"
        assert body["advisory_only"] is True
        assert body["clip"]["duration_sec"] == 4.0
    finally:
        sl.set_second_listener_for_testing(None)
        app.dependency_overrides.clear()
        app.dependency_overrides.update(saved_overrides)


def test_clip_downsampling_does_not_fold_highs_into_the_midrange(tmp_path):
    """A 15 kHz tone is above the clip's Nyquist: it must vanish, not turn up
    at 7 kHz as harshness the mix does not have. 1 kHz must survive as is."""
    import io
    sr = 44100
    t = np.arange(sr * 2) / sr
    for freq, kept in ((15000.0, False), (1000.0, True)):
        path = tmp_path / f"tone_{int(freq)}.wav"
        sf.write(str(path), 0.5 * np.sin(2 * np.pi * freq * t), sr, subtype="PCM_24")
        wav, meta = sl.extract_clip_wav(str(path))
        y, out_sr = sf.read(io.BytesIO(wav))
        assert out_sr == meta["sample_rate_hz"] == 22050
        assert len(y) == pytest.approx(2 * out_sr, abs=2)
        rms = float(np.sqrt(np.mean(y[2000:-2000] ** 2)))
        if kept:
            assert rms == pytest.approx(0.5 / np.sqrt(2), rel=0.01)
        else:
            assert rms < 0.5 * 10 ** (-60 / 20)


def test_clip_keeps_one_target_rate_whatever_the_source_rate(tmp_path):
    for sr in (48000, 96000, 22050, 16000):
        path = tmp_path / f"sr{sr}.wav"
        sf.write(str(path), np.zeros(sr, dtype=np.float32), sr)
        _wav, meta = sl.extract_clip_wav(str(path))
        assert meta["sample_rate_hz"] == min(sr, 22050)
