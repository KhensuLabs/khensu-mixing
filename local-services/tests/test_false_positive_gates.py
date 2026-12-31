# local-services/tests/test_false_positive_gates.py
"""AUD-FALSE-004 / AUD-FALSE-005: analyzers say "nothing found" for audio with
no pitch, no beat or a dead channel instead of a confident reading."""
import numpy as np
import pytest
import soundfile as sf

from khensu_services.analysis.genre_detector import estimate_genre_and_subgenre
from khensu_services.analysis.pan_balance import analyze_pan_balance
from khensu_services.analysis.quick_analyzer import analyze_quick
from khensu_services.analysis.tuning_reference import analyze_tuning_reference

SR = 44100
DUR = 12.0


def _t():
    return np.arange(int(DUR * SR)) / SR


def _noise(seed=0):
    return 0.1 * np.random.default_rng(seed).standard_normal(int(DUR * SR))


def _clicks(bpm=120.0):
    y = np.zeros(int(DUR * SR))
    step = int(SR * 60.0 / bpm)
    burst = np.sin(2 * np.pi * 1000.0 * np.arange(1323) / SR) * np.exp(-np.arange(1323) / 200.0)
    for start in range(0, y.size - burst.size, step):
        y[start:start + burst.size] += 0.8 * burst
    return y


def _triad(ref=440.0):
    t = _t()
    return 0.2 * sum(np.sin(2 * np.pi * ref * 2.0 ** (s / 12.0) * t) for s in (-9, -5, -2))


def _write(tmp_path, name, y):
    p = tmp_path / name
    sf.write(str(p), np.asarray(y, dtype=np.float32), SR)
    return str(p)


# --- tuning ---------------------------------------------------------------

@pytest.mark.parametrize("name,make", [("noise", _noise), ("clicks", _clicks),
                                       ("silence", lambda: np.zeros(int(DUR * SR)))])
def test_tuning_reports_no_stable_pitch(tmp_path, name, make):
    r = analyze_tuning_reference(_write(tmp_path, f"{name}.wav", make()))
    assert r["stable_pitch"] is False
    assert r["verdict"] == "No stable pitch found"
    assert r["confidence"] < 0.3
    # No number a consumer could retune against.
    assert r["reference_hz"] == 440.0 and r["cents_from_440"] == 0.0
    assert r["drift"] == [] and r["drifting"] is False


def test_tuning_still_reads_pitched_audio(tmp_path):
    r = analyze_tuning_reference(_write(tmp_path, "triad432.wav", _triad(432.0)))
    assert r["stable_pitch"] is True
    assert r["confidence"] > 0.8
    assert abs(r["reference_hz"] - 432.0) < 2.0
    # Pitch under a noise bed 10 dB down still reads.
    r = analyze_tuning_reference(_write(tmp_path, "triad_noise.wav", _triad(440.0) + 0.3 * _noise()))
    assert r["stable_pitch"] is True
    assert abs(r["cents_from_440"]) < 8.0


# --- tempo and genre ------------------------------------------------------

def test_noise_has_no_tempo_confidence_and_no_genre(tmp_path):
    r = analyze_quick(_write(tmp_path, "noise.wav", _noise()))
    assert r["bpm_confidence"] == 0.0
    assert r["detected_genre"] is None and r["detected_subgenre"] is None


@pytest.mark.parametrize("name,make", [("silence", lambda: np.zeros(int(DUR * SR))),
                                       ("sine", lambda: 0.3 * np.sin(2 * np.pi * 440.0 * _t()))])
def test_beatless_audio_has_no_genre(tmp_path, name, make):
    r = analyze_quick(_write(tmp_path, f"{name}.wav", make()))
    assert r["bpm_confidence"] == 0.0
    assert r["detected_genre"] is None and r["detected_subgenre"] is None


def test_a_real_beat_keeps_its_tempo_confidence_and_genre(tmp_path):
    r = analyze_quick(_write(tmp_path, "clicks.wav", _clicks(120.0) + 0.02 * _noise()))
    assert abs(r["bpm"] - 120.0) < 2.0
    assert r["bpm_confidence"] > 0.8
    assert r["detected_genre"]


def test_genre_heuristic_abstains_without_a_tempo():
    y = _noise()
    assert estimate_genre_and_subgenre(y, SR, 0.0) == ("", "")
    assert estimate_genre_and_subgenre(y, SR, 120.0, 0.0) == ("", "")
    assert estimate_genre_and_subgenre(np.zeros(SR), SR, 120.0) == ("", "")
    assert estimate_genre_and_subgenre(y, SR, 120.0)[0]          # confidence unknown: as before
    assert estimate_genre_and_subgenre(y, SR, 120.0, 0.9)[0]


# --- dead channel ---------------------------------------------------------

def test_pan_balance_names_a_dead_channel_once(tmp_path):
    left = _triad(440.0) + 0.05 * _noise()
    path = _write(tmp_path, "left_only.wav", np.stack([left, np.zeros_like(left)], axis=1))
    r = analyze_pan_balance(path)
    silent = [w for w in r["warnings"] if "right channel is silent" in w.lower()]
    assert len(silent) == 1
    assert not [w for w in r["warnings"] if "leans" in w.lower()]
