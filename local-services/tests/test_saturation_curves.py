"""The saturation curve library and level-compensated drive (TapeSaturation, Exciter)."""
from __future__ import annotations

import numpy as np
import pytest

from khensu_services.copilot.dsp_color import (
    SATURATION_CURVES,
    _apply_exciter,
    _apply_tape_saturation,
    saturation_curve,
    soft_clip_curve,
)

SR = 48000
N = SR  # 1 s: the 1 kHz harmonics land exactly on bins


def _sine(level_dbfs: float, freq: float = 1000.0) -> np.ndarray:
    t = np.arange(N) / SR
    return 10.0 ** (level_dbfs / 20.0) * np.sin(2.0 * np.pi * freq * t)


def _harmonics_db(y: np.ndarray, freq: float = 1000.0) -> tuple[float, float, float]:
    """H1 level (dBFS) and H2 / H3 relative to H1 (dB), skipping the DC blocker's settle."""
    seg = y[SR // 4: SR // 4 + SR // 2]
    w = np.blackman(seg.size)
    spec = np.abs(np.fft.rfft(seg * w)) / (w.sum() / 2.0)
    step = int(round(freq * seg.size / SR))

    def peak(k: int) -> float:
        return float(np.max(spec[k * step - 2: k * step + 3]))

    h1 = peak(1)
    return (20 * np.log10(h1), 20 * np.log10(peak(2) / h1 + 1e-20), 20 * np.log10(peak(3) / h1 + 1e-20))


def _sat(level: float, curve: int, drive_db: float = 6.0, **kw) -> tuple[float, float, float]:
    y = _apply_tape_saturation(_sine(level), SR, drive_db=drive_db, mix=1.0, curve=curve, **kw)
    return _harmonics_db(y)


@pytest.mark.parametrize("level", [-18.0, -6.0])
def test_pure_second_has_essentially_no_third(level):
    _, h2, h3 = _sat(level, 1)
    assert h2 > -40.0
    assert h3 < h2 - 30.0


@pytest.mark.parametrize("level", [-18.0, -6.0])
def test_second_dominant_keeps_h2_above_h3(level):
    _, h2, h3 = _sat(level, 2)
    assert h2 > h3 + 10.0


def test_second_dominant_third_catches_up_with_level():
    _, h2_lo, h3_lo = _sat(-18.0, 2)
    _, h2_hi, h3_hi = _sat(-6.0, 2)
    assert (h2_hi - h3_hi) < (h2_lo - h3_lo) - 6.0


def test_balanced_has_h2_and_h3_within_10_db_at_minus_6():
    _, h2, h3 = _sat(-6.0, 3)
    assert abs(h2 - h3) < 10.0
    assert h2 > -35.0 and h3 > -35.0


@pytest.mark.parametrize("level", [-18.0, -6.0])
def test_odd_only_has_no_even_harmonics(level):
    _, h2, h3 = _sat(level, 4)
    assert h2 < -100.0
    assert h3 > -60.0


def test_harmonics_grow_at_their_order():
    # Moderate level: H2 ~1 dB/dB, H3 ~2 dB/dB relative to the fundamental
    # (i.e. relative to H1 they rise 1 and 2 dB per dB of input).
    _, h2a, _ = _sat(-30.0, 2)
    _, h2b, _ = _sat(-24.0, 2)
    assert (h2b - h2a) == pytest.approx(6.0, abs=1.0)
    _, _, h3a = _sat(-30.0, 4)
    _, _, h3b = _sat(-24.0, 4)
    assert (h3b - h3a) == pytest.approx(12.0, abs=1.5)


@pytest.mark.parametrize("curve", range(len(SATURATION_CURVES)))
@pytest.mark.parametrize("drive_db", [0.0, 6.0, 12.0, 18.0])
def test_auto_gain_keeps_small_signal_gain_unity(curve, drive_db):
    level = -50.0
    h1, _, _ = _sat(level, curve, drive_db=drive_db, warmth=0.5)
    assert h1 == pytest.approx(level, abs=0.1)


def test_auto_gain_off_raises_level_with_drive():
    h1, _, _ = _sat(-50.0, 0, drive_db=12.0, auto_gain=0.0, warmth=0.0)
    assert h1 == pytest.approx(-38.0, abs=0.2)


def _old_formula(audio, sr, drive_db, warmth, mix, output_trim_db):
    """dsp_color._apply_tape_saturation before the curve library."""
    from scipy.signal import resample_poly, lfilter
    drive = 10.0 ** (drive_db / 20.0)
    up = resample_poly(audio, 4, 1) * drive
    shaped = (1.0 - warmth) * np.tanh(up) + warmth * (np.tanh(up + 0.25) - np.tanh(np.array(0.25)))
    r = float(np.exp(-2.0 * np.pi * 5.0 / (4 * sr)))
    shaped = lfilter([1.0, -1.0], [1.0, -r], shaped)
    down = resample_poly(shaped, 1, 4)[: audio.shape[0]]
    return audio * (1.0 - mix) + down * 10.0 ** (output_trim_db / 20.0) * mix


def test_classic_without_auto_gain_is_the_old_formula():
    x = 0.4 * _sine(0.0, 220.0) + 0.1 * _sine(0.0, 3100.0)
    new = _apply_tape_saturation(x, SR, drive_db=9.0, warmth=0.7, mix=0.8, output_trim_db=-2.0,
                                 curve=0.0, soft_clip=0.0, auto_gain=0.0)
    old = _old_formula(x, SR, 9.0, 0.7, 0.8, -2.0)
    np.testing.assert_allclose(new, old, atol=1e-12)


def test_classic_with_auto_gain_is_the_old_formula_scaled():
    x = 0.01 * _sine(0.0, 220.0)
    drive_db, warmth = 6.0, 0.5
    new = _apply_tape_saturation(x, SR, drive_db=drive_db, warmth=warmth, mix=1.0)
    old = _old_formula(x, SR, drive_db, warmth, 1.0, 0.0)
    scale = 1.0 / (10 ** (drive_db / 20.0) * (1.0 - warmth * np.tanh(0.25) ** 2))
    np.testing.assert_allclose(new, old * scale, atol=1e-12)


def test_soft_clip_bounds_the_output_and_leaves_quiet_signals_alone():
    hot = _apply_tape_saturation(1.0 * _sine(0.0), SR, drive_db=0.0, curve=1.0, soft_clip=1.0)
    assert np.max(np.abs(hot[SR // 4:])) < 1.1  # under 1 before the DC blocker / resampler ripple
    quiet = _sine(-24.0)
    a = _apply_tape_saturation(quiet, SR, drive_db=6.0, curve=2.0, soft_clip=1.0)
    b = _apply_tape_saturation(quiet, SR, drive_db=6.0, curve=2.0, soft_clip=0.0)
    np.testing.assert_allclose(a, b, atol=1e-12)
    s = np.linspace(-4, 4, 2001)
    c = soft_clip_curve(s)
    assert np.max(np.abs(c)) < 1.0
    assert np.all(np.diff(c) >= 0.0)


@pytest.mark.parametrize("curve", range(len(SATURATION_CURVES)))
def test_curves_are_bounded_and_monotonic(curve):
    u = np.linspace(-200.0, 200.0, 400001)
    y = saturation_curve(u, curve, 0.5)
    assert np.all(np.isfinite(y))
    assert np.max(np.abs(y)) < 10.0
    assert np.all(np.diff(y) >= -1e-12)


def test_exciter_curve_and_auto_gain():
    x = 0.3 * _sine(0.0, 5000.0) + 0.3 * _sine(0.0, 300.0)
    classic = _apply_exciter(x, SR, frequency_hz=3000.0, drive=4.0, even_harmonics=0.35, mix=0.5)
    # curve 0 is the old shaper (tanh), RMS-matched.
    explicit = _apply_exciter(x, SR, frequency_hz=3000.0, drive=4.0, even_harmonics=0.35, mix=0.5,
                              curve=0.0, auto_gain=1.0)
    np.testing.assert_allclose(classic, explicit, atol=1e-12)
    odd = _apply_exciter(x, SR, frequency_hz=3000.0, drive=4.0, even_harmonics=0.0, mix=0.5, curve=4.0)
    pure = _apply_exciter(x, SR, frequency_hz=3000.0, drive=4.0, even_harmonics=0.0, mix=0.5, curve=1.0)
    assert not np.allclose(odd, pure, atol=1e-4)
    # Level-compensated: the excited band's level does not follow the drive.
    lo = _apply_exciter(x, SR, frequency_hz=3000.0, drive=1.0, even_harmonics=0.0, mix=0.5, curve=2.0) - x
    hi = _apply_exciter(x, SR, frequency_hz=3000.0, drive=8.0, even_harmonics=0.0, mix=0.5, curve=2.0) - x
    assert np.sqrt(np.mean(hi ** 2)) == pytest.approx(np.sqrt(np.mean(lo ** 2)), rel=0.02)
    raw_lo = _apply_exciter(x, SR, frequency_hz=3000.0, drive=1.0, even_harmonics=0.0, mix=0.5, curve=2.0,
                            auto_gain=0.0) - x
    raw_hi = _apply_exciter(x, SR, frequency_hz=3000.0, drive=8.0, even_harmonics=0.0, mix=0.5, curve=2.0,
                            auto_gain=0.0) - x
    assert np.sqrt(np.mean(raw_hi ** 2)) > 2.0 * np.sqrt(np.mean(raw_lo ** 2))


def test_chain_clamps_pass_the_new_parameters():
    from khensu_services.copilot.dsp_params import _clamped_params
    p = _clamped_params("TapeSaturation", {"curve": 9, "soft_clip": 1, "auto_gain": 0, "drive_db": 3})
    assert p == {"drive_db": 3.0, "curve": 4.0, "soft_clip": 1.0, "auto_gain": 0.0}
    e = _clamped_params("Exciter", {"curve": 2, "auto_gain": 0})
    assert e == {"curve": 2.0, "auto_gain": 0.0}
