"""EQ-FIT: least-squares match-EQ over the real band responses, the
K-weighted loudness prediction and make-up gain, and the master guard rails."""
from __future__ import annotations

import numpy as np
import pytest
import soundfile as sf

from khensu_services.analysis.loudness import integrated_lufs
from khensu_services.analysis.reference_spectral_delta import shared_band_edges
from khensu_services.copilot import eq_fit
from khensu_services.copilot import reference_chain as rc
from khensu_services.copilot.dsp_eq import _apply_eq

SR = 44100


def _pink(seconds: float, seed: int, channels: int = 2) -> np.ndarray:
    rng = np.random.default_rng(seed)
    n = int(SR * seconds)
    spec = np.fft.rfft(rng.standard_normal((channels, n)), axis=1)
    f = np.fft.rfftfreq(n, 1.0 / SR)
    f[0] = f[1]
    x = np.fft.irfft(spec / np.sqrt(f), n=n, axis=1)
    return 0.25 * x / np.max(np.abs(x))          # (channels, n)


def _grid():
    edges = shared_band_edges(28, SR, SR)
    return edges, np.sqrt(np.maximum(edges[:-1], 1.0) * edges[1:])


def _old_group_mean(delta, edges, n_eq=5, max_db=6.0):
    """The match-EQ before EQ-FIT: each band group's mean delta, inverted."""
    eff = []
    for g in np.array_split(np.arange(len(delta)), min(n_eq, len(delta))):
        gain = round(float(np.clip(-np.mean(delta[g]), -max_db, max_db)), 1)
        if abs(gain) < 0.7:
            continue
        lo, hi = max(edges[g[0]], 1.0), edges[g[-1] + 1]
        eff.append({"effect": "PeakFilter", "parameters": {
            "cutoff_frequency_hz": float(np.sqrt(lo * hi)), "gain_db": gain, "q": 1.0}})
    return eff


def _landing_error(delta, eff, centres):
    """Weighted RMS (dB) of where the summed response lands vs the
    correction, up to a level offset."""
    target = -delta
    resp = eq_fit.chain_eq_response_db(eff, centres, SR)
    w2 = eq_fit.loudness_weights(centres, SR) ** 2
    err = resp - target
    err = err - np.sum(w2 * err) / np.sum(w2)
    return float(np.sqrt(np.sum(w2 * err * err) / np.sum(w2)))


@pytest.mark.parametrize("shape", ["tilt", "bump", "shelf"])
def test_least_squares_lands_closer_than_the_group_mean(shape):
    edges, c = _grid()
    oc = np.log2(c / 1000.0)
    delta = {"tilt": 1.0 * oc,
             "bump": 3.0 * np.exp(-0.5 * np.log2(c / 300.0) ** 2),
             "shelf": 4.0 / (1.0 + np.exp(-4.0 * np.log2(c / 3000.0)))}[shape]
    delta = delta - delta.mean()
    old = _landing_error(delta, _old_group_mean(delta, edges), c)
    eff, after = rc.fit_match_eq(delta, edges, SR)
    new = _landing_error(delta, eff, c)
    assert new < 0.8 * old, (shape, old, new)
    # The predicted curve is the delta plus the bells' real summed response.
    np.testing.assert_allclose(after, delta + eq_fit.chain_eq_response_db(eff, c, SR), atol=1e-9)


def test_fit_recovers_known_gains_with_overlapping_bands():
    _, c = _grid()
    bands = [("peak", 200.0, 0.7), ("peak", 500.0, 0.7), ("peak", 1200.0, 0.7), ("high", 6000.0, 0.707)]
    truth = np.array([3.0, -2.0, 1.5, -4.0])
    target = sum(eq_fit.band_response_db(s, f, q, g, c, SR) for (s, f, q), g in zip(bands, truth))
    got = eq_fit.fit_eq_gains(c, target, bands, SR, max_gain_db=6.0, lam=1e-6)
    np.testing.assert_allclose(got, truth, atol=0.15)


def test_fit_respects_the_gain_range():
    _, c = _grid()
    bands = [("peak", 1000.0, 1.0)]
    target = eq_fit.band_response_db("peak", 1000.0, 1.0, 10.0, c, SR)
    got = eq_fit.fit_eq_gains(c, target, bands, SR, max_gain_db=4.0)
    assert got[0] == pytest.approx(4.0)


def test_match_eq_on_a_master_keeps_the_guard_rails():
    edges, c = _grid()
    delta = 2.5 * np.log2(c / 1000.0)             # a steep tilt wants big moves
    delta -= delta.mean()
    eff, _ = rc.fit_match_eq(delta, edges, SR, master=True)
    assert eff
    for e in eff:
        assert abs(e["parameters"]["gain_db"]) <= eq_fit.MASTER_EQ_MAX_GAIN_DB + 1e-9
        assert e["parameters"]["q"] <= eq_fit.MASTER_EQ_MAX_Q + 1e-9
    mix, _ = rc.fit_match_eq(delta, edges, SR, master=False)
    assert max(abs(e["parameters"]["gain_db"]) for e in mix) > eq_fit.MASTER_EQ_MAX_GAIN_DB


def test_apply_master_eq_caps():
    fx = [{"effect": "PeakFilter", "parameters": {"cutoff_frequency_hz": 3000.0, "gain_db": -9.0, "q": 6.0}},
          {"effect": "HighShelfFilter", "parameters": {"cutoff_frequency_hz": 8000.0, "gain_db": 5.0, "q": 0.7}},
          {"effect": "Gain", "parameters": {"gain_db": 9.0}}]
    eq_fit.apply_master_eq_caps(fx)
    assert fx[0]["parameters"] == {"cutoff_frequency_hz": 3000.0, "gain_db": -4.0, "q": 1.5}
    assert fx[1]["parameters"]["gain_db"] == 4.0 and fx[1]["parameters"]["q"] == 0.7
    assert fx[2]["parameters"]["gain_db"] == 9.0          # not an EQ


def test_high_shelf_loudness_prediction_matches_the_meter():
    x = _pink(12.0, 7)
    shelf = [{"effect": "HighShelfFilter", "parameters": {"cutoff_frequency_hz": 4000.0, "gain_db": 6.0,
                                                          "q": 0.707}}]
    freqs, power = eq_fit.track_power_spectrum(x.T, SR)
    predicted = eq_fit.predict_loudness_change_db(eq_fit.chain_eq_response_db(shelf, freqs, SR), freqs, power, SR)
    y = _apply_eq(x, SR, "high", cutoff_frequency_hz=4000.0, gain_db=6.0, q=0.707)
    measured = integrated_lufs(y, SR) - integrated_lufs(x, SR)
    assert predicted > 1.0                        # a +6 dB shelf on pink noise is clearly louder
    assert predicted == pytest.approx(measured, abs=0.5)

    makeup, d_l = eq_fit.makeup_gain_effect(shelf, freqs, power, SR)
    assert makeup is not None and makeup["parameters"]["gain_db"] == pytest.approx(-d_l, abs=0.01)
    compensated = y * 10.0 ** (makeup["parameters"]["gain_db"] / 20.0)
    assert integrated_lufs(compensated, SR) == pytest.approx(integrated_lufs(x, SR), abs=0.5)


def test_reference_chain_holds_the_match_eq_level(tmp_path):
    # Bright pink target vs a darker reference at the same level: the match-EQ
    # cuts highs, and its make-up keeps the rendered loudness where it was.
    from scipy.signal import butter, sosfilt
    x = _pink(8.0, 11)
    dark = sosfilt(butter(2, 2500.0 / (SR / 2), output="sos"), _pink(8.0, 12), axis=1)
    dark = dark * np.sqrt(np.mean(x ** 2) / np.mean(dark ** 2))
    tgt, ref = tmp_path / "t.wav", tmp_path / "r.wav"
    sf.write(str(tgt), x.T.astype(np.float32), SR, subtype="FLOAT")
    sf.write(str(ref), dark.T.astype(np.float32), SR, subtype="FLOAT")
    out = rc.build_reference_chain(str(tgt), str(ref))
    names = [e["effect"] for e in out["effects"]]
    peaks = [i for i, n in enumerate(names) if n == "PeakFilter"]
    assert peaks
    makeup = out["effects"][peaks[-1] + 1]
    assert makeup["effect"] == "Gain"
    assert makeup["parameters"]["gain_db"] == pytest.approx(-out["eq_loudness_change_db"], abs=0.01)
    y = x.copy()
    for e in out["effects"][: peaks[-1] + 2]:
        p = e["parameters"]
        if e["effect"] == "PeakFilter":
            y = _apply_eq(y, SR, "peak", cutoff_frequency_hz=p["cutoff_frequency_hz"], gain_db=p["gain_db"],
                          q=p["q"])
        else:
            y = y * 10.0 ** (p["gain_db"] / 20.0)
    assert integrated_lufs(y, SR) == pytest.approx(integrated_lufs(x, SR), abs=0.5)


def test_reference_chain_route_takes_master(client, tmp_path):
    x = _pink(4.0, 21)
    t = np.arange(x.shape[1]) / SR
    ref = x + 0.5 * np.sin(2 * np.pi * 120.0 * t)          # much more low end
    tgt_p, ref_p = tmp_path / "t.wav", tmp_path / "r.wav"
    sf.write(str(tgt_p), x.T.astype(np.float32), SR, subtype="FLOAT")
    sf.write(str(ref_p), (0.6 * ref / np.max(np.abs(ref))).T.astype(np.float32), SR, subtype="FLOAT")
    r = client.post("/copilot/reference_chain",
                    json={"file_path": str(tgt_p), "reference_path": str(ref_p), "master": True})
    assert r.status_code == 200, r.text
    for e in r.json()["effects"]:
        if e["effect"] in eq_fit.EQ_SHAPES:
            assert abs(e["parameters"]["gain_db"]) <= eq_fit.MASTER_EQ_MAX_GAIN_DB
            assert e["parameters"]["q"] <= eq_fit.MASTER_EQ_MAX_Q


def test_chain_fit_on_a_master_keeps_the_guard_rails(tmp_path):
    from scipy.signal import butter, sosfilt

    from khensu_services.copilot import chain_fit
    x = _pink(6.0, 31)
    ref = sosfilt(butter(2, 1500.0 / (SR / 2), output="sos"), _pink(6.0, 32), axis=1)
    mix_p, ref_p = tmp_path / "m.wav", tmp_path / "r.wav"
    sf.write(str(mix_p), x.T.astype(np.float32), SR, subtype="FLOAT")
    sf.write(str(ref_p), (0.25 * ref / np.max(np.abs(ref))).T.astype(np.float32), SR, subtype="FLOAT")
    out = chain_fit.public(chain_fit.fit_chain(str(mix_p), str(ref_p), master=True))
    for e in out["effects"]:
        if e["effect"] in eq_fit.EQ_SHAPES:
            assert abs(e["parameters"]["gain_db"]) <= eq_fit.MASTER_EQ_MAX_GAIN_DB + 0.01
            if e["effect"] == "PeakFilter":
                assert e["parameters"]["q"] <= eq_fit.MASTER_EQ_MAX_Q + 0.01
    assert "eq_loudness_change_db" in out["chain"]
