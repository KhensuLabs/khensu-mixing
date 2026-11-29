"""Measure how far under a -1 dBTP ceiling each of our limiters actually lands.

A commercial true-peak limiter set to -1 dBFS was found landing its sample
peak at -4.2 dBFS on a hot tone - about 3 dB of loudness given up. This
script measures ours on real music:

  service         copilot/tp_limiter.true_peak_limit (the chain runner's
                  Limiter, 8x detector, 0.05 dB margin, residual trim), then
                  the render's output stage dsp._apply_output_gain (clip guard)
  native_chain    OfflineChainRenderer [Limiter] - the Fix render without the
                  service (LimiterStage, same design)            (C++)
  native_preview  RealtimeChain's Limiter stand-in (lookahead brickwall keyed
                  on 4x true peak since MH-6) - the desktop transport's live
                  preview (C++)
  plugin          CopilotOutputStage with its limiter on - the VST3's output
                  ceiling (4x-detector brickwall)                (C++)

Each track (a middle excerpt) is normalised so its 4x true peak sits ON the
ceiling, then driven +0/+3/+6/+9 dB over it ("drive" = dB of input true peak
over the ceiling). Every output is metered with the service's own BS.1770
meters (analysis/loudness.py): 4x true peak, the margin = ceiling - true
peak, sample peak, integrated LUFS, and whether it overshot the ceiling.

The C++ limiters run in the hidden KhensuPluginTests case
"[.measure][limiter]" (tests/plugin/LimiterMarginMeasureTest.cpp); build
KhensuPluginTests first, and run this under scripts/with_build_lock.ps1 when
the tree is shared. --no-native measures the service limiter only.

Inputs: every .wav/.flac under scratch_audio/ (study_* synthetic test-signal
folders and >2-channel files skipped), plus --corpus-tracks tracks (default
20, one per genre, seeded) from KHENSU_CORPUS_DIR or the genre corpus
measure_genre_norms.py uses (corpus_data/genre_corpus_archive_org).

  python scripts/measure_limiter_margin.py [--out bench-results/limiter_margin.json]
"""
from __future__ import annotations

import argparse
import json
import os
import random
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "local-services"))

CEILING_DBTP = -1.0
DRIVES_DB = (0.0, 3.0, 6.0, 9.0)
CORPUS = Path(os.environ.get("KHENSU_CORPUS_DIR") or ROOT / "corpus_data" / "genre_corpus_archive_org")
TEST_EXE = Path(os.environ.get("KHENSU_PLUGIN_TESTS_EXE")
                or ROOT / "build" / "tests" / "Release" / "KhensuPluginTests.exe")
NATIVE = ("native_chain", "native_preview", "plugin")
#: An overshoot smaller than this is float rounding in the meter, not a miss.
OVERSHOOT_TOL_DB = 0.001


def _db(x: float) -> float:
    return 20.0 * np.log10(max(float(x), 1e-12))


def _scratch_files() -> list[Path]:
    base = ROOT / "scratch_audio"
    if not base.is_dir():
        return []
    files, seen = [], set()
    for p in sorted(base.rglob("*")):
        if p.suffix.lower() not in (".wav", ".flac") or not p.is_file():
            continue
        if any(part.startswith("study_") for part in p.relative_to(base).parts):
            continue  # synthetic immersive test signals, not music
        key = (p.name, p.stat().st_size)  # the soak folder repeats sample.wav
        if key in seen:
            continue
        seen.add(key)
        files.append(p)
    return files


def _corpus_files(count: int, seed: int) -> list[Path]:
    manifest_path = CORPUS / "manifest.json"
    if count <= 0 or not manifest_path.is_file():
        return []
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    rng = random.Random(seed)
    genres = sorted(manifest)
    rng.shuffle(genres)
    picked: list[Path] = []
    for genre in genres:
        tracks = [CORPUS / genre / t["file"] for t in manifest[genre] if (CORPUS / genre / t["file"]).is_file()]
        if tracks:
            picked.append(rng.choice(tracks))
        if len(picked) >= count:
            break
    return picked


def _load_excerpt(path: Path, seconds: float) -> tuple[np.ndarray, int] | None:
    """(channels, samples) float64 middle excerpt, or None when unusable."""
    import soundfile as sf
    try:
        with sf.SoundFile(str(path)) as f:
            sr, n, ch = f.samplerate, f.frames, f.channels
            if ch > 2:
                return None
            want = int(seconds * sr)
            if n > want:
                f.seek((n - want) // 2)
            data = f.read(min(n, want), dtype="float64", always_2d=True)
    except (RuntimeError, OSError, ValueError, TypeError):
        try:  # mp3 and friends libsndfile cannot read
            import librosa
            dur = librosa.get_duration(path=str(path))
            y, sr = librosa.load(str(path), sr=None, mono=False, offset=max(0.0, (dur - seconds) / 2),
                                 duration=seconds)
            data = np.atleast_2d(y).T.astype(np.float64)
        except Exception:  # noqa: BLE001 - any decoder failure means "skip this file"
            return None
    if data.shape[0] < sr * 5:
        return None
    x = data.T
    if x.shape[0] == 1:
        x = np.vstack([x, x])
    return np.ascontiguousarray(x), int(sr)


def _metrics(y: np.ndarray, sr: int) -> dict:
    from khensu_services.analysis.loudness import integrated_lufs, true_peak_dbtp
    tp = float(true_peak_dbtp(y, sr))
    lufs = integrated_lufs(y, sr)
    margin = CEILING_DBTP - tp
    return {
        "true_peak_dbtp": round(tp, 3),
        "margin_db": round(margin, 3),
        "sample_peak_dbfs": round(_db(np.max(np.abs(y))), 3),
        "integrated_lufs": None if lufs is None else round(float(lufs), 2),
        "overshoot": bool(margin < -OVERSHOOT_TOL_DB),
    }


def _service(x: np.ndarray, sr: int) -> np.ndarray:
    from khensu_services.copilot.dsp import _apply_output_gain
    from khensu_services.copilot.tp_limiter import true_peak_limit
    y = true_peak_limit(x, sr, ceiling_dbtp=CEILING_DBTP)
    return _apply_output_gain(y, False, CEILING_DBTP)


def _run_native(jobs: list[tuple[Path, str]]) -> None:
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False, encoding="utf-8") as listing:
        for wav, prefix in jobs:
            listing.write(f"{wav}\t{prefix}\n")
    try:
        env = dict(os.environ, KHENSU_LIMITER_LIST=listing.name)
        proc = subprocess.run([str(TEST_EXE), "[.measure][limiter]"], env=env, capture_output=True, text=True,
                              timeout=1800, check=False)
        if proc.returncode != 0:
            raise RuntimeError(f"native limiter run failed ({proc.returncode}):\n{proc.stdout[-3000:]}")
    finally:
        os.unlink(listing.name)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=str(ROOT / "bench-results" / "limiter_margin.json"))
    ap.add_argument("--excerpt-sec", type=float, default=30.0)
    ap.add_argument("--corpus-tracks", type=int, default=20)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--no-native", action="store_true", help="measure the service limiter only")
    ap.add_argument("files", nargs="*", help="audio files (default: scratch_audio + a corpus sample)")
    args = ap.parse_args()

    import soundfile as sf

    files = [Path(f) for f in args.files] or (_scratch_files() + _corpus_files(args.corpus_tracks, args.seed))
    native = not args.no_native
    if native and not TEST_EXE.is_file():
        print(f"{TEST_EXE} not built; measuring the service limiter only", file=sys.stderr)
        native = False
    limiters = ("service",) + (NATIVE if native else ())

    rows: list[dict] = []
    for path in files:
        loaded = _load_excerpt(path, args.excerpt_sec)
        if loaded is None:
            print(f"skip {path.name} (unreadable, >2 channels or < 5 s)")
            continue
        x, sr = loaded
        from khensu_services.analysis.loudness import true_peak_dbtp
        natural = float(true_peak_dbtp(x, sr))
        if not np.isfinite(natural) or natural < -60.0:
            continue
        with tempfile.TemporaryDirectory(prefix="khensu_limiter_") as tmp:
            jobs, driven_rows = [], []
            for drive in DRIVES_DB:
                gain_db = CEILING_DBTP - natural + drive
                driven = x * 10.0 ** (gain_db / 20.0)
                row = {"file": str(path.relative_to(ROOT)) if path.is_relative_to(ROOT) else str(path),
                       "sr": sr, "natural_tp_dbtp": round(natural, 3), "drive_db": drive,
                       "input_lufs": None, "results": {}}
                from khensu_services.analysis.loudness import integrated_lufs
                lufs_in = integrated_lufs(driven, sr)
                row["input_lufs"] = None if lufs_in is None else round(float(lufs_in), 2)
                row["results"]["service"] = _metrics(_service(driven, sr), sr)
                if native:
                    wav = Path(tmp) / f"in_{int(drive)}.wav"
                    sf.write(str(wav), driven.T.astype(np.float32), sr, subtype="FLOAT")
                    jobs.append((wav, str(Path(tmp) / f"out_{int(drive)}")))
                driven_rows.append(row)
            if native:
                _run_native(jobs)
                for row, (_, prefix) in zip(driven_rows, jobs):
                    for name in NATIVE:
                        y, _ = sf.read(f"{prefix}.{name}.wav", dtype="float64", always_2d=True)
                        row["results"][name] = _metrics(y.T, sr)
            rows.extend(driven_rows)
        print(f"{path.name[:60]:60s} natural {natural:+.2f} dBTP  "
              + "  ".join(f"+{int(r['drive_db'])}: " + "/".join(f"{r['results'][n]['margin_db']:.2f}" for n in limiters)
                          for r in driven_rows))

    summary: dict = {}
    for name in limiters:
        summary[name] = {}
        for drive in DRIVES_DB:
            res = [r["results"][name] for r in rows if r["drive_db"] == drive]
            if not res:
                continue
            margins = [m["margin_db"] for m in res]
            summary[name][f"+{int(drive)}"] = {
                "tracks": len(res),
                "median_margin_db": round(statistics.median(margins), 3),
                "worst_margin_db": round(max(margins), 3),   # most loudness given up
                "min_margin_db": round(min(margins), 3),     # closest to / over the ceiling
                "median_sample_peak_dbfs": round(statistics.median(m["sample_peak_dbfs"] for m in res), 3),
                "overshoots": sum(1 for m in res if m["overshoot"]),
            }

    print(f"\nceiling {CEILING_DBTP} dBTP, {len({r['file'] for r in rows})} tracks; margin = ceiling - 4x true peak")
    print(f"{'limiter':15s} {'drive':>5s} {'median':>8s} {'worst':>7s} {'min':>7s} {'smpl pk':>8s} {'over':>5s}")
    for name, by_drive in summary.items():
        for drive, s in by_drive.items():
            print(f"{name:15s} {drive:>5s} {s['median_margin_db']:8.3f} {s['worst_margin_db']:7.3f} "
                  f"{s['min_margin_db']:7.3f} {s['median_sample_peak_dbfs']:8.2f} {s['overshoots']:5d}")

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps({"ceiling_dbtp": CEILING_DBTP, "drives_db": list(DRIVES_DB),
                               "excerpt_sec": args.excerpt_sec, "summary": summary, "rows": rows}, indent=2),
                   encoding="utf-8")
    print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
