# local-services/khensu_services/analysis/extended_analyzer.py
"""
Extended audio analysis: harshness, sibilance, mono compatibility, translation risk, resonance.
All functions are stateless and take numpy arrays.
"""
from __future__ import annotations
import numpy as np
import numpy.typing as npt
from typing import Any

from khensu_services.analysis.dsp_metrics import stereo_correlation, stereo_width


# ---------------------------------------------------------------------------
# Frequency band definitions for mono compat analysis
# ---------------------------------------------------------------------------
_BANDS: dict[str, tuple[float, float]] = {
    "sub":       (20.0,   80.0),
    "bass":      (80.0,  250.0),
    "midrange":  (250.0, 2000.0),
    "upper_mid": (2000.0, 6000.0),
    "air":       (6000.0, 20000.0),
}


def _bandpass(y: npt.NDArray, sr: int, low_hz: float, high_hz: float) -> npt.NDArray:
    """Causal (``sosfilt``, NOT zero-phase) 4th-order Butterworth band-pass.
    Returns a mono array. Only band RMS ratios are taken from it, so the
    filter's phase delay does not matter. (DSP-14)

    Accepts mono (1-D) or multi-channel (2-D shape: channels × samples).
    Always reduces to mono via mean(axis=0) before filtering.
    """
    from scipy import signal as sig  # lazy: scipy.signal is ~0.9 s of service start-up (PERF-4)

    nyq = sr * 0.5
    low = max(low_hz / nyq, 1e-6)
    high = min(high_hz / nyq, 1.0 - 1e-6)
    if low >= high:
        return np.zeros(y.shape[-1])
    sos = sig.butter(4, [low, high], btype="band", output="sos")
    mono = y.mean(axis=0) if y.ndim == 2 else y
    return np.asarray(sig.sosfilt(sos, mono))


def _amplitude_norm(window: npt.NDArray) -> float:
    """|rfft| divisor that maps a sinusoid of peak amplitude A to A (so
    20*log10 of the result is dBFS: a full-scale sine reads 0 dB)."""
    return float(np.sum(window)) / 2.0


def _averaged_spectrum(mono: npt.NDArray, sr: int, n_fft: int = 4096) -> tuple[npt.NDArray, npt.NDArray]:
    """Return (freqs, averaged magnitude spectrum) over the full track using
    overlapping windows, normalised to sinusoid peak amplitude (dBFS-ready).

    The magnitude is the RMS over frames, ``sqrt(mean |X|^2)`` from the
    shared ``dsp_metrics.averaged_power_spectrum`` - the power average, so a
    fluctuating component is not under-weighted (DSP-15). A steady sinusoid
    reads the same as before."""
    from khensu_services.analysis.dsp_metrics import averaged_power_spectrum

    spectrum = np.sqrt(averaged_power_spectrum(mono, n_fft))
    freqs = np.fft.rfftfreq(n_fft, d=1.0 / sr)
    return freqs, spectrum / _amplitude_norm(np.hanning(n_fft))


# ---------------------------------------------------------------------------
# Harshness detection (2.5–5.0 kHz transient energy)
# ---------------------------------------------------------------------------
#: TUNE-9 harshness measure: the 2.5-5 kHz band's level per Hz against the
#: mean of its neighbours' (1-2.5 kHz and 5-10 kHz), in dB - a bump in the
#: presence range, not overall brightness. The old ratio (2.5-5 kHz over
#: 500 Hz-8 kHz) also rose with any bright master: it fired on 14% of tracks
#: given a broad +10 dB high shelf and caught 56% of +8 dB, Q 1 bells at
#: 3.5 kHz at a 10% fire rate. The bump catches 66% at the same fire rate and
#: fires on none of the shelved tracks (209 lossless originals,
#: two-minute middle excerpts).
#: The edge is the bump's 90th percentile on those releases (3.8 dB), mapped
#: to the recommender's threshold 0.35; each HARSH_DB_PER_UNIT dB beyond it
#: adds 1.0.
HARSH_EDGE_DB = 3.8
HARSH_EDGE_SCORE = 0.35
HARSH_DB_PER_UNIT = 10.0
HARSH_BANDS = ((1000.0, 2500.0), (2500.0, 5000.0), (5000.0, 10000.0))


def harshness_from_bands(ms_low: float, ms_harsh: float, ms_high: float, sr: int) -> float:
    """The 0-1 harshness score from the mean-square levels of HARSH_BANDS
    (TUNE-9): the presence band's level per Hz over the mean of its
    neighbours' (geometric, in dB)."""
    top = min(HARSH_BANDS[2][1], 0.45 * sr)
    if top <= HARSH_BANDS[2][0] + 500.0 or min(ms_low, ms_harsh, ms_high) <= 1e-18:
        return 0.0
    widths = (HARSH_BANDS[0][1] - HARSH_BANDS[0][0], HARSH_BANDS[1][1] - HARSH_BANDS[1][0], top - HARSH_BANDS[2][0])
    d_low, d_harsh, d_high = (10.0 * np.log10(ms / w) for ms, w in zip((ms_low, ms_harsh, ms_high), widths))
    bump_db = d_harsh - 0.5 * (d_low + d_high)
    return float(np.clip(HARSH_EDGE_SCORE + (bump_db - HARSH_EDGE_DB) / HARSH_DB_PER_UNIT, 0.0, 1.0))


def _harsh_band_power(y: npt.NDArray, sr: int) -> list[npt.NDArray]:
    """Per-sample power in each of HARSH_BANDS, averaged over the channels
    (each channel filtered on its own, so wide content counts as it does on
    two speakers: (L^2 + R^2) / 2 = M^2 + S^2, the calibration's measure)."""
    x = y if y.ndim == 2 else y[np.newaxis, :]
    top = min(HARSH_BANDS[2][1], 0.45 * sr)
    edges = (HARSH_BANDS[0], HARSH_BANDS[1], (HARSH_BANDS[2][0], max(top, HARSH_BANDS[2][0] + 1.0)))
    out = []
    for lo, hi in edges:
        acc = np.zeros(x.shape[-1])
        for ch in x:
            acc += _bandpass(ch, sr, lo, hi) ** 2
        out.append(acc / x.shape[0])
    return out


def analyze_harshness(y: npt.NDArray, sr: int) -> dict[str, Any]:
    """
    Detect 2.5–5 kHz harshness: a bump in the presence range over its
    neighbours (1–2.5 kHz and 5–10 kHz), so a bright master is not called
    harsh (TUNE-9; see HARSH_EDGE_DB).

    Peak frequency is identified by averaging the FFT magnitude spectrum over
    the **full track** (not just the first window), so a harsh chorus that
    occurs in the middle of the file is correctly detected.

    Returns:
        harshness_score: float 0–1 (0.35 = the released-music 90th percentile,
            1 = 6.5 dB beyond it; see HARSH_EDGE_DB)
        peak_hz: float | None — dominant harsh frequency if score > 0.2
        peak_db: float | None — dB level of dominant peak
    """
    mono = y.mean(axis=0) if y.ndim == 2 else y
    if 0.45 * sr <= HARSH_BANDS[2][0] + 500.0:
        harshness_score = 0.0
    else:
        lo, harsh, hi = (float(np.mean(p)) for p in _harsh_band_power(y, sr))
        harshness_score = harshness_from_bands(lo, harsh, hi, sr)

    peak_hz: float | None = None
    peak_db: float | None = None

    if harshness_score > 0.2:
        # Average FFT over the full track to find the dominant harsh frequency.
        freqs, spectrum = _averaged_spectrum(mono, sr, n_fft=4096)
        mask = (freqs >= 2500) & (freqs <= 5000)
        if mask.any():
            sub = spectrum[mask]
            sub_freqs = freqs[mask]
            idx = int(np.argmax(sub))
            peak_hz = float(sub_freqs[idx])
            peak_db = float(20.0 * np.log10(sub[idx] + 1e-12))

    return {
        "score": harshness_score,
        "peak_hz": peak_hz,
        "peak_db": peak_db,
    }


def windowed_harshness_curve(y: npt.NDArray, sr: int,
                             block_sec: float = 3.0, hop_sec: float = 1.0) -> list[float]:
    """Per-window harshness score (the same presence-band bump as
    analyze_harshness, windowed) so a harsh chorus is localizable instead of
    being averaged into one whole-track scalar (pipeline #6). Same block/hop as
    short_term_loudness_curve, so the series align window-for-window."""
    block = max(1, int(round(block_sec * sr)))
    hop = max(1, int(round(hop_sec * sr)))
    x = y if y.ndim == 2 else y[np.newaxis, :]
    n = x.shape[-1]
    if 0.45 * sr <= HARSH_BANDS[2][0] + 500.0:
        return [0.0] * (1 if n < block else len(range(0, n - block + 1, hop)))
    sq = [np.concatenate([[0.0], np.cumsum(p)]) for p in _harsh_band_power(y, sr)]

    # Digital silence is judged on the input (the band-pass filters ring on
    # past the end of content, so their output alone can't tell).
    nz = np.concatenate([[0], np.cumsum(np.any(x != 0.0, axis=0))])

    def _score(s0: int, s1: int) -> float:
        if nz[s1] == nz[s0]:   # silent window: 0, not "max harsh"
            return 0.0
        lo, harsh, hi = ((c[s1] - c[s0]) / max(1, s1 - s0) for c in sq)
        return harshness_from_bands(lo, harsh, hi, sr)

    if n < block:
        return [_score(0, n)]
    return [_score(s0, s0 + block) for s0 in range(0, n - block + 1, hop)]


# ---------------------------------------------------------------------------
# Sibilance detection (5–10 kHz)  — separate from harshness (2.5–5 kHz)
# ---------------------------------------------------------------------------
def analyze_sibilance(y: npt.NDArray, sr: int) -> dict[str, Any]:
    """
    Detect sibilance energy in the 5–10 kHz de-essing zone, relative to the
    broader 4–12 kHz air band.

    A high score indicates 5–10 kHz energy is disproportionately loud, which
    typically causes listener fatigue on modern headphones and bright playback
    systems, and requires de-essing on vocal tracks.

    Returns:
        score: float 0–1 (1 = highly sibilant)
        peak_hz: float | None — dominant sibilant frequency when score > 0.25
    """
    if sr < 12000:
        return {"score": 0.0, "peak_hz": None}

    sib_band = _bandpass(y, sr, 5000.0, 10000.0)
    air_band = _bandpass(y, sr, 4000.0, 12000.0)

    rms_sib = float(np.sqrt(np.mean(sib_band ** 2)) + 1e-12)
    rms_air = float(np.sqrt(np.mean(air_band ** 2)) + 1e-12)

    ratio = rms_sib / rms_air
    sibilance_score = float(np.clip(ratio * 2.0, 0.0, 1.0))

    peak_hz: float | None = None
    if sibilance_score > 0.25:
        mono = y.mean(axis=0) if y.ndim == 2 else y
        freqs, spectrum = _averaged_spectrum(mono, sr, n_fft=4096)
        mask = (freqs >= 5000) & (freqs <= 10000)
        if mask.any():
            sub = spectrum[mask]
            sub_freqs = freqs[mask]
            peak_hz = float(sub_freqs[int(np.argmax(sub))])

    return {"score": sibilance_score, "peak_hz": peak_hz}


# ---------------------------------------------------------------------------
# Mono compatibility — per-band stereo correlation
# ---------------------------------------------------------------------------
def analyze_mono_compat(y: npt.NDArray, sr: int) -> dict[str, Any]:
    """
    Compute L/R stereo correlation per frequency band.

    Uses separate left and right channel bandpass paths so the Pearson
    correlation reflects actual L-vs-R decorrelation, not (L+R)/2 vs R.

    Returns:
        per_band_correlation: dict[band_name, float -1..1]
        low_end_stereo_pct: float 0–100, a low-end DECORRELATION index
            ``(1 - mean(sub, bass correlation)) * 50``: 0 = the low end is
            fully correlated (mono), 50 = uncorrelated, 100 = anti-phase. It
            is not a percentage of energy. (DSP-14)
    """
    per_band: dict[str, float] = {}
    for band_name, (low, high) in _BANDS.items():
        if y.ndim == 2 and y.shape[0] >= 2:
            # Pass each channel as a (1, N) array so _bandpass returns a mono filtered signal
            # for that channel only — NOT a downmix of both channels.
            bl = _bandpass(y[:1], sr, low, high)  # left channel
            br = _bandpass(y[1:], sr, low, high)  # right channel
        else:
            bl = _bandpass(y, sr, low, high)
            br = bl

        # Shared Pearson with a silence guard: a band with no content in
        # either channel can't cancel in mono (1.0) — the old epsilon form
        # read silence as 0 correlation, i.e. a mono-compat problem.
        per_band[band_name] = stereo_correlation(bl, br)

    sub_corr  = per_band["sub"]
    bass_corr = per_band["bass"]
    avg_low   = (sub_corr + bass_corr) / 2.0
    low_end_stereo_pct = float(np.clip((1.0 - avg_low) * 50.0, 0.0, 100.0))

    return {
        "per_band_correlation": per_band,
        "low_end_stereo_pct": low_end_stereo_pct,
    }


# ---------------------------------------------------------------------------
# Translation risk — per playback environment
# ---------------------------------------------------------------------------
def analyze_translation_risk(
    mono_result: dict[str, Any],
    spectral_result: dict[str, Any],
    dynamics_result: dict[str, Any],
) -> dict[str, Any]:
    """
    Estimate mix translation risk for 5 playback environments.
    Each score is 0–1 where 1 = high risk (poor translation).

    Environments: studio, earbuds, phone, car, club
    """
    per_band = mono_result.get("per_band_correlation", {})
    centroid_hz   = float(spectral_result.get("centroid_hz", 3000.0))
    balance_low   = float(spectral_result.get("balance_low", 0.35))
    crest_factor  = float(dynamics_result.get("crest_factor_db", 10.0))

    upper_mid_corr = per_band.get("upper_mid", 1.0)
    sub_corr       = per_band.get("sub", 1.0)
    bass_corr      = per_band.get("bass", 1.0)
    low_stereo_pct = mono_result.get("low_end_stereo_pct", 0.0)

    def clamp01(v: float) -> float:
        return max(0.0, min(1.0, v))

    avg_corr    = sum(per_band.values()) / max(len(per_band), 1)
    studio_risk = clamp01((1.0 - avg_corr) * 0.5)

    harsh_risk   = clamp01((centroid_hz - 3000.0) / 3000.0) if centroid_hz > 3000 else 0.0
    missing_sub  = clamp01(0.35 - balance_low) * 2.0 if balance_low < 0.35 else 0.0
    earbuds_risk = clamp01((harsh_risk * 0.5) + (missing_sub * 0.3) + ((1.0 - upper_mid_corr) * 0.2))

    excess_bass  = clamp01((balance_low - 0.40) * 3.0) if balance_low > 0.40 else 0.0
    mono_problem = clamp01((1.0 - (bass_corr + 1.0) / 2.0))
    phone_risk   = clamp01((excess_bass * 0.5) + (mono_problem * 0.3) + ((1.0 - upper_mid_corr) * 0.2))

    weak_low             = clamp01((0.30 - balance_low) * 4.0) if balance_low < 0.30 else 0.0
    over_compressed_risk = clamp01((6.0 - crest_factor) / 6.0) if crest_factor < 6.0 else 0.0
    car_risk             = clamp01((weak_low * 0.5) + (over_compressed_risk * 0.3) + (low_stereo_pct / 100.0 * 0.2))

    weak_sub_risk = clamp01((0.30 - balance_low) * 3.0) if balance_low < 0.30 else 0.0
    sub_mono_risk = clamp01((1.0 - sub_corr) * 0.5)
    club_risk     = clamp01((weak_sub_risk * 0.5) + (sub_mono_risk * 0.3) + (over_compressed_risk * 0.2))

    per_env: dict[str, float] = {
        "studio":  round(studio_risk, 3),
        "earbuds": round(earbuds_risk, 3),
        "phone":   round(phone_risk, 3),
        "car":     round(car_risk, 3),
        "club":    round(club_risk, 3),
    }
    return {
        "per_environment": per_env,
        "score": float(np.mean(list(per_env.values()))),
    }


# ---------------------------------------------------------------------------
# Vocal clarity / presence analysis
# ---------------------------------------------------------------------------
def analyze_vocal_clarity(y: npt.NDArray, sr: int) -> dict[str, Any]:
    """
    Estimate vocal presence and clarity from spectral energy distribution.

    This is a spectral proxy — not true vocal analysis. It measures how much
    energy lives in the 1–5 kHz vocal presence zone versus the 300 Hz–1 kHz
    mud zone. A high presence score with good clarity indicates a mix where
    vocals and upper-mid instruments have space and cut through.

    For true vocal-specific analysis, stem separation (HPSS or Demucs) is
    required. This function provides a fast approximation without stem separation.

    Returns:
        presence_score: 0–1 (presence zone energy relative to full mid band; 1 = well-represented)
        clarity_score:  0–1 (presence-to-mud ratio; 1 = vocal cuts cleanly through mud)
        presence_ratio: raw 1–5 kHz / 200 Hz–8 kHz energy ratio
        mud_ratio:      raw 300 Hz–1 kHz / 200 Hz–8 kHz energy ratio
    """
    pres_band = _bandpass(y, sr, 1000.0, 5000.0)
    mud_band  = _bandpass(y, sr,  300.0, 1000.0)
    full_band = _bandpass(y, sr,  200.0, 8000.0)

    rms_pres = float(np.sqrt(np.mean(pres_band ** 2)) + 1e-12)
    rms_mud  = float(np.sqrt(np.mean(mud_band  ** 2)) + 1e-12)
    rms_full = float(np.sqrt(np.mean(full_band ** 2)) + 1e-12)

    presence_ratio = rms_pres / rms_full
    mud_ratio      = rms_mud  / rms_full

    # 0.25 presence ratio is a reference for a balanced vocal-forward mix → score = 1.0
    presence_score = float(np.clip(presence_ratio / 0.25, 0.0, 1.0))
    # Clarity: how well presence energy dominates over mud (>1 = vocal cuts through)
    clarity_score  = float(np.clip((rms_pres / (rms_mud + 1e-12) - 0.5) / 1.5, 0.0, 1.0))

    return {
        "presence_score": round(presence_score, 3),
        "clarity_score":  round(clarity_score, 3),
        "presence_ratio": round(presence_ratio, 4),
        "mud_ratio":      round(mud_ratio, 4),
    }


# ---------------------------------------------------------------------------
# Mid-side frequency imbalance analysis
# ---------------------------------------------------------------------------
def analyze_mid_side_imbalance(y: npt.NDArray, sr: int) -> dict[str, Any]:
    """Detect spectral imbalance between mid (L+R)/2 and side (L-R)/2 channels.

    Computes whether the side channel carries a disproportionate amount of:
      - High-frequency energy above 4 kHz (side-channel brightness)
      - Sub-bass energy below 100 Hz (sub-bass width — should be near mono)

    Returns:
        side_bright_ratio: side/mid energy ratio above 4 kHz (>1.0 = side brighter than mid; the
            ms_brightness_imbalance edge, FULL-3)
        side_heavy_ratio:  side/mid energy ratio below 100 Hz (>0.3 = sub too wide)
        brightness_imbalance_db: dB difference (side − mid) in high band
        heaviness_imbalance_db:  dB difference (side − mid) in low band
        imbalance_severity: 0–1 composite severity
        warning: human-readable message when severity is notable, else None
    """
    if y.ndim < 2 or y.shape[0] < 2:
        return {
            "side_bright_ratio": 1.0, "side_heavy_ratio": 0.0,
            "brightness_imbalance_db": 0.0, "heaviness_imbalance_db": 0.0,
            "imbalance_severity": 0.0, "warning": None,
        }

    from khensu_services.analysis.dsp_metrics import averaged_power_spectrum

    left  = y[0].astype(np.float64)
    right = y[1].astype(np.float64)
    mid   = (left + right) * 0.5
    side  = (left - right) * 0.5

    # Frame-averaged power spectra (bounded memory) instead of two
    # full-length rFFTs (~230 MB each for 10 min at 48 kHz); 8192-point
    # frames keep ~6 Hz bins for the 20-100 Hz band. The "high" band stops at
    # 20 kHz so a 96 kHz file's ultrasonic side noise is not counted. (DSP-14)
    n_fft = 8192
    freqs = np.fft.rfftfreq(n_fft, d=1.0 / sr)
    mid_pow = averaged_power_spectrum(mid, n_fft)
    side_pow = averaged_power_spectrum(side, n_fft)

    def _band_energy(power: npt.NDArray, lo: float, hi: float) -> float:
        mask = (freqs >= lo) & (freqs < hi)
        return float(np.sum(power[mask]) + 1e-12)

    top = min(sr / 2.0, 20000.0)
    mid_high  = _band_energy(mid_pow,  4000.0, top)
    side_high = _band_energy(side_pow, 4000.0, top)
    mid_low   = _band_energy(mid_pow,  20.0,   100.0)
    side_low  = _band_energy(side_pow, 20.0,   100.0)

    bright_ratio = side_high / (mid_high + 1e-12)
    heavy_ratio  = side_low  / (mid_low  + 1e-12)

    brightness_db = float(10.0 * np.log10(side_high / (mid_high + 1e-12)))
    heaviness_db  = float(10.0 * np.log10(side_low  / (mid_low  + 1e-12)))

    # Severity: bright_ratio > 1.0 and heavy_ratio > 0.2 are penalty thresholds
    bright_severity = float(np.clip((bright_ratio - 1.0) / 2.0, 0.0, 1.0))
    heavy_severity  = float(np.clip((heavy_ratio  - 0.2) / 0.8, 0.0, 1.0))
    severity = float(np.clip(max(bright_severity, heavy_severity), 0.0, 1.0))

    warning: str | None = None
    if heavy_ratio > 0.3:
        warning = (
            f"Sub-bass is too wide (side/mid energy ratio = {heavy_ratio:.2f}); "
            "mono compatibility risk below 100 Hz."
        )
    elif bright_ratio > 1.8:
        warning = (
            f"Side channel is significantly brighter than mid (ratio = {bright_ratio:.2f}); "
            "may sound harsh on mono playback."
        )

    return {
        "side_bright_ratio":       round(float(bright_ratio), 3),
        "side_heavy_ratio":        round(float(heavy_ratio), 3),
        "brightness_imbalance_db": round(brightness_db, 1),
        "heaviness_imbalance_db":  round(heaviness_db, 1),
        "imbalance_severity":      round(severity, 3),
        "warning":                 warning,
    }


# ---------------------------------------------------------------------------
# Resonance hotspot detection
# ---------------------------------------------------------------------------
#: FULL-3: resonances are judged at mixing scale. The old detector found
#: 1.3 Hz-wide peaks in a 32k FFT - sustained notes, mostly - and flagged 87%
#: of released tracks while missing a +12 dB, Q 8 bell (1/6 octave wide) on
#: 60% of them. Now: 1/12-octave band powers, each band's prominence over
#: the median of the half octave either side, averaged over 1/4 octave (a
#: note is one semitone wide, a resonance two or more), between 300 Hz and
#: 10 kHz (below, the low-end findings cover boom). On the genre corpus's 209
#: lossless originals a 5 dB edge fires on 12% of released tracks and finds
#: 78% of injected +12 dB, Q 8 bells at 2.5 kHz.
RES_BAND_EDGES = 40.0 * 2.0 ** (np.arange(0, 12 * np.log2(16000.0 / 40.0) + 1) / 12.0)
RES_BAND_CENTRES = np.sqrt(RES_BAND_EDGES[:-1] * RES_BAND_EDGES[1:])
RES_MIN_HZ = 300.0
RES_MAX_HZ = 10000.0
#: The old fixed edge, kept for detector="fixed" (comparison runs, MEAS-4).
RES_EDGE_DB = 5.0
#: RES-1: the statistical edge (detector="zscore", the default). A fixed
#: 5 dB edge fires on any dense spectrum whose bands swing by 5 dB anyway;
#: a peak now counts when its quarter-octave prominence stands out of the
#: local distribution of prominence - its z-score against the bands within
#: 1/3 octave either side (RES_Z_REACH), leaving out the bands next to it
#: (RES_Z_GUARD, the quarter-octave average spreads the peak onto them) -
#: by RES_Z_EDGE, and reaches the absolute floor RES_FLOOR_DB, so flat noise
#: (whose prominences are all tiny, std floored at RES_Z_MIN_STD_DB) cannot
#: produce hits. Calibrate against the corpus before shipping (MEAS-4).
RES_Z_EDGE = 2.0
RES_Z_GUARD = 1
RES_Z_REACH = 4
RES_Z_MIN_STD_DB = 1.0
RES_FLOOR_DB = 3.0
RES_DETECTORS = ("zscore", "fixed")
RES_NEIGHBOURS = 6      # bands either side (half an octave)
RES_SMOOTH_BANDS = 3    # 1/4 octave
RES_PERSIST_DB = 3.0
#: TUNE-6: an EQ bump or a room mode is there all song; a note comes and
#: goes. Requiring the peak in 70% of frames (was half) takes the released
#: tracks that fire from 19% to 14% and keeps 76% of injected +12 dB, Q 8
#: bells at 2.5 kHz (68% at 400 Hz).
RES_MIN_PERSISTENCE = 0.7
_RES_N_FFT = 8192
_RES_HOP = 4096


def _band_prominence(db: npt.NDArray, valid: npt.NDArray) -> npt.NDArray:
    """Each band's level over the median of its neighbours within half an
    octave (last axis = bands); NaN where too few neighbours are measured."""
    out = np.full(db.shape, np.nan)
    n = db.shape[-1]
    for k in range(n):
        lo, hi = max(0, k - RES_NEIGHBOURS), min(n, k + RES_NEIGHBOURS + 1)
        nb = [j for j in range(lo, hi) if j != k and valid[j]]
        if valid[k] and len(nb) >= 4:
            out[..., k] = db[..., k] - np.median(db[..., nb], axis=-1)
    return out


def _local_zscore(smooth: npt.NDArray, valid: npt.NDArray, k: int) -> float:
    """RES-1: z-score of band k's (quarter-octave) prominence against the
    bands RES_Z_GUARD+1 .. RES_Z_REACH either side; NaN with fewer than three
    measured neighbours. The spread is floored at RES_Z_MIN_STD_DB, so a
    smooth spectrum does not make a fraction of a dB significant."""
    n = smooth.size
    nb = [float(smooth[j]) for d in range(RES_Z_GUARD + 1, RES_Z_REACH + 1)
          for j in (k - d, k + d) if 0 <= j < n and valid[j] and np.isfinite(smooth[j])]
    if len(nb) < 3:
        return float("nan")
    arr = np.asarray(nb)
    return float((smooth[k] - arr.mean()) / max(float(arr.std()), RES_Z_MIN_STD_DB))


def _parabolic_offset(a: float, b: float, c: float) -> float:
    """Peak offset (in bins, -0.5..0.5) of the parabola through three dB
    values around a local maximum b: 0.5 (a - c) / (a - 2b + c)."""
    den = a - 2.0 * b + c
    if not np.isfinite(den) or den >= 0.0:
        return 0.0
    return float(np.clip(0.5 * (a - c) / den, -0.5, 0.5))


def _refine_peak(power: npt.NDArray, freqs: npt.NDArray, j: int) -> dict[str, Any]:
    """RES-1: band j's peak on the fine (n_fft-bin) average power spectrum.

    - frequency: the strongest bin under the (lightly smoothed) peak within
      a band either side, refined by parabolic interpolation of its dB value;
    - width: where the smoothed spectrum falls to half the peak's dB height
      over the local floor (the medians of the rings 1/2 to 1 octave below
      and above, averaged; a wide peak is measured again with the rings
      moved outside twice its width), interpolated between bins. That is the
      bandwidth a peaking EQ's Q is defined on (RBJ: between the midpoint-dB
      frequencies), so q = f / (f_hi - f_lo) is the bell that matches it.

    Returns {"hz", "q" (None when the peak is under 1 dB over its floor),
    "f_lo", "f_hi"}.
    """
    centre = float(RES_BAND_CENTRES[j])
    out: dict[str, Any] = {"hz": centre, "q": None,
                           "f_lo": float(RES_BAND_EDGES[j]), "f_hi": float(RES_BAND_EDGES[j + 1])}
    df = float(freqs[1] - freqs[0])
    lo_hz = float(RES_BAND_EDGES[max(j - 1, 0)])
    hi_hz = float(RES_BAND_EDGES[min(j + 2, RES_BAND_EDGES.size - 1)])
    search = np.nonzero((freqs >= lo_hz) & (freqs < hi_hz))[0]
    search = search[(search >= 1) & (search <= power.size - 2)]
    if search.size < 3:
        return out
    db = 10.0 * np.log10(power + 1e-30)
    # ~1/96 octave of smoothing (odd, at least 3 bins) steadies the noise of
    # the frame average without widening a mixing-scale resonance.
    width = max(3, int(round(centre * (2.0 ** (1.0 / 96.0) - 1.0) / df)) | 1)
    sdb = 10.0 * np.log10(np.convolve(power, np.ones(width) / width, mode="same") + 1e-30)
    m = int(search[np.argmax(sdb[search])])
    half_w = width // 2 + 1
    lo_b, hi_b = max(1, m - half_w), min(power.size - 2, m + half_w)
    b = lo_b + int(np.argmax(db[lo_b:hi_b + 1]))
    hz = (b + _parabolic_offset(float(db[b - 1]), float(db[b]), float(db[b + 1]))) * df
    if not hz > 0.0:
        return out
    out["hz"] = float(hz)

    def _width(excl_oct: float, outer_oct: float) -> tuple[float, float] | None:
        # The local floor under the peak: the medians of the rings between
        # excl_oct and outer_oct octaves below and above it, interpolated to
        # the peak in log frequency (so the spectrum's tilt does not move it).
        lo_ring = (freqs >= hz / 2.0 ** outer_oct) & (freqs < hz / 2.0 ** excl_oct)
        hi_ring = (freqs > hz * 2.0 ** excl_oct) & (freqs <= hz * 2.0 ** outer_oct)
        if np.count_nonzero(lo_ring) < 2 or np.count_nonzero(hi_ring) < 2:
            return None
        floor = 0.5 * (float(np.median(sdb[lo_ring])) + float(np.median(sdb[hi_ring])))
        height = float(sdb[m]) - floor
        if height < 1.0:
            return None
        half = floor + 0.5 * height
        i = m
        while i > 0 and sdb[i] > half and freqs[i] > hz / 2.0:
            i -= 1
        r = m
        while r < sdb.size - 1 and sdb[r] > half and freqs[r] < hz * 2.0:
            r += 1

        def _cross(i0: int, i1: int) -> float:
            # Linear in frequency between the bin under `half` and the one over it.
            d0, d1 = float(sdb[i0]), float(sdb[i1])
            t = 0.5 if d1 == d0 else (half - d0) / (d1 - d0)
            return float(freqs[i0] + np.clip(t, 0.0, 1.0) * (freqs[i1] - freqs[i0]))

        f_lo, f_hi = _cross(i, i + 1), _cross(r, r - 1)
        return (f_lo, f_hi) if f_hi > f_lo > 0.0 else None

    # A bell's skirts fall slowly (a +12 dB, Q 8 bell is still +1.6 dB a
    # quarter octave out), so the floor is read from half an octave out; a
    # wide peak is measured again with it read outside twice its first width.
    edges = _width(0.5, 1.0)
    if edges is not None:
        bw = float(np.log2(edges[1] / edges[0]))
        if 2.0 * bw > 0.5:
            edges = _width(2.0 * bw, 2.0 * bw + 0.5) or edges
    if edges is not None:
        f_lo, f_hi = edges
        out.update(q=float(hz / (f_hi - f_lo)), f_lo=f_lo, f_hi=f_hi)
    return out


def _band_levels_db(mono: npt.NDArray, window: npt.NDArray, sr: int,
                    bands: list[tuple[float, float]]) -> list[float]:
    """RES-1: each band's typical level - the median over frames of its RMS
    level in dBFS (RMS, so a full-scale sine reads -3 dB) - from the
    frames' power spectra (Parseval: ms = 2 sum|X|^2 / (N sum w^2)). The
    dynamic notch's threshold is set from it."""
    n_fft, hop = _RES_N_FFT, _RES_HOP
    freqs = np.fft.rfftfreq(n_fft, d=1.0 / sr)
    df = float(freqs[1] - freqs[0])
    masks = []
    for lo, hi in bands:
        mask = (freqs >= lo) & (freqs <= hi)
        if not mask.any():   # narrower than a bin: the nearest bin
            mask = np.zeros(freqs.size, dtype=bool)
            mask[min(freqs.size - 1, int(round(np.sqrt(lo * hi) / df)))] = True
        masks.append(mask)
    norm = 2.0 / (n_fft * float(np.sum(window ** 2)))
    rows = []
    for i in range(0, mono.size - n_fft + 1, hop):
        p = np.abs(np.fft.rfft(mono[i:i + n_fft] * window)) ** 2
        rows.append([float(p[m].sum()) * norm for m in masks])
    ms = np.asarray(rows)
    return [float(np.median(10.0 * np.log10(ms[:, b] + 1e-20))) for b in range(len(bands))]


def analyze_resonances(y: npt.NDArray, sr: int,
                       max_hotspots: int = 5,
                       detector: str = "zscore") -> dict[str, Any]:
    """
    Resonance hotspots: bands between RES_MIN_HZ and RES_MAX_HZ whose
    quarter-octave prominence over their surroundings stands out in the
    whole-track average and stands out (>= RES_PERSIST_DB) in at least
    RES_MIN_PERSISTENCE of the frames - a static peak, not a passing note.
    At most `max_hotspots`, most prominent first.

    `detector`: "zscore" (RES-1, default) - prominence >= RES_FLOOR_DB and a
    z-score >= RES_Z_EDGE against the local distribution of prominence;
    "fixed" - the old rule, prominence >= RES_EDGE_DB. Both stay callable so
    the corpus runs can compare them (MEAS-4).

    Each entry: {"hz": the refined peak frequency (parabolic interpolation
    on the fine spectrum), "band_hz": the 1/12-octave band centre, "db": the
    band's peak level (dBFS, a full-scale sine = 0), "prominence": dB over
    its surroundings, "persistence": share of frames, "z_score": the
    prominence's local z-score, "q": the peak's Q from its width at half
    its height (None when unmeasurable), "level_db": the typical (median)
    RMS level, dBFS, of the band between the half-height edges}.
    """
    if detector not in RES_DETECTORS:
        raise ValueError(f"detector must be one of {RES_DETECTORS}, got {detector!r}")
    mono = np.asarray(y.mean(axis=0) if y.ndim == 2 else y, dtype=np.float64)
    n_fft, hop = _RES_N_FFT, _RES_HOP
    if mono.size < n_fft:
        mono = np.pad(mono, (0, n_fft - mono.size))
    window = np.hanning(n_fft)
    freqs = np.fft.rfftfreq(n_fft, d=1.0 / sr)
    band = np.digitize(freqs, RES_BAND_EDGES) - 1
    in_band = (band >= 0) & (band < RES_BAND_CENTRES.size)
    counts = np.bincount(band[in_band], minlength=RES_BAND_CENTRES.size).astype(float)
    valid = (counts > 0) & (RES_BAND_EDGES[1:] <= sr / 2.0)

    rows = []
    mag_sum = np.zeros(freqs.size)
    pow_sum = np.zeros(freqs.size)
    for i in range(0, mono.size - n_fft + 1, hop):
        mag = np.abs(np.fft.rfft(mono[i:i + n_fft] * window))
        mag_sum += mag
        pow_sum += mag ** 2
        rows.append(np.bincount(band[in_band], weights=(mag ** 2)[in_band],
                                minlength=RES_BAND_CENTRES.size) / np.maximum(counts, 1.0))
    frames_db = 10.0 * np.log10(np.asarray(rows) + 1e-20)
    avg_db = 10.0 * np.log10(np.mean(np.asarray(rows), axis=0) + 1e-20)
    spectrum_db = 20.0 * np.log10(mag_sum / len(rows) / _amplitude_norm(window) + 1e-12)

    prom = _band_prominence(avg_db, valid)
    smooth = np.convolve(np.nan_to_num(prom, nan=0.0), np.ones(RES_SMOOTH_BANDS) / RES_SMOOTH_BANDS, mode="same")
    persistence = np.nanmean(_band_prominence(frames_db, valid) >= RES_PERSIST_DB, axis=0)

    hotspots = []
    seen: set[int] = set()
    raw = np.nan_to_num(prom, nan=-np.inf)
    edge = RES_EDGE_DB if detector == "fixed" else RES_FLOOR_DB
    for k in range(1, RES_BAND_CENTRES.size - 1):
        if smooth[k] < edge or smooth[k] < smooth[k - 1] or smooth[k] < smooth[k + 1]:
            continue
        # The quarter-octave average spreads a peak over its neighbours: the
        # hotspot is the strongest band under it (its frequency, its
        # persistence), once.
        j = k - 1 + int(np.argmax(raw[k - 1:k + 2]))
        z = _local_zscore(prom, valid, j)
        if detector == "zscore" and not z >= RES_Z_EDGE:
            continue
        hz = float(RES_BAND_CENTRES[j])
        if j in seen or not valid[j] or not (RES_MIN_HZ <= hz <= RES_MAX_HZ):
            continue
        if persistence[j] < RES_MIN_PERSISTENCE:
            continue
        seen.add(j)
        k = j
        members = np.nonzero(band == k)[0]
        fine = _refine_peak(pow_sum / len(rows), freqs, k)
        hotspots.append({
            "hz": round(float(fine["hz"]), 1),
            "band_hz": round(hz, 1),
            "db": float(spectrum_db[members].max()) if members.size else float(avg_db[k]),
            "prominence": float(max(smooth[k - 1:k + 2])),
            "persistence": float(persistence[k]),
            "z_score": round(z, 2) if np.isfinite(z) else None,
            "q": round(float(fine["q"]), 2) if fine["q"] is not None else None,
            "_edges": (float(fine["f_lo"]), float(fine["f_hi"])),
        })
    hotspots.sort(key=lambda h: h["prominence"], reverse=True)
    hotspots = hotspots[:max_hotspots]
    if hotspots:
        levels = _band_levels_db(mono, window, sr, [h["_edges"] for h in hotspots])
        for h, level in zip(hotspots, levels):
            h["level_db"] = round(level, 2)
    for h in hotspots:
        del h["_edges"]
    return {"hotspots": hotspots}


def analyze_symmetry(y: np.ndarray, sr: int) -> dict:
    """Measures the symmetry and skewness of the waveform to identify headroom-wasting asymmetry."""
    mono = y.mean(axis=0) if y.ndim == 2 else y
    if len(mono) < 1000:
        return {"skewness": 0.0, "peak_asymmetry_ratio": 1.0, "is_asymmetric": False}

    mean = np.mean(mono)
    std = np.std(mono) + 1e-12
    skew = float(np.mean((mono - mean) ** 3) / (std ** 3))

    max_pos = float(np.max(mono))
    max_neg = float(np.abs(np.min(mono)))

    ratio = max_pos / max_neg if max_neg > 1e-12 else 1.0

    # Sane threshold for asymmetry: ratio > 1.25 or < 0.8 (25% imbalance)
    is_asymmetric = abs(skew) > 0.15 or ratio > 1.25 or ratio < 0.8

    return {
        "skewness": skew,
        "peak_asymmetry_ratio": ratio,
        "is_asymmetric": is_asymmetric
    }


# ---------------------------------------------------------------------------
# Stereo field over time — time-windowed correlation/width/sub-bass-mono%
# ---------------------------------------------------------------------------
def analyze_stereo_field_over_time(y: npt.NDArray, sr: int, n_windows: int = 8) -> dict[str, Any]:
    """Time-windowed companion to analyze_mono_compat(): the whole-track
    per-band correlation there hides *when* a mix loses/gains stereo
    information (e.g. a mono intro widening into the chorus, or bass
    drifting out of mono-compatibility only in the bridge). Runs the same
    correlation math plus the shared mid-side width per window.

    width = clamp(2*S^2 / (M^2 + S^2), 0, 1) with M=(L+R)/2, S=(L-R)/2
    energies (dsp_metrics.stereo_width) — 0 = mono, 1 = uncorrelated
    equal-power L/R, anti-phase clamps to 1. The same definition as the C++
    width meter, so the desktop and the service agree.
    """
    from khensu_services.analysis.time_windows import time_window_bounds

    if y.ndim != 2 or y.shape[0] < 2:
        return {"points": []}

    left, right = y[0], y[1]
    n = len(left)
    bounds = time_window_bounds(n, sr, n_windows)

    points = []
    for i, (start, end) in enumerate(bounds):
        l_seg, r_seg = left[start:end], right[start:end]
        if len(l_seg) < sr * 0.1:
            continue

        seg_stereo = np.stack([l_seg, r_seg])
        mono_result = analyze_mono_compat(seg_stereo, sr)

        width = stereo_width(l_seg, r_seg)
        correlation = stereo_correlation(l_seg, r_seg)

        points.append({
            "window_index": i,
            "progress_fraction": round(start / n, 4),
            "correlation": round(correlation, 3),
            "width": round(width, 3),
            # Was the low-end STEREO index under a "mono" name - the opposite
            # meaning (DSP-14). Now the complement: 100 = mono low end.
            "sub_bass_mono_pct": round(100.0 - mono_result["low_end_stereo_pct"], 2),
        })

    return {"points": points}
