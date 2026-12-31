"""T3-A UpwardExpander and T3-B PhaseRotation chain stages, and the
sub_bass_phase analyzer's best rotation.

The parity probes (``EXPANDER_PROBES`` / ``ROTATION_PROBES``) are the
service's outputs on deterministic signals that
tests/shared-core/test_restoration_stages.cpp rebuilds sample for sample (the
same LCG and recipes) and renders through the native ChainProcessor: change a
processor on purpose and both copies of the numbers move together.
"""
from __future__ import annotations

import numpy as np
import pytest

from khensu_services.analysis.sub_bass_phase import best_phase_rotation
from khensu_services.copilot.dsp import _run_serial_chain
from khensu_services.copilot.dsp_dynamics import _apply_upward_expander
from khensu_services.copilot.dsp_params import _clamped_params
from khensu_services.copilot.dsp_spatial import _apply_phase_rotation, hilbert_fir_taps

SR = 48000


class _Lcg:
    """The C++ test's generator: seed = seed * 1664525 + 1013904223 (mod 2^32)."""

    def __init__(self, seed: int) -> None:
        self.seed = seed

    def __call__(self) -> float:
        self.seed = (self.seed * 1664525 + 1013904223) & 0xFFFFFFFF
        return (self.seed >> 8) / 16777216.0 * 2.0 - 1.0


def limited_drums(seconds: float = 2.0) -> np.ndarray:
    """Noise hits every 0.25 s (30 ms decay) over a 110 Hz tone, crushed by a
    tanh - a limited master's flattened transients. Stored as float32."""
    n = int(SR * seconds)
    rnd = _Lcg(0x2468ACE)
    out = np.zeros((2, n))
    norm = np.tanh(3.0)
    for i in range(n):
        t = i / SR
        env = np.exp(-(i % 12000) / 1440.0)
        tone = 0.15 * np.sin(2.0 * np.pi * 110.0 * t)
        for c in range(2):
            v = 0.9 * env * rnd() + tone
            out[c, i] = np.float32(np.tanh(3.0 * v) / norm * 0.9)
    return out


def bass_line(seconds: float = 1.5) -> np.ndarray:
    """Stereo bass: 55 + 110 Hz partials, a little noise, float32."""
    n = int(SR * seconds)
    rnd = _Lcg(0x13579B)
    out = np.zeros((2, n))
    for i in range(n):
        t = i / SR
        base = 0.5 * np.cos(2.0 * np.pi * 55.0 * t + 0.7) + 0.2 * np.cos(2.0 * np.pi * 110.0 * t)
        for c in range(2):
            out[c, i] = np.float32(base * (1.0 if c == 0 else 0.8) + 0.05 * rnd())
    return out


EXPANDER_PARAMS = {"threshold_db": -12.0, "ratio": 1.4, "knee_db": 6.0, "attack_ms": 1.0,
                   "release_ms": 100.0, "max_gain_db": 6.0, "detector_highpass_frequency_hz": 80.0,
                   "auto_gain": 1.0}
ROTATION_CASES = {
    "full": {"angle_deg": 63.0},
    "band": {"angle_deg": -120.0, "band_frequency_hz": 200.0},
}
PROBE_INDICES = (0, 5, 777, 12000, 30001, 47999, -6, -1)

# Pinned outputs (channel 0 at PROBE_INDICES) and per-channel sums of squares.
EXPANDER_PROBES = {
    "samples": [-0.596252268423788, -0.31943517047733283, -0.29281468703267927, -0.10846299504536432,
                -0.371022814247602, -0.004334204620933296, -0.02644038413503424, -0.004226818486014927],
    "energy": [11501.331283460117, 11453.205181974969],
}
ROTATION_PROBES = {
    "full": {
        "samples": [-1.1323562406483865, -1.1063306975961615, 0.12564480987730473, 0.43359424539197094,
                    -0.08112036507161807, -0.027423147621477684, -0.015639338219417667, 0.0926000976196678],
        "energy": [10997.690753696435, 7036.158126155204],
    },
    "band": {
        "samples": [1.0561767649338425, 1.0565798155256378, -0.15133200419268114, -0.4093679643124799,
                    0.12165632895040243, -0.04868173630695649, 1.0056520167246554, 1.020707252054855],
        "energy": [11151.855735262505, 7110.02530419536],
    },
}


def _render(effect: str, params: dict, x: np.ndarray) -> np.ndarray:
    y, applied, skipped, _, _ = _run_serial_chain(x, SR, [{"effect": effect, "parameters": params}])
    assert applied == [effect] and not skipped
    return y


def _probe(y: np.ndarray) -> dict:
    return {"samples": [float(y[0, i]) for i in PROBE_INDICES],
            "energy": [float(np.sum(y[c] ** 2)) for c in range(y.shape[0])]}


def _crest_db(y: np.ndarray) -> float:
    return float(20.0 * np.log10(np.max(np.abs(y)) / np.sqrt(np.mean(y ** 2))))


# ---- UpwardExpander ---------------------------------------------------------

def test_expander_raises_crest_on_a_limited_signal_at_matched_level() -> None:
    x = limited_drums()
    y = _render("UpwardExpander", EXPANDER_PARAMS, x)
    assert _crest_db(y) > _crest_db(x) + 0.5
    # Level-matched: the same whole-signal power (it is not "better" by being louder).
    assert abs(10.0 * np.log10(np.sum(y ** 2) / np.sum(x ** 2))) < 0.01


def test_expander_defaults_and_bypass() -> None:
    x = limited_drums(0.5)
    assert _apply_upward_expander(x, SR, ratio=1.0) is x
    assert _apply_upward_expander(x, SR, max_gain_db=0.0) is x
    # Defaults: a gentle 1.3:1 above -24 dBFS.
    y = _apply_upward_expander(x, SR)
    assert not np.array_equal(y, x)
    # Without auto gain the expander only ever adds gain.
    z = _apply_upward_expander(x, SR, threshold_db=-12.0, ratio=1.4, auto_gain=0.0)
    assert np.all(np.abs(z) >= np.abs(x) - 1e-12)
    assert np.sum(z ** 2) > np.sum(x ** 2)


def test_expander_gain_curve_is_continuous_through_the_knee() -> None:
    from khensu_services.copilot.dsp_dynamics import _upward_gain_db
    over = np.linspace(-10.0, 10.0, 2001)
    g = _upward_gain_db(over, 1.5, 6.0)
    assert np.max(np.abs(np.diff(g))) < 0.01
    assert g[0] == 0.0 and g[-1] == pytest.approx(0.5 * 10.0)


def test_expander_clamps() -> None:
    p = _clamped_params("UpwardExpander", {"ratio": 9.0, "max_gain_db": 40.0, "threshold_db": 5.0})
    assert p == {"ratio": 3.0, "max_gain_db": 24.0, "threshold_db": 0.0}
    q = _clamped_params("UpwardExpander", {"crest_gain_db": 40.0})
    assert q == {"crest_gain_db": 12.0}


# TD-13: the over_compressed fix asks for a crest gain; the stage solves the ratio.
SOLVE_PARAMS = {"threshold_db": -12.0, "ratio": 3.0, "knee_db": 0.0, "attack_ms": 1.0,
                "release_ms": 10.0, "max_gain_db": 12.0, "auto_gain": 1.0}


def test_expander_crest_solve_reaches_the_requested_gain_with_the_least_ratio() -> None:
    from khensu_services.copilot.dsp_dynamics import CREST_SOLVE_RATIO_STEP
    from khensu_services.copilot.dsp_dynamics import _crest_db as crest
    x = limited_drums()
    for want in (0.5, 1.5):
        y = _render("UpwardExpander", {**SOLVE_PARAMS, "crest_gain_db": want}, x)
        got = crest(y) - crest(x)
        assert got >= want
        # Level-matched, as without the solve.
        assert abs(10.0 * np.log10(np.sum(y ** 2) / np.sum(x ** 2))) < 0.01
        # The least ratio on the grid: one step less falls short.
        for k in range(1, 41):
            r = 1.0 + k * CREST_SOLVE_RATIO_STEP
            z = _apply_upward_expander(x, SR, **{**SOLVE_PARAMS, "ratio": r})
            if crest(z) - crest(x) >= want:
                assert np.allclose(z, y, atol=1e-9)
                break
        else:
            pytest.fail("no grid ratio reached the gain")


def test_expander_crest_solve_takes_the_best_ratio_when_out_of_reach() -> None:
    from khensu_services.copilot.dsp_dynamics import _crest_db as crest
    x = limited_drums()
    y = _apply_upward_expander(x, SR, **{**SOLVE_PARAMS, "crest_gain_db": 12.0})
    full = _apply_upward_expander(x, SR, **{**SOLVE_PARAMS, "ratio": 3.0})
    # Short of 12 dB, but at least what the largest ratio gives (the scan
    # keeps the best, which the max_gain cap can put below the top ratio).
    assert crest(x) < crest(y) < crest(x) + 12.0
    assert crest(y) >= crest(full) - 1e-9


# The solve on limited_drums() for a 1.5 dB crest gain (it picks 1.4:1);
# tests/shared-core/test_restoration_stages.cpp pins the same numbers.
SOLVE_PROBES = {
    "samples": [-0.656980137200244, -0.35196941502891027, -0.29747485096196197, -0.11966137517559111,
                -0.3458994871590792, -0.004755729728259308, -0.029126590679417245, -0.004638051502466359],
    "energy": [11499.312910660257, 11455.22355477482],
}


def test_expander_crest_solve_matches_the_pinned_native_parity_probes() -> None:
    y = _render("UpwardExpander", {**SOLVE_PARAMS, "crest_gain_db": 1.5}, limited_drums())
    got = _probe(y)
    assert got["samples"] == pytest.approx(SOLVE_PROBES["samples"], abs=1e-9)
    assert got["energy"] == pytest.approx(SOLVE_PROBES["energy"], rel=1e-9)


def test_expander_crest_solve_off_is_the_plain_stage() -> None:
    x = limited_drums(0.5)
    a = _apply_upward_expander(x, SR, **{**EXPANDER_PARAMS})
    b = _apply_upward_expander(x, SR, **{**EXPANDER_PARAMS, "crest_gain_db": 0.0})
    assert np.array_equal(a, b)


def test_expander_matches_the_pinned_native_parity_probes() -> None:
    y = _render("UpwardExpander", EXPANDER_PARAMS, limited_drums())
    got = _probe(y)
    assert got["samples"] == pytest.approx(EXPANDER_PROBES["samples"], abs=1e-9)
    assert got["energy"] == pytest.approx(EXPANDER_PROBES["energy"], rel=1e-9)


# ---- PhaseRotation ----------------------------------------------------------

def test_rotation_is_a_constant_phase_shift() -> None:
    t = np.arange(SR) / SR
    for f in (45.0, 120.0, 1000.0):
        x = np.cos(2.0 * np.pi * f * t)
        y = _apply_phase_rotation(x, SR, angle_deg=40.0)
        mid = slice(SR // 4, -SR // 4)
        want = np.cos(2.0 * np.pi * f * t + np.radians(40.0))
        assert np.max(np.abs(y[mid] - want[mid])) < 1e-3, f


def test_rotation_bypass_and_band_limit() -> None:
    x = bass_line(0.5)
    assert _apply_phase_rotation(x, SR, angle_deg=0.0) is x
    t = np.arange(SR) / SR
    hi = np.sin(2.0 * np.pi * 2000.0 * t)
    y = _apply_phase_rotation(hi, SR, angle_deg=90.0, band_frequency_hz=150.0)
    mid = slice(SR // 4, -SR // 4)
    assert np.max(np.abs(y[mid] - hi[mid])) < 1e-3  # above the band: untouched


def test_hilbert_taps_are_antisymmetric() -> None:
    h = hilbert_fir_taps(SR)
    assert h.shape == (2 * 4800 + 1,)
    assert np.allclose(h, -h[::-1]) and h[4800] == 0.0


@pytest.mark.parametrize("case", sorted(ROTATION_CASES))
def test_rotation_matches_the_pinned_native_parity_probes(case: str) -> None:
    y = _render("PhaseRotation", ROTATION_CASES[case], bass_line())
    got = _probe(y)
    want = ROTATION_PROBES[case]
    assert got["samples"] == pytest.approx(want["samples"], abs=1e-9)
    assert got["energy"] == pytest.approx(want["energy"], rel=1e-9)


# ---- the analyzer's best rotation -------------------------------------------

def _kick_and_bass(offset_deg: float, delay_ms: float = 0.0) -> tuple[np.ndarray, np.ndarray]:
    t = np.arange(int(SR * 2.0)) / SR
    rng = np.random.default_rng(7)
    kick = np.cos(2.0 * np.pi * 60.0 * t) + 0.6 * np.cos(2.0 * np.pi * 90.0 * t)
    td = t - delay_ms * 1e-3
    bass = (0.8 * np.cos(2.0 * np.pi * 60.0 * td + np.radians(offset_deg))
            + 0.5 * np.cos(2.0 * np.pi * 90.0 * td + np.radians(offset_deg)))
    return kick + 0.01 * rng.standard_normal(t.size), bass + 0.01 * rng.standard_normal(t.size)


@pytest.mark.parametrize("offset", [-150.0, -60.0, 35.0, 120.0, 175.0])
def test_best_rotation_recovers_a_constant_phase_offset(offset: float) -> None:
    kick, bass = _kick_and_bass(offset)
    deg, gain_db = best_phase_rotation(kick, bass, SR)
    err = (deg + offset + 180.0) % 360.0 - 180.0  # the rotation undoes the offset
    assert abs(err) < 3.0
    assert gain_db > 0.0


def test_best_rotation_on_a_delayed_bass_makes_the_low_band_sum_louder() -> None:
    kick, bass = _kick_and_bass(0.0, delay_ms=6.0)
    deg, gain_db = best_phase_rotation(kick, bass, SR)
    # A 6 ms delay is ~130 deg at 60 Hz and ~194 deg at 90 Hz: one constant
    # rotation cannot undo both, but it must still win energy back.
    assert gain_db > 1.0
    rotated = _apply_phase_rotation(bass, SR, angle_deg=deg)

    def low_sum_energy(b: np.ndarray) -> float:
        from scipy.signal import butter, sosfiltfilt
        sos = butter(4, [40.0, 150.0], btype="band", fs=SR, output="sos")
        mid = slice(SR // 4, -SR // 4)
        return float(np.sum(sosfiltfilt(sos, kick + b)[mid] ** 2))

    assert low_sum_energy(rotated) > low_sum_energy(bass) * 1.2


def test_best_rotation_sign_convention_brute_force() -> None:
    kick, bass = _kick_and_bass(80.0, delay_ms=2.0)
    deg, _ = best_phase_rotation(kick, bass, SR)
    from scipy.signal import butter, hilbert, sosfiltfilt
    sos = butter(4, [40.0, 150.0], btype="band", fs=SR, output="sos")
    s, x = sosfiltfilt(sos, kick), sosfiltfilt(sos, bass)
    xh = np.imag(hilbert(x))
    grid = np.radians(np.arange(-180.0, 180.0, 0.5))
    energy = [np.sum((s + x * np.cos(a) - xh * np.sin(a)) ** 2) for a in grid]
    best = float(np.degrees(grid[int(np.argmax(energy))]))
    assert abs((deg - best + 180.0) % 360.0 - 180.0) < 1.0


def test_sub_bass_phase_reports_the_rotation(tmp_path) -> None:
    import soundfile as sf
    from khensu_services.analysis.sub_bass_phase import analyze_sub_bass_phase
    kick, bass = _kick_and_bass(150.0)
    kp, bp = tmp_path / "kick.wav", tmp_path / "bass.wav"
    sf.write(kp, (0.4 * kick).astype(np.float32), SR, subtype="FLOAT")
    sf.write(bp, (0.4 * bass).astype(np.float32), SR, subtype="FLOAT")
    out = analyze_sub_bass_phase(str(kp), str(bp))
    assert abs((out["best_rotation_degrees"] + 150.0 + 180.0) % 360.0 - 180.0) < 3.0
    assert out["rotation_gain_db"] > 3.0
