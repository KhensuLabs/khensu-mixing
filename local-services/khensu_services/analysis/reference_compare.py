# local-services/khensu_services/analysis/reference_compare.py
"""Per-band comparison of a mix against a reference: tone, width, phase, punch.

One frequency axis, four lines, so tone, stereo image, mono safety and
dynamics can be read together:

* ``tone_delta_db``  - level-independent tonal balance, mix minus reference
  (dB of mean band power minus the band mean on each side, as
  ``reference_spectral_delta.average_tonal_delta``). Inside ``tolerance_db``
  the band counts as matched.
* ``width_delta_db`` - side-to-mid power ratio, mix minus reference (dB);
  positive = the mix is wider in that band.
* ``mix_correlation`` / ``ref_correlation`` - L/R correlation of the band
  over the whole file (sum Re(L R*) / sqrt(sum|L|^2 sum|R|^2) on the STFT);
  below 0 the band cancels in mono.
* ``punch_delta_db`` - peak-to-average of the band's short-time level
  (95th percentile minus mean, in dB, over the frames that are not silent),
  mix minus reference; negative = the mix's band is more compressed.

``match_percent`` is ``100 - 10 x`` the mean absolute tone delta over the
bands from 40 Hz to 16 kHz, clipped to 0..100: a 2 dB average deviation
reads 80. It is a summary for the display, not a graded finding.

Both files are measured on ONE shared band-edge set with the same FFT bin
width in Hz (``reference_spectral_delta.shared_band_edges``), so band b is
the same frequencies at any pair of sample rates. Whole-track STFTs run in
bounded batches (``dsp_metrics.stft_batches``); memory is frames x bands.
"""
from __future__ import annotations

from typing import Any

import numpy as np
import numpy.typing as npt

from khensu_services.analysis.reference_spectral_delta import _n_fft, shared_band_edges

TOLERANCE_DB = 3.0
# Octave-wide bands from 20 Hz: coarse enough that a whole song's balance is
# stable, fine enough to tell low-mids from mids.
N_BANDS = 10
# Frames more than this far below the band's loudest frame are left out of
# the punch statistic (fade-ins, gaps), like a relative loudness gate.
_PUNCH_GATE_DB = 40.0
_MATCH_LO_HZ, _MATCH_HI_HZ = 40.0, 16000.0
_MATCH_DB_TO_PERCENT = 10.0


def _load_stereo(path: str) -> tuple[npt.NDArray, npt.NDArray, int]:
    from khensu_services.analysis.context import load_audio
    y, sr = load_audio(path, sr=None, mono=False)
    y = np.asarray(y, dtype=np.float64)
    if y.ndim == 1:
        return y, y, int(sr)
    if y.shape[0] == 1:
        return y[0], y[0], int(sr)
    return y[0], y[1], int(sr)


def _band_stats(left: npt.NDArray, right: npt.NDArray, sr: int,
                edges: npt.NDArray) -> tuple[dict[str, npt.NDArray], npt.NDArray]:
    """Whole-file per-band powers (L, R, mid, side, cross), and the
    ``(frames, bands)`` mid band power for the punch statistic."""
    from khensu_services.analysis.dsp_metrics import _bincount_rows, band_bin_index, stft_batches

    n_fft = _n_fft(sr)
    hop = n_fft // 2
    n_bands = len(edges) - 1
    band_of_bin, valid = band_bin_index(np.fft.rfftfreq(n_fft, d=1.0 / sr), edges)
    acc = {k: np.zeros(n_bands) for k in ("ll", "rr", "lr", "mid", "side")}
    mid_frames: list[npt.NDArray] = []
    for (_, sl), (_, sr_) in zip(stft_batches(left, n_fft, hop), stft_batches(right, n_fft, hop)):
        m = 0.5 * (sl + sr_)
        s = 0.5 * (sl - sr_)
        pl = sl.real ** 2 + sl.imag ** 2
        pr = sr_.real ** 2 + sr_.imag ** 2
        cross = sl.real * sr_.real + sl.imag * sr_.imag  # Re(L R*)
        pm = m.real ** 2 + m.imag ** 2
        ps = s.real ** 2 + s.imag ** 2
        bm = _bincount_rows(pm, band_of_bin, valid, n_bands)
        mid_frames.append(bm)
        acc["ll"] += _bincount_rows(pl, band_of_bin, valid, n_bands).sum(axis=0)
        acc["rr"] += _bincount_rows(pr, band_of_bin, valid, n_bands).sum(axis=0)
        acc["lr"] += _bincount_rows(cross, band_of_bin, valid, n_bands).sum(axis=0)
        acc["side"] += _bincount_rows(ps, band_of_bin, valid, n_bands).sum(axis=0)
        acc["mid"] += bm.sum(axis=0)
    frames = np.concatenate(mid_frames, axis=0) if mid_frames else np.zeros((0, n_bands))
    return acc, frames


def _balance_db(power: npt.NDArray) -> npt.NDArray:
    db = 10.0 * np.log10(power + 1e-12)
    return db - db.mean()


def _correlation(st: dict[str, npt.NDArray]) -> npt.NDArray:
    denom = np.sqrt(st["ll"] * st["rr"])
    return np.where(denom > 1e-12, st["lr"] / np.maximum(denom, 1e-12), 1.0)


def _width_db(st: dict[str, npt.NDArray]) -> npt.NDArray:
    return 10.0 * np.log10((st["side"] + 1e-12) / (st["mid"] + 1e-12))


def _punch_db(mid_frames: npt.NDArray) -> npt.NDArray:
    """Per band: 95th percentile minus mean of the band's frame level (dB),
    over frames within ``_PUNCH_GATE_DB`` of the band's loudest frame."""
    n_bands = mid_frames.shape[1]
    out = np.zeros(n_bands)
    if mid_frames.shape[0] < 4:
        return out
    db = 10.0 * np.log10(mid_frames + 1e-12)
    for b in range(n_bands):
        col = db[:, b]
        kept = col[col >= col.max() - _PUNCH_GATE_DB]
        if kept.size >= 4:
            out[b] = float(np.percentile(kept, 95) - kept.mean())
    return out


def compare_profiles(left_t: npt.NDArray, right_t: npt.NDArray, sr_t: int,
                     left_r: npt.NDArray, right_r: npt.NDArray, sr_r: int,
                     n_bands: int = N_BANDS) -> dict[str, Any]:
    """The comparison on decoded audio (the route and the tests both use it)."""
    edges = shared_band_edges(n_bands, sr_t, sr_r)
    mix, mix_frames = _band_stats(left_t, right_t, sr_t, edges)
    ref, ref_frames = _band_stats(left_r, right_r, sr_r, edges)

    tone = _balance_db(mix["mid"]) - _balance_db(ref["mid"])
    width = _width_db(mix) - _width_db(ref)
    corr_m, corr_r = _correlation(mix), _correlation(ref)
    punch = _punch_db(mix_frames) - _punch_db(ref_frames)

    centres = np.sqrt(edges[:-1] * edges[1:])
    in_match = (centres >= _MATCH_LO_HZ) & (centres <= _MATCH_HI_HZ)
    mad = float(np.mean(np.abs(tone[in_match]))) if in_match.any() else float(np.mean(np.abs(tone)))
    match = float(np.clip(100.0 - _MATCH_DB_TO_PERCENT * mad, 0.0, 100.0))

    bands = []
    for i in range(len(edges) - 1):
        bands.append({
            "lo_hz": round(float(edges[i]), 1),
            "hi_hz": round(float(edges[i + 1]), 1),
            "tone_delta_db": round(float(tone[i]), 2),
            "width_delta_db": round(float(width[i]), 2),
            "mix_correlation": round(float(corr_m[i]), 3),
            "ref_correlation": round(float(corr_r[i]), 3),
            "punch_delta_db": round(float(punch[i]), 2),
        })
    return {
        "tolerance_db": TOLERANCE_DB,
        "match_percent": round(match, 1),
        "mean_abs_tone_delta_db": round(mad, 2),
        "bands": bands,
    }


def analyze_reference_compare(target_path: str, reference_path: str) -> dict[str, Any]:
    lt, rt, srt = _load_stereo(target_path)
    lr, rr, srr = _load_stereo(reference_path)
    return compare_profiles(lt, rt, srt, lr, rr, srr)
