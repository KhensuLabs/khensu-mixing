"""PeakFilter / LowShelfFilter / HighShelfFilter (MH-1).

The chain's EQ bands used to be pedalboard's PeakFilter / LowShelfFilter /
HighShelfFilter: JUCE's RBJ-cookbook biquads, whose bilinear transform
squashes a bell or shelf near Nyquist ("cramping": a +12 dB bell at 15 kHz
delivers about +3 dB at 18 kHz at 44.1 kHz). The default design is now the
*matched* one: the cookbook's analogue prototypes with the poles mapped
exactly (impulse invariance, z = e^(sT)) and the numerator solved so the
digital magnitude equals the analogue one at DC, at the corner and at Nyquist
(M. Vicanek, "Matched Second Order Digital Filters", 2016). It keeps the
analogue shape up to Nyquist with no latency and no oversampling.

A cut is the exact reciprocal of the matching boost (low shelf, peak) and a
high-shelf boost the reciprocal of its cut, so the designed poles always sit
at or below the corner. ``vintage=1`` selects the cookbook biquad (what
pedalboard ran). Gain 0 is an exact bypass in both designs.

The native renderer, the live stages, the plugin and the drawn EQ curve run
the same design (shared-core IirDesign.h ``eqBand``); keep the two in
lock-step - the render-parity fixture compares them.
"""
from __future__ import annotations

import math

import numpy as np

_SHAPES = ("peak", "low", "high")


def _analog_mag2(shape: str, A: float, q: float, x: float) -> float:
    """|H(jx)|^2 of the cookbook's analogue prototype, x = f / f0."""
    s = 1j * x
    sa = math.sqrt(A)
    if shape == "peak":
        n = s * s + s * (A / q) + 1.0
        d = s * s + s / (A * q) + 1.0
    elif shape == "low":
        n = A * (s * s + (sa / q) * s + A)
        d = A * s * s + (sa / q) * s + 1.0
    else:
        n = A * (A * s * s + (sa / q) * s + 1.0)
        d = s * s + (sa / q) * s + A
    return abs(n / d) ** 2


def matched_eq(shape: str, sr: float, frequency_hz: float, q: float,
               gain_db: float) -> tuple[float, float, float, float, float]:
    """(b0, b1, b2, a1, a2) of the matched design, a0 = 1."""
    if shape not in _SHAPES:
        raise ValueError(f"matched_eq: unknown shape {shape!r}")
    if gain_db == 0.0 or sr <= 0:
        return (1.0, 0.0, 0.0, 0.0, 0.0)
    f0 = min(max(float(frequency_hz), 2.0), sr * 0.45)
    q = max(float(q), 1e-3)
    A = 10.0 ** (gain_db / 40.0)
    invert = False
    if (shape == "high" and A > 1.0) or (shape != "high" and A < 1.0):
        A = 1.0 / A
        invert = True
    if shape == "peak":
        c1, c0 = 1.0 / (A * q), 1.0
    elif shape == "low":
        c1, c0 = math.sqrt(A) / q / A, 1.0 / A
    else:
        c1, c0 = math.sqrt(A) / q, A
    w0t = 2.0 * math.pi * f0 / sr
    wn = math.sqrt(c0) * w0t
    zeta = c1 / (2.0 * math.sqrt(c0))
    if zeta < 1.0:
        r = math.exp(-zeta * wn)
        a1 = -2.0 * r * math.cos(min(wn * math.sqrt(1.0 - zeta * zeta), math.pi))
        a2 = r * r
    else:
        sq = math.sqrt(zeta * zeta - 1.0)
        p1, p2 = math.exp(-wn * (zeta - sq)), math.exp(-wn * (zeta + sq))
        a1, a2 = -(p1 + p2), p1 * p2
    big_a0 = (1.0 + a1 + a2) ** 2
    big_a1 = (1.0 - a1 + a2) ** 2
    big_a2 = -4.0 * a2
    ph1 = math.sin(math.pi * f0 / sr) ** 2
    ph0 = 1.0 - ph1
    ph2 = 4.0 * ph0 * ph1
    b_0 = _analog_mag2(shape, A, q, 0.0) * big_a0
    b_1 = _analog_mag2(shape, A, q, sr * 0.5 / f0) * big_a1
    b_m = _analog_mag2(shape, A, q, 1.0) * (big_a0 * ph0 + big_a1 * ph1 + big_a2 * ph2)
    b_2 = (b_m - b_0 * ph0 - b_1 * ph1) / ph2
    sb0, sb1 = math.sqrt(b_0), math.sqrt(b_1)
    w = 0.5 * (sb0 + sb1)
    b0 = 0.5 * (w + math.sqrt(max(w * w + b_2, 0.0)))
    b1 = 0.5 * (sb0 - sb1)
    b2 = -b_2 / (4.0 * b0)
    if not invert:
        return (b0, b1, b2, a1, a2)
    return (1.0 / b0, a1 / b0, a2 / b0, b1 / b0, b2 / b0)


def vintage_eq(shape: str, sr: float, frequency_hz: float, q: float,
               gain_db: float) -> tuple[float, float, float, float, float]:
    """juce::dsp::IIR::Coefficients makePeakFilter / makeLowShelf / makeHighShelf
    (what pedalboard's PeakFilter / LowShelfFilter / HighShelfFilter run)."""
    if gain_db == 0.0 or sr <= 0:
        return (1.0, 0.0, 0.0, 0.0, 0.0)
    f0 = min(max(float(frequency_hz), 2.0), sr * 0.45)
    q = max(float(q), 1e-3)
    A = math.sqrt(max(0.0, 10.0 ** (gain_db / 20.0)))
    omega = 2.0 * math.pi * f0 / sr
    if shape == "peak":
        alpha = math.sin(omega) / (q * 2.0)
        c2 = -2.0 * math.cos(omega)
        b = (1.0 + alpha * A, c2, 1.0 - alpha * A)
        a = (1.0 + alpha / A, c2, 1.0 - alpha / A)
    else:
        am1, ap1 = A - 1.0, A + 1.0
        coso = math.cos(omega)
        beta = math.sin(omega) * math.sqrt(A) / q
        if shape == "low":
            b = (A * (ap1 - am1 * coso + beta), A * 2.0 * (am1 - ap1 * coso), A * (ap1 - am1 * coso - beta))
            a = (ap1 + am1 * coso + beta, -2.0 * (am1 + ap1 * coso), ap1 + am1 * coso - beta)
        else:
            b = (A * (ap1 + am1 * coso + beta), A * -2.0 * (am1 + ap1 * coso), A * (ap1 + am1 * coso - beta))
            a = (ap1 - am1 * coso + beta, 2.0 * (am1 - ap1 * coso), ap1 - am1 * coso - beta)
    return (b[0] / a[0], b[1] / a[0], b[2] / a[0], a[1] / a[0], a[2] / a[0])


def eq_band(shape: str, sr: float, frequency_hz: float, q: float, gain_db: float,
            vintage: bool = False) -> tuple[float, float, float, float, float]:
    design = vintage_eq if vintage else matched_eq
    return design(shape, sr, frequency_hz, q, gain_db)


def magnitude_db(coeffs, frequency_hz, sr: float):
    """|H| in dB of one section at ``frequency_hz`` (scalar or array)."""
    b0, b1, b2, a1, a2 = coeffs
    z = np.exp(-1j * 2.0 * np.pi * np.asarray(frequency_hz, dtype=np.float64) / sr)
    h = (b0 + b1 * z + b2 * z * z) / (1.0 + a1 * z + a2 * z * z)
    return 20.0 * np.log10(np.abs(h))


# pedalboard's defaults (float32(1/sqrt(2)) for q).
_DEFAULT_Q = 0.7071067690849304


def _apply_eq(audio: np.ndarray, sr: int, shape: str, cutoff_frequency_hz: float = 440.0,
              gain_db: float = 0.0, q: float = _DEFAULT_Q, vintage: float = 0.0) -> np.ndarray:
    """One EQ band along the last axis; gain 0 returns the input unchanged."""
    x = np.asarray(audio, dtype=np.float64)
    if gain_db == 0.0:
        return x
    from scipy.signal import sosfilt

    b0, b1, b2, a1, a2 = eq_band(shape, sr, cutoff_frequency_hz, q, gain_db, vintage >= 0.5)
    return sosfilt(np.array([[b0, b1, b2, 1.0, a1, a2]]), x, axis=-1)


def _apply_peak_filter(audio: np.ndarray, sr: int, **params) -> np.ndarray:
    return _apply_eq(audio, sr, "peak", **params)


def _apply_low_shelf(audio: np.ndarray, sr: int, **params) -> np.ndarray:
    return _apply_eq(audio, sr, "low", **params)


def _apply_high_shelf(audio: np.ndarray, sr: int, **params) -> np.ndarray:
    return _apply_eq(audio, sr, "high", **params)
