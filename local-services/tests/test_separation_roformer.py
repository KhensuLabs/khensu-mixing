"""CE-AI-4: the RoFormer separation backend (no checkpoint needed), the
RoFormer -> Demucs -> HPSS fallback chain, and separation.json provenance."""
from __future__ import annotations

import dataclasses
import hashlib
import importlib.util
import json
import os
import time

import httpx
import numpy as np
import pytest
import soundfile as sf
from fastapi.testclient import TestClient

from khensu_services.analysis import roformer, separator
from khensu_services.server import app

SR = 22050


def _mix(path, seconds=1.0):
    t = np.arange(int(SR * seconds)) / SR
    y = 0.2 * np.sin(2 * np.pi * 220 * t) + 0.05 * np.random.default_rng(0).standard_normal(t.size)
    sf.write(path, np.stack([y, y], axis=1).astype(np.float32), SR)
    return str(path)


@pytest.fixture
def fake_model(monkeypatch):
    """Both models "cached", and a stand-in for inference that scales the mix."""
    state: dict = {"ran": []}

    def separate(model, audio, device="cpu", progress=None, cancel_check=None, overlap=0.25):
        state["ran"].append((model.key, device, audio.shape))
        if state.get("error"):
            raise state["error"]
        out = {name: audio * 0.25 for name in model.stems}
        if model.residual:
            out[model.residual] = audio - audio * 0.25
        progress(1.0)
        return out

    monkeypatch.setattr(roformer, "unavailable_reason", lambda model: None)
    monkeypatch.setattr(roformer, "is_ready", lambda model: True)
    monkeypatch.setattr(roformer, "separate", separate)
    monkeypatch.setattr(separator, "_accel_torch_device", lambda: "cpu")
    return state


def test_vocal_model_splits_the_instrumental_further(fake_model, monkeypatch, tmp_path):
    monkeypatch.setattr(separator, "demucs_unavailable_reason", lambda: "no demucs (test)")
    out = tmp_path / "stems"
    res = separator.separate_stems_roformer(_mix(tmp_path / "m.wav"), str(out))
    assert res is not None
    assert fake_model["ran"] == [("mel_roformer", "cpu", (2, 44100))]      # at the model's rate
    assert res["stem_methods"] == {"vocals": "roformer", "drums": "hpss", "bass": "hpss", "other": "hpss"}
    for name in separator.STEM_NAMES:
        data, sr = sf.read(res[name])
        assert sr == 44100 and data.shape == (44100, 2)
    prov = json.loads((out / "separation.json").read_text())
    assert prov["method"] == "roformer" and prov["device"] == "cpu" and prov["model"] == "mel_roformer"
    assert prov["stem_methods"]["drums"] == "hpss"
    assert not (out / ".roformer_work").exists()
    # The vocal alone is model-separated; any HPSS stem makes a set "hpss".
    assert separator.stems_separation_method({"vocals": res["vocals"]}) == "roformer"
    assert separator.stems_separation_method({n: res[n] for n in separator.STEM_NAMES}) == "hpss"


def test_four_stem_model_makes_every_stem(fake_model, tmp_path):
    res = separator.separate_stems_roformer(_mix(tmp_path / "m.wav"), str(tmp_path / "s"), model="bs_roformer_4stem")
    assert res is not None and fake_model["ran"][0][0] == "bs_roformer_4stem"
    assert set(res["stem_methods"].values()) == {"roformer"}
    assert separator.stems_separation_method({n: res[n] for n in separator.STEM_NAMES}) == "roformer"


def test_failure_reports_the_reason_and_leaves_no_stems(fake_model, tmp_path):
    fake_model["error"] = RuntimeError("boom")
    errors: list[str] = []
    out = tmp_path / "s"
    assert separator.separate_stems_roformer(_mix(tmp_path / "m.wav"), str(out), on_error=errors.append) is None
    assert errors == ["RoFormer separation failed: boom"]
    assert not list(out.glob("*.wav"))


def test_a_cancel_is_a_cancel(fake_model, tmp_path):
    with pytest.raises(separator.SeparationCancelled):
        separator.separate_stems_roformer(_mix(tmp_path / "m.wav"), str(tmp_path / "s"), cancel_check=lambda: True)


# --- the checkpoints ----------------------------------------------------------

def _tiny(tmp_path, monkeypatch, body=b"weights"):
    monkeypatch.setattr(roformer, "model_dir", lambda: tmp_path / "models")
    return dataclasses.replace(roformer.VOCALS, size=len(body), sha256=hashlib.sha256(body).hexdigest())


def _client(body, status=200):
    return httpx.Client(transport=httpx.MockTransport(lambda request: httpx.Response(status, content=body)))


def test_every_model_is_pinned_to_one_file():
    for model in roformer.MODELS.values():
        assert len(model.sha256) == 64 and model.size > 1_000_000 and model.licence
        assert "/main/" not in model.url and "/latest/" not in model.url


def test_the_suite_cannot_download_a_model(tmp_path, monkeypatch):
    import khensu_services.common.online as online
    monkeypatch.setattr(online, "hf_downloads_allowed", lambda: True)
    with pytest.raises(roformer.RoformerError, match="a test tried"):
        roformer.fetch(_tiny(tmp_path, monkeypatch))


def test_download_needs_the_online_toggles(tmp_path, monkeypatch):
    import khensu_services.common.online as online
    model = _tiny(tmp_path, monkeypatch)
    monkeypatch.setattr(online, "hf_downloads_allowed", lambda: False)
    with pytest.raises(roformer.RoformerError, match="blocked"):
        roformer.fetch(model, client=_client(b"weights"))
    if importlib.util.find_spec("torch"):
        assert "downloads are off" in roformer.unavailable_reason(model)
    assert not roformer.model_path(model).exists()


def test_only_the_pinned_bytes_are_kept(tmp_path, monkeypatch):
    import khensu_services.common.online as online
    monkeypatch.setattr(online, "hf_downloads_allowed", lambda: True)
    model = _tiny(tmp_path, monkeypatch)
    for body in (b"weightz", b"short", b"far too long"):
        with pytest.raises(roformer.RoformerError, match="not the expected file"):
            roformer.fetch(model, client=_client(body))
    with pytest.raises(roformer.RoformerError, match="HTTP 404"):
        roformer.fetch(model, client=_client(b"weights", 404))
    with pytest.raises(roformer.Cancelled):
        roformer.fetch(model, cancel_check=lambda: True, client=_client(b"weights"))
    assert not list((tmp_path / "models").iterdir())
    ticks: list[float] = []
    path = roformer.fetch(model, ticks.append, client=_client(b"weights"))
    assert path.read_bytes() == b"weights" and ticks[-1] == 1.0 and roformer.is_ready(model)
    path.write_bytes(b"tampers")                       # same size, other bytes
    os.utime(path, ns=(1, 1))
    assert not roformer.is_ready(model)


# --- inference ----------------------------------------------------------------

@pytest.mark.parametrize("n", [1, 500, 1000, 1001, 4321])
def test_overlap_add_returns_what_an_identity_model_is_given(n):
    audio = np.random.default_rng(1).standard_normal((2, n)).astype(np.float32)
    seen: list[int] = []

    def run(block):
        seen.append(block.shape[-1])
        return np.stack([block, block * 2])

    ticks: list[float] = []
    out = roformer.overlap_add(audio, 1000, 0.25, 2, run, ticks.append)
    assert out.shape == (2, 2, n) and set(seen) == {1000} and ticks[-1] == 1.0
    np.testing.assert_allclose(out[0], audio, atol=1e-5)
    np.testing.assert_allclose(out[1], audio * 2, atol=1e-5)


def test_the_crossfade_never_divides_by_zero():
    audio = np.ones((2, 50), dtype=np.float32)
    with np.errstate(all="raise"):
        out = roformer.overlap_add(audio, 352800, 0.25, 1, lambda block: block[None])
    np.testing.assert_allclose(out[0], audio, atol=1e-5)


@pytest.mark.parametrize("mel", [None, 60])
def test_the_network_runs_and_loads_its_own_weights(mel, tmp_path):
    torch = pytest.importorskip("torch")
    from khensu_services.analysis import roformer_net
    arch = {"dim": 16, "depth": 1, "num_stems": 2, "hop": 441, "mel_bands": mel, "heads": 2, "dim_head": 8}
    torch.manual_seed(0)
    net = roformer_net.RoFormer(**arch).eval()
    torch.save(net.state_dict(), tmp_path / "w.ckpt")
    again = roformer_net.load(str(tmp_path / "w.ckpt"), **arch)
    audio = torch.randn(2, 22050)
    with torch.inference_mode():
        out = net(audio)
        assert out.shape == (2, 2, 22050) and bool(out.isfinite().all())
        torch.testing.assert_close(again(audio), out)
        # `core` is the same network run elsewhere: all-pass masks give the mix back.
        ones = net(audio, core=lambda x: torch.stack([torch.ones_like(x).view(*x.shape[:-1], -1, 2)
                                                      * torch.tensor([1.0, 0.0])] * 2).flatten(-2))
        torch.testing.assert_close(ones[0], audio, atol=1e-4, rtol=1e-3)


def _run_job(client, src, out, method, **extra):
    r = client.post("/separate/start", json={"file_path": src, "output_dir": out, "method": method,
                                             **extra})
    assert r.status_code == 200, r.text
    job_id = r.json()["job_id"]
    for _ in range(400):
        status = client.get(f"/separate/status/{job_id}").json()
        if status["status"] in ("completed", "failed", "cancelled"):
            return status
        time.sleep(0.05)
    raise AssertionError(status)


def test_route_roformer_success(fake_model, monkeypatch, tmp_path):
    monkeypatch.setattr(separator, "demucs_unavailable_reason", lambda: "no demucs (test)")
    client = TestClient(app)
    status = _run_job(client, _mix(tmp_path / "mix.wav"), str(tmp_path / "stems"), "roformer")
    assert status["status"] == "completed", status
    assert status["result"]["method_used"] == "roformer"
    assert status["result"]["model"] == "mel_roformer"


def test_route_falls_back_roformer_demucs_hpss(monkeypatch, tmp_path):
    import khensu_services.analysis.router as main_router
    monkeypatch.setattr(separator, "roformer_unavailable_reason", lambda model=None: "no rof (test)")
    monkeypatch.setattr(separator, "demucs_unavailable_reason", lambda: "no demucs (test)")
    seen: dict = {}
    real = main_router.separate_stems

    def _hpss(file_path, output_dir, **kwargs):
        seen.update(kwargs)
        return real(file_path, output_dir, **kwargs)

    monkeypatch.setattr(main_router, "separate_stems", _hpss)
    client = TestClient(app)
    out = tmp_path / "stems"
    status = _run_job(client, _mix(tmp_path / "mix.wav", 0.5), str(out), "auto")
    assert status["status"] == "completed", status
    assert status["result"]["method_used"] == "hpss"
    assert status["roformer_fallback_reason"] == "no rof (test)"
    assert status["demucs_fallback_reason"] == "no demucs (test)"
    prov = json.loads((out / "separation.json").read_text())
    assert prov["method"] == "hpss"
    assert "RoFormer: no rof (test)" in prov["reason"] and "Demucs: no demucs (test)" in prov["reason"]
    assert seen["fallback_reason"] == prov["reason"]


def test_route_falls_back_to_demucs_with_reason(monkeypatch, tmp_path):
    import khensu_services.analysis.router as main_router
    monkeypatch.setattr(separator, "roformer_unavailable_reason", lambda model=None: "no rof (test)")
    monkeypatch.setattr(separator, "demucs_unavailable_reason", lambda: None)
    seen: dict = {}

    def _demucs(file_path, output_dir, progress_cb=None, on_error=None, fallback_reason=None):
        seen["fallback_reason"] = fallback_reason
        os.makedirs(output_dir, exist_ok=True)
        stems = {n: os.path.join(output_dir, f"{n}.wav") for n in separator.STEM_NAMES}
        separator.write_separation_provenance(output_dir, "demucs", reason=fallback_reason,
                                              model="htdemucs")
        return stems

    monkeypatch.setattr(main_router, "separate_stems_demucs", _demucs)
    client = TestClient(app)
    out = tmp_path / "stems"
    status = _run_job(client, _mix(tmp_path / "mix.wav", 0.5), str(out), "roformer",
                      roformer_model="mel_roformer")
    assert status["status"] == "completed", status
    assert status["result"]["method_used"] == "demucs"
    assert seen["fallback_reason"] == "RoFormer: no rof (test)"
    assert json.loads((out / "separation.json").read_text())["reason"] == "RoFormer: no rof (test)"


def test_route_rejects_unknown_roformer_model(client, tmp_path):
    r = client.post("/separate/start", json={"file_path": _mix(tmp_path / "m.wav", 0.2),
                                             "method": "roformer", "roformer_model": "../evil.ckpt"})
    assert r.status_code == 422
