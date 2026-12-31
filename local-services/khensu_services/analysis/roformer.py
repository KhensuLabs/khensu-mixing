"""RoFormer separation models: which ones, fetching them, running them.

Runs on torch alone (``roformer_net.py``), the stack the Demucs profile
installs; the ``audio-separator`` package this replaced needed an ONNX build
that conflicts with the AI-detection stack.

Every checkpoint is pinned: one commit or release, one size, one SHA-256. It is
fetched only when the user's download toggles allow it, checked before it is
opened, and opened with ``weights_only`` (tensors, no code). The licence of each
was read at its source on 2026-12-18. They are downloaded on request and never
shipped with the app.
"""
from __future__ import annotations

import hashlib
import logging
import os
import threading
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

import numpy as np

_log = logging.getLogger(__name__)

SAMPLE_RATE = 44100
_HTTP_CHUNK = 1 << 20


class RoformerError(RuntimeError):
    """The model cannot be fetched, verified or run; the text says why."""


class Cancelled(Exception):
    """``cancel_check`` asked to stop."""


@dataclass(frozen=True)
class RoformerModel:
    key: str
    name: str
    url: str
    sha256: str
    size: int
    licence: str
    source: str
    stems: tuple[str, ...]          # what the network emits, in order
    residual: str | None            # what is left of the mix, if it has a name
    chunk: int                      # samples the network was trained on
    architecture: dict[str, Any] = field(default_factory=dict)

    @property
    def filename(self) -> str:
        return f"{self.key}.ckpt"


VOCALS = RoformerModel(
    key="mel_roformer", name="Mel-Band RoFormer vocals (Kimberley Jensen)",
    url="https://huggingface.co/KimberleyJSN/melbandroformer/resolve/"
        "ac9b0614ab3cd7f77219e18ba494dfd93956c348/MelBandRoformer.ckpt",
    sha256="87201f4d31afb5bc79993230fc49446918425574db48c01c405e44f365c7559e", size=913106900,
    licence="MIT", source="https://huggingface.co/KimberleyJSN/melbandroformer",
    stems=("vocals",), residual="instrumental", chunk=352800,
    architecture={"dim": 384, "depth": 6, "num_stems": 1, "hop": 441, "mel_bands": 60, "mask_depth": 3})

FOUR_STEM = RoformerModel(
    key="bs_roformer_4stem", name="BS-RoFormer 4-stem (ZFTurbo, MUSDB18-HQ)",
    url="https://github.com/ZFTurbo/Music-Source-Separation-Training/releases/download/v1.0.12/"
        "model_bs_roformer_ep_17_sdr_9.6568.ckpt",
    sha256="3e9daecd70aaed5b5a0d1f861cc4d77eaa45afb3fc6301b1cf32c1be0f5868fb", size=527385512,
    licence="MIT (repository); trained on MUSDB18-HQ, which is for non-commercial use",
    source="https://github.com/ZFTurbo/Music-Source-Separation-Training/releases/tag/v1.0.12",
    stems=("drums", "bass", "other", "vocals"), residual=None, chunk=485100,
    architecture={"dim": 384, "depth": 8, "num_stems": 4, "hop": 441, "mask_expansion": 2})

DEREVERB = RoformerModel(
    key="bs_roformer_dereverb", name="BS-RoFormer dereverb (anvuew)",
    url="https://huggingface.co/anvuew/dereverb_bs_roformer/resolve/"
        "bd5c6b55a429b4b74ce85fe5dcb690cfe36d91ec/dereverb_bs_roformer_anvuew_sdr_22.5050.ckpt",
    sha256="b4dfa4c4aa251c0afc303e5d512d904a1c2255e51d8d0dbfbddb18d740563d42", size=204496717,
    licence="GPL-3.0", source="https://huggingface.co/anvuew/dereverb_bs_roformer",
    stems=("dry",), residual="reverb", chunk=448000,
    architecture={"dim": 256, "depth": 12, "num_stems": 1, "hop": 512})

MODELS: dict[str, RoformerModel] = {m.key: m for m in (VOCALS, FOUR_STEM, DEREVERB)}


def model_dir() -> Path:
    from khensu_services.common.config import config_dir
    return config_dir() / "models" / "roformer"


def model_path(model: RoformerModel) -> Path:
    return model_dir() / model.filename


# --- fetching ----------------------------------------------------------------

_verified: dict[str, tuple[int, int]] = {}


def _sha256(path: Path) -> str:
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def is_ready(model: RoformerModel) -> bool:
    """The checkpoint is on disk and is the pinned file. Hashed once per
    process and again whenever the file changes."""
    path = model_path(model)
    try:
        st = path.stat()
    except OSError:
        return False
    stamp = (st.st_mtime_ns, st.st_size)
    if _verified.get(str(path)) == stamp:
        return True
    if st.st_size != model.size or _sha256(path) != model.sha256:
        from khensu_services.common.security_log import KIND_MODEL_HASH_MISMATCH, record_event
        record_event(KIND_MODEL_HASH_MISMATCH, f"cached target={path.name}")
        return False
    _verified[str(path)] = stamp
    return True


def unavailable_reason(model: RoformerModel) -> str | None:
    """None when the model can run now or be fetched; otherwise why not."""
    from khensu_services.common.accel import torch_installed
    if not torch_installed():
        return "RoFormer separation needs the stem separation component (PyTorch), which is not installed."
    if not model_path(model).is_file():
        from khensu_services.common.online import hf_downloads_allowed
        if not hf_downloads_allowed():
            return (f"{model.name} is not downloaded ({model.size // 1_000_000} MB) and model downloads "
                    "are off in Settings (Model downloads / Hugging Face Hub).")
    return None


def _http_client() -> Any:
    """The client a real download uses. The test suite replaces this, so no
    test can fetch a model."""
    import httpx
    return httpx.Client(timeout=30.0, follow_redirects=True)


def fetch(model: RoformerModel, progress: Callable[[float], None] | None = None,
          cancel_check: Callable[[], bool] | None = None, client: Any = None) -> Path:
    """The verified checkpoint, downloaded first if need be."""
    path = model_path(model)
    if is_ready(model):
        return path
    from khensu_services.common.online import hf_downloads_allowed
    if not hf_downloads_allowed():   # re-checked right before the fetch
        from khensu_services.common.security_log import KIND_ONLINE_GATE_BLOCKED, record_event
        record_event(KIND_ONLINE_GATE_BLOCKED, f"{model.key} model download (not cached)")
        raise RoformerError(f"The {model.name} download is blocked by the online settings.")
    import httpx

    path.parent.mkdir(parents=True, exist_ok=True)
    part = path.with_suffix(".part")
    digest, done = hashlib.sha256(), 0
    http = client or _http_client()
    try:
        with http.stream("GET", model.url) as resp, part.open("wb") as f:
            if resp.status_code != 200:
                raise RoformerError(f"{model.name} could not be downloaded (HTTP {resp.status_code}).")
            for block in resp.iter_bytes(_HTTP_CHUNK):
                if cancel_check is not None and cancel_check():
                    raise Cancelled
                done += len(block)
                if done > model.size:
                    break
                digest.update(block)
                f.write(block)
                if progress is not None:
                    progress(done / model.size)
        if done != model.size or digest.hexdigest() != model.sha256:
            from khensu_services.common.security_log import KIND_MODEL_HASH_MISMATCH, record_event
            record_event(KIND_MODEL_HASH_MISMATCH, f"download of {model.key}")
            raise RoformerError(f"The {model.name} download is not the expected file; it was discarded.")
        part.replace(path)
    except httpx.HTTPError as exc:
        raise RoformerError(f"{model.name} could not be downloaded: {exc}") from exc
    finally:
        part.unlink(missing_ok=True)
        if client is None:
            http.close()
    st = path.stat()
    _verified[str(path)] = (st.st_mtime_ns, st.st_size)
    return path


# --- running -----------------------------------------------------------------

_lock = threading.Lock()
_loaded: dict[tuple[str, str], Any] = {}


def _network(model: RoformerModel, device: str) -> Any:
    """The loaded network; one stays in memory."""
    from khensu_services.analysis import roformer_net
    with _lock:
        key = (model.key, device)
        if key not in _loaded:
            _loaded.clear()
            _loaded[key] = roformer_net.load(os.fspath(fetch(model)), **model.architecture).to(device)
        return _loaded[key]


def _window(length: int, fade: int) -> np.ndarray:
    """Flat with raised-cosine ends, never zero (it is divided out)."""
    w = np.ones(length, dtype=np.float32)
    ramp = np.sin(0.5 * np.pi * (np.arange(fade) + 0.5) / fade) ** 2     # float64: 1 - cos is 0 in float32
    w[:fade], w[-fade:] = ramp, ramp[::-1]
    return w


def overlap_add(audio: np.ndarray, chunk: int, overlap: float, stems: int,
                run: Callable[[np.ndarray], np.ndarray],
                tick: Callable[[float], None] | None = None) -> np.ndarray:
    """``run`` over overlapping chunks of ``audio`` (2, n) -> (stems, 2, n),
    cross-faded. The ends are reflected so the first and last samples have
    context too; a song shorter than a chunk is padded to one."""
    n = audio.shape[-1]
    fade = max(1, int(chunk * overlap))
    step = chunk - fade
    pad = min(fade, n - 1) if n > 1 else 0
    x = np.pad(audio, ((0, 0), (pad, pad)), mode="reflect") if pad else audio
    total = x.shape[-1]
    count = 1 + max(0, -(-(total - chunk) // step))
    x = np.pad(x, ((0, 0), (0, max(0, chunk + (count - 1) * step - total))))
    out = np.zeros((stems, 2, x.shape[-1]), dtype=np.float32)
    weight = np.zeros(x.shape[-1], dtype=np.float32)
    window = _window(chunk, fade)
    for i in range(count):
        at = slice(i * step, i * step + chunk)
        out[..., at] += run(x[:, at]) * window
        weight[at] += window
        if tick is not None:
            tick((i + 1) / count)
    return (out / weight)[..., pad:pad + n]


#: Share of each chunk that overlaps the next one.
OVERLAP = 0.25


def separate(model: RoformerModel, audio: np.ndarray, device: str = "cpu",
             progress: Callable[[float], None] | None = None,
             cancel_check: Callable[[], bool] | None = None, overlap: float = OVERLAP) -> dict[str, np.ndarray]:
    """``audio`` (2, n) at 44.1 kHz -> {stem: (2, n)}, plus the residual (the
    mix minus the model's stem) when the model names one. ``cancel_check`` is
    asked between chunks."""
    import torch

    from khensu_services.common.torch_runtime import ensure_threads
    ensure_threads()
    net = _network(model, device)

    def run(block: np.ndarray) -> np.ndarray:
        if cancel_check is not None and cancel_check():
            raise Cancelled
        with torch.inference_mode():
            return net(torch.from_numpy(np.ascontiguousarray(block)).to(device)).cpu().numpy()

    out = overlap_add(audio.astype(np.float32, copy=False), model.chunk, overlap, len(model.stems), run, progress)
    result = {name: out[i] for i, name in enumerate(model.stems)}
    if model.residual is not None:
        result[model.residual] = audio - out[0]
    return result
