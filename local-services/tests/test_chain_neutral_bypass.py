"""Neutral settings leave audio untouched (the chain-runner half of
tests/shared-core/test_chain_neutral_bypass.cpp).

Every custom (non-pedalboard) processor of an effect the native renderer
also runs returns its input bit for bit at its neutral settings - ratio 1,
gain 0 dB, width 1, mix 0, reduction 0 - the way a Metric Halo plugin passes
a sine untouched. Parameters go through ``_clamped_params`` as the chain
runner sends them, so a clamp cannot move a neutral value off neutral.

No neutral setting (always change the signal, by design): HighpassFilter /
LowpassFilter (the cutoff never leaves the audio band) and BassMonoMaker (the
crossover is at least 40 Hz). PeakFilter / shelves / Compressor / NoiseGate
run in pedalboard here.
"""
from __future__ import annotations

import numpy as np
import pytest

from khensu_services.copilot.dsp_color import _apply_exciter, _apply_tape_saturation
from khensu_services.copilot.dsp_dynamics import (
    _apply_deesser,
    _apply_dynamic_eq,
    _apply_limiter,
    _apply_multiband_compressor,
    _apply_spectral_denoise,
    _apply_transient_shaper,
    _apply_upward_expander,
)
from khensu_services.copilot.dsp_filters import _apply_gain
from khensu_services.copilot.dsp_params import _clamped_params
from khensu_services.copilot.dsp_spatial import (
    _apply_mid_side_processor,
    _apply_phase_rotation,
    _apply_stereo_widener,
)

SR = 48000

# effect -> (processor, neutral parameters)
NEUTRAL = {
    "Gain": (_apply_gain, {"gain_db": 0.0}),
    "DeEsser": (_apply_deesser, {"ratio": 1.0, "threshold_db": -60.0}),
    "DynamicEQ": (_apply_dynamic_eq, {"ratio": 1.0, "threshold_db": -60.0}),
    "DynamicEQ/no-range": (_apply_dynamic_eq, {"max_reduction_db": 0.0, "threshold_db": -60.0}),
    "MultibandCompressor": (_apply_multiband_compressor,
                            {"low_ratio": 1.0, "mid_ratio": 1.0, "high_ratio": 1.0, "makeup_db": 0.0}),
    "TransientShaper": (_apply_transient_shaper, {"attack_gain_db": 0.0, "sustain_gain_db": 0.0}),
    "StereoWidener": (_apply_stereo_widener, {"width": 1.0}),
    "MidSideProcessor": (_apply_mid_side_processor, {"mid_gain_db": 0.0, "side_gain_db": 0.0}),
    "SpectralDenoise": (_apply_spectral_denoise, {"reduction_db": 0.0}),
    "Exciter": (_apply_exciter, {"mix": 0.0}),
    "TapeSaturation": (_apply_tape_saturation, {"mix": 0.0}),
    # A ceiling the signal (peak 0.6) cannot reach.
    "Limiter": (_apply_limiter, {"threshold_db": 0.0}),
    "UpwardExpander": (_apply_upward_expander, {"ratio": 1.0, "threshold_db": -60.0}),
    "UpwardExpander/no-range": (_apply_upward_expander, {"max_gain_db": 0.0, "threshold_db": -60.0}),
    "PhaseRotation": (_apply_phase_rotation, {"angle_deg": 0.0}),
}


def _signal(seconds: float = 2.0) -> np.ndarray:
    rng = np.random.default_rng(1234)
    t = np.arange(int(SR * seconds)) / SR
    left = 0.4 * np.sin(2 * np.pi * 1000.0 * t) + 0.05 * rng.standard_normal(t.size)
    right = 0.3 * np.sin(2 * np.pi * 220.0 * t + 0.3) + 0.05 * rng.standard_normal(t.size)
    return np.clip(np.stack([left, right]), -0.6, 0.6)


@pytest.mark.parametrize("name", sorted(NEUTRAL))
def test_neutral_settings_are_bit_exact(name: str) -> None:
    fn, params = NEUTRAL[name]
    effect = name.split("/")[0]
    x = _signal()
    original = x.copy()
    y = fn(x, SR, **_clamped_params(effect, params, SR))
    assert y.shape == x.shape
    assert np.array_equal(y, original), (
        f"{name} changed the signal at neutral settings "
        f"(max diff {np.max(np.abs(np.asarray(y) - original)):.3g})")
    assert np.array_equal(x, original), f"{name} modified its input in place"


def test_off_neutral_still_processes() -> None:
    """The short-circuits are exact, not a disabled stage."""
    x = _signal()
    assert not np.array_equal(_apply_stereo_widener(x, SR, width=1.01), x)
    assert not np.array_equal(_apply_mid_side_processor(x, SR, side_gain_db=0.1), x)
    assert not np.array_equal(_apply_deesser(x, SR, ratio=1.5, threshold_db=-60.0), x)
    assert not np.array_equal(_apply_dynamic_eq(x, SR, ratio=1.5, threshold_db=-60.0), x)
    assert not np.array_equal(_apply_spectral_denoise(x, SR, reduction_db=0.5), x)
    assert not np.array_equal(_apply_multiband_compressor(x, SR, low_ratio=1.0, mid_ratio=1.0, high_ratio=1.0,
                                                          makeup_db=0.5), x)
