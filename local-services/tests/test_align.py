"""GCC-PHAT alignment of two versions (analysis/align, /analyze/align)."""
from __future__ import annotations

import numpy as np
import pytest
import soundfile as sf
from scipy.signal import butter, sosfiltfilt

from khensu_services.analysis.align import analyze_alignment, apply_lag, gcc_phat

SR = 44100


def _fractional_delay(x: np.ndarray, d: float) -> np.ndarray:
    """``x`` delayed by ``d`` samples (exact band-limited shift, circular)."""
    n = x.size
    spec = np.fft.rfft(x) * np.exp(-2j * np.pi * np.fft.rfftfreq(n) * d)
    if n % 2 == 0:
        spec[-1] = spec[-1].real
    return np.fft.irfft(spec, n)


def _music(seconds: float, seed: int, notes: list[float], beat_sec: float) -> np.ndarray:
    """Music-like: gated tones with vibrato, a drum hit grid, a little noise."""
    rng = np.random.default_rng(seed)
    n = int(seconds * SR)
    t = np.arange(n) / SR
    y = np.zeros(n)
    for k, f0 in enumerate(notes):
        gate = (np.sin(2 * np.pi * (0.37 + 0.21 * k) * t + rng.uniform(0, 6)) > 0).astype(float)
        y += 0.2 * gate * np.sin(2 * np.pi * f0 * (1 + 0.002 * np.sin(2 * np.pi * 5 * t)) * t)
    hits = np.zeros(n)
    hits[::int(beat_sec * SR)] = 1.0
    burst = rng.standard_normal(2000) * np.exp(-np.arange(2000) / 300.0)
    y += np.convolve(hits, burst, "same")
    return y + 0.01 * rng.standard_normal(n)


def _heavy_eq(y: np.ndarray) -> np.ndarray:
    """+10 dB mid boost and a 6 kHz low-pass, zero-phase (no delay of its own)."""
    mid = butter(2, [300, 3000], btype="bandpass", fs=SR, output="sos")
    y = y + 2.2 * sosfiltfilt(mid, y)
    return 0.3 * sosfiltfilt(butter(4, 6000, fs=SR, output="sos"), y)


@pytest.mark.parametrize("delay", [0.0, 441.0, -300.0, 123.37, -57.5, 1105.25])
def test_known_delay_on_noise(delay):
    x = np.random.default_rng(0).standard_normal(SR * 10)
    res = gcc_phat(x, _fractional_delay(x, delay), SR, max_lag_sec=0.25)
    assert res.lag_samples == pytest.approx(delay, abs=0.1)
    assert res.same_material and res.confidence > 0.9 and not res.polarity_inverted


@pytest.mark.parametrize("delay", [441.0, -300.0, 123.37, -57.5])
def test_known_delay_on_music_after_heavy_eq(delay):
    x = _music(15.0, 1, [110, 220, 330, 440, 523, 659], 0.25)
    y = _heavy_eq(_fractional_delay(x, delay))
    res = gcc_phat(x, y, SR, max_lag_sec=0.25)
    assert res.lag_samples == pytest.approx(delay, abs=0.1)
    assert res.same_material


def test_survives_noise_and_saturation():
    rng = np.random.default_rng(4)
    x = _music(15.0, 1, [110, 220, 330, 440, 523, 659], 0.25)
    y = np.tanh(3.0 * np.roll(x, 200)) + np.std(x) * rng.standard_normal(x.size)   # 0 dB SNR
    res = gcc_phat(x, y, SR)
    assert res.lag_samples == pytest.approx(200.0, abs=0.1) and res.same_material


def test_polarity_flip_is_reported_not_misread():
    x = np.random.default_rng(5).standard_normal(SR * 5)
    res = gcc_phat(x, -np.roll(x, 50), SR)
    assert res.lag_samples == pytest.approx(50.0, abs=0.1)
    assert res.polarity_inverted and res.same_material


def test_unrelated_material_reports_low_confidence():
    rng = np.random.default_rng(6)
    a, b = rng.standard_normal(SR * 10), rng.standard_normal(SR * 10)
    res = gcc_phat(a, b, SR)
    assert res.confidence < 0.2 and not res.same_material and res.lag_int == 0
    songs = [_music(15.0, 1, [110, 220, 330, 440, 523, 659], 0.25),
             _music(15.0, 3, [98, 196, 294, 392, 494], 0.3),
             _music(15.0, 4, [146, 293, 370, 587], 0.5)]
    for other in songs[1:]:
        res = gcc_phat(songs[0], other, SR, max_lag_sec=3.0)
        assert not res.same_material and res.confidence < 0.5


def test_too_short_is_not_a_match():
    res = gcc_phat(np.ones(100), np.ones(100), SR)
    assert not res.same_material and res.lag_samples == 0.0


def test_apply_lag_shifts_and_pads():
    ref = np.arange(10, dtype=float)[:, None]
    late = np.concatenate([np.zeros((3, 1)), ref])
    assert np.array_equal(apply_lag(ref, late, 3), ref)
    early = apply_lag(ref, ref[2:], -2)
    assert np.array_equal(early[2:], ref[2:]) and early.shape == ref.shape


def test_analyze_alignment_across_sample_rates(tmp_path):
    x = _music(8.0, 2, [130, 260, 390], 0.4)
    a = tmp_path / "a.wav"
    b = tmp_path / "b.wav"
    sf.write(a, x.astype(np.float32), SR, subtype="FLOAT")
    sf.write(b, np.concatenate([np.zeros(882), x]).astype(np.float32), SR, subtype="FLOAT")
    out = analyze_alignment(str(a), str(b), 500.0)
    assert out["same_material"] and out["lag_samples"] == pytest.approx(882.0, abs=0.1)
    assert out["lag_ms"] == pytest.approx(20.0, abs=0.01)
    assert out["sample_rate_reference"] == SR == out["sample_rate_target"]


def test_align_endpoint(client, tmp_path):
    x = np.random.default_rng(7).standard_normal(SR * 3) * 0.2
    a = tmp_path / "a.wav"
    b = tmp_path / "b.wav"
    sf.write(a, x.astype(np.float32), SR)
    sf.write(b, np.concatenate([np.zeros(100), x]).astype(np.float32), SR)
    resp = client.post("/analyze/align", json={"reference_path": str(a), "target_path": str(b),
                                               "max_lag_ms": 200})
    assert resp.status_code == 200, resp.text
    body = resp.json()
    assert body["same_material"] and abs(body["lag_samples"] - 100.0) < 0.2
    bad = client.post("/analyze/align", json={"reference_path": str(a), "target_path": str(b),
                                              "max_lag_ms": 0})
    assert bad.status_code == 422
    missing = client.post("/analyze/align", json={"reference_path": str(a),
                                                  "target_path": str(tmp_path / "nope.wav")})
    assert missing.status_code == 404
