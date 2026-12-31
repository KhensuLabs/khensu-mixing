"""Reverb removal for a vocal (or any dry source) with the BS-RoFormer
dereverb model (``roformer.DEREVERB``).

The model separates the reverb at 44.1 kHz; the render subtracts that reverb,
scaled by ``amount``, from the file at its own rate. So ``amount`` 0 is the
file itself, the rate, length and channels never change, and nothing above the
model's range is touched.
"""
from __future__ import annotations

import logging
from collections.abc import Callable
from typing import Any

import numpy as np
import soundfile as sf

_log = logging.getLogger(__name__)

DEFAULT_AMOUNT = 1.0


class DereverbCancelled(Exception):
    """The job was cancelled; nothing was written."""


def unavailable_reason() -> str | None:
    """None when the model is here or may be downloaded; otherwise why not."""
    from khensu_services.analysis import roformer
    return roformer.unavailable_reason(roformer.DEREVERB)


def _db(x: np.ndarray) -> float:
    return 10.0 * float(np.log10(max(float(np.mean(np.square(x, dtype=np.float64))), 1e-12)))


def _resampled(x: np.ndarray, src: int, dst: int) -> np.ndarray:
    if src == dst:
        return x
    import librosa
    return librosa.resample(x, orig_sr=src, target_sr=dst, res_type="soxr_hq", axis=-1)


def _fit(x: np.ndarray, n: int) -> np.ndarray:
    return x[..., :n] if x.shape[-1] >= n else np.pad(x, ((0, 0), (0, n - x.shape[-1])))


def render(file_path: str, output_path: str, amount: float = DEFAULT_AMOUNT, *,
           progress_cb: Callable[[float], None] | None = None,
           cancel_check: Callable[[], bool] | None = None) -> dict[str, Any]:
    """Write ``file_path`` with ``amount`` (0..1) of its reverb taken out."""
    from khensu_services.analysis import roformer
    from khensu_services.analysis.separator import _accel_torch_device
    from khensu_services.copilot.dsp import _atomic_render_write, require_finite_audio

    def span(start: float, end: float) -> Callable[[float], None]:
        def tick(frac: float) -> None:
            if cancel_check is not None and cancel_check():
                raise DereverbCancelled
            if progress_cb is not None:
                progress_cb(start + (end - start) * frac)
        return tick

    data, sr = sf.read(file_path, always_2d=True, dtype="float32")
    require_finite_audio(data, "dereverb source")
    source = data.T                                                    # (channels, n)
    channels, n = source.shape
    if channels > 2:
        raise ValueError("Reverb removal works on mono and stereo files.")
    model = roformer.DEREVERB
    try:
        begin = 0.0
        if not roformer.is_ready(model):
            begin = 0.2
            roformer.fetch(model, span(0.0, begin), cancel_check)
        at_model = _resampled(source, int(sr), roformer.SAMPLE_RATE)
        stereo = np.repeat(at_model, 2, axis=0) if channels == 1 else at_model
        tick = span(begin, 0.95)
        tick(0.0)
        device = _accel_torch_device()
        try:
            made = roformer.separate(model, stereo, device, tick, cancel_check)
        except (DereverbCancelled, roformer.Cancelled):
            raise
        except Exception as exc:
            if device == "cpu":
                raise
            _log.warning("Dereverb on %s failed (%s); retrying on the CPU", device, exc)
            device = "cpu"
            made = roformer.separate(model, stereo, device, tick, cancel_check)
        assert model.residual is not None
        reverb = made[model.residual]
        if channels == 1:
            reverb = reverb.mean(axis=0, keepdims=True)
        reverb = _fit(_resampled(reverb, roformer.SAMPLE_RATE, int(sr)), n)
        out = source - float(amount) * reverb
        require_finite_audio(out, "dereverb output")
        span(0.95, 0.99)(1.0)                                          # last cancellation point
    except roformer.Cancelled:
        raise DereverbCancelled from None
    _atomic_render_write(output_path, lambda tmp: sf.write(tmp, out.T, int(sr), format="WAV", subtype="FLOAT"))
    if progress_cb is not None:
        progress_cb(1.0)
    return {"rendered_path": output_path, "amount": float(amount), "model": model.key, "device": device,
            # How loud the reverb was against the dry sound: near 0 dB is a
            # very wet recording, below about -40 dB there was nothing to take.
            "reverb_level_db": round(_db(reverb) - _db(source - reverb), 1)}
