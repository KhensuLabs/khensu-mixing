"""FEAT-4: stem rebalance - suggested gains from the genre's stem balance,
and the re-summed render (true peak held, residual to the mix)."""
import numpy as np
import soundfile as sf

SR = 44100


def _stem(tmp_path, name, freq, amp, seconds=2.0):
    t = np.arange(int(SR * seconds)) / SR
    x = amp * np.sin(2 * np.pi * freq * t)
    p = tmp_path / f"{name}.wav"
    sf.write(str(p), np.stack([x, x]).T.astype(np.float32), SR, subtype="FLOAT")
    return str(p), np.stack([x, x])


def _stems(tmp_path, vocal_amp=0.05):
    out, arrays = {}, {}
    for name, f, a in (("vocals", 440.0, vocal_amp), ("drums", 120.0, 0.2), ("bass", 60.0, 0.2), ("other", 900.0, 0.1)):
        out[name], arrays[name] = _stem(tmp_path, name, f, a)
    return out, arrays


def test_suggestion_lifts_a_buried_vocal(tmp_path):
    from khensu_services.copilot.stem_rebalance import suggest
    stems, _ = _stems(tmp_path, vocal_amp=0.02)
    out = suggest(stems, "pop")
    assert out["available"]
    assert out["gains_db"]["vocals"] > 0.0
    assert all(abs(g) <= 6.0 for g in out["gains_db"].values())
    assert abs(sum(out["measured_share"].values()) - 1.0) < 1e-6


def test_unknown_genre_suggests_nothing(tmp_path):
    from khensu_services.copilot.stem_rebalance import suggest
    stems, _ = _stems(tmp_path)
    out = suggest(stems, "no-such-genre")
    assert out["available"] is False and set(out["gains_db"].values()) == {0.0}


def test_render_applies_gains_and_holds_the_ceiling(tmp_path):
    from khensu_services.copilot.stem_rebalance import render
    stems, arrays = _stems(tmp_path)
    out = render(stems, {"vocals": 6.0, "drums": 0.0, "bass": 0.0, "other": 0.0}, str(tmp_path / "mix_rb.wav"))
    y, _ = sf.read(out["output_path"], always_2d=True)
    assert out["true_peak_dbtp"] <= -0.9
    expected = sum(arrays[n] * (2.0 if n == "vocals" else 1.0) for n in arrays) * (10 ** (out["trim_db"] / 20))
    assert np.allclose(y.T, expected, atol=0.02)


def test_null_test_residual_against_the_original(tmp_path):
    from khensu_services.copilot.stem_rebalance import render
    stems, arrays = _stems(tmp_path)
    mix = sum(arrays.values()) * 0.5
    mix_path = tmp_path / "mix.wav"
    sf.write(str(mix_path), mix.T.astype(np.float32), SR, subtype="FLOAT")
    # stems are 2x the mix here, so the residual is about 0 dB; equal sums give a deep null
    sf.write(str(mix_path), sum(arrays.values()).T.astype(np.float32), SR, subtype="FLOAT")
    out = render(stems, {n: 0.0 for n in stems}, str(tmp_path / "rb0.wav"), str(mix_path))
    assert out["residual_db"] is not None and out["residual_db"] < -40.0


def test_routes(client, tmp_path):
    stems, _ = _stems(tmp_path)
    r = client.post("/copilot/stem_rebalance/suggest", json={"stems": stems, "genre_id": "pop"})
    assert r.status_code == 200, r.text
    r = client.post("/copilot/stem_rebalance", json={"stems": stems, "gains_db": {"vocals": 3.0},
                                                      "output_path": str(tmp_path / "out.wav")})
    assert r.status_code == 200, r.text
    assert r.json()["gains_db"]["vocals"] == 3.0
    bad = client.post("/copilot/stem_rebalance", json={"stems": stems, "gains_db": {"vocals": 40.0},
                                                        "output_path": str(tmp_path / "out2.wav")})
    assert bad.status_code == 422


def test_network_paths_are_refused(client, tmp_path):
    """A UNC / URL path must be refused before anything stats it (an SMB
    connection would leak NTLM credentials)."""
    stems, _ = _stems(tmp_path)
    r = client.post("/copilot/stem_rebalance", json={"stems": stems, "gains_db": {},
                                                      "output_path": str(tmp_path / "o.wav"),
                                                      "original_mix": r"\\attacker\share\mix.wav"})
    assert r.status_code == 403
    bad = dict(stems, vocals=r"\\attacker\share\v.wav")
    assert client.post("/copilot/stem_rebalance/suggest", json={"stems": bad}).status_code == 403


# --- Reference target (separation mocked) -----------------------------------

def _fake_demucs(tmp_path, amps, calls):
    """A stand-in for separator.separate_stems_demucs writing stems at ``amps``."""
    def fake(file_path, output_dir, progress_cb=None, on_error=None, fallback_reason=None):
        calls.append(file_path)
        out = {}
        for name, freq in (("vocals", 440.0), ("drums", 120.0), ("bass", 60.0), ("other", 900.0)):
            t = np.arange(SR) / SR
            x = amps[name] * np.sin(2 * np.pi * freq * t)
            p = f"{output_dir}/{name}.wav"
            sf.write(p, np.stack([x, x]).T.astype(np.float32), SR, subtype="FLOAT")
            out[name] = p
        if progress_cb is not None:
            progress_cb(1.0)
        out["model"] = "htdemucs"
        return out
    return fake


def _reference_file(tmp_path, name="ref.wav", seed=1):
    p = tmp_path / name
    sf.write(str(p), (0.1 * np.random.default_rng(seed).standard_normal((SR, 2))).astype(np.float32), SR)
    return str(p)


def test_reference_target_is_separated_once_and_measured(tmp_path, monkeypatch):
    from khensu_services.analysis import separator
    from khensu_services.copilot import stem_rebalance as sr
    calls = []
    # Equal amplitudes -> equal shares in the reference.
    monkeypatch.setattr(separator, "demucs_unavailable_reason", lambda: None)
    monkeypatch.setattr(separator, "separate_stems_demucs",
                        _fake_demucs(tmp_path, dict.fromkeys(("vocals", "drums", "bass", "other"), 0.1), calls))
    ref = _reference_file(tmp_path)
    assert sr.cached_reference_balance(ref) is None
    bal = sr.reference_balance(ref)
    assert bal["separator"] == "demucs"
    assert all(abs(v - 0.25) < 1e-3 for v in bal["shares"].values())
    assert sr.reference_balance(ref) == bal and len(calls) == 1      # disk tier: separated once
    assert sr.cached_reference_balance(ref) == bal

    stems, _ = _stems(tmp_path, vocal_amp=0.05)        # vocals quieter than the reference's
    out = sr.suggest(stems, "pop", bal)
    assert out["available"] and out["target"] == "reference"
    assert out["reference_separation"] == "demucs:htdemucs"
    assert out["gains_db"]["vocals"] > 0.0
    assert abs(out["target_share"]["vocals"] - 0.25) < 1e-3
    assert sr.suggest(stems, "pop")["target"] == "genre"


def test_reference_target_needs_demucs(tmp_path, monkeypatch):
    import pytest
    from khensu_services.analysis import separator
    from khensu_services.copilot import stem_rebalance as sr
    monkeypatch.setattr(separator, "demucs_unavailable_reason", lambda: "not installed")
    with pytest.raises(sr.ReferenceSeparationUnavailable):
        sr.reference_balance(_reference_file(tmp_path))


def test_reference_routes(client, tmp_path, monkeypatch):
    import time
    from khensu_services.analysis import separator
    monkeypatch.setattr(separator, "demucs_unavailable_reason", lambda: None)
    calls = []
    monkeypatch.setattr(separator, "separate_stems_demucs",
                        _fake_demucs(tmp_path, {"vocals": 0.2, "drums": 0.1, "bass": 0.1, "other": 0.1}, calls))
    stems, _ = _stems(tmp_path)
    ref = _reference_file(tmp_path)
    body = {"stems": stems, "genre_id": "pop", "reference_path": ref}
    # Not separated yet: the synchronous route says so.
    assert client.post("/copilot/stem_rebalance/suggest", json=body).status_code == 409
    r = client.post("/copilot/stem_rebalance/suggest/start", json=body)
    assert r.status_code == 200, r.text
    job_id = r.json()["job_id"]
    for _ in range(200):
        st = client.get(f"/copilot/stem_rebalance/suggest/status/{job_id}").json()
        if st["status"] in ("completed", "failed", "cancelled"):
            break
        time.sleep(0.05)
    assert st["status"] == "completed", st
    assert st["result"]["target"] == "reference" and st["result"]["gains_db"]["vocals"] > 0.0
    # Stored now: the synchronous route answers from the disk tier.
    r = client.post("/copilot/stem_rebalance/suggest", json=body)
    assert r.status_code == 200 and r.json()["target"] == "reference" and len(calls) == 1
    # Without Demucs and nothing stored, start is a 503.
    monkeypatch.setattr(separator, "demucs_unavailable_reason", lambda: "not installed")
    other = _reference_file(tmp_path, "ref2.wav", seed=2)   # new bytes: not stored
    r = client.post("/copilot/stem_rebalance/suggest/start", json={**body, "reference_path": other})
    assert r.status_code == 503
