"""EQ fitting, loudness prediction and master guard rails (EQ-FIT).

Three things every service path that proposes a corrective EQ shares:

* **A least-squares fit over the real band responses.** ``fit_eq_gains``
  takes a fixed set of proposed bands (shape, frequency, Q) and solves their
  gains together: B holds each band's dB magnitude response per dB of gain -
  the renderer's own design (``dsp_eq.eq_band``, the matched biquads) sampled
  on the target's band grid - and

      g* = argmin  (1/K) sum_k w_k^2 ((B g + c)_k - d_k)^2  +  lambda ||g||^2

  with d the wanted correction, c a free level offset (the target is a
  level-free tonal balance; level is the make-up gain's job, not the EQ's),
  w the loudness weighting below and lambda = ``FIT_LAMBDA``. Gains are then
  clipped to the range and the clipped ones held at their bound while the rest
  are solved again (active set); each pass also re-linearises B at the current
  gains (a matched band's dB response is odd in its gain but not exactly
  proportional to it). Averaging the delta per band group and inverting it -
  the old match-EQ - ignored that wide neighbouring bells add up, so the
  summed response overshot the target where they overlap.
* **Weighting.** ``loudness_weights`` is the BS.1770 K-weighting magnitude
  relative to 1 kHz, floored at 0.25, with the bands above 16 kHz halved: an
  equal-loudness-ish weight - errors below ~40 Hz and in the top octave count
  less, the 2-10 kHz presence region (where K-weighting is +4 dB) counts more.
  It is the loudness model's own ear curve, so the fit and the loudness
  prediction below agree on what matters.
* **A loudness prediction.** ``predict_loudness_change_db`` is the K-weighted
  loudness change of an EQ on a track's average power spectrum:
  dL = 10 log10( sum_k |H_k|^2 W_k S_k / sum_k W_k S_k ), W = |K-weighting|^2.
  A suggested EQ is followed by a Gain of -dL (``makeup_gain_effect``) so it
  cannot win an A/B by being louder. (Ungated and spectrum-only: the gated
  integrated LUFS of a real track moves within a few tenths of it.)

**Master guard rails.** ``MASTER_EQ_MAX_GAIN_DB`` (4 dB) and
``MASTER_EQ_MAX_Q`` (Q 1.5, RBJ / matched-design Q: f0 over the bandwidth
between the bell's half-gain points; a larger Q is narrower) cap an EQ fix on
a master - ``apply_master_eq_caps``. The native mapper uses the same numbers
(``khensu/mixerchain/RecommendationDspMapper.h`` kMasterEqMaxGainDb /
kMasterEqMaxQ).
"""
from __future__ import annotations

import math
from typing import Any, Iterable, Sequence

import numpy as np

from khensu_services.copilot.dsp_eq import eq_band, magnitude_db

# Effect name -> dsp_eq shape.
EQ_SHAPES = {"PeakFilter": "peak", "LowShelfFilter": "low", "HighShelfFilter": "high"}
_DEFAULT_Q = 0.7071067690849304     # dsp_eq / pedalboard default

MASTER_EQ_MAX_GAIN_DB = 4.0
MASTER_EQ_MAX_Q = 1.5

FIT_LAMBDA = 0.005                  # gain^2 penalty (dB^2), per the weighted mean-square error
_WEIGHT_FLOOR = 0.25
_TOP_BAND_HZ = 16000.0
_LINEARISE_DB = 1.0                 # B's columns at a near-zero gain


# --- responses ---------------------------------------------------------------

def band_response_db(shape: str, frequency_hz: float, q: float, gain_db: float,
                     freqs: np.ndarray, sr: float, vintage: bool = False) -> np.ndarray:
    """dB magnitude of one band (the renderer's design) at ``freqs``."""
    f = np.asarray(freqs, dtype=np.float64)
    if gain_db == 0.0:
        return np.zeros_like(f)
    f = np.minimum(f, 0.5 * sr)
    return magnitude_db(eq_band(shape, sr, frequency_hz, q, gain_db, vintage), f, sr)


def chain_eq_response_db(effects: Iterable[dict[str, Any]], freqs: np.ndarray, sr: float) -> np.ndarray:
    """Summed dB response of the EQ stages in an apply_chain effect list
    (other effects are ignored)."""
    total = np.zeros_like(np.asarray(freqs, dtype=np.float64))
    for e in effects:
        shape = EQ_SHAPES.get(str(e.get("effect")))
        if shape is None:
            continue
        p = e.get("parameters") or {}
        total = total + band_response_db(
            shape, float(p.get("cutoff_frequency_hz", 440.0)), float(p.get("q", _DEFAULT_Q)),
            float(p.get("gain_db", 0.0)), freqs, sr, float(p.get("vintage", 0.0)) >= 0.5)
    return total


# --- loudness ----------------------------------------------------------------

def k_weighting_power(freqs: np.ndarray, sr: float) -> np.ndarray:
    """|H_K(f)|^2 of the BS.1770 K-weighting (loudness.py's coefficients)."""
    from khensu_services.analysis.loudness import k_weighting_coefficients
    f = np.minimum(np.asarray(freqs, dtype=np.float64), 0.5 * sr)
    z = np.exp(-1j * 2.0 * np.pi * f / sr)
    h = np.ones_like(z)
    for b, a in k_weighting_coefficients(int(round(sr))):
        h = h * (b[0] + b[1] * z + b[2] * z * z) / (a[0] + a[1] * z + a[2] * z * z)
    return np.abs(h) ** 2


def loudness_weights(freqs: np.ndarray, sr: float) -> np.ndarray:
    """The fit's per-band weight (see the module docstring)."""
    f = np.asarray(freqs, dtype=np.float64)
    ref = float(k_weighting_power(np.array([1000.0]), sr)[0])
    w = np.sqrt(k_weighting_power(f, sr) / max(ref, 1e-20))
    w = np.maximum(w, _WEIGHT_FLOOR)
    w[f > _TOP_BAND_HZ] *= 0.5
    return w


def track_power_spectrum(y: np.ndarray, sr: int, n_fft: int = 8192) -> tuple[np.ndarray, np.ndarray]:
    """``(freqs, power)``: the per-bin power averaged over Hann frames and
    over channels (``y`` is (frames, channels) as soundfile reads it, or 1-D).
    Loudness sums channel powers, so the channels' mean spectrum - not the
    mono fold-down, which loses the side - is what it sees."""
    from khensu_services.analysis.dsp_metrics import averaged_power_spectrum
    x = np.asarray(y, dtype=np.float64)
    chans = [x] if x.ndim == 1 else [x[:, c] for c in range(x.shape[1])]
    n = int(min(n_fft, max(256, 1 << int(math.floor(math.log2(max(len(chans[0]), 256)))))))
    power = np.mean([averaged_power_spectrum(c, n) for c in chans], axis=0)
    return np.fft.rfftfreq(n, d=1.0 / sr), power


def predict_loudness_change_db(eq_response_db: np.ndarray, freqs: np.ndarray, power: np.ndarray,
                               sr: float) -> float:
    """K-weighted loudness change (dB) of an EQ whose response is
    ``eq_response_db`` at ``freqs`` on a track whose average power spectrum
    is ``power`` at the same bins. 0 for silence."""
    w = k_weighting_power(freqs, sr) * np.asarray(power, dtype=np.float64)
    den = float(np.sum(w))
    if not den > 0.0:
        return 0.0
    num = float(np.sum(w * 10.0 ** (np.asarray(eq_response_db, dtype=np.float64) / 10.0)))
    return 10.0 * math.log10(max(num, 1e-30) / den)


def makeup_gain_effect(effects: Sequence[dict[str, Any]], freqs: np.ndarray, power: np.ndarray, sr: float,
                       min_db: float = 0.1) -> tuple[dict[str, Any] | None, float]:
    """``(Gain effect or None, predicted dL)``: the stage that holds the
    track's loudness where it was after the EQ stages in ``effects``."""
    d_l = predict_loudness_change_db(chain_eq_response_db(effects, freqs, sr), freqs, power, sr)
    if abs(d_l) < min_db:
        return None, d_l
    return {"effect": "Gain", "parameters": {"gain_db": round(-d_l, 2)}}, d_l


# --- fitting -----------------------------------------------------------------

def _columns(bands: Sequence[tuple[str, float, float]], gains: np.ndarray, freqs: np.ndarray,
             sr: float) -> np.ndarray:
    """B: each band's dB response per dB of gain, linearised at its current gain."""
    cols = []
    for (shape, fc, q), g in zip(bands, gains):
        at = abs(float(g)) if abs(float(g)) >= 0.1 else _LINEARISE_DB
        cols.append(band_response_db(shape, fc, q, at, freqs, sr) / at)
    return np.stack(cols, axis=1) if cols else np.zeros((len(freqs), 0))


def fit_eq_gains(freqs: np.ndarray, target_db: np.ndarray, bands: Sequence[tuple[str, float, float]],
                 sr: float, max_gain_db: float, weights: np.ndarray | None = None,
                 lam: float = FIT_LAMBDA, min_gain_db: float = 0.0, passes: int = 4) -> np.ndarray:
    """Gains (dB) of ``bands`` [(shape, frequency_hz, q)] whose summed real
    response best matches ``target_db`` at ``freqs`` up to a level offset.
    Gains under ``min_gain_db`` are dropped (held at 0) and the rest refitted."""
    f = np.asarray(freqs, dtype=np.float64)
    d = np.asarray(target_db, dtype=np.float64)
    n = len(bands)
    g = np.zeros(n)
    if n == 0 or f.size == 0:
        return g
    w = loudness_weights(f, sr) if weights is None else np.asarray(weights, dtype=np.float64)
    w2 = w * w
    w2 = w2 / max(float(np.mean(w2)), 1e-20)
    k = float(f.size)
    lo, hi = -abs(max_gain_db), abs(max_gain_db)
    fixed = np.zeros(n, dtype=bool)     # held at a bound, or dropped at 0
    for _ in range(max(1, passes) + 2):
        B = _columns(bands, g, f, sr)
        A = np.concatenate([B, np.ones((f.size, 1))], axis=1)      # + the free offset
        free = np.concatenate([~fixed, [True]])
        r = d - B[:, fixed] @ g[fixed]
        Af = A[:, free]
        reg = np.full(Af.shape[1], lam)
        reg[-1] = 0.0                                              # the offset is free
        lhs = (Af.T * w2) @ Af / k + np.diag(reg)
        rhs = (Af.T * w2) @ r / k
        sol = np.linalg.lstsq(lhs, rhs, rcond=None)[0]
        new = g.copy()
        new[~fixed] = sol[:-1]
        over = ~fixed & ((new < lo) | (new > hi))
        new = np.clip(new, lo, hi)
        fixed |= over
        converged = not over.any() and float(np.max(np.abs(new - g))) < 0.01
        g = new
        if converged:
            break
    if min_gain_db > 0.0:
        small = ~fixed & (np.abs(g) < min_gain_db)
        if small.any() and not small.all():
            g[small] = 0.0
            keep = [i for i in range(n) if not small[i]]
            sub = fit_eq_gains(f, d, [bands[i] for i in keep], sr, max_gain_db, w, lam, min_gain_db, passes)
            g = np.zeros(n)
            g[keep] = sub
        elif small.all():
            g[:] = 0.0
    return g


def q_for_octaves(octaves: float) -> float:
    """The RBJ Q whose bandwidth is ``octaves`` (between the half-gain points)."""
    n = max(float(octaves), 0.05)
    return math.sqrt(2.0 ** n) / (2.0 ** n - 1.0)


# --- master guard rails ------------------------------------------------------

def apply_master_eq_caps(effects: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Clamp every EQ stage to the master guard rails in place: gain within
    +/-``MASTER_EQ_MAX_GAIN_DB``, Q at most ``MASTER_EQ_MAX_Q`` (no narrower).
    Returns ``effects``."""
    for e in effects:
        if str(e.get("effect")) not in EQ_SHAPES:
            continue
        p = e.setdefault("parameters", {})
        if "gain_db" in p:
            p["gain_db"] = float(min(MASTER_EQ_MAX_GAIN_DB, max(-MASTER_EQ_MAX_GAIN_DB, float(p["gain_db"]))))
        if "q" in p:
            p["q"] = float(min(MASTER_EQ_MAX_Q, float(p["q"])))
    return effects
