from __future__ import annotations
import json
import os
import threading
from typing import Any, Callable
import numpy as np
import librosa
import soundfile as sf
from khensu_services.analysis.context import load_audio


STEM_NAMES = ("vocals", "drums", "bass", "other")


class SeparationCancelled(Exception):
    """Raised from a progress / cancel callback to abort a running separation
    (AUDIT-047). Never swallowed by the separators; partial stems are removed."""


def stem_output_paths(output_dir: str) -> dict[str, str]:
    """The four stem files a separation writes into `output_dir`."""
    return {name: os.path.join(output_dir, f"{name}.wav") for name in STEM_NAMES}


# --- separation provenance (AID-07) ------------------------------------------
#
# The HPSS fallback writes the same four file names as Demucs, but its
# "vocals" is the whole harmonic mix. Every separation now records how its
# stems were made in `<stems_dir>/separation.json`, so stem consumers can tell
# model-separated stems from an HPSS approximation and label or refuse them.

SEPARATION_PROVENANCE_FILE = "separation.json"
METHOD_DEMUCS = "demucs"
METHOD_HPSS = "hpss"
METHOD_ROFORMER = "roformer"
METHOD_UNKNOWN = "unknown"
#: Methods whose stems come from a trained separation model.
MODEL_METHODS = frozenset({METHOD_DEMUCS, METHOD_ROFORMER})


def write_separation_provenance(output_dir: str, method: str, reason: str | None = None,
                                model: str | None = None, *,
                                stem_methods: dict[str, str] | None = None,
                                device: str | None = None) -> str | None:
    """Write `<output_dir>/separation.json` = {method, reason, model, stems}
    (+ `stem_methods` when the stems were not all made the same way - a
    RoFormer vocal with an HPSS-split instrumental - and the `device` the
    model ran on). Never raises (a provenance write failure must not fail
    the separation)."""
    path = os.path.join(output_dir, SEPARATION_PROVENANCE_FILE)
    data: dict[str, Any] = {"method": method, "reason": reason, "model": model,
                            "stems": list(STEM_NAMES)}
    if stem_methods:
        data["stem_methods"] = dict(stem_methods)
    if device:
        data["device"] = device
    try:
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(data, f, indent=2)
        os.replace(tmp, path)
        return path
    except OSError:
        return None


def read_separation_provenance(stems_dir: str) -> dict[str, Any] | None:
    """The `separation.json` of a stems directory, or None when absent/invalid."""
    try:
        with open(os.path.join(stems_dir, SEPARATION_PROVENANCE_FILE), encoding="utf-8") as f:
            data = json.load(f)
        return data if isinstance(data, dict) and isinstance(data.get("method"), str) else None
    except (OSError, ValueError):
        return None


def _stem_file_method(path: str) -> str:
    """How one stem file was made: its per-stem entry in separation.json's
    `stem_methods` when present (mixed RoFormer + HPSS sets), else the
    directory-level `method`, else "unknown"."""
    prov = read_separation_provenance(os.path.dirname(os.path.abspath(path)))
    if not prov:
        return METHOD_UNKNOWN
    per_stem = prov.get("stem_methods")
    if isinstance(per_stem, dict):
        stem = os.path.splitext(os.path.basename(path))[0]
        value = per_stem.get(stem)
        if isinstance(value, str):
            return value
    return prov["method"]


def stems_separation_method(stems: dict[str, str] | None) -> str:
    """How a set of stem files was produced: "demucs", "roformer", "hpss" or
    "unknown" (no provenance file - e.g. stems from before this record
    existed, or a user-supplied multitrack). Any HPSS stem makes the whole
    set "hpss"; a model-separated set that mixes RoFormer and Demucs stems
    reports "roformer" (both are model separations)."""
    methods = set()
    for path in (stems or {}).values():
        if not path:
            continue
        methods.add(_stem_file_method(path))
    if METHOD_HPSS in methods:
        return METHOD_HPSS
    if methods == {METHOD_DEMUCS}:
        return METHOD_DEMUCS
    if methods and methods <= MODEL_METHODS:
        return METHOD_ROFORMER
    return METHOD_UNKNOWN


def hpss_stems_note() -> str:
    return ("Stems are an HPSS approximation (Demucs was unavailable): 'vocals' is the "
            "whole harmonic part of the mix and 'drums' its percussive part, so "
            "per-instrument results do not apply.")


def _remove_partial_stems(written: list[str]) -> None:
    for path in written:
        try:
            os.remove(path)
        except OSError:
            pass


def _ffmpeg_tools_available() -> bool:
    import shutil
    return shutil.which("ffmpeg") is not None and shutil.which("ffprobe") is not None


def _load_for_demucs(file_path: str, samplerate: int, channels: int):
    """Decode `file_path` to a (channels, samples) float tensor at the model's
    rate (AUDIT-046). demucs' own ``AudioFile`` shells out to ffprobe/ffmpeg,
    which Khensu neither ships nor checks for, so every failure surfaced as a
    bare "separation run failed". libsndfile (soundfile) decodes WAV/AIFF/FLAC/
    OGG/MP3 in-process; ffmpeg is only tried for anything else, and only when
    it is actually on PATH - otherwise the error says exactly what is missing."""
    import torch
    from demucs.audio import convert_audio
    try:
        data, sr = sf.read(file_path, dtype="float32", always_2d=True)   # (n, ch)
    except Exception as sf_exc:
        if not _ffmpeg_tools_available():
            raise RuntimeError(
                f"Cannot decode {os.path.basename(file_path)} for Demucs: libsndfile does not "
                f"support it ({sf_exc}) and ffmpeg/ffprobe are not on PATH. Convert the file "
                "to WAV/FLAC, or install ffmpeg.") from sf_exc
        from demucs.audio import AudioFile
        return AudioFile(file_path).read(streams=0, samplerate=samplerate, channels=channels)
    wav = torch.from_numpy(np.ascontiguousarray(data.T))
    return convert_audio(wav, int(sr), int(samplerate), int(channels))


def _demucs_progress_fraction(info: dict) -> float:
    """Translate a Demucs api.Separator callback dict into a 0-1 fraction.

    info carries 'state' ("start"/"end"/absent-during-chunks), 'segment_offset'
    (monotonically advancing sample offset through the track), and
    'audio_length' (total samples) — see demucs/apply.py's callback call
    sites for the exact keys. Pure function, no Demucs import needed, so it's
    unit-testable without running a real model.
    """
    if info.get("state") == "end":
        return 1.0
    total = info.get("audio_length", 0)
    if not total:
        return 0.0
    offset = info.get("segment_offset", 0)
    return min(0.99, offset / total)


def demucs_unavailable_reason() -> str | None:
    """None if Demucs can run; otherwise a human-readable reason.

    Lets the job status distinguish "Demucs isn't installed" from "Demucs
    crashed mid-run" — previously both collapsed into a silent HPSS fallback
    and the desktop could only say "did not complete" (spec §0.5).

    Probes the stable programmatic API present in the PyPI demucs>=4.0.0
    (`apply.apply_model` + `audio.AudioFile`) and the local weights-only
    loader, NOT `demucs.api` — the latter's `Separator` wrapper only exists on
    the git main branch and is absent from every released wheel, so probing it
    wrongly reported a fully working install as "not installed".
    """
    try:
        import torchaudio  # noqa: F401
        from demucs.apply import apply_model  # noqa: F401
        from demucs.audio import AudioFile  # noqa: F401
        from khensu_services.analysis.demucs_safe_loader import weights_only_demucs_supported
        if not weights_only_demucs_supported():
            return "Torch weights_only Demucs loading is unavailable in this environment."
        from khensu_services.copilot.downloader import ModelDownloader
        downloader = ModelDownloader()
        downloader.load_config()
        if not downloader.is_installed():
            return ("Verified Demucs checkpoint not installed. Download the model first; "
                    "Khensu no longer loads raw .th checkpoints through an unrestricted pickle path.")
        return None
    except ImportError as exc:
        return ("Demucs/torchaudio not installed. Install the reviewed `stems` "
                f"profile with packaging/install-optional-stack.ps1: {exc}")


_DEMUCS_CACHE: dict[tuple, Any] = {}
_DEMUCS_LOCK = threading.Lock()


def _cached_demucs_model(checkpoint, device: str):
    """The verified HTDemucs model, loaded once per (checkpoint, mtime, size,
    device) and reused across jobs (AID-20: it was reloaded every job).
    Separation runs on a single worker; the lock keeps it safe regardless."""
    from khensu_services.analysis.demucs_safe_loader import load_hdemucs_model
    try:
        st = os.stat(checkpoint)
        key = (os.path.abspath(str(checkpoint)), st.st_mtime_ns, st.st_size, device)
    except OSError:
        key = None
    with _DEMUCS_LOCK:
        if key is not None and key in _DEMUCS_CACHE:
            return _DEMUCS_CACHE[key]
        model = load_hdemucs_model(checkpoint)
        model.to(device)
        model.eval()
        if key is not None:
            _DEMUCS_CACHE.clear()          # one checkpoint resident at a time
            _DEMUCS_CACHE[key] = model
        return model


def separate_stems_demucs(
    file_path: str,
    output_dir: str,
    progress_cb: Callable[[float], None] | None = None,
    on_error: Callable[[str], None] | None = None,
    fallback_reason: str | None = None,
) -> dict | None:
    """Separate using the Demucs AI model (htdemucs). Returns None if unavailable.

    `fallback_reason` is recorded in separation.json when Demucs runs as the
    fallback for a RoFormer request (CE-AI-4), so the provenance says why the
    preferred model was not used.

    Requires the reviewed Windows `stems` profile, installed by
    packaging/install-optional-stack.ps1. Falls back gracefully to HPSS when
    absent.

    Uses the stable released-wheel API (get_model + apply_model). apply_model
    on htdemucs splits the mix into overlapping ~7.8s segments internally; we
    drive `progress_cb` from that real segment loop (via a lightweight tqdm
    shim), so the reported 0-1 fraction tracks actual work, not an estimate.

    `progress_cb` may raise `SeparationCancelled` to abort; it propagates (with
    any stems already written removed). A run failure returns None and reports
    the concrete reason through `on_error` (AUDIT-046).
    """
    from khensu_services.common.online import online_allowed
    downloads_allowed = online_allowed("model_downloads")
    downloader = None
    try:
        from khensu_services.copilot.downloader import ModelDownloader
        downloader = ModelDownloader()
        downloader.load_config()
    except Exception:
        downloader = None

    if not downloads_allowed:
        # Cached-only semantics (audit SEC-02): a *new* download must never
        # happen with the toggle off, but an already-verified local checkpoint
        # requires no network I/O to load — torch.hub itself skips the
        # network entirely for a file that already exists on disk (see
        # torch/hub.py's `if not os.path.exists(cached_file): ... download`),
        # so permitting this specific case doesn't reopen the download path.
        already_cached = downloader is not None and downloader.is_installed()
        if not already_cached:
            from khensu_services.common.security_log import KIND_ONLINE_GATE_BLOCKED, record_event
            record_event(KIND_ONLINE_GATE_BLOCKED, "demucs separation get_model() (not cached)")
            return None

    try:
        import torch as _torch
        import torchaudio  # noqa: F401  (part of the reviewed stems profile)
        from khensu_services.common.torch_runtime import ensure_threads
        ensure_threads()
        from demucs.apply import apply_model as _apply_model
        import khensu_services.analysis.demucs_safe_loader  # noqa: F401
    except ImportError:
        return None

    os.makedirs(output_dir, exist_ok=True)
    written: list[str] = []
    try:
        if downloader is not None and downloader.get_target_path().exists() and \
                not downloader.is_installed():
            # A cached checkpoint exists but fails our checksum verification —
            # torch.hub silently skips its own hash check for a file that's
            # already present, so this is the only gate standing between a
            # corrupt/tampered cache entry and an unsafe torch.load. Never
            # hand it to Demucs.
            return None

        if downloader is None or not downloader.is_installed():
            return None

        # CE-PLT-1: the device follows Settings > Acceleration (common.accel);
        # KHENSU_DEMUCS_DEVICE still overrides it for debugging.
        device = os.environ.get("KHENSU_DEMUCS_DEVICE", "").strip() or _accel_torch_device()
        model = _cached_demucs_model(downloader.get_target_path(), device)

        # Load + resample/channel-match to what the model expects.
        wav = _load_for_demucs(file_path, model.samplerate, model.audio_channels)
        ref = wav.mean(0)
        wav = (wav - ref.mean()) / (ref.std() + 1e-8)

        def _infer(dev: str, mdl):
            # apply_model reports progress only through a tqdm bar; wrap that
            # tqdm so each segment update forwards a real fraction to
            # progress_cb. The bar's total/`n` are the model's own counters.
            _forward_tqdm_progress(progress_cb)
            try:
                with _torch.no_grad():
                    return _apply_model(
                        mdl, wav[None], device=dev, split=True,
                        overlap=0.25, progress=progress_cb is not None,
                    )[0]
            finally:
                _restore_tqdm()   # never leave demucs.apply.tqdm patched (AUDIT-046)

        try:
            sources = _infer(device, model)
        except SeparationCancelled:
            raise
        except Exception as gpu_exc:
            if device == "cpu":
                raise
            # A GPU that runs out of memory or whose driver fails mid-run
            # must not cost the user the model separation: retry on the CPU.
            import logging
            logging.getLogger(__name__).warning(
                "Demucs on %s failed (%s); retrying on the CPU", device, gpu_exc)
            device = "cpu"
            model = _cached_demucs_model(downloader.get_target_path(), device)
            sources = _infer(device, model)
        sources = sources.cpu() * (ref.std() + 1e-8) + ref.mean()

        if any(name not in model.sources for name in STEM_NAMES):
            if on_error is not None:
                on_error(f"Unexpected Demucs sources {list(model.sources)}")
            return None  # unexpected model output — fall back to HPSS
        stems: dict = {}
        mono_stems: dict[str, np.ndarray] = {}
        for name, path in stem_output_paths(output_dir).items():
            if progress_cb is not None:
                progress_cb(0.99)   # cancellation point between stem writes
            tensor = sources[model.sources.index(name)].cpu()
            written.append(path)
            sf.write(path, tensor.numpy().T, int(model.samplerate), subtype="FLOAT")
            stems[name] = path
            mono_stems[name] = tensor.numpy().mean(axis=0)
        # Measure quality the same way as the HPSS path (inverse vocal/drum
        # cross-correlation) instead of reporting a constant.
        stems["separation_quality_score"] = _compute_separation_quality(
            mono_stems["vocals"], mono_stems["drums"], int(model.samplerate)
        )
        write_separation_provenance(output_dir, METHOD_DEMUCS, reason=fallback_reason,
                                    model="htdemucs", device=device)
        if progress_cb is not None:
            progress_cb(1.0)
        return stems
    except SeparationCancelled:
        _remove_partial_stems(written)
        raise
    except Exception as exc:
        import logging
        logging.getLogger(__name__).warning("Demucs separation failed: %s", exc)
        _remove_partial_stems(written)
        if on_error is not None:
            on_error(f"Demucs separation failed: {exc}")
        return None


_ORIG_TQDM = None


def _forward_tqdm_progress(progress_cb: Callable[[float], None] | None) -> None:
    """Monkeypatch demucs.apply.tqdm so its segment bar drives progress_cb.

    demucs 4.0.1's apply_model has no callback hook — its only progress signal
    is a tqdm bar it constructs internally. We swap in a tqdm subclass that
    forwards (n / total) to progress_cb on every update, giving genuine
    per-segment progress without reimplementing demucs's overlap-add split.
    """
    global _ORIG_TQDM
    if progress_cb is None:
        return
    import types
    import demucs.apply as _apply
    # demucs.apply does `import tqdm` and calls `tqdm.tqdm(...)`, so _apply.tqdm
    # is the MODULE. Save it, then substitute a stand-in module exposing a
    # progress-forwarding `.tqdm` class (real tqdm subclass). Other module
    # attributes demucs might touch are proxied through __getattr__.
    _ORIG_TQDM = getattr(_apply, "tqdm", None)
    if _ORIG_TQDM is None:
        return
    from tqdm import tqdm as _RealTqdm

    class _ProgressTqdm(_RealTqdm):  # type: ignore[misc, valid-type]
        def update(self, n=1):
            super().update(n)
            try:
                if self.total:
                    progress_cb(min(0.99, float(self.n) / float(self.total)))
            except SeparationCancelled:
                raise           # the cancel must reach apply_model's caller
            except Exception:
                pass

    class _TqdmShim(types.ModuleType):
        tqdm = _ProgressTqdm

        def __getattr__(self, item):  # fall through to the real module
            return getattr(_ORIG_TQDM, item)

    _apply.tqdm = _TqdmShim("tqdm")


def _restore_tqdm() -> None:
    global _ORIG_TQDM
    if _ORIG_TQDM is None:
        return
    import demucs.apply as _apply
    _apply.tqdm = _ORIG_TQDM
    _ORIG_TQDM = None


def _accel_torch_device() -> str:
    """The torch device Settings > Acceleration picks (CE-PLT-1); "cpu" if
    the selector itself fails."""
    try:
        from khensu_services.common.accel import torch_device
        return torch_device()
    except Exception:
        return "cpu"


# --- RoFormer (CE-AI-4) --------------------------------------------------------
#
# The models, their pins and the inference loop are in roformer.py. Mel-Band
# RoFormer is a vocal model: its instrumental is split further by Demucs when
# it can run, else by HPSS, and separation.json records per stem how each one
# was made. BS-RoFormer 4-stem makes all four itself.

DEFAULT_ROFORMER_MODEL = "mel_roformer"
#: The models a separation request may name.
ROFORMER_MODELS = ("mel_roformer", "bs_roformer_4stem")


def _roformer(model: str | None):
    from khensu_services.analysis import roformer
    return roformer.MODELS[model if model in ROFORMER_MODELS else DEFAULT_ROFORMER_MODEL]


def roformer_unavailable_reason(model: str | None = None) -> str | None:
    """None when the RoFormer backend can run; otherwise why not."""
    from khensu_services.analysis import roformer
    return roformer.unavailable_reason(_roformer(model))


def separate_stems_roformer(
    file_path: str,
    output_dir: str,
    model: str | None = None,
    cancel_check: Callable[[], bool] | None = None,
    progress_cb: Callable[[float], None] | None = None,
    on_error: Callable[[str], None] | None = None,
) -> dict | None:
    """Separate with a RoFormer model (CE-AI-4). Returns the stems dict (like
    the Demucs path, plus "method"/"model"/"device"/"stem_methods") or None
    when the backend is unavailable or failed - the reason goes to `on_error`,
    and the caller falls back to Demucs, then HPSS.

    The checkpoint is downloaded on first use, and only when
    `hf_downloads_allowed()`. A cancel raises `SeparationCancelled` within one
    chunk and removes anything written.
    """
    import logging
    import shutil

    from khensu_services.analysis import roformer

    def _report(start: float, end: float) -> Callable[[float], None]:
        def tick(frac: float) -> None:
            if cancel_check is not None and cancel_check():
                raise SeparationCancelled()
            if progress_cb is not None:
                progress_cb(start + (end - start) * frac)
        return tick

    chosen = _roformer(model)
    reason = roformer_unavailable_reason(model)
    if reason is not None:
        if on_error is not None:
            on_error(reason)
        return None
    device = _accel_torch_device()
    os.makedirs(output_dir, exist_ok=True)
    work_dir = os.path.join(output_dir, ".roformer_work")
    written: list[str] = []
    try:
        cached = roformer.is_ready(chosen)
        if not cached:
            roformer.fetch(chosen, _report(0.0, 0.3), cancel_check)
        sr = roformer.SAMPLE_RATE
        mix, _ = load_audio(file_path, sr=sr)
        mix = np.atleast_2d(mix)
        mix = np.repeat(mix, 2, axis=0) if mix.shape[0] == 1 else mix[:2]
        end = 0.95 if chosen.residual is None else 0.75
        run = _report(0.0 if cached else 0.3, end)
        run(0.0)
        try:
            made = roformer.separate(chosen, mix, device, run, cancel_check)
        except (SeparationCancelled, roformer.Cancelled):
            raise
        except Exception as exc:
            if device == "cpu":
                raise
            logging.getLogger(__name__).warning("RoFormer on %s failed (%s); retrying on the CPU", device, exc)
            device = "cpu"
            made = roformer.separate(chosen, mix, device, run, cancel_check)

        parts = {name: made[name].T for name in STEM_NAMES if name in made}       # (n, 2)
        stem_methods = dict.fromkeys(parts, METHOD_ROFORMER)
        if chosen.residual is not None:
            split_method, split = _split_instrumental(made[chosen.residual].T, sr, work_dir, cancel_check)
            parts.update(split)
            stem_methods.update(dict.fromkeys(split, split_method))
        n = mix.shape[-1]
        stems: dict[str, Any] = {}
        for name, path in stem_output_paths(output_dir).items():
            _report(end, 0.99)(1.0)                     # a cancellation point between stem writes
            part = parts[name][:n]
            written.append(path)
            sf.write(path, np.pad(part, ((0, n - part.shape[0]), (0, 0))).astype(np.float32), sr, subtype="FLOAT")
            stems[name] = path
        stems["separation_quality_score"] = _compute_separation_quality(
            parts["vocals"].mean(axis=1), parts["drums"].mean(axis=1), sr)
        stems["method"] = METHOD_ROFORMER
        stems["model"] = chosen.key
        stems["device"] = device
        stems["stem_methods"] = stem_methods
        write_separation_provenance(output_dir, METHOD_ROFORMER, reason=None, model=chosen.key,
                                    stem_methods=stem_methods, device=device)
        if progress_cb is not None:
            progress_cb(1.0)
        return stems
    except (SeparationCancelled, roformer.Cancelled):
        _remove_partial_stems(written)
        raise SeparationCancelled() from None
    except Exception as exc:
        logging.getLogger(__name__).warning("RoFormer separation failed: %s", exc)
        _remove_partial_stems(written)
        if on_error is not None:
            on_error(f"RoFormer separation failed: {exc}")
        return None
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def _read_stereo(path: str) -> tuple[np.ndarray, int]:
    data, sr = sf.read(path, dtype="float32", always_2d=True)     # (n, ch)
    if data.shape[1] == 1:
        data = np.repeat(data, 2, axis=1)
    return data[:, :2], int(sr)


def _split_instrumental(inst: np.ndarray, sr: int, work_dir: str,
                        cancel_check: Callable[[], bool] | None) -> tuple[str, dict[str, np.ndarray]]:
    """Drums / bass / other from a RoFormer instrumental: Demucs when it can
    run (its vocal output is discarded), else the HPSS approximation."""
    if demucs_unavailable_reason() is None:
        tmp_in = os.path.join(work_dir, "instrumental_for_demucs.wav")
        os.makedirs(work_dir, exist_ok=True)
        sf.write(tmp_in, inst.astype(np.float32), sr, subtype="FLOAT")
        res = separate_stems_demucs(tmp_in, os.path.join(work_dir, "demucs"))
        if res is not None:
            out = {}
            for name in ("drums", "bass", "other"):
                data, dsr = _read_stereo(res[name])
                if dsr != sr:
                    data = librosa.resample(data.T, orig_sr=dsr, target_sr=sr).T
                out[name] = data
            return METHOD_DEMUCS, out
    if cancel_check is not None and cancel_check():
        raise SeparationCancelled()
    left = _hpss_channel(inst[:, 0], sr)
    right = _hpss_channel(inst[:, 1], sr)
    return METHOD_HPSS, {name: np.stack([left[name], right[name]], axis=1)
                         for name in ("drums", "bass", "other")}


def separate_stems(file_path: str, output_dir: str,
                   cancel_check: Callable[[], bool] | None = None,
                   fallback_reason: str | None = None) -> dict:
    """Separate a stereo mix into 4 approximate stem files using HPSS.

    Uses librosa's Harmonic-Percussive Source Separation (HPSS) to produce
    approximate stems WITHOUT the phase-destructive L/R subtraction used by
    the previous implementation.

    Output stems:
    - vocals:  harmonic component of the mix (melody, pads, vocals)
    - drums:   percussive component (kick, snare, hi-hats)
    - bass:    sub-80Hz band of the harmonic component
    - other:   residual (harmonic minus bass)

    Note: True deep-learning separation (Demucs) is the recommended long-term
    replacement. This HPSS approach avoids phase cancellation and is suitable
    for analysis purposes.

    `cancel_check` is polled between the expensive steps; when it returns
    True the run raises `SeparationCancelled` and removes any stems it wrote.

    AID-07: stems are written at unity gain (no per-stem peak normalisation,
    which destroyed their relative levels), as 32-bit float so nothing clips,
    and `separation.json` records method "hpss" plus `fallback_reason`.
    """
    def _checkpoint() -> None:
        if cancel_check is not None and cancel_check():
            raise SeparationCancelled()

    os.makedirs(output_dir, exist_ok=True)

    # Load stereo audio preserving channels
    y_stereo, sr = load_audio(file_path, sr=None, mono=False)
    if y_stereo.ndim == 1:
        y_stereo = np.stack([y_stereo, y_stereo])

    sr = int(sr)
    n_fft      = 2048
    hop_length = 512

    stems: dict = {"vocals": None, "drums": None, "bass": None, "other": None}

    # Process each channel independently to preserve stereo field
    _checkpoint()
    left_stems  = _hpss_channel(y_stereo[0], sr, n_fft, hop_length)
    _checkpoint()
    right_stems = _hpss_channel(y_stereo[1], sr, n_fft, hop_length)

    written: list[str] = []
    paths = stem_output_paths(output_dir)
    try:
        for name in stems:
            _checkpoint()
            stem_stereo = np.stack([left_stems[name], right_stems[name]]).astype(np.float32)
            path = paths[name]
            written.append(path)
            sf.write(path, stem_stereo.T, sr, subtype="FLOAT")
            stems[name] = path
    except SeparationCancelled:
        _remove_partial_stems(written)
        raise

    # Separation quality: inverse normalized cross-correlation between harmonic and
    # percussive components. Low correlation = well-separated; high = significant leakage.
    stems["separation_quality_score"] = _compute_separation_quality(
        left_stems["vocals"], left_stems["drums"], sr
    )
    write_separation_provenance(
        output_dir, METHOD_HPSS,
        reason=fallback_reason or "Demucs unavailable or failed; HPSS approximation",
        model=None)

    return stems


def _compute_separation_quality(harmonic: np.ndarray, percussive: np.ndarray,
                                sr: int = 44100) -> float:
    """Estimate HPSS quality from H/P cross-correlation; returns 0–1 (1 = best).

    Cross-correlation near 0 means the stems share little content (good separation).
    Cross-correlation near 1 means they are nearly identical (heavy leakage, poor separation).
    We cap evaluation at the first 10 seconds (at ``sr``) to bound compute time.
    """
    cap = min(len(harmonic), len(percussive), 10 * int(sr))
    if cap == 0:
        return 0.5  # an empty stem — np.std would be nan and slip past the silence guard
    h = harmonic[:cap].astype(np.float64)
    p = percussive[:cap].astype(np.float64)
    h_std = float(np.std(h))
    p_std = float(np.std(p))
    if h_std < 1e-9 or p_std < 1e-9:
        return 0.5  # one stem silent — indeterminate
    h_norm = h / h_std
    p_norm = p / p_std
    corr = abs(float(np.dot(h_norm, p_norm)) / len(h))
    return float(np.clip(1.0 - corr, 0.0, 1.0))


def _hpss_channel(
    y: np.ndarray,
    sr: int,
    n_fft: int = 2048,
    hop_length: int = 512,
    margin: float = 3.0,
) -> dict:
    """Run HPSS on a single audio channel and derive 4 stems.

    Returns dict with keys: vocals, drums, bass, other.
    - vocals = harmonic component (melody, pads, sustained tones)
    - drums  = percussive component (transients, attack-heavy)
    - bass   = sub-80Hz low-pass of harmonic
    - other  = harmonic minus bass
    """
    D = librosa.stft(y, n_fft=n_fft, hop_length=hop_length)
    from khensu_services.analysis._shared_analysis import hpss  # kernel-clamped (short clips)
    H, P = hpss(D, margin=margin)

    harmonic   = librosa.istft(H, hop_length=hop_length, length=len(y))
    percussive = librosa.istft(P, hop_length=hop_length, length=len(y))

    # Bass: sub-80Hz low-pass filter on harmonic
    from scipy.signal import butter, sosfilt
    sos  = butter(4, 80.0 / (0.5 * sr), btype="low", output="sos")
    bass = sosfilt(sos, harmonic)
    other = harmonic - bass

    # Trim all stems to exactly the input length
    n = len(y)
    return {
        "vocals": harmonic[:n],
        "drums":  percussive[:n],
        "bass":   bass[:n],
        "other":  other[:n],
    }
