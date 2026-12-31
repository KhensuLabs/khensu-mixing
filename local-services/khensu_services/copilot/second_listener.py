"""Phase 2: Gemini as an optional qualitative second listener.

Sends a short clip (at most 30 s, typically the section a finding points at) to
Gemini through the existing ``GeminiProvider`` and asks for qualitative listening
notes with timestamps.

Design constraints:
- Uploads audio, so it sits behind its own opt-in toggle
  (``online.audio_second_listener``, OFF by default) AND the master online switch.
- The response explicitly discloses which clip window was uploaded and its length.
- Output is strictly labelled as advisory ``listening_notes`` — never converted
  into calibrated findings or automatic fixes.
"""
from __future__ import annotations

import io
import json
import math
from typing import Any, Callable

import numpy as np
import soundfile as sf

from khensu_services.common.online import online_allowed
from khensu_services.copilot.llm_provider import (
    GeminiProvider,
    ProviderUnavailable,
    _check_and_reserve_budget,
    _provider_call,
)

MAX_CLIP_DURATION_SEC = 30.0
_TARGET_SR = 22050
_MAX_NOTES = 12

_LISTENING_SYSTEM_PROMPT = (
    "You are an experienced mixing engineer providing brief, qualitative listening "
    "notes on a short audio excerpt (<= 30 s). Describe tonal balance, vocal clarity, "
    "dynamics, space, and masking in plain language with timestamps relative to the "
    "start of the full track. Never invent dB measurements or claim calibration."
)

_NOTES_SCHEMA: dict[str, Any] = {
    "type": "object",
    "properties": {
        "summary": {"type": "string"},
        "notes": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {
                    "timestamp_sec": {"type": "number"},
                    "end_sec": {"type": "number"},
                    "aspect": {"type": "string"},
                    "observation": {"type": "string"},
                },
                "required": ["timestamp_sec", "observation"],
            },
        },
    },
    "required": ["summary", "notes"],
}


class SecondListenerDisabledError(PermissionError):
    """Raised when the opt-in audio_second_listener toggle or master switch is off."""


def extract_clip_wav(file_path: str, start_sec: float = 0.0,
                     end_sec: float | None = None) -> tuple[bytes, dict[str, Any]]:
    """Read a bounded (<= 30 s) slice from ``file_path`` and encode as 16-bit mono WAV."""
    info = sf.info(file_path)
    sr = int(info.samplerate)
    total_frames = int(info.frames)
    total_sec = total_frames / sr if sr > 0 else 0.0

    start = max(0.0, min(float(start_sec), max(0.0, total_sec - 0.1)))
    requested_end = total_sec if end_sec is None else float(end_sec)
    if requested_end <= start:
        requested_end = min(total_sec, start + MAX_CLIP_DURATION_SEC)
    end = min(total_sec, start + MAX_CLIP_DURATION_SEC, requested_end)
    duration = max(0.0, end - start)
    if duration <= 0.0:
        raise ValueError("Audio clip window is empty.")

    start_frame = int(round(start * sr))
    n_frames = max(1, int(round(duration * sr)))
    audio, _ = sf.read(file_path, start=start_frame, frames=n_frames, dtype="float32", always_2d=True)
    mono = audio.mean(axis=1)

    out_sr = sr
    if sr > _TARGET_SR:
        # Band-limited: taking every n-th sample folded the highs back (a
        # 15 kHz tone came out at 7 kHz) and Gemini would note a harshness
        # the mix does not have.
        from scipy.signal import resample_poly
        common = math.gcd(sr, _TARGET_SR)
        mono = resample_poly(mono, _TARGET_SR // common, sr // common).astype(np.float32)
        out_sr = _TARGET_SR

    mono = np.clip(mono, -1.0, 1.0)
    buf = io.BytesIO()
    sf.write(buf, mono, out_sr, format="WAV", subtype="PCM_16")
    clip_meta = {
        "file_path": file_path,
        "start_sec": round(start, 3),
        "end_sec": round(end, 3),
        "duration_sec": round(duration, 3),
        "sample_rate_hz": out_sr,
        "bytes": buf.tell(),
    }
    return buf.getvalue(), clip_meta


def _call_gemini_audio(wav_bytes: bytes, clip_meta: dict[str, Any],
                       finding_context: str = "") -> dict[str, Any]:
    """Send WAV bytes to GeminiProvider and return parsed qualitative notes."""
    provider = GeminiProvider()
    if not provider.is_available():
        raise ProviderUnavailable("Gemini second listener requires google-generativeai and a Gemini API key.")
    provider._reraise_if_gated()
    if not online_allowed("audio_second_listener"):
        raise SecondListenerDisabledError("Optional audio second listener is disabled in Settings.")
    max_tokens = 600
    _check_and_reserve_budget(provider.name, max_tokens, provider.model_name())

    user_prompt = (
        f"Listen to this {clip_meta['duration_sec']:.1f} s excerpt "
        f"(track timestamps {clip_meta['start_sec']:.1f} s to {clip_meta['end_sec']:.1f} s). "
        "Provide concise qualitative listening notes with timestamps."
    )
    if finding_context.strip():
        user_prompt += f" Focus context: {finding_context.strip()}"

    with _provider_call(provider.name):
        genai = provider._configured_genai()
        model = genai.GenerativeModel(
            provider.model_name(),
            system_instruction=_LISTENING_SYSTEM_PROMPT,
            generation_config={
                "response_mime_type": "application/json",
                "response_schema": _NOTES_SCHEMA,
                "max_output_tokens": max_tokens,
            },
        )
        resp = model.generate_content(
            [user_prompt, {"mime_type": "audio/wav", "data": wav_bytes}],
            request_options=provider._request_options(),
        )
        text = getattr(resp, "text", "") or "{}"
        parsed = json.loads(text)
        if not isinstance(parsed, dict):
            return {"summary": str(parsed), "notes": []}
        return parsed


_listener_override: Callable[[bytes, dict[str, Any], str], dict[str, Any]] | None = None


def set_second_listener_for_testing(
    fn: Callable[[bytes, dict[str, Any], str], dict[str, Any]] | None,
) -> None:
    global _listener_override
    _listener_override = fn


def listen_to_clip(file_path: str, *, start_sec: float = 0.0, end_sec: float | None = None,
                   finding_context: str = "") -> dict[str, Any]:
    """Extract a <= 30 s clip and request advisory qualitative listening notes from Gemini."""
    if not online_allowed("audio_second_listener"):
        raise SecondListenerDisabledError(
            "Audio second listener is off. Enable both the master online switch and "
            "online.audio_second_listener in Settings to upload short clips."
        )
    wav_bytes, clip_meta = extract_clip_wav(file_path, start_sec=start_sec, end_sec=end_sec)
    caller = _listener_override or _call_gemini_audio
    raw = caller(wav_bytes, clip_meta, finding_context)

    notes: list[dict[str, Any]] = []
    for item in (raw.get("notes") or [])[:_MAX_NOTES]:
        if not isinstance(item, dict) or not item.get("observation"):
            continue
        ts = float(item.get("timestamp_sec", clip_meta["start_sec"]))
        ts = max(clip_meta["start_sec"], min(clip_meta["end_sec"], ts))
        note: dict[str, Any] = {
            "timestamp_sec": round(ts, 2),
            "aspect": str(item.get("aspect") or "general"),
            "observation": str(item["observation"]).strip(),
        }
        if item.get("end_sec") is not None:
            note["end_sec"] = round(max(ts, min(clip_meta["end_sec"], float(item["end_sec"]))), 2)
        notes.append(note)

    return {
        "kind": "listening_notes",
        "advisory_only": True,
        "generates_findings": False,
        "generates_fixes": False,
        "clip": clip_meta,
        "summary": str(raw.get("summary") or "").strip(),
        "notes": notes,
    }
