# local-services/tests/test_reference_compare.py
"""Per-band mix vs reference comparison: tone, width, phase, punch, match %."""
import numpy as np
import soundfile as sf

from khensu_services.analysis.reference_compare import analyze_reference_compare, compare_profiles

SR = 44100


def _noise(n, seed):
    return np.random.default_rng(seed).standard_normal(n)


def _band(bands, hz):
    for b in bands:
        if b["lo_hz"] <= hz < b["hi_hz"]:
            return b
    return bands[-1]


def _write(tmp_path, name, stereo):
    p = tmp_path / name
    sf.write(str(p), np.asarray(stereo, dtype=np.float32).T, SR)
    return str(p)


def test_identical_files_match_fully():
    n = 4 * SR
    left, right = 0.2 * _noise(n, 1), 0.2 * _noise(n, 2)
    r = compare_profiles(left, right, SR, left, right, SR)
    assert r["match_percent"] == 100.0
    assert r["tolerance_db"] == 3.0
    for b in r["bands"]:
        assert abs(b["tone_delta_db"]) < 0.01
        assert abs(b["width_delta_db"]) < 0.01
        assert abs(b["punch_delta_db"]) < 0.01


def test_level_alone_does_not_change_the_tone_line():
    n = 4 * SR
    left, right = 0.2 * _noise(n, 1), 0.2 * _noise(n, 2)
    r = compare_profiles(0.25 * left, 0.25 * right, SR, left, right, SR)
    assert r["match_percent"] > 99.0


def test_bright_mix_reads_hot_in_the_highs_and_lowers_match():
    from scipy.signal import butter, sosfilt
    n = 4 * SR
    left, right = 0.2 * _noise(n, 1), 0.2 * _noise(n, 2)
    sos = butter(2, 5000, btype="high", fs=SR, output="sos")
    bright_l = left + 2.0 * np.asarray(sosfilt(sos, left))
    bright_r = right + 2.0 * np.asarray(sosfilt(sos, right))
    r = compare_profiles(bright_l, bright_r, SR, left, right, SR)
    assert _band(r["bands"], 10000)["tone_delta_db"] > 3.0
    assert _band(r["bands"], 200)["tone_delta_db"] < 0.0
    assert r["match_percent"] < 90.0


def test_mono_mix_is_narrower_and_fully_correlated():
    n = 4 * SR
    left, right = 0.2 * _noise(n, 1), 0.2 * _noise(n, 2)
    mono = 0.5 * (left + right)
    r = compare_profiles(mono, mono, SR, left, right, SR)
    b = _band(r["bands"], 1000)
    assert b["width_delta_db"] < -20.0
    assert b["mix_correlation"] > 0.99
    assert abs(b["ref_correlation"]) < 0.2


def test_polarity_flipped_band_reads_negative_correlation():
    n = 4 * SR
    x = 0.2 * _noise(n, 1)
    r = compare_profiles(x, -x, SR, x, x, SR)
    assert _band(r["bands"], 1000)["mix_correlation"] < -0.99
    assert _band(r["bands"], 1000)["ref_correlation"] > 0.99


def test_compressed_mix_has_less_punch():
    n = 6 * SR
    t = np.arange(n) / SR
    # Reference: noise bursts with a strong 4 Hz envelope. Mix: the same
    # noise with the envelope mostly flattened.
    noise = _noise(n, 5)
    env_ref = 0.05 + 0.95 * (0.5 + 0.5 * np.sin(2 * np.pi * 0.5 * t)) ** 4
    env_mix = 0.6 + 0.4 * env_ref
    ref = 0.2 * noise * env_ref
    mix = 0.2 * noise * env_mix
    r = compare_profiles(mix, mix, SR, ref, ref, SR)
    assert _band(r["bands"], 1000)["punch_delta_db"] < -2.0


def test_route_shape_through_files(tmp_path):
    n = 2 * SR
    st = np.stack([0.2 * _noise(n, 1), 0.2 * _noise(n, 2)])
    a = _write(tmp_path, "a.wav", st)
    b = _write(tmp_path, "b.wav", st[::-1])
    r = analyze_reference_compare(a, b)
    assert set(r) == {"tolerance_db", "match_percent", "mean_abs_tone_delta_db", "bands"}
    assert 6 <= len(r["bands"]) <= 10
    assert set(r["bands"][0]) == {"lo_hz", "hi_hz", "tone_delta_db", "width_delta_db",
                                  "mix_correlation", "ref_correlation", "punch_delta_db"}


def test_reference_compare_endpoint(client, tmp_path):
    n = 2 * SR
    st = np.stack([0.2 * _noise(n, 1), 0.2 * _noise(n, 2)])
    a = _write(tmp_path, "a.wav", st)
    resp = client.post("/analyze/reference_compare", json={"target_path": a, "reference_path": a})
    assert resp.status_code == 200, resp.text
    body = resp.json()
    assert body["match_percent"] == 100.0
    missing = client.post("/analyze/reference_compare",
                                json={"target_path": a, "reference_path": str(tmp_path / "nope.wav")})
    assert missing.status_code == 404
