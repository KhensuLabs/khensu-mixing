"""BS-RoFormer and Mel-Band RoFormer, inference only.

The band-split transformer separators of Lu et al. (2023) and Wang et al.
(2023). A compact rewrite of the parts inference needs from
github.com/lucidrains/BS-RoFormer and the variant the published checkpoints
were trained with (ZFTurbo/Music-Source-Separation-Training), both MIT; see
THIRD_PARTY_NOTICES.md. Parameter names match those checkpoints, so
``load_state_dict(strict=True)`` proves the architecture is the right one.

Only torch is needed (the same as the Demucs stack). This module imports torch
at the top, so import it lazily: ``roformer.py`` does.
"""
from __future__ import annotations

from collections.abc import Callable
from typing import Any

import torch
import torch.nn.functional as F
from torch import Tensor, nn

#: The 62 bands of the BS-RoFormer paper, in STFT bins (n_fft 2048).
BS_BANDS: tuple[int, ...] = (2,) * 24 + (4,) * 12 + (12,) * 8 + (24,) * 8 + (48,) * 8 + (128, 129)


class _RMSNorm(nn.Module):
    def __init__(self, dim: int) -> None:
        super().__init__()
        self.scale = dim ** 0.5
        self.gamma = nn.Parameter(torch.ones(dim))

    def forward(self, x: Tensor) -> Tensor:
        return F.normalize(x, dim=-1) * self.scale * self.gamma


class _Rotary(nn.Module):
    def __init__(self, dim: int) -> None:
        super().__init__()
        self.freqs = nn.Parameter(1.0 / (10000 ** (torch.arange(0, dim, 2).float() / dim)), requires_grad=False)

    def forward(self, x: Tensor) -> Tensor:
        """Rotate ``x`` (batch, heads, n, dim_head) by its position."""
        pos = torch.arange(x.shape[-2], device=x.device, dtype=torch.float32)
        angle = torch.outer(pos, self.freqs.float())
        cos, sin = angle.cos().to(x.dtype), angle.sin().to(x.dtype)
        a, b = x[..., 0::2], x[..., 1::2]
        return torch.stack((a * cos - b * sin, a * sin + b * cos), dim=-1).flatten(-2)


class _Attention(nn.Module):
    def __init__(self, dim: int, heads: int, dim_head: int, rotary: _Rotary) -> None:
        super().__init__()
        self.heads = heads
        self.rotary_embed = rotary
        self.norm = _RMSNorm(dim)
        self.to_qkv = nn.Linear(dim, heads * dim_head * 3, bias=False)
        self.to_gates = nn.Linear(dim, heads)
        self.to_out = nn.Sequential(nn.Linear(heads * dim_head, dim, bias=False), nn.Identity())

    def forward(self, x: Tensor) -> Tensor:
        x = self.norm(x)
        b, n, _ = x.shape
        q, k, v = self.to_qkv(x).view(b, n, 3, self.heads, -1).permute(2, 0, 3, 1, 4)
        out = F.scaled_dot_product_attention(self.rotary_embed(q), self.rotary_embed(k), v)
        out = out * self.to_gates(x).sigmoid().transpose(1, 2).unsqueeze(-1)
        return self.to_out(out.transpose(1, 2).reshape(b, n, -1))


class _FeedForward(nn.Module):
    def __init__(self, dim: int) -> None:
        super().__init__()
        self.net = nn.Sequential(_RMSNorm(dim), nn.Linear(dim, dim * 4), nn.GELU(), nn.Identity(),
                                 nn.Linear(dim * 4, dim), nn.Identity())

    def forward(self, x: Tensor) -> Tensor:
        return self.net(x)


class _Transformer(nn.Module):
    def __init__(self, dim: int, heads: int, dim_head: int, rotary: _Rotary, norm_output: bool) -> None:
        super().__init__()
        self.layers = nn.ModuleList([nn.ModuleList([_Attention(dim, heads, dim_head, rotary), _FeedForward(dim)])])
        self.norm = _RMSNorm(dim) if norm_output else nn.Identity()

    def forward(self, x: Tensor) -> Tensor:
        for layer in self.layers:
            attn, ff = layer[0], layer[1]
            x = attn(x) + x
            x = ff(x) + x
        return self.norm(x)


class _BandSplit(nn.Module):
    def __init__(self, dim: int, widths: list[int]) -> None:
        super().__init__()
        self.widths = widths
        self.to_features = nn.ModuleList([nn.Sequential(_RMSNorm(w), nn.Linear(w, dim)) for w in widths])

    def forward(self, x: Tensor) -> Tensor:
        return torch.stack([net(part) for part, net in zip(x.split(self.widths, dim=-1), self.to_features)], dim=-2)


class _MaskEstimator(nn.Module):
    def __init__(self, dim: int, widths: list[int], depth: int, expansion: int) -> None:
        super().__init__()
        hidden = dim * expansion
        self.to_freqs = nn.ModuleList()
        for w in widths:
            sizes = [dim, *([hidden] * (depth - 1)), w * 2]
            mlp: list[nn.Module] = []
            for i, (a, b) in enumerate(zip(sizes[:-1], sizes[1:])):
                mlp += [nn.Linear(a, b)] + ([nn.Tanh()] if i < len(sizes) - 2 else [])
            self.to_freqs.append(nn.Sequential(nn.Sequential(*mlp), nn.GLU(dim=-1)))

    def forward(self, x: Tensor) -> Tensor:
        return torch.cat([net(band) for band, net in zip(x.unbind(dim=-2), self.to_freqs)], dim=-1)


def _mel_bands(num_bands: int, sample_rate: int, n_fft: int) -> Tensor:
    """(bands, bins) membership of the overlapping mel bands."""
    from librosa import filters

    bank = torch.from_numpy(filters.mel(sr=sample_rate, n_fft=n_fft, n_mels=num_bands)).clone()
    bank[0, 0] = 1.0
    bank[-1, -1] = 1.0
    return bank > 0


class RoFormer(nn.Module):
    """Stereo in, ``num_stems`` stereo stems out.

    ``mel_bands`` selects the Mel-Band variant (overlapping bands, masks
    averaged where they overlap); None is BS-RoFormer (``BS_BANDS``).
    """

    def __init__(self, dim: int, depth: int, num_stems: int, hop: int, *, mel_bands: int | None = None,
                 mask_depth: int = 2, mask_expansion: int = 4, heads: int = 8, dim_head: int = 64,
                 n_fft: int = 2048, sample_rate: int = 44100) -> None:
        super().__init__()
        self.num_stems, self.hop, self.n_fft = num_stems, hop, n_fft
        mel = mel_bands is not None
        time_rotary, freq_rotary = _Rotary(dim_head), _Rotary(dim_head)
        self.layers = nn.ModuleList([
            nn.ModuleList([_Transformer(dim, heads, dim_head, time_rotary, mel),
                           _Transformer(dim, heads, dim_head, freq_rotary, mel)]) for _ in range(depth)])
        if mel_bands is not None:
            member = _mel_bands(mel_bands, sample_rate, n_fft)
            bins = torch.arange(n_fft // 2 + 1).expand(mel_bands, -1)[member]
            # Bins and channels are interleaved: bin f of channel c is 2 f + c.
            self.register_buffer("freq_indices", (bins[:, None] * 2 + torch.arange(2)).flatten(), persistent=False)
            self.register_buffer("bands_per_freq", member.sum(dim=0).repeat_interleave(2), persistent=False)
            widths = [4 * int(n) for n in member.sum(dim=1)]
        else:
            self.final_norm = _RMSNorm(dim)
            widths = [4 * n for n in BS_BANDS]
        self.mel = mel
        self.band_split = _BandSplit(dim, widths)
        self.mask_estimators = nn.ModuleList(
            [_MaskEstimator(dim, widths, mask_depth, mask_expansion) for _ in range(num_stems)])
        self.register_buffer("window", torch.hann_window(n_fft), persistent=False)

    def masks(self, x: Tensor) -> Tensor:
        """The network proper, on real numbers only (so it exports to ONNX):
        (frames, bins * 2) -> (stems, frames, bins * 2)."""
        x = self.band_split(x)                                                # (t, bands, dim)
        for layer in self.layers:
            time_tf, freq_tf = layer[0], layer[1]
            x = time_tf(x.transpose(0, 1)).transpose(0, 1)
            x = freq_tf(x)
        if not self.mel:
            x = self.final_norm(x)
        return torch.stack([estimator(x) for estimator in self.mask_estimators])

    def forward(self, audio: Tensor, core: Callable[[Tensor], Tensor] | None = None) -> Tensor:
        """``audio`` (2, samples) -> (stems, 2, samples). ``core`` replaces
        ``masks`` (the ONNX Runtime session)."""
        length = audio.shape[-1]
        spec = torch.stft(audio, self.n_fft, self.hop, window=self.window, return_complex=True)  # (2, f, t)
        frames = spec.shape[-1]
        merged = spec.transpose(0, 1).reshape(-1, frames)                     # (f * 2, t)
        x = merged[self.freq_indices] if self.mel else merged
        x = torch.view_as_real(x).transpose(0, 1).flatten(1)                  # (t, bins * 2)
        stems = []
        for raw in (core or self.masks)(x):
            mask = torch.view_as_complex(raw.view(frames, -1, 2).transpose(0, 1).float().contiguous())
            if self.mel:
                summed = torch.zeros_like(merged).index_add_(0, self.freq_indices, mask)
                mask = summed / self.bands_per_freq[:, None].clamp(min=1)
            out = (merged * mask).view(-1, 2, frames).transpose(0, 1)         # (2, f, t)
            stems.append(torch.istft(out, self.n_fft, self.hop, window=self.window, length=length))
        return torch.stack(stems)


def load(path: str, **architecture: Any) -> RoFormer:
    """Build the network and load a checkpoint. Tensors only (``weights_only``):
    a checkpoint is a pickle, and this one came from the internet."""
    state = torch.load(path, map_location="cpu", weights_only=True, mmap=True)
    for key in ("state", "state_dict", "model_state_dict"):
        if isinstance(state, dict) and isinstance(state.get(key), dict):
            state = state[key]
    model = RoFormer(**architecture)
    model.load_state_dict(state, strict=True)
    return model.eval()
