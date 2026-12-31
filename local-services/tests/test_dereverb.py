"""Reverb removal: the render's arithmetic, and the job around it (no model)."""
from __future__ import annotations

import time

import numpy as np
import pytest
import soundfile as sf

from khensu_services.analysis import dereverb, roformer, router_dereverb, separator

SR = 48000


@pytest.fixture
def fake_model(monkeypatch):
    """A "model" that calls 20% of what it hears reverb."""
    state: dict = {"shapes": []}

    def separate(model, audio, device="cpu", progress=None, cancel_check=None, overlap=0.25):
        assert model is roformer.DEREVERB
        state["shapes"].append(audio.shape)
        if state.get("error"):
            raise state["error"]
        if cancel_check is not None and (state.get("cancel") or cancel_check()):
            raise roformer.Cancelled
        progress(1.0)
        return {"dry": audio * 0.8, "reverb": audio * 0.2}

    monkeypatch.setattr(roformer, "unavailable_reason", lambda model: None)
    monkeypatch.setattr(roformer, "is_ready", lambda model: True)
    monkeypatch.setattr(roformer, "separate", separate)
    monkeypatch.setattr(separator, "_accel_torch_device", lambda: "cpu")
    return state


def _tone(path, channels=2, sr=SR, seconds=1.0):
    t = np.arange(int(sr * seconds)) / sr
    y = np.stack([0.4 * np.sin(2 * np.pi * (440 + 110 * c) * t) for c in range(channels)], axis=1)
    sf.write(path, y.astype(np.float32), sr, subtype="FLOAT")
    return str(path)


@pytest.mark.parametrize("channels,sr", [(1, 48000), (2, 48000), (2, 44100)])
def test_render_keeps_the_format_and_takes_out_the_asked_share(fake_model, tmp_path, channels, sr):
    src, out = _tone(tmp_path / "v.wav", channels, sr), tmp_path / "o.wav"
    res = dereverb.render(src, str(out), 0.5)
    a, b = sf.read(src, always_2d=True)[0], sf.read(out, always_2d=True)
    assert b[1] == sr and b[0].shape == a.shape
    assert fake_model["shapes"][0][0] == 2                      # the network is stereo
    inner = slice(2000, -2000)                                  # away from the resampler's ends
    assert np.allclose(b[0][inner], a[inner] * 0.9, atol=2e-3)
    assert res["reverb_level_db"] == pytest.approx(20 * np.log10(0.2 / 0.8), abs=0.2)


def test_amount_zero_is_the_source(fake_model, tmp_path):
    src, out = _tone(tmp_path / "v.wav"), tmp_path / "o.wav"
    dereverb.render(src, str(out), 0.0)
    assert np.array_equal(sf.read(src)[0], sf.read(out)[0])


def test_cancel_and_surround_write_nothing(fake_model, tmp_path):
    out = tmp_path / "o.wav"
    fake_model["cancel"] = True
    with pytest.raises(dereverb.DereverbCancelled):
        dereverb.render(_tone(tmp_path / "v.wav"), str(out), cancel_check=lambda: False)
    with pytest.raises(ValueError, match="mono and stereo"):
        dereverb.render(_tone(tmp_path / "s.wav", channels=4), str(out))
    assert not out.exists()


def _finish(client, job_id):
    for _ in range(200):
        body = client.get(f"/dereverb/status/{job_id}").json()
        if body["status"] not in ("pending", "processing", "running", "cancelling"):
            return body
        time.sleep(0.05)
    raise AssertionError(body)


def test_job_renders_beside_the_source(fake_model, client, tmp_path):
    src = _tone(tmp_path / "vocals.wav")
    started = client.post("/dereverb/start", json={"file_path": src, "amount": 0.7})
    assert started.status_code == 200, started.text
    body = _finish(client, started.json()["job_id"])
    assert body["status"] == "completed", body
    assert body["result"]["rendered_path"].endswith("vocals_dry.wav") and (tmp_path / "vocals_dry.wav").is_file()
    assert body["result"]["amount"] == 0.7 and body["result"]["model"] == "bs_roformer_dereverb"


def test_job_failure_carries_the_reason(fake_model, client, tmp_path):
    fake_model["error"] = RuntimeError("out of memory")
    started = client.post("/dereverb/start", json={"file_path": _tone(tmp_path / "v.wav")})
    body = _finish(client, started.json()["job_id"])
    assert body["status"] == "failed" and "out of memory" in body["error"]


def test_start_refuses_what_it_cannot_do(client, tmp_path, monkeypatch):
    src = _tone(tmp_path / "v.wav")
    monkeypatch.setattr(dereverb, "unavailable_reason", lambda: "model downloads are off")
    assert client.post("/dereverb/start", json={"file_path": src}).status_code == 503
    assert client.post("/dereverb/start", json={"file_path": src, "output_path": src}).status_code == 409
    assert client.post("/dereverb/start", json={"file_path": src, "amount": 1.5}).status_code == 422
    assert client.post("/dereverb/start", json={"file_path": str(tmp_path / "no.wav")}).status_code == 404


def test_the_job_is_deduplicated_by_amount(fake_model, client, tmp_path, monkeypatch):
    keys = []
    monkeypatch.setattr(router_dereverb, "start_job",
                        lambda *a, dedup_key, **k: (keys.append(dedup_key) or "j", True))
    src = _tone(tmp_path / "v.wav")
    for amount in (0.5, 0.5, 0.6):
        client.post("/dereverb/start", json={"file_path": src, "amount": amount})
    assert keys[0] == keys[1] != keys[2]
