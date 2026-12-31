# Backend — Python Analysis Service

Covers `local-services/` — the FastAPI microservice that does heavy feature
extraction, rendering, and the mastering/delivery toolset. See
[`architecture.md`](architecture.md) for how it fits into the whole system,
[`frontend.md`](frontend.md) for the client that calls it,
[`ml-models.md`](ml-models.md) for the learned-model subsystem, and
[`dsp-and-math.md`](dsp-and-math.md) for the measurements the analyzers make.

## Layout

```text
local-services/
  khensu_services/
    analysis/        # Analyzer modules + their routers, recommendations glue
      learned/        # Trained-model training/inference/model-card code (see ml-models.md)
      reference_library/
      model_registry.json
    recommendations/  # Deterministic narrative: text_factory templates + myth_guardrail, combined in narrative.py
    report/           # Client/engineer report generation
    copilot/          # LLM agent: chat, mixer-chain generation, mastering agent, renders + guardrails
    common/           # executors.py (thread pools), worker_process.py (separation and renders), errors.py (status codes), jobs.py (job helpers),
                      #   output_paths.py (write roots), online.py (online toggles), audio_limits.py, ...
    events/           # Event/telemetry plumbing
    feedback/         # User feedback capture
    util/             # Misc shared helpers
    server.py         # FastAPI app, lifespan, router mounting (re-exports the executors)
    auth.py           # Per-machine bearer token
    version.py         # SERVICE_VERSION
  tests/              # pytest suite, tests/golden/ (DSP-regression fingerprint)
  scripts/            # One-off data-acquisition/training scripts (see ml-models.md)
  launch_service.py   # Entry point the desktop app spawns
  pyproject.toml      # Base deps + optional extras
```

## One analyzer + one router per feature

Analyzers live in `khensu_services/analysis/<feature>.py`; their HTTP surface
lives in a sibling `router_<feature>.py`. Routers are aggregated in
`analysis/router.py` and mounted in `server.py`. This 1:1 pairing keeps the
"what does this endpoint actually compute" question answerable by reading two
files, never a shared god-router.

## Heavy work runs off the event loop

All blocking librosa/scipy/pedalboard/onnxruntime calls go through
`await run_blocking(fn, ...)`, which dispatches to the bounded `dsp_executor`
(4 workers — deliberately small to cap RAM from concurrent decodes). The pools
and helpers live in `khensu_services/common/executors.py`; routers import them
from there (`server.py` only re-exports them — routers importing
`run_blocking` back from `server` was a circular import that only worked by
accident of definition order):

| Pool | Workers | Entry point | Used for |
|---|---|---|---|
| `dsp_executor` | 4 | `run_blocking` | analysis and render DSP |
| `separation_executor` | 1 | (separation router) | Demucs/HPSS, one pass at a time, so a long run doesn't starve everything else |
| `llm_executor` | 4 | `run_llm_blocking` | LLM/copilot provider calls (chat, explain, chain generation) — model latency is unbounded from our side, so it never occupies a DSP worker |
| `long_job_executor` | 2 | `start_job(..., long_job_executor)` / `run_long_blocking` | batch, section, mastering and platform renders, album master, multitrack, full intake - jobs can't fill the interactive DSP pool |
| `io_executor` | 4 | `run_io_blocking` | header probes, MMC seek, update checks |

**Worker processes (AUD-CONC-001).** `common/worker_process.py` runs the heavy
half of a separation or a render outside the service:
`worker_process.call(lane, fn, ...)` from a pool thread. Lanes are
`separation` (1 worker, below-normal priority on Windows), `render` (2) and
`render_long` (2). A worker is `python -m khensu_services.common.worker_process`,
talks in pickles over its own stdin and stdout, forwards its log, is reused,
closes after 5 idle minutes and ends with the service (end of its stdin). So
`fn` must be a module-level function and its arguments picklable; progress
events and cancel are passed as `events=` and `cancel=`. What cannot be pickled,
or a worker that cannot start, runs in the calling thread as before; a worker
that dies raises `WorkerProcessDied` and fails that one job. A render that goes
through `render_through_pipeline` is passed as a `RenderCall(fn, source, ...)`.
Each worker keeps its own numba cache, so its first job after an install also
compiles (tens of seconds, once). `KHENSU_WORKER_PROCESS=0` turns the workers
off; the test suite does that except in `test_worker_process`.

`shutdown_executors()` stops every pool and worker when Uvicorn exits. **Never** call
blocking DSP directly inside an `async def` endpoint — it stalls Uvicorn for
every other request. (The audit found `/copilot/chat/stream` iterating a
synchronous provider stream on the loop, and `/transport/seek` doing MIDI I/O
there; both now run off-loop.)

## Start-up imports stay light (PERF-4)

The desktop app waits for the service on every launch, so the import of
`khensu_services.server` has a budget: 1.5 s (it is ~1.35 s). Heavy stacks -
torch, TensorFlow, ONNX Runtime, transformers, scikit-learn, numba, Demucs,
faster-whisper, the watermark models, `scipy.signal`, `scipy.stats` and
ReportLab - are imported inside the function that uses them, not at the top
of an analyzer or router module. Examples: `extended_analyzer` imports
`scipy.signal` in `_bandpass` and `analyze_resonances`; the report router's
`generate_pdf_report` imports the PDF writer on first use, and the
ReportLab-free caveat text lives in `report/_report_common.py`; the HTML
report builds its jinja2 environment on first use (`generator._env()`) and
the MIDI transport imports mido on first use (`router_transport._mido()`),
about 55 ms between them. torch's
intra-op thread cap is applied where torch is first used
(`common/torch_runtime.ensure_threads()`), not by importing torch in
`server.py`. `tests/test_service_import_budget.py` fails if any listed module
loads at start-up or the import (best of three fresh interpreters) exceeds
the budget.

**numba's kernel cache.** librosa compiles some kernels with numba, whose
cache defaults to a folder beside librosa in site-packages - the installed
runtime's folder, which the user often cannot write (every launch then
recompiles), and a cache several processes write at once can be left with
variants that crash the process on load. `launch_service.py` sets
`NUMBA_CACHE_DIR` to `<config dir>/cache/numba` before anything imports
numba (`apply_numba_cache_env`; a value already set wins), and the
basic-pitch worker caches in its own `basic-pitch` subfolder of it. The test
suite gives each pytest process its own folder (`tests/conftest.py`).

**The listening socket survives a client that left (Windows).** asyncio's
proactor loop closes the listening socket on any accept error, and a client
that gives up before its accept completes (a timed-out health probe against
a busy engine) causes one: the process lived on with no listener and every
request failed until the desktop restarted it. `launch_service.py` calls
`common/win_accept.harden_proactor_accept()` before Uvicorn starts, which
re-arms the accept for those errors (ERROR_NETNAME_DELETED, resets, aborts)
and keeps asyncio's behaviour for any other.

## Status codes

`common/errors.py` defines one status code per failure *kind*, so the desktop
client (`BridgeError::http_status`) can classify a failure without parsing
the `detail` text:

| Status | Meaning |
|---|---|
| 401 | Bad/missing bearer token (owned by `auth.py`) |
| 403 | An online feature disabled in Settings, or an output path outside the allowed write roots |
| 404 | A referenced input doesn't exist — missing audio/reference/stem file (`require_file`), unknown job id (`get_job_or_404`), or an unknown route |
| 409 | Conflict with current state — render blocked by a validator/guardrail, an output aliasing its source, an abstaining agent, a cancel underneath the request |
| 413 | Audio over the decode budget (512 MiB of float32 samples: ~25 min of 44.1 kHz stereo, ~5.8 min at 192 kHz or 48 kHz 7.1; `KHENSU_MAX_DECODED_AUDIO_BYTES`) or an oversized body |
| 422 | Invalid input (Pydantic's own validation code, reused for hand-rolled checks), or an existing file that can't be decoded as audio |
| 429 | Admission cap — too many jobs of this kind in flight (`admit_or_429`) |
| 500 | Unexpected failure (`internal_error`); the detail stays generic and the traceback goes to the service log |
| 503 | An optional extra isn't installed (e.g. `.[asr]`), or the service is shutting down |
| 504 | A synchronous wrapper gave up waiting on its job (legacy `/separate`, which now also cancels the job) |

Raise through the helpers (`not_found`, `invalid_input`, `too_large`,
`online_disabled`, `conflict`, `internal_error`, `require_file`) rather than
hand-rolled `HTTPException`s. Every endpoint that loads user audio checks the
decode budget — `await require_decode_budget(path)` in async code,
`check_decode_budget(path)` inside a worker. The desktop's
`ServiceErrorHint` relies on this split to tell a missing file (404 with a
"… not found: <path>" detail) from a stale service missing a route (404
"Not Found") and from an over-budget file (413).

## Output paths

Anything the service writes goes through `common/output_paths.py`:
`validate_output_path()` resolves the path and returns 403 unless it sits
under one of `allowed_output_roots()` — the user's home directory, the system
temp directory, the service config dir, or the source file's own directory.
The process CWD is deliberately **not** a root. `reject_output_alias()`
returns 409 when an output would overwrite one of its own sources. Batch
renders validate their filename `suffix` and every per-file output path
(the audit found a path-traversal through `suffix`).

## Decode once, keep scan results (PERF-2 / PERF-3, 2026-11-09)

- **One decode per file.** `analysis/context.py` keeps decoded audio in a
  process-wide cache (`decoded_audio_cache`, key: path, mtime, size, sample
  rate, mono; 600 MiB, LRU; arrays read-only). Load user audio with
  `load_audio(path, sr=None, mono=...)` or an `AnalysisContext`, never
  `librosa.load`: sections, drums, the reference metrics, vocal, lyrics,
  chords, the deep job's base and extended passes, tuning reference and sound
  recreation all do now. `source_forensics` and `reference_spectral_delta`
  still read with `soundfile` (float64; switching changes their numbers).
- **One quick pass.** `router_audio.cached_analyze_quick` is shared by
  `/analyze`, `/analyze/sections`, full intake and the trust map
  (`measurement_quality`), so `analyze_quick` runs once per file.
- **The deep job keeps reporting.** The app cancels a job that shows no new stage
  for 120 s. `compute_extended_result` names a stage before each slow step after
  the base pass (all at index 10 of 10), and `analyze_advanced` does the same for
  its last four steps (symmetry, the genre rules, the learned genre model, mood:
  index 9 of 9). A cold engine's first genre-model load used to run past the
  limit with nothing reported; the wait for it (`genre_probe.Ahead.settle`)
  reports every 30 s, for ten minutes at most. A new slow step needs its own
  `report()`.
- **Results on disk.** `common/analysis_cache.py` keys results by the file's
  content hash, the analyzer, its version, the parameters and
  `SERVICE_VERSION`. Besides the deep job, sections, drums and reference, the
  Dashboard's follow-up scans (signal integrity, pan balance, source triage,
  streaming normalisation, source forensics, tuning, mono compatibility,
  mid/side spectrogram, phase heatmap, reference spectral delta), quick
  stats, the trust map and chords now go through it -
  `run_blocking(_acache.persistent_call, path, "<name>", params, fn, *args)`
  behind each router's in-memory `BoundedCache` - so a reopened session or a
  restarted service reads them back. Full intake writes the quick stats,
  signal integrity and pan balance entries under the same names, so the
  Dashboard reads what intake measured. The artifact scan and MIDI extraction
  stay memory-only: their results depend on which optional models are
  installed. `KHENSU_ANALYSIS_CACHE=0` turns the disk tier off.
- **Concurrent post-deep requests.** The desktop's `AnalysisController`
  sends sections, drums, reference, chords and the trust map at the same
  time (one bridge each), so the pipeline waits on the slowest, not the sum.

## Shared measurement modules

Every analyzer reads its core numbers from a handful of shared modules — the
2026-10-10 audit found up to nine divergent copies of these (mono measured
+3.01 LU hot on some endpoints, three LRA implementations, three true-peak
implementations), so **never reimplement one locally**:

- `analysis/loudness.py` — BS.1770-4 integrated LUFS (a mono file is **one**
  channel, never duplicated to stereo); EBU Tech 3342 short-term series
  (ungated 3 s windows at a 0.1 s hop; silent windows are NaN, never dropped,
  so the series stays time-aligned); Tech 3342 LRA (absolute −70 LUFS,
  relative −20 LU, P95 − P10; `None` under one 400 ms block); true peak via 4×
  polyphase FIR oversampling (257-tap Kaiser-windowed sinc, zero-padded — no
  circular FFT resample); per-channel crest factor (the largest channel's,
  `None` below a −90 dBFS RMS floor).
- `analysis/dsp_metrics.py` — stereo width `clamp(2S²/(M²+S²), 0, 1)` (the
  same definition as the C++ `StereoAnalyzer`), silence-guarded Pearson
  correlation, spectral tilt over a fixed octave-band set capped at 20 kHz,
  and `merge_log_band_edges` so no log band is narrower than one FFT bin.
- `analysis/_note_names.py` — key-aware sharp/flat spelling (Bb major, not
  A#), Hz ↔ MIDI ↔ cents, and the tuning-reference estimate (circular mean of
  vibrato-smoothed pitch offsets) behind the pitch endpoints' `reference_hz`.
- `analysis/_harmony.py` — Camelot code, circle-of-fifths index,
  relative/parallel key, Roman numerals and diatonic checks.
- `analysis/_shared_analysis.py` — `estimate_meter` (4/4, 3/4, or 6/8 plus
  downbeat phase, from accent periodicity, bar-level chroma self-similarity
  and a ternary-subdivision check; 4/4 at low confidence is the fallback) and
  octave-folded BPM matching against genre ranges.
  `resources/genre_norms/genre_targets.json` declares its `tempo_convention`:
  ranges are the notated (DAW-project) tempo, and detected BPM is matched at
  ×½, ×1 and ×2.
- `analysis/delivery_targets.py` — the delivery / platform target table
  (DT-1). The rows live once, in `resources/targets/delivery_targets.json`
  (copied beside the app by the desktop build, as `resources/genre_norms` is);
  `scripts/gen_delivery_targets.py` writes the C++ copy
  (`khensu/targets/DeliveryTargetsTable.h`, read by `PlatformTargets.h`) and
  `check_doc_drift.py` fails when it is stale. Each row carries the integrated
  target / tolerance, true-peak ceiling, advisory LRA and short-term maxima,
  the playback turn-up policy, and two advisory values that are null unless a
  `*_source` names where they come from: `plr_min_db` and
  `low_end_correlation_floor`. `/analyze/delivery_compliance` grades them as
  `advisory` checks (`plr`, `low_end_correlation`) with `sustained_sec`.
- `analysis/_key.py` — Krumhansl–Schmuckler key estimation with a
  best-vs-runner-up margin confidence (silence reports "unknown", not
  "C major").

Response fields exposed by these (2026-10-10, `SERVICE_VERSION` 0.2.77):
`/analyze/chords` adds `camelot`, `circle_of_fifths_index`, `relative_key`,
`parallel_key` and per-chord `roman` / `diatonic`, with `"N"` as the no-chord
label; the advanced `/analyze` result adds `time_signature`,
`meter_confidence`, the same key relations, and waveform `skewness` /
`peak_asymmetry_ratio` / `is_asymmetric`; pitch endpoints report the detected
`reference_hz`; a silent section reports `null` LUFS/LRA/crest instead of
`-inf`, and quick stats return `null` LRA/crest for silence (their LUFS floors
at −70); `pan_balance` bands report the shared `width` plus `side_share`
(S/(M+S)).

## Auth & versioning

- Every request needs a **per-machine bearer token** (`auth.py`) written to a
  platform config dir on first launch — never checked into the repo, never
  transmitted anywhere except between the desktop app and its own local
  service instance.
- `version.py`'s `SERVICE_VERSION` is compared against the client's expected
  version over `/health`. **Bump it on any route or response-model shape
  change.** A mismatch is the signature of a stale service process still
  bound to the port from before a rebuild — the desktop app detects this and
  respawns.
- The master **online toggle** (`common/online.py`) gates every feature that
  would leave the machine (AcoustID lookups, LLM calls, model downloads).
  With it off, `online.py` is the single choke point that enforces nothing
  goes out — don't add a second, independent network-enabled check
  elsewhere. Hugging Face fetches (the AudioSeal/WavMark watermark models,
  ASR weights) go through `online.hf_downloads_allowed()`, which requires
  **both** the `model_downloads` and `hf_hub` toggles; with either off, only
  already-cached models load. Note `HF_HUB_OFFLINE` is snapshotted when
  `huggingface_hub` is first imported, so setting the env var later does
  nothing — `watermark_precache.py` patches the library constant directly
  (the audit found the watermark detectors reaching the Hub with downloads
  off).

- `POST /settings/credentials` - the desktop's saved API keys for this run,
  held in memory (`online.set_session_credentials`); a credential reference
  in `settings.json` resolves to them first, then the OS store. On macOS the
  service never runs `/usr/bin/security` (it prompted at every read).

## Keyed renders

`/copilot/apply_chain` (and the section and batch chain routes) take
`key_stem`: the name of a separated stem in the request's `stem_paths` (batch
files: `file_stem_paths`) that a keyed DynamicEQ follows - the masking fix
ducks a part only while the competing stem plays. The key file is charged to
the decode budget (413 over it). An unknown name, a missing or unreadable
file is not an error: the stage keys on its own input and the result carries
`warnings`. Region renders and plain graph renders don't send a key yet.

## Event streams

Server-sent event routes (`/copilot/chat/stream`, the render's
`/copilot/apply_chain/events/{id}`) go through `common/jobs.with_sse_prelude`:
they open with a 1 KB SSE comment, because macOS's URL loading holds a
response until it has 512 bytes of body to sniff. Clients ignore comments.

## Diagnostics endpoints (operator-only)

Two endpoints exist for operator debugging and are **called by no client** —
they are intentionally outside the desktop app's surface (audit AUD-11):

- `GET /diagnostics/queues` — per-queue depth/wait metrics and the current
  24 h per-provider LLM token/dollar usage (audit ARCH-01's spend-visibility
  work).
- `GET /diagnostics/security_events` — recent security-log events plus
  anomaly counters (`common/security_log.py`).

Both still require the bearer token; from a shell:
`curl -H "Authorization: Bearer $(cat %APPDATA%/KhensuMixing/token.txt)" http://127.0.0.1:47239/diagnostics/queues`.

## Job-based long-running endpoints

Deep analysis and renders use a start-job/poll-progress pattern
(`startAnalysisJob` → `getAnalysisProgress`) instead of one long blocking
HTTP call, so the desktop client can cancel mid-flight (see `frontend.md`).
New long-running endpoints should follow this pattern rather than a single
synchronous call, unless the operation is already sub-second.

The boilerplate is shared in `common/jobs.py` — use it rather than another
hand-rolled copy:

- `new_job_id()`, `start_job(store, executor, worker, ...)`, and
  `track_future()` (futures are dropped once a job settles or is cancelled,
  so they don't leak).
- `get_job_or_404()` and `cancel_job()`; a job in `cancelling` state is never
  rejoined by a new request, and a cancelled render is never promoted or
  logged as applied.
- `admit_or_429()` / `admit_or_join_or_429()` for admission caps and dedup.
  Build the dedup key with `request_fingerprint(...)` over **every** parameter
  that changes the output — the audit found apply-chain, section-chain, the
  mastering agent and `/separate` keyed on the file alone, so a second request
  with different settings joined the first one's job.

**Per-file smart batch (ENH-4).** `/copilot/batch/smart/start`, `status/{id}`
and `{id}/cancel` (`copilot/batch_smart.py`, `router_batch_smart.py`) run on
`long_job_executor`. The dedup fingerprint includes each file's mtime and
size. `input_dir`, every `file_paths` entry and `output_dir` pass
`require_local_path` before any filesystem call (a UNC / network path is a
403), and outputs go through `validate_output_path`. Per file: measure, fix
with the verified `agent_loop.run_agent` (only findings with a renderable fix;
advice-only and denoise are skipped), optionally master in a style, then
re-check against the original under the guardrail. It writes
`<name>_smart.wav` and reports LUFS and true peak before / after and findings
before / after / cleared.

**Stem balance toward a reference (STEM-REF).** `/copilot/stem_rebalance/suggest`
takes an optional `reference_path`: the gains then aim at that track's own
stem shares instead of the genre's, and the reply says which (`target`:
`genre` | `reference`, `reference_separation`). The reference is separated
with the pinned Demucs model into a temporary folder (`stem_rebalance.
reference_balance`), each stem's mean square over the four (the measure used
for the mix's stems) is stored on the disk tier as `reference_stem_balance`
(keyed on the reference bytes and the model) and the folder removed, so a
reference separates once. The synchronous route answers 409 until that is
stored; `/copilot/stem_rebalance/suggest/start`, `status/{id}` and
`{id}/cancel` run it as a job - on the single separation worker when it must
separate, else `long_job_executor`; 503 when Demucs cannot run (an HPSS split
is not four instrument stems, so it never stands in).

**Reference folder scan (REFS-1).** `analysis/reference_scan.py` +
`router_reference_scan.py`, stored in `reference_scan_roots` /
`reference_scan_items` (migration 017): `GET/POST /references/scan/roots`,
`POST /references/scan/roots/remove`, `POST /references/scan/start` (a long
job, 429 cap), `GET /references/scan/status/{id}`,
`POST /references/scan/{id}/cancel`, `GET /references/scan/current`,
`GET /references/scan/items | packs | summary`,
`POST /references/scan/items/genre` and
`GET /references/scan/thumbnail/{id}`. A network path or the config dir is a
403, a missing folder a 404. The walk is incremental (size + mtime); tags
come from mutagen plus the WAV RIFF INFO chunk; thumbnails (160 px, Pillow)
go to `<config>/cache/reference_thumbs`. Genre: the tag, folder names, the
genre probe, then the ranker on a 30 s excerpt (confidence capped at 0.5).
New and changed songs are added to the embeddings index with their genre and
a `scanned` tag; a user's genre correction survives rescans and is stored as
a genre example (GEN-1). A root with rescan-on-launch is rescanned 45 s after
the service starts (a timer in `server.py`'s lifespan, cancelled on
shutdown). `GET /embeddings/index` resolves its backend and reads the index
on the I/O pool (a cold huggingface_hub import took 75 s on the event loop -
the stuck "Reading your library...", UXR-4). `embed_file` refuses a region
shorter than 0.5 s or digitally silent (peak under -120 dBFS) with a 422
before any model loads: a one-sample or silent file used to wait for a cold
CLAP load - minutes from a synced folder - for a meaningless vector, and a
silent file is never added to the index.

## Headless CLI and MCP (ENH-3)

`khensu_services/cli.py` runs in process and calls the job routes' own
handlers and job stores, so each command gets the route's validation, output
path checks, guardrails and executors: `analyze`, `targets`, `fix` (findings
from `/agent/findings`, one chain by the desktop's Fix all safe merge rule,
`--top`, `--include-denoise`, rendered through `/copilot/apply_chain` and
re-measured), `master` (`/mastering_agent` with `--style` / `--strength`;
the best safe candidate copied to `--out`), `deliver` (`--platforms`,
`--match-loudness`, `--package` and its options, `--list`), `album`
(consistency, the CD plan, `--render` for WAV / cue / DDP, `--apply-gains`)
and `batch` (analyse, fix, master per file into `khensu_batch/`; one bad file
does not stop the run). Every command takes `--json` (`-` = stdout) and
`--fail-on`; progress goes to stderr. Exit codes: 0 ok, 1 `--fail-on`
reached, 2 usage, 3 error. `warm_engine()` imports librosa's numba kernels on
the main thread before any job, since a cold process otherwise spent over
60 s compiling inside the first render and tripped the post-render
guardrail's timeout. The app's `--fix` runs natively with no service;
`--master` runs `khensu_services.cli master` in the bundled runtime and falls
back to a native loudness master (`HeadlessCli.cpp`). `mcp_server.py` adds
`fix`, `master`, `platform_masters`, `delivery_package`, `album_master` and
`separate_stems` over HTTP; each fails cleanly on an older service that lacks
the route.

## Recommendation engine

Recommendations are generated by the C++ `shared-core` engine
(`shared-core/include/khensu/recommendations/`), following an explicit
**Detected → Cause → Fix → Trade-off → Verify** chain — never a bare score.
The service supplies the measurements (deep analysis, the measurement trust
map, the evidence graph); it no longer has a recommendation endpoint of its
own. The deprecated `/recommend` route — a stale Python copy of the C++ stage
table — was removed in the 2026-10-10 audit (`SERVICE_VERSION` 0.2.77).

`recommendations/` keeps the service's **deterministic narrative** layer,
wired into two live paths through `recommendations/narrative.py`
(`SERVICE_VERSION` 0.2.78):

- `text_factory.py` — per-issue-code templates (what / cause / fix / why /
  trade-off / how to verify / alternatives, 26 codes). `narrative_for()`
  renders each field on its own, so callers that only know the issue code
  (the C++ engine sends text, not raw numbers) still get every number-free
  field instead of a failure.
- `myth_guardrail.py` — flags issue codes that sit next to a common
  production myth ("louder competes better", "low LRA is always bad", ...)
  and supplies the clarification.

Consumers: **`/copilot/explain`** puts the cause and any myth context into the
LLM prompt (so a model can't repeat the myth as fact), uses the narrative as
its offline explanation when no LLM is available, and returns
`is_myth_adjacent`, `myth_clarification`, `most_likely_cause`, `trade_off`,
`how_to_verify` and `alternative_strategies` whichever source answered. The
desktop's "why this?" overlay shows the result as **In plain words** and
**Myth check**. The **HTML/PDF reports** take an optional `issue_code` per
recommendation and add the myth context (both modes) plus cause / trade-off /
verification the engine left empty (engineer mode).

## Render safety

Two independent gates, both enforced service-side so no client can bypass
them by calling the render endpoint directly:

- **Pre-render validator** — fails closed on unsupported layouts (e.g.
  unusual channel counts) or phase-risky operations, before any rendering
  starts.
- **Post-render guardrail** (`copilot/render_guardrails.py`) — re-measures
  the rendered result at matched loudness against the source and blocks a
  render that added clipping, collapsed mono bass, or crushed dynamics. The
  iterative Mastering Agent loop (`copilot/mastering_agent.py`) runs this
  guardrail every iteration and folds vocal-presence/artifact deltas into its
  objective score, not just a hard pass/fail gate — see `ml-models.md` for
  why it's still fully rule-based rather than a learned preference model.

## Copilot / LLM layer

`copilot/` hosts the chat agent, mixer-chain generator, mastering agent, and
recommendation explainer. Every one of these has a **deterministic offline
fallback** that runs with no API key and no network call:

- Chat: a 14-intent keyword-scored heuristic (`copilot/router.py`'s
  `heuristic_chat()`), not a shallow if/else chain — it picks the
  highest-scoring intent by keyword-hit count and falls back to generic help
  text if nothing scores above zero.
- Chain generation: a rule-based chain builder.
- Mastering agent: fully rule-based render→critique→adjust loop (see
  `ml-models.md`). It takes `style` (`warm` | `balanced` | `open` | `loud`)
  and `strength` (0-1, default 0.5); Balanced leaves the genre targets
  unchanged and adds no seed stages, so the default request renders exactly
  as before. The result carries `style`, `strength`, `style_summary` and the
  `targets` it mastered toward (`MasteringAgentTargets`). The formulas are
  in `dsp-and-math.md` §8.
- Explanations: a plain-text template.

`llm_config.py` handles provider selection/keys; `decision_hash()` gives every
agent decision a reproducible fingerprint for debugging/audit. Provider calls
run on the dedicated `llm_executor` (`run_llm_blocking`), never the DSP pool;
`/copilot/chat/stream` has an admission cap and, if the provider fails
mid-stream, ends the stream with an error rather than appending heuristic text
after real LLM tokens. The LLM response cache (`llm_provider.py`) is
lock-guarded, keeps each key once, and never stores malformed structured
output.

## DAW bridges, second listener, and autopilot

`khensu_services/daw/` and `khensu_services/copilot/second_listener.py` expose
optional DAW-control and advisory-listening routes under `/daw/*` (all mounted
behind `_PROTECTED`, running blocking I/O on `io_executor` or `llm_executor`):

- **FL Studio bridge (`/daw/fl/*`):** `fl_bridge.py` speaks SysEx v1
  (`F0 7D 4B 01 <type> <seq:2> <part> <parts> <7-bit JSON> F7`, ≤ 256 payload
  bytes per frame, ≤ 127 parts) over two loopMIDI ports (`Khensu to FL`,
  `FL to Khensu`) to `packaging/fl/device_KhensuBridge.py` (v1.1.0; an older
  installed script is refused with the reason).
  - Every request carries the session id `sid`, and a reply counts only when it
    echoes `sid`, `seq` and `cmd`, so a reply cached for an earlier service
    process is never taken for this one.
  - Reads retry up to 3×. A write is never sent twice: a lost reply is asked
    for with `status(seq)`, and when FL has no record of it the call fails.
  - A reply too long for one message is announced as `paged` and fetched with
    `reply.page`, 6000 characters at a time (a VST's 4240 parameters arrive).
  - Volume is in dB: the script steers the fader by FL's own dB reading and
    falls back to `gain = (11^(1.25 n) - 1) / 10` (0.8 = 0 dB, 1.0 = +5.6 dB).
    A parameter set by display text ("-12 dB") is searched the same way and
    fails when the plugin gives no text.
  - Every write has `dry_run`; `batch` runs many writes as one FL undo step.
- **Reaper bridge (`/daw/reaper/*`):** `reaper_bridge.py` talks to Reaper's
  loopback Web Interface (`is_loopback_http_url` enforced) with `dry_run` on
  every write.
- **Optional Gemini second listener (`/daw/second_listener/notes`):** extracts
  at most 30 s of audio (band-limited to 22.05 kHz mono), discloses the exact clip window, and returns
  advisory-only `listening_notes` (never converted into findings or fixes).
  Gated by both the master online switch and opt-in
  `online.audio_second_listener` (default `false`).
- **Screen control (`/daw/screen_control/run`):** the last resort for a plugin
  window without parameters, on Windows (`win32_screen.py`). A plan is clicks,
  drags, keys (no Win or Alt) and screenshots inside one named window; a live
  run needs `confirmed`, `dry_run=false` and a non-empty project backup. Before
  each action the window must be open, unmoved, in front and uncovered at that
  point, and the mouse where the last action left it; otherwise the run stops
  and says why.
  Only windows of a known DAW or its plugin bridge can be driven
  (`_DAW_PROGRAMS`, by the owning program's file name). `confirmed` comes from
  the caller, so it is not what allows a live run: the request's level has to
  be within the Settings ceiling (below).
- **Autopilot (`/daw/autopilot/{levels,default,run}`):**
  `autopilot.py`. The level saved in Settings (`daw.autopilot_level`) is a
  ceiling the service enforces: `/default` can choose a lower level until
  that setting changes, never a higher one, and a run or a screen-control
  plan above it answers 403 (`require_level`). A live write to the DAW
  (`dry_run=false` on the `/daw/fl/*` and `/daw/reaper/*` write routes, a
  `confirmed` autopilot run, a live screen-control plan) needs level 3 or 4
  (`require_live_write`). The saved level is the user's permission: there is
  no second approval in the app (decided 2026-12-18). The MCP write tools
  default to `dry_run=True`. `/levels` reports `ceiling` and `ceiling_name`.
  1. *Suggest* measures `file_path` and returns the steps `/agent/mix` would
     take.
  2. *Auto-render* starts the `/agent/mix` job and returns its `job_id`.
  3. *Write to the DAW* applies validated `daw_writes`, or plans gain staging.
  4. *Full DAW clean-up* adds names, colors and group buses.

  Levels 3-4 return a plan and a `plan_id`; `confirmed` with that id applies
  exactly that plan, once, within 15 minutes, and answers 409 when the mixer
  changed since. `daw/cleanup.py` builds the plans: tracks are grouped by whole
  words ("That Pad" is not a hat), and gain staging trims every track that
  feeds the Master by one amount so it peaks at -6 dBFS, from the meters of a
  project that is playing.

Every route above is also a `khensu-mcp` tool (`khensu_services/mcp_server.py`).

## Updates

`updates/` (`checker.py`, `downloader.py`, `release_notes.py`, `router.py`).

- **Feed.** The releases list of the public repository
  (`api.github.com/repos/KhensuLabs/khensu-mixing/releases`); an override is
  accepted only on that host. Nothing about the user, the machine or a
  session is sent.
- **`GET /updates/check`** never downloads. It answers with the newest
  release's name, version, date, download size, whether the installer has a
  published SHA-256 digest (`download_verifiable`), and `changes`: one entry
  per release newer than the running version (at most 10), each a summary
  and sections of short items made from the release notes by
  `release_notes.summarise` (install instructions, checksums and SBOM lines
  dropped; at most 40 items of 220 characters, ASCII only). Bullets under no
  heading are filed by kind of work (`GROUPS`: New features, UX / UI, ML
  models & analysis, Plug-in & DAW, ...). `scripts/generate_release_notes.py
  <version>` writes a release's notes under the same headings from its
  CHANGELOG section and the commits since the previous version; the public
  repository is a snapshot and has no commit history to read.
- **`POST /updates/download`** starts the download of the version the last
  check reported (409 for any other), `GET /updates/download?version=`
  reports `state`, `downloaded_bytes` and `download_total`, and
  `POST /updates/download/cancel` stops it and removes the partial file. An
  installer without a published digest is refused (`NO_DIGEST`); a finished
  file is kept only when its SHA-256 matches.
- Installing is the desktop app's job, and only on the user's "Install and
  restart" ([frontend.md](frontend.md)).

## Data folder

Everything the service stores (`khensu.db`, `token.txt`, `settings.json`,
caches, jobs) is under `config.data_dir()`: `%APPDATA%\KhensuMixing` on
Windows, or the folder named by `KHENSU_DATA_DIR`. The desktop app honours
the same variable (`AppPaths`), and passes its own value to the engine it
starts. Tests, `scripts/verify_all.ps1 -DataDir/-FreshData`, the self-hosted
job and the screenshot harness all set it, and `tests/conftest.py` refuses to
run against the real profile.

Generated audio (stems, fix renders) goes where Settings > Files says
(`KHENSU_GENERATED_DIR` plus the `files.*` settings; `validate_output_dir`),
by default a Khensu folder outside the song's own folder.

## Corpus data (training-only, not shipped)

`corpus_data/` (git-ignored, see `corpus_data/README.md`) holds the raw audio
used to train the learned models — MUSDB18, SONICS, the full MTG-Jamendo
mirror, and an archive.org-sourced genre/subgenre corpus. None of this ships
with the app; it's a local, reproducible input to the training scripts under
`khensu_services/analysis/learned/` and `scripts/`. The actual runtime
artifacts (`resources/models/*.onnx`, `*.json`, `*.card.md`) are also
git-ignored — they're built locally via the training scripts, not committed.
See `ml-models.md` for the full model list and how to reproduce each one.

## Testing

How to run pytest, ruff and the golden-regression gate is in the README's
"Verify changes" section. Backend-specific notes worth calling out here:
auth is bypassed in tests via FastAPI `dependency_overrides`
(`tests/conftest.py`) rather than any production-code environment check, and
the `analysis/learned/` training scripts aren't exercised in CI since they
need real corpus audio that doesn't exist there (see `ml-models.md`). The
2026-10-10 audit's regression tests pin the conventions on this page:
`test_dsp_math.py` (shared loudness/true-peak/width math),
`test_harmony_and_tuning.py` and `test_meter_harmony_tempo.py` (spelling,
chords, meter, key relations, octave-folded tempo),
`test_service_hardening.py` and `test_service_refactors_p1.py` (status
codes, job helpers, output roots, executors), `test_hf_offline_guard.py`
(the Hugging Face gate), and `test_waveform_symmetry_response.py`.
