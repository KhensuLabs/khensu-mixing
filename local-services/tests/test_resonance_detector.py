"""RES-1: the resonance detector's statistical edge, refined frequency and
measured Q (extended_analyzer.analyze_resonances), and its dynamic-notch fix
rendered by the service's DynamicEQ (copilot/dsp_dynamics)."""
from __future__ import annotations

import numpy as np
import pytest

from khensu_services.analysis.extended_analyzer import (
    RES_FLOOR_DB, RES_Z_EDGE, _parabolic_offset, analyze_resonances,
)

SR = 44100


def _pink(seconds: float, amp: float, seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    n = int(seconds * SR)
    spec = np.fft.rfft(rng.standard_normal(n))
    f = np.fft.rfftfreq(n, 1.0 / SR)
    f[0] = f[1]
    x = np.fft.irfft(spec / np.sqrt(f), n)
    return amp * x / np.std(x)


def _peaking(x: np.ndarray, f0: float, gain_db: float, q: float) -> np.ndarray:
    """RBJ peaking bell: its Q is f0 over the width at half its dB gain."""
    from scipy.signal import lfilter
    a_lin = 10.0 ** (gain_db / 40.0)
    w0 = 2.0 * np.pi * f0 / SR
    alpha = np.sin(w0) / (2.0 * q)
    b = [1 + alpha * a_lin, -2 * np.cos(w0), 1 - alpha * a_lin]
    a = [1 + alpha / a_lin, -2 * np.cos(w0), 1 - alpha / a_lin]
    return lfilter(b, a, x)


def _stereo(x: np.ndarray) -> np.ndarray:
    return np.stack([x, x])


def test_parabolic_offset():
    # A parabola sampled at -1, 0, 1 around a vertex at +0.25.
    vals = [-(t - 0.25) ** 2 for t in (-1.0, 0.0, 1.0)]
    assert _parabolic_offset(*vals) == pytest.approx(0.25)
    assert _parabolic_offset(1.0, 1.0, 1.0) == 0.0   # flat: no offset


def test_tone_in_noise_frequency_refined_within_a_fraction_of_a_bin():
    f_tone = 1003.7                                  # between two 5.38 Hz bins
    t = np.arange(6 * SR) / SR
    x = _pink(6, 0.01, seed=3) + 0.5 * np.sin(2 * np.pi * f_tone * t)
    hot = analyze_resonances(_stereo(x), SR)["hotspots"]
    assert hot, "a steady tone 30 dB over the noise is a peak"
    top = max(hot, key=lambda h: h["prominence"])
    bin_hz = SR / 8192
    assert abs(top["hz"] - f_tone) < 0.25 * bin_hz
    assert top["band_hz"] != top["hz"]               # the band centre is kept apart
    assert top["z_score"] >= RES_Z_EDGE
    # The level of a -6 dBFS-peak sine's band, as RMS: -9 dB.
    assert top["level_db"] == pytest.approx(-9.03, abs=0.5)


@pytest.mark.parametrize("f0,q", [(400.0, 8.0), (1000.0, 6.0), (2500.0, 8.0), (800.0, 3.0), (5000.0, 20.0)])
def test_bell_found_and_q_tracks_true_width(f0, q):
    x = _peaking(_pink(10, 0.1, seed=int(f0)), f0, 12.0, q)
    hot = analyze_resonances(_stereo(x), SR)["hotspots"]
    assert len(hot) == 1, hot
    h = hot[0]
    assert h["hz"] == pytest.approx(f0, rel=0.02)
    assert h["q"] == pytest.approx(q, rel=0.2)
    assert h["prominence"] >= RES_FLOOR_DB
    assert h["z_score"] >= RES_Z_EDGE


def test_wider_bell_measures_lower_q():
    narrow = analyze_resonances(_stereo(_peaking(_pink(10, 0.1, seed=7), 1500.0, 12.0, 12.0)), SR)
    wide = analyze_resonances(_stereo(_peaking(_pink(10, 0.1, seed=7), 1500.0, 12.0, 4.0)), SR)
    assert narrow["hotspots"][0]["q"] > 2.0 * wide["hotspots"][0]["q"]


@pytest.mark.parametrize("detector", ["zscore", "fixed"])
def test_flat_pink_noise_yields_nothing(detector):
    for seed in (1, 2, 3):
        assert analyze_resonances(_stereo(_pink(10, 0.1, seed=seed)), SR, detector=detector)["hotspots"] == []


def _dense(seed: int, per_band: int = 2, seconds: float = 6.0) -> np.ndarray:
    """A spectrum crowded with steady partials of random level - every band
    swings by several dB, so a fixed 5 dB edge fires all over it."""
    rng = np.random.default_rng(seed)
    t = np.arange(int(seconds * SR)) / SR
    x = 0.003 * rng.standard_normal(t.size)
    n = int(per_band * 12 * np.log2(8000 / 300))
    freqs = 300 * 2 ** rng.uniform(0, np.log2(8000 / 300), n)
    amps = 10 ** rng.uniform(-3, -1.3, n) * np.sqrt(1000 / freqs)
    for f, a in zip(freqs, amps):
        x += a * np.sin(2 * np.pi * f * t + rng.uniform(0, 6.3))
    return _stereo(x)


@pytest.mark.parametrize("seed", [3, 4])
def test_dense_spectrum_fixed_edge_false_positives_are_gone(seed):
    x = _dense(seed)
    fixed = analyze_resonances(x, SR, detector="fixed")["hotspots"]
    zscore = analyze_resonances(x, SR)["hotspots"]
    assert len(fixed) >= 4
    assert len(zscore) <= len(fixed) // 2
    unremarkable = {h["band_hz"] for h in fixed if h["z_score"] is not None and h["z_score"] < RES_Z_EDGE}
    assert unremarkable, "the dense spectrum should give the fixed edge peaks that do not stand out"
    assert not unremarkable & {h["band_hz"] for h in zscore}
    assert all(h["z_score"] >= RES_Z_EDGE for h in zscore)


def test_unknown_detector_rejected():
    with pytest.raises(ValueError):
        analyze_resonances(_stereo(_pink(1, 0.1, seed=1)), SR, detector="nope")


def test_dynamic_notch_plan_clears_the_resonance():
    """The plan ResonanceRecommender writes (threshold = level + 4 dB -
    prominence, ratio 4, max cut 1.5 x prominence), rendered by the service's
    DynamicEQ, takes the bell below the detector's edge."""
    from khensu_services.copilot.dsp_dynamics import _apply_dynamic_eq
    x = _stereo(_peaking(_pink(10, 0.1, seed=11), 2500.0, 12.0, 8.0))
    h = analyze_resonances(x, SR)["hotspots"][0]
    q = float(np.clip(h["q"], 2.0, 40.0))
    octaves = 2.0 / np.log(2.0) * np.arcsinh(1.0 / (2.0 * q))
    y = _apply_dynamic_eq(x, SR, frequency_hz=h["hz"], q=float(np.clip(1.0 / octaves, 0.3, 18.0)),
                          threshold_db=h["level_db"] + 4.0 - h["prominence"], ratio=4.0,
                          attack_ms=5.0, release_ms=120.0,
                          max_reduction_db=float(np.clip(1.5 * h["prominence"], 3.0, 12.0)))
    assert analyze_resonances(y, SR)["hotspots"] == []
    assert analyze_resonances(y, SR, detector="fixed")["hotspots"] == []
