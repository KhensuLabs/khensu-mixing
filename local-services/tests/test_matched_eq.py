"""MH-1: the chain's EQ bands are matched (analogue-shaped) biquads, with the
RBJ cookbook (pedalboard's) kept as ``vintage``."""
from __future__ import annotations

import numpy as np
import pytest

from khensu_services.copilot import dsp
from khensu_services.copilot.dsp_eq import eq_band, magnitude_db, matched_eq, vintage_eq


def _analog_db(shape: str, f0: float, q: float, gain_db: float, hz) -> np.ndarray:
    A = 10.0 ** (gain_db / 40.0)
    sa = np.sqrt(A)
    s = 1j * np.asarray(hz, dtype=np.float64) / f0
    if shape == "peak":
        n, d = s * s + s * (A / q) + 1.0, s * s + s / (A * q) + 1.0
    elif shape == "low":
        n, d = A * (s * s + (sa / q) * s + A), A * s * s + (sa / q) * s + 1.0
    else:
        n, d = A * (A * s * s + (sa / q) * s + 1.0), s * s + (sa / q) * s + A
    return 20.0 * np.log10(np.abs(n / d))


def test_teardown_bell_keeps_its_top_end():
    sr = 44100
    hz = np.array([14000.0, 16000.0, 18000.0, 20000.0])
    matched = magnitude_db(matched_eq("peak", sr, 15000.0, 1.41, 12.0), hz, sr)
    vintage = magnitude_db(vintage_eq("peak", sr, 15000.0, 1.41, 12.0), hz, sr)
    target = _analog_db("peak", 15000.0, 1.41, 12.0, hz)
    assert np.max(np.abs(matched - target)) < 1.0
    assert vintage[2] < target[2] - 5.0


@pytest.mark.parametrize("sr", [44100, 48000, 96000])
@pytest.mark.parametrize("shape", ["peak", "low", "high"])
def test_matched_is_stable_and_close_to_analogue(sr, shape):
    hz = np.geomspace(20.0, min(20000.0, sr * 0.4995), 200)
    worst = 0.0
    for f0 in np.geomspace(20.0, sr * 0.45, 25):
        for q in ([0.1, 0.7071, 2.0, 18.0] if shape == "peak" else [0.1, 0.7071, 2.0]):
            for g in (-24.0, -6.0, 6.0, 24.0):
                b0, b1, b2, a1, a2 = matched_eq(shape, sr, f0, q, g)
                assert np.all(np.abs(np.roots([1.0, a1, a2])) < 1.0)
                err = magnitude_db((b0, b1, b2, a1, a2), hz, sr) - _analog_db(shape, f0, q, g, hz)
                worst = max(worst, float(np.max(np.abs(err))))
    assert worst < 4.0


def test_gain_zero_is_an_exact_bypass():
    x = np.random.default_rng(3).standard_normal((2, 4096))
    for name in ("PeakFilter", "LowShelfFilter", "HighShelfFilter"):
        for vintage in (0.0, 1.0):
            out, applied, *_ = dsp._run_serial_chain(
                x, 48000, [{"effect": name, "parameters": {"cutoff_frequency_hz": 9000.0,
                                                            "gain_db": 0.0, "vintage": vintage}}])
            assert applied == [name]
            assert np.array_equal(out, x)


def test_chain_runs_the_matched_design_and_vintage_on_request():
    sr = 44100
    t = np.arange(sr) / sr
    x = np.vstack([np.sin(2 * np.pi * 18000.0 * t) * 0.1] * 2)
    spec = {"cutoff_frequency_hz": 15000.0, "gain_db": 12.0, "q": 1.41}
    matched, *_ = dsp._run_serial_chain(x, sr, [{"effect": "PeakFilter", "parameters": spec}])
    vintage, *_ = dsp._run_serial_chain(x, sr, [{"effect": "PeakFilter",
                                                 "parameters": {**spec, "vintage": 1.0}}])

    def gain_db(y):
        return 20.0 * np.log10(np.sqrt(np.mean(y[:, sr // 2:] ** 2)) / np.sqrt(np.mean(x[:, sr // 2:] ** 2)))

    assert gain_db(matched) == pytest.approx(float(magnitude_db(eq_band("peak", sr, 15000.0, 1.41, 12.0), 18000.0, sr)), abs=0.05)
    assert gain_db(vintage) == pytest.approx(float(magnitude_db(eq_band("peak", sr, 15000.0, 1.41, 12.0, True), 18000.0, sr)), abs=0.05)
    assert gain_db(matched) - gain_db(vintage) > 4.0


def test_vintage_matches_pedalboard():
    from pedalboard import HighShelfFilter, PeakFilter

    sr = 48000
    x = np.random.default_rng(5).standard_normal((1, 8192)).astype(np.float32) * 0.1
    for cls, shape in ((PeakFilter, "PeakFilter"), (HighShelfFilter, "HighShelfFilter")):
        ref = cls(cutoff_frequency_hz=6000.0, gain_db=5.0, q=0.9)(x, sr).astype(np.float64)
        ours, *_ = dsp._run_serial_chain(x.astype(np.float64), sr, [
            {"effect": shape, "parameters": {"cutoff_frequency_hz": 6000.0, "gain_db": 5.0, "q": 0.9,
                                             "vintage": 1.0}}])
        assert np.max(np.abs(ours - ref)) < 1e-4


def test_vintage_eq_stable_above_nyquist_and_degenerate_q():
    """Audit M-1: vintage peak/shelf filters clamp f below Nyquist and guard q."""
    for sr in (16000.0, 22050.0, 32000.0, 44100.0):
        for shape in ("peak", "low", "high"):
            for f0 in (10000.0, 15000.0, 20000.0, 40000.0):
                for q in (0.0, -1.0, 1e-5, 0.7071, 2.0):
                    for gain_db in (-24.0, 6.0, 24.0):
                        b0, b1, b2, a1, a2 = eq_band(shape, sr, f0, q, gain_db, vintage=True)
                        assert all(np.isfinite(c) for c in (b0, b1, b2, a1, a2))
                        poles = np.roots([1.0, a1, a2])
                        assert np.all(np.abs(poles) < 1.0)
    assert eq_band("peak", 0.0, 1000.0, 1.0, 6.0, vintage=True) == (1.0, 0.0, 0.0, 0.0, 0.0)
