"""Reference-matched full corrective chain.

Reverse-engineers a corrective processing chain to move a master toward a loaded
reference — beyond match-EQ. It derives:

* Match-EQ: a handful of PeakFilter bands fitted by least squares to the
  averaged reference spectral delta (boost where the master is shy, cut where
  it is hot), clamped for safety, then a make-up Gain for their predicted
  loudness change (EQ-FIT, ``eq_fit``).
* Loudness: a Gain toward the reference integrated LUFS, driving a true-peak
  Limiter that closes the chain (so the boost survives the output stage).
* Dynamics: a gentle Compressor when the master is meaningfully more dynamic
  (higher crest factor) than the reference.
* Width: a StereoWidener move toward the reference's side/mid ratio.

The chain is emitted in the /copilot/apply_chain effect format, so applying it
runs through the existing pre-render validator and post-render guardrail. This
module also runs the pre-render validator itself and returns the verdict.
"""
from __future__ import annotations

from typing import Any

import numpy as np
import soundfile as sf


def _clamp(v: float, lo: float, hi: float) -> float:
    return float(max(lo, min(hi, v)))


# The limiter that closes a loudness move: true-peak ceiling, dBTP.
_CEILING_DBTP = -1.0


def _integrated_lufs(y_frames: np.ndarray, sr: int) -> float:
    """Shared, layout-aware BS.1770 meter (CPL-11); NaN when unmeasurable."""
    from khensu_services.copilot.render_guardrails import _integrated_lufs as shared
    return shared(y_frames, sr)


def _crest_db(y_frames: np.ndarray) -> float:
    """Shared per-channel crest (``loudness.crest_factor_db``); 0 for silence."""
    from khensu_services.analysis.loudness import crest_factor_db
    crest = crest_factor_db(np.asarray(y_frames).T)
    return float(crest) if crest is not None else 0.0


def _rms_db(mono: np.ndarray) -> float:
    return 20.0 * float(np.log10(np.sqrt(np.mean(mono ** 2)) + 1e-12))


def _width(y_frames: np.ndarray) -> float:
    if y_frames.ndim < 2 or y_frames.shape[1] < 2:
        return 0.0
    mid = (y_frames[:, 0] + y_frames[:, 1]) * 0.5
    side = (y_frames[:, 0] - y_frames[:, 1]) * 0.5
    return float(np.sqrt(np.mean(side ** 2)) / (np.sqrt(np.mean(mid ** 2)) + 1e-12))


# A band the fit leaves under this is inaudible and dropped (then the rest refit).
_MIN_EQ_GAIN_DB = 0.7
# The match bells' Q follows their group's width (eq_fit.q_for_octaves), kept
# in this range: wide enough to join up, never a surgical notch.
_MATCH_Q_RANGE = (0.5, 1.5)


def _band_centres(edges: np.ndarray) -> np.ndarray:
    return np.sqrt(np.maximum(edges[:-1], 1.0) * np.maximum(edges[1:], 1.0))


def fit_match_eq(avg_delta: np.ndarray, edges: np.ndarray, sr: float, n_eq_bands: int = 5,
                 max_eq_gain_db: float = 6.0, amount: float = 1.0, master: bool = False):
    """``(PeakFilter effects, delta after)`` for a tonal delta (target - reference,
    dB, +hot/-shy) on ``edges``. The bells sit at the centres of
    ``n_eq_bands`` contiguous band groups; their gains are fitted together by
    regularised least squares over their real responses (eq_fit.fit_eq_gains)
    to ``amount`` x the correction (-delta), so overlapping bells no longer add
    up past the target. ``delta after`` is the delta plus the bells' summed
    response at the band centres. ``master`` applies the master guard rails
    (+/-4 dB, Q <= 1.5)."""
    from khensu_services.copilot import eq_fit
    avg_delta = np.asarray(avg_delta, dtype=float)
    edges = np.asarray(edges, dtype=float)
    after_delta = avg_delta.copy()
    effects: list[dict[str, Any]] = []
    if not avg_delta.size or edges.size != avg_delta.size + 1 or amount <= 0.0:
        return effects, after_delta
    if master:
        max_eq_gain_db = min(max_eq_gain_db, eq_fit.MASTER_EQ_MAX_GAIN_DB)
    centres = _band_centres(edges)
    n_bands = len(avg_delta)
    bands: list[tuple[str, float, float]] = []
    for g in np.array_split(np.arange(n_bands), min(n_eq_bands, n_bands)):
        if g.size == 0:
            continue
        lo = max(float(edges[g[0]]), 1.0)
        hi = max(float(edges[g[-1] + 1]), 1.0)
        q = _clamp(eq_fit.q_for_octaves(np.log2(hi / lo)), *_MATCH_Q_RANGE)
        if master:
            q = min(q, eq_fit.MASTER_EQ_MAX_Q)
        bands.append(("peak", round(float(np.sqrt(lo * hi)), 1), round(q, 2)))
    gains = eq_fit.fit_eq_gains(centres, -amount * avg_delta, bands, sr, max_eq_gain_db,
                                min_gain_db=_MIN_EQ_GAIN_DB)
    for (_shape, fc, q), gain in zip(bands, gains):
        gain = round(float(gain), 1)
        if abs(gain) < _MIN_EQ_GAIN_DB:
            continue
        effects.append({"effect": "PeakFilter",
                        "parameters": {"cutoff_frequency_hz": fc, "gain_db": gain, "q": q}})
    if effects:
        after_delta = avg_delta + eq_fit.chain_eq_response_db(effects, centres, sr)
    return effects, after_delta


def match_eq_bands(target_path: str, reference_path: str, n_eq_bands: int = 5,
                   max_eq_gain_db: float = 6.0, amount: float = 1.0, master: bool = False):
    """The match-EQ toward a reference (CON-9: the one engine - the reference
    chain and Reference Compare's match curve both read it): PeakFilter
    effects, the per-band tonal delta before, and after. Whole-file delta on
    one shared band grid, dB of mean power both sides (AUDIT-007); the gains
    are a least-squares fit (``fit_match_eq``)."""
    from khensu_services.analysis.reference_spectral_delta import average_tonal_delta
    sd = average_tonal_delta(target_path, reference_path)
    avg_delta = np.asarray(sd["delta_db"], dtype=float)  # (bands,): +hot/-shy
    edges = np.asarray(sd["band_edges_hz"], dtype=float)
    try:
        sr = float(sf.info(target_path).samplerate)
    except Exception:   # a format only the decode cache reads: the response barely depends on it
        sr = max(44100.0, 2.0 * float(edges[-1])) if edges.size else 44100.0
    effects, after_delta = fit_match_eq(avg_delta, edges, sr, n_eq_bands, max_eq_gain_db,
                                        float(min(1.0, max(0.0, amount))), master)
    return effects, avg_delta, after_delta, edges


def build_reference_chain(target_path: str, reference_path: str,
                          n_eq_bands: int = 5, max_eq_gain_db: float = 6.0,
                          amount: float = 1.0, master: bool = False) -> dict[str, Any]:
    """Derive the corrective chain + rationale. Never raises on the DSP path.

    ``amount`` (FEAT-3, 0..1) is how far toward the reference: every EQ gain
    and the loudness gain scale by it, the compressor ratio and the width
    move that share of the way from "no change". ``predicted_curve`` is the
    tonal delta per band before and after the match-EQ, so the move can be
    judged before rendering.

    The match-EQ is followed by a make-up Gain of minus its predicted
    K-weighted loudness change on the target's spectrum (EQ-FIT,
    ``eq_fit.makeup_gain_effect``), so the tonal move is judged at the same
    loudness; the loudness move toward the reference is its own Gain into the
    limiter and is not cancelled. ``master`` caps the EQ at the master guard
    rails (+/-4 dB, Q <= 1.5)."""
    amount = float(min(1.0, max(0.0, amount)))
    yt, srt = sf.read(target_path, always_2d=True)
    yr, srr = sf.read(reference_path, always_2d=True)
    tgt_mono = yt.mean(axis=1)

    effects: list[dict[str, Any]] = []
    rationale: list[str] = []

    # --- Match-EQ from the averaged spectral delta -------------------------
    eq, avg_delta, after_delta, edges = match_eq_bands(target_path, reference_path, n_eq_bands, max_eq_gain_db,
                                                       amount, master)
    effects.extend(eq)
    eq_loudness_change = 0.0
    if eq:
        rationale.append(f"Match-EQ: {len(eq)} corrective band(s) toward the reference tone.")
        from khensu_services.copilot.eq_fit import makeup_gain_effect, track_power_spectrum
        freqs, power = track_power_spectrum(yt, int(srt))
        makeup, eq_loudness_change = makeup_gain_effect(eq, freqs, power, float(srt))
        if makeup is not None:
            effects.append(makeup)
            rationale.append(f"Make-up: the match-EQ changes loudness by {eq_loudness_change:+.1f} dB; "
                             f"{makeup['parameters']['gain_db']:+.1f} dB holds it level.")

    # --- Dynamics: compress when the master is more dynamic than the ref ----
    tgt_crest, ref_crest = _crest_db(yt), _crest_db(yr)
    if tgt_crest > ref_crest + 2.0:
        threshold = round(_clamp(_rms_db(tgt_mono), -40.0, -6.0), 1)
        ratio = round(1.0 + 1.0 * amount, 2)
        if ratio > 1.05:
            effects.append({"effect": "Compressor",
                            "parameters": {"threshold_db": threshold, "ratio": ratio,
                                           "attack_ms": 20.0, "release_ms": 200.0}})
        rationale.append(
            f"Dynamics: master crest {tgt_crest:.1f} dB vs reference {ref_crest:.1f} dB — "
            "gentle 2:1 compression to tighten it.")

    # --- Width: move toward the reference side/mid ratio --------------------
    tgt_w, ref_w = _width(yt), _width(yr)
    if tgt_w > 1e-3 and abs(ref_w - tgt_w) / tgt_w > 0.15:
        width = round(1.0 + (_clamp(ref_w / tgt_w, 0.5, 1.6) - 1.0) * amount, 2)
        if abs(width - 1.0) >= 0.02:
            effects.append({"effect": "StereoWidener", "parameters": {"width": width}})
        rationale.append(
            f"Width: side/mid {tgt_w:.2f} vs reference {ref_w:.2f} — "
            f"{'widen' if width > 1.0 else 'narrow'} toward the reference.")

    # --- Loudness toward the reference: Gain INTO a limiter, limiter last ---
    # A bare Gain at the end of the chain (no limiter) was scaled straight
    # back down to -1 dBTP by the render's output stage, so loudness barely
    # moved while the rationale still claimed "X -> reference LUFS" (CPL-07).
    # Driving a true-peak Limiter instead makes the boost real: the limiter
    # holds the ceiling and the output stage, which honours the chain's own
    # limiter ceiling (CPL-12), has nothing left to undo.
    tgt_lufs, ref_lufs = _integrated_lufs(yt, srt), _integrated_lufs(yr, srr)
    loudness_gain = 0.0
    if np.isfinite(tgt_lufs) and np.isfinite(ref_lufs):
        gain_db = round(amount * _clamp(ref_lufs - tgt_lufs, -12.0, 12.0), 1)
        if abs(gain_db) >= 0.5:
            loudness_gain = gain_db
            effects.append({"effect": "Gain", "parameters": {"gain_db": gain_db}})
            rationale.append(
                f"Loudness: {tgt_lufs:.1f} -> {ref_lufs:.1f} LUFS ({gain_db:+.1f} dB into a "
                f"{_CEILING_DBTP:g} dBTP true-peak limiter).")
    if loudness_gain > 0.0:
        effects.append({"effect": "Limiter",
                        "parameters": {"threshold_db": _CEILING_DBTP, "release_ms": 60.0}})

    # --- Pre-render safety verdict -----------------------------------------
    # A validator that cannot run is a failed check, never a pass (CPL-07).
    try:
        from khensu_services.copilot.render_validator import validate_render_request
        pre_render: dict[str, Any] = validate_render_request(target_path, effects, None)
    except Exception as exc:
        pre_render = {"ok": False, "blocks": [f"Pre-render validator could not run: {type(exc).__name__}"],
                      "warnings": []}

    centres = [float(np.sqrt(max(edges[i], 1.0) * max(edges[i + 1], 1.0))) for i in range(len(edges) - 1)] \
        if edges.size >= 2 else []
    n = min(len(centres), int(avg_delta.size))
    return {
        "target_path": target_path,
        "reference_path": reference_path,
        "amount": amount,
        "predicted_curve": {
            "band_centers_hz": [round(c, 1) for c in centres[:n]],
            "delta_before_db": [round(float(x), 2) for x in avg_delta[:n]],
            "delta_after_db": [round(float(x), 2) for x in after_delta[:n]],
        },
        "effects": effects,
        "eq_loudness_change_db": round(float(eq_loudness_change), 2),
        "rationale": rationale,
        "pre_render": pre_render,
        "measured": {
            "target_lufs": round(tgt_lufs, 1) if np.isfinite(tgt_lufs) else None,
            "reference_lufs": round(ref_lufs, 1) if np.isfinite(ref_lufs) else None,
            "target_crest_db": round(tgt_crest, 1),
            "reference_crest_db": round(ref_crest, 1),
            "target_width": round(tgt_w, 3),
            "reference_width": round(ref_w, 3),
        },
    }
