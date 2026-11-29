"""Alignment of two versions of the same material (GCC-PHAT).

One shared answer to "how far is B behind A, and is B the same material?":
the processing latency the gain X-ray undoes, the encoder delay the stream
preview undoes, and the offset the desktop applies before an A/B of two
versions (``/analyze/align``).

**Method.** Generalised cross-correlation with the phase transform: the
cross-spectra ``G_k = B_k . conj(A_k)`` of up to 32 frames spread over the
files are summed and whitened by the sum of their magnitudes
(``W = sum G_k / (sum |G_k| + eps)``): each bin keeps only its phase, so a
heavy EQ on one side, which changes magnitudes, does not move the peak, and
its weight is the bin's phase consistency across the frames (1 for the same
material, small for unrelated material). The band is 40 Hz .. 16 kHz (a lossy
codec's empty top band carries no phase). ``r = IFFT(W)`` peaks at the
lag; the peak is refined below a sample by evaluating the band-limited
correlation on a 1/16-sample grid around it and fitting a parabola through
the best three points.

**Confidence.** Two measures, both needed: the peak against the
correlation's noise floor (RMS over the search window away from the peak) -
unrelated noise gives about 4-5, the same material well over 100 even at
0 dB SNR - and the coherence (the normalised peak, 0..1) - the same material
0.3-0.9 (0.2 at -6 dB SNR), unrelated material under 0.1 unless it shares
phase-locked steady tones. ``confidence`` is the smaller of the two mapped
onto 0..1 (PNR 8..30, coherence 0.05..0.25) and ``same_material`` is
``confidence >= 0.5``.

**Memory.** Never a whole-track FFT: frames of a power-of-two length (at
least four times the search window), each FFT'd on its own. A 5-minute
48 kHz file with a 3 s search window costs a few tens of MB.

Sign: a positive ``lag_samples`` means B is late - ``b[n] ~ a[n - lag]`` -
so B lines up with A after its first ``lag`` samples are skipped.
"""
from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Any

import numpy as np
import numpy.typing as npt

BAND_LO_HZ = 40.0
BAND_HI_HZ = 16000.0
#: Peak-to-noise ratios and coherences mapped onto confidence 0 and 1.
PNR_FLOOR = 8.0
PNR_FULL = 30.0
COHERENCE_FLOOR = 0.05
COHERENCE_FULL = 0.25
SAME_MATERIAL_CONFIDENCE = 0.5
_MIN_EXCERPT = 1 << 10
_MIN_FRAME = 1 << 14                # ~0.37 s at 44.1 kHz
_FINE_STEP = 1.0 / 16.0
_GUARD = 32                         # samples either side of the peak left out of the noise floor


@dataclass(frozen=True)
class Alignment:
    lag_samples: float          # B late by this many samples (fractional)
    confidence: float           # 0..1
    same_material: bool
    peak_to_noise: float
    coherence: float            # normalised peak height, 0..1 (1 = identical phase)
    polarity_inverted: bool
    search_samples: int         # the search window actually used, +/- samples
    analysed_samples: int       # total samples in the frames

    @property
    def lag_int(self) -> int:
        """The lag rounded to a whole sample, 0 when not the same material."""
        return int(round(self.lag_samples)) if self.same_material else 0


def _confidence(pnr: float, coherence: float) -> float:
    if math.isnan(pnr) or math.isnan(coherence):
        return 0.0
    by_pnr = float(np.clip((pnr - PNR_FLOOR) / (PNR_FULL - PNR_FLOOR), 0.0, 1.0))
    by_coh = float(np.clip((coherence - COHERENCE_FLOOR) / (COHERENCE_FULL - COHERENCE_FLOOR), 0.0, 1.0))
    return min(by_pnr, by_coh)


def _pow2_floor(n: int) -> int:
    return 1 << (int(n).bit_length() - 1) if n >= 1 else 0


def _pow2_ceil(n: int) -> int:
    return 1 << max(0, int(n - 1).bit_length())


def _frame_starts(n: int, length: int, count: int) -> list[int]:
    if count <= 1 or n <= length:
        return [max(0, (n - length) // 2)]
    span = n - length
    return [int(round(span * i / (count - 1))) for i in range(count)]


def _empty(search: int) -> Alignment:
    return Alignment(0.0, 0.0, False, 0.0, 0.0, False, search, 0)


def gcc_phat(a: npt.ArrayLike, b: npt.ArrayLike, sr: int, *, max_lag_sec: float = 0.25,
             region_sec: float | None = None, max_frames: int = 32) -> Alignment:
    """How far ``b`` lags ``a`` (mono, same sample rate). See the module doc.

    ``region_sec`` limits the analysis to the start of the files (the gain
    X-ray's first 30 s); ``None`` spreads the frames over the overlap."""
    a = np.asarray(a)
    b = np.asarray(b)
    if a.ndim > 1:
        a = a.mean(axis=0) if a.shape[0] < a.shape[-1] else a.mean(axis=1)
    if b.ndim > 1:
        b = b.mean(axis=0) if b.shape[0] < b.shape[-1] else b.mean(axis=1)
    n = min(a.shape[0], b.shape[0])
    if region_sec is not None:
        n = min(n, int(region_sec * sr))
    max_lag = max(1, int(max_lag_sec * sr))
    length = min(_pow2_ceil(max(4 * max_lag, _MIN_FRAME)), _pow2_floor(n))
    if length < _MIN_EXCERPT:
        return _empty(max_lag)
    max_lag = min(max_lag, length // 4)
    nfft = 2 * length
    count = max(1, min(int(max_frames), (n - length) // (length // 2) + 1))
    freqs = np.fft.rfftfreq(nfft, d=1.0 / sr)
    band = (freqs >= BAND_LO_HZ) & (freqs <= min(BAND_HI_HZ, 0.45 * sr))
    if not np.any(band):
        return _empty(max_lag)

    # Sum of the frames' cross-spectra and of their magnitudes: their ratio
    # is each bin's phase consistency across the frames (1 = the same delay
    # everywhere, ~1/sqrt(frames) for unrelated material).
    nb = int(np.count_nonzero(band))
    cross = np.zeros(nb, dtype=np.complex128)
    total = np.zeros(nb, dtype=np.float64)
    for s in _frame_starts(n, length, count):
        xa = np.asarray(a[s:s + length], dtype=np.float64)
        xb = np.asarray(b[s:s + length], dtype=np.float64)
        g = (np.fft.rfft(xb, nfft) * np.conj(np.fft.rfft(xa, nfft)))[band]
        cross += g
        total += np.abs(g)
        del xa, xb, g
    mean_mag = float(np.mean(total))
    if not math.isfinite(mean_mag) or mean_mag <= 0.0:
        return _empty(max_lag)
    w = cross / (total + 1e-4 * mean_mag)
    m = w.shape[0]

    full = np.zeros(nfft // 2 + 1, dtype=np.complex128)
    full[band] = w
    r = np.fft.irfft(full, nfft) * (nfft / (2.0 * m))     # ~1 at a perfect peak
    del full
    window = np.concatenate([r[nfft - max_lag:], r[:max_lag + 1]])   # lags -max_lag..+max_lag
    i = int(np.argmax(np.abs(window)))
    peak = float(window[i])
    lag0 = i - max_lag
    mask = np.ones(window.shape[0], dtype=bool)
    mask[max(0, i - _GUARD):i + _GUARD + 1] = False
    rest = window[mask]
    noise = float(np.sqrt(np.mean(rest ** 2))) if rest.size else 0.0
    pnr = abs(peak) / noise if noise > 0 else float("inf")

    # Sub-sample: the band-limited correlation on a fine grid, then a parabola.
    omega = 2.0 * np.pi * freqs[band] / sr                    # rad / sample
    sign = 1.0 if peak >= 0 else -1.0
    grid = lag0 + np.arange(-16, 17) * _FINE_STEP
    vals = np.array([sign * float(np.sum((w * np.exp(1j * omega * t)).real)) for t in grid])
    k = int(np.argmax(vals))
    lag = float(grid[k])
    if 0 < k < len(vals) - 1:
        y0, y1, y2 = vals[k - 1], vals[k], vals[k + 1]
        den = y0 - 2.0 * y1 + y2
        if den < 0:
            lag += float(0.5 * (y0 - y2) / den) * _FINE_STEP
    coherence = float(np.clip(vals[k] / m, 0.0, 1.0))
    conf = _confidence(pnr, coherence)
    return Alignment(lag_samples=lag, confidence=conf, same_material=conf >= SAME_MATERIAL_CONFIDENCE,
                     peak_to_noise=float(min(pnr, 1e6)), coherence=coherence,
                     polarity_inverted=peak < 0, search_samples=max_lag,
                     analysed_samples=count * length)


def apply_lag(reference: np.ndarray, signal: np.ndarray, lag: int) -> np.ndarray:
    """``signal`` (``(frames, ch)``) shifted by a whole-sample ``lag`` (B late
    by ``lag``) and cut / zero-padded to ``reference``'s length."""
    n = reference.shape[0]
    if lag >= 0:
        out = signal[lag:lag + n]
    else:
        out = np.concatenate([np.zeros((-lag, signal.shape[1])), signal[:n + lag]], axis=0)
    if out.shape[0] < n:
        out = np.concatenate([out, np.zeros((n - out.shape[0], signal.shape[1]))], axis=0)
    return np.asarray(out, dtype=np.float64)


def analyze_alignment(reference_path: str, target_path: str, max_lag_ms: float = 3000.0) -> dict[str, Any]:
    """Blocking: the ``/analyze/align`` result - how far ``target_path`` lags
    ``reference_path`` and whether it is the same material. The target is
    decoded at the reference's sample rate, so lags are in reference samples."""
    from khensu_services.analysis.context import load_audio

    a, sr_a = load_audio(reference_path, sr=None, mono=True)
    sr_a = int(sr_a)
    import soundfile as sf
    try:
        sr_b = int(sf.info(target_path).samplerate)
    except Exception:           # a format soundfile can't read: whatever the decoder gives
        sr_b = 0
    b, sr_rs = load_audio(target_path, sr=sr_a, mono=True)
    if not sr_b:
        sr_b = int(sr_rs)
    res = gcc_phat(a, b, sr_a, max_lag_sec=max(0.001, float(max_lag_ms) / 1000.0))
    return {
        "lag_samples": round(res.lag_samples, 3),
        "lag_ms": round(1000.0 * res.lag_samples / sr_a, 3),
        "confidence": round(res.confidence, 3),
        "same_material": bool(res.same_material),
        "peak_to_noise": round(res.peak_to_noise, 2),
        "coherence": round(res.coherence, 3),
        "polarity_inverted": bool(res.polarity_inverted),
        "search_ms": round(1000.0 * res.search_samples / sr_a, 1),
        "analysed_sec": round(res.analysed_samples / sr_a, 2),
        "sample_rate_reference": sr_a,
        "sample_rate_target": sr_b,
    }
