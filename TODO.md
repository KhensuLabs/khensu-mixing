# TODO

Open work only (reviewed 2026-12-21). Finished work is in Git history and in [docs/](docs/architecture.md).

Entries that start with an `AUD-` id come from the 2026-12-16 audit ([AUDIT.md](AUDIT.md), which lists only what is still open); the level is severity and the letter is effort (S, M, L). Suggested order: AUDIT.md section 5.

## Roadmap

What is left for each version (app 1.0.9 is the current release; it also carries the work planned as 1.0.10). Adopted 2026-12-18; the aim is to be ahead of it. An item's detail is in the sections below.

| Version | Goal | Left |
|---|---|---|
| **1.0.9** | Ship the December work | Checks to finish after the release: the engine exit of 2026-12-17, live FL Studio and Reaper checks, the "too quiet" hand check |
| **1.0.10** | Data safety and first run (shipped in 1.0.9) | A Touch-mode check of fix automation in a real host |
| **1.1** | macOS, and a signed Windows installer | Apple and Windows certificates, 7 secrets, tests on an Intel and an Apple Silicon Mac |
| **1.2** | A simpler workflow | Export preflight, one Versions strip, one reference slot, results as they arrive, Labs switch |
| **1.3** | Better models (ML-1 to ML-8) | Measurements, new defaults for separation and vocal pitch, MuQ, fadtk, ViSQOL, auraloss |
| **1.4** | Albums, EPs and LPs (ML-9 to ML-16, LIVE-23) | Set scores, song order, singles, lyric files, proof against real albums |
| **1.5** | Production workflow (SK and LIVE items) | Song stages, blind picks that teach the taste profile, vocal take and tuning reports, chain and tempo checks |
| **Later** | Larger ideas | Meter self-test, bounce folder, native first in the whole app, data kept with each song |
| No version | Outside validation | Listener study (30-50 people, no ratings yet), section marking, Dolby comparison, ARA and other DAW checks |

## Fix

- [ ] **Engine exit of 2026-12-17 (1.0.9):** the engine process ended 8.5 minutes into a deep analysis on a machine short of memory (2.5 GB free, disk queue 20). It wrote no output, no Python fault and no hang report, and Windows logged no crash, so something ended it from outside or it exited by itself. The capture now records the exit code: read it if this happens again.
- [ ] **[AUD-FALSE-001](AUDIT.md#aud-false-001) (High, M):** Left: one hand check in a normal run, since a diagnostics run never learns: fix a "too quiet" finding and see that Copilot > Taste profile does not move.
- [ ] **[AUD-SEC-001](AUDIT.md#aud-sec-001) (Medium, S):** Left: confirm the digest check and the update panel (in the code since `04972303`) with a real release. The signature check waits on "Windows installer signing".
- [ ] **[AUD-PLUG-001](AUDIT.md#aud-plug-001) (Medium, M):** Left: record and release fix automation in Touch mode in a real host, with "Timeline automation" below.
- [ ] **[AUD-UX-002](AUDIT.md#aud-ux-002) (High, M):** Left: see in the app that a finding the fix check still raises reopens its issue (proven by unit tests only).
- [ ] **[AUD-SEC-002](AUDIT.md#aud-sec-002) (Medium, S):** Left: a green `installer-smoke` step, which tests that the installer refuses to run while a DAW holds the plug-in.
- [ ] **[AUD-DB-004](AUDIT.md#aud-db-004) (Low, S):** Local-time timestamps and missing foreign keys against what the schema says.
- [ ] **[AUD-CODE-002](AUDIT.md#aud-code-002) (Low, M):** Sixteen source files over 1,000 lines; split only while fixing the defects in them.

## CI

- [ ] **[AUD-CI-001](AUDIT.md#aud-ci-001) (Medium, S):** the release gate is the self-hosted verify (decided 2026-12-18): a release needs a green run on its own commit. GitHub-hosted runs on the private repository stay blocked by the billing hold and gate nothing; the public mirror's Nightly covers published snapshots only.
- [ ] **[AUD-CI-003](AUDIT.md#aud-ci-003) (Low, S):** the macOS jobs read two sets of secret names (settle them with "macOS release").
- [ ] **Self-hosted verify:** the 2026-12-16 scheduled run failed five steps. Recheck each on the next run:
  - the profile: confirm that a full self-hosted run leaves `%APPDATA%\KhensuMixing` unchanged, as `pytest` and `verify_all.ps1 -Fast` did on 2026-12-17 ([AUD-DB-001](AUDIT.md#aud-db-001)).
  - `app-loop`: the app exited without writing `analysis-gate-log.txt`. A clean profile also exits 1 because stem separation has no Demucs model there.
  - `pytest`: the two `/embeddings/sections` cases that timed out on 2026-12-16 passed locally twice on 2026-12-17; see whether they pass on the runner.
  - `debug-capture`: assertions or leak reports in `KhensuTests` and `KhensuPluginTests`.
  - `bad-files`: passed its 38-minute deadline.
  - `installer-smoke`: the runner's app and plugin are stamped 1.0.2 while `Version.h` says 1.0.8.

## Improve

Redesigns and product ideas from [AUDIT.md](AUDIT.md#4-improvements-and-overhauls); the level is impact, not severity.

- [ ] **[AUD-UX-005](AUDIT.md#aud-ux-005) (High, M):** Export: a preflight that says what will be written and whether it is ready.
- [ ] **[AUD-UX-001](AUDIT.md#aud-ux-001) (High, L):** Import: the drop is the session; results fill in as they arrive; no blocking overlay.
- [ ] **[AUD-IDEA-001](AUDIT.md#aud-idea-001) (High, M):** Ship the proven core by default; everything unvalidated behind a Labs switch.
- [ ] **[AUD-IDEA-002](AUDIT.md#aud-idea-002) (High, M):** A built-in self-test that proves the meters on the user's machine.
- [ ] **[AUD-IDEA-003](AUDIT.md#aud-idea-003) (High, L):** A bounce folder: each new bounce becomes a version and shows what changed.
- [ ] **[AUD-IDEA-004](AUDIT.md#aud-idea-004) (High, L):** Native first: the core loop works without the Python engine.
- [ ] **[AUD-UX-003](AUDIT.md#aud-ux-003) (Medium, M):** Compare versions: one Versions strip instead of five places.
- [ ] **[AUD-UX-004](AUDIT.md#aud-ux-004) (Medium, M):** Match a reference: one reference slot and one Match card.
- [ ] **[AUD-UX-006](AUDIT.md#aud-ux-006) (Medium, S):** Left: check the plug-in's status chip (standalone, connected, disconnected) in FL Studio and Reaper.
- [ ] **[AUD-IDEA-005](AUDIT.md#aud-idea-005) (Medium, L):** Keep each song's versions, renders and findings in a folder with the song.

## AI/ML Model

Planned 2026-12-18; nothing in this section is built unless an item says so. Every model here is opt-in and downloaded on request with a pinned hash. Non-commercial weights are never bundled or made the default for other users. A new default needs a measurement first, and the result goes in [docs/ml-models.md](docs/ml-models.md).

### Models to add or switch

Local copies (2026-12-18, this workstation only): the files for these items are in the app's models folder, `%APPDATA%/KhensuMixing/models/library`. `library.json` beside it lists each model's item, path, size and SHA-256. The app does not read that list yet; only the three pinned RoFormers (vocals, 4-stem, dereverb) are where the code looks (`models/roformer`), and each passes its hash check. None has been run on a song yet. The music-trained CLAP file matches its pin but still has to be read from this folder. Every other file needs a pin, its settings in code and a licence check. Still missing:

- ML-1: the MUSDB18 test clips, to compare the pinned 4-stem and dereverb models with the copied 6-stem BS-RoFormer and Mel-Band dereverb.
- ML-2: sung recordings with known pitch to test on.

- [ ] **ML-1 RoFormer separation, replacing htdemucs:** Mel-Band RoFormer (vocals), BS-RoFormer (4-stem) and BS-RoFormer dereverb are in the code on the Demucs stack's PyTorch, pinned and fetched on first use; Demucs is still the default, and the app has not been built and checked with them. Left:
  - compare quality and run time with htdemucs on the MUSDB18 7-second clips and on whole songs, on the CPU and through DirectML (ONNX);
  - try a 6-stem model (guitar and piano as their own stems), and karaoke, de-bleed and denoise models;
  - make the winner the default and keep Demucs as the fallback; say in the result which model made the stems;
  - listen to Remove Reverb (Vocal > Edit) on real room recordings.
- [ ] **ML-2 FCPE (MIT) or RMVPE (Apache-2.0 code) for vocal pitch:** today's `vocal_pitch.onnx` is CREPE-tiny. Measure all three on dry, reverberant and breathy vocals with known pitch, export the winner to ONNX behind `vocal_pitch.track`, and re-check every tuning threshold against it before switching.
- [ ] **ML-3 MuQ and CLAP embeddings:** Similar References already says how close a mix is to the reference set, using LAION's general checkpoint. Left: compare it with the music-trained checkpoint (pinned as `CLAP_MUSIC_WEIGHTS`; within noise for genre in GEN-2, never measured for similarity) and with MuQ (code MIT, weights CC BY-NC 4.0). A switch means rebuilding the genre, mood and AI probes and the CLAP index, because their numbers belong to one checkpoint. The same vectors feed ML-7, ML-10 and ML-11.
- [ ] **ML-4 auraloss (Apache-2.0), tests only:** multi-resolution STFT distance as a render regression check beside the golden fingerprints. Needs short reference renders stored with the tests.
- [ ] **ML-5 ViSQOL (Apache-2.0):** a listening-quality score for codec previews, restoration and stem clean-up. Try the pure-Python port (`visqol-python`, also Apache-2.0) in audio mode at 48 kHz. Starting bands to confirm by ear: 4.5 and up transparent, 4.0 to 4.5 slight loss, under 4.0 audible damage.
- [ ] **ML-7 fadtk (MIT) for projects, albums, EPs and LPs:** Frechet audio distance between the set and the user's own approved masters or references, and between each song and the rest of the set. Use many short windows per song as samples, because a set of 4 to 20 songs is too small to measure song by song, and show the uncertainty. Compare versions with it; never gate on it.
- [ ] **ML-8 Use models already on the computer:** let Settings > Components point at a local model folder and accept a file whose SHA-256 matches the pin, instead of downloading it again.

### Albums, EPs and LPs: scores, order and singles

Built on what exists: projects and the project board, album consistency (loudness window, tone, width), the normalisation preview, the album master, hooks, memorability and mood.

- [ ] **ML-9 A set is one drop:** create an EP, LP or album, or drop a folder or several files on Intake and choose "one project" or "separate songs". Show each song's state (draft, mix, master, done), next step and optional due date, and group duplicate or alternate versions under one song.
- [ ] **ML-10 Set scores:** four scores with the numbers behind them, never one unexplained grade:
  - **Mix:** each song's readiness, and which songs hold the set back.
  - **Master:** loudness on the loudest passage, true peak, density, tone and width against the set, including one shared tone correction when every song leans the same way.
  - **Energy:** the curve over the running order, with flat runs and clustered peaks marked.
  - **Mood:** the valence and arousal path, and songs that sit apart (ML-3, ML-7). Mood is a coarse estimate (valence comes from major or minor alone), so let the user correct a song's mood and energy.
- [ ] **ML-11 Song order:** score the current order, then suggest up to three others with a reason for each move.
  - Inputs: opener strength and time to the first hook, energy and mood path, loudness and tone jumps at each seam, key and tempo of neighbours, similar songs side by side, the closer, total length and vinyl or CD sides.
  - Styles the user picks: front-loaded, build and release, story, or concert-style groups of 3 or 4 songs with longer gaps between groups. Weights are visible and adjustable.
  - Songs can be locked to a position. A transition player plays the last 15 and first 15 seconds of each seam with the planned gap or crossfade. Nothing moves until the user accepts, and Undo restores the old order.
  - Advice, not rules: follow the framework in [docs/dsp-and-math.md](docs/dsp-and-math.md#album-ep-and-lp-order-guidance-not-rules). The current order is never marked wrong, an unusual order is not a finding and lowers no score, and "keep your order" is always one of the answers. The user can switch off any input or the whole feature.
  - Learned ordering (["Automatic Album Sequencing"](https://arxiv.org/abs/2411.07772)) is a later comparison; check its licence first.
- [ ] **ML-12 Singles:** suggest which songs to release first, in what order and how many.
  - Rank by readiness, hook strength and how soon it arrives, memorability, how well the song represents the set, a clean version, and contrast with the single before it.
  - Starting count, to be tuned: 1 for an EP of up to 6 songs, 2 for 7 to 10, 3 for longer sets, and never more than about a third of the set. Suggest spacing and show the date each master has to be ready.
  - Call it a musical and technical fit. It does not predict streams.
- [ ] **ML-13 Prove the order and singles advice:** hide the order of released albums and compare the suggestions with the real order, random orders and a simple "loudest first" rule; then a blind listening test of suggested against current order. Until it beats both, label it "Suggestion" and keep it behind the Labs switch (AUD-IDEA-001).

### Lyric files (optional)

- [ ] **ML-14 Add lyrics beside a song:** drop or choose `.txt`, `.lrc`, `.srt` or `.vtt` with the audio, matched by file name with a manual picker, and read lyrics already in the file's tags. Never required. The Intake hint says: "Optional, recommended: with your lyrics, Khensu checks the real words instead of guessing them from the vocal."
- [ ] **ML-15 Use them:** timed files give line times directly; for plain text, match the written words to the transcription first, then test a forced aligner (check its licence and size). Show where the sheet and the vocal differ and let the user choose; never edit the user's file. Improves:
  - word intelligibility, missing or swallowed words, and take comparison;
  - explicit words for a clean version;
  - open gaps between lines for effects and ad-libs;
  - theme and mood for ML-10 to ML-12.
- [ ] **ML-16 Lyric privacy and limits:** lyrics stay on the computer, out of logs and reports. A cloud chat or listener gets them only when the user includes them. Word times can be off by up to half a second, so they never place an audio cut.

### Skill overhaul

From a review of the mixing, mastering, tuning, FL Studio, release and album skills on this workstation (2026-12-18). These are working rules, not proof: a threshold enters the app only with corpus numbers behind it.

- [ ] **SK-1 Song stages with gates:** one tracker per song: song map, clean-up, gain staging, comping, repair, tuning, alignment, rides, low end, mix, mix check, loudness, master, translation, clean version, deliverables. Each has a measured pass or fail, "does not apply", and the next step; the choices of taste (mix direction, master) end in a blind pick. It feeds ML-9.
- [ ] **SK-2 Hear only what changed:** a delta button for every process in a chain, time-aligned and level-matched, not just for the whole render.
- [ ] **SK-3 Find who owns a band before cutting it:** with stems loaded, name the stem that carries most of a problem band, and send the fix there instead of to the master.
- [ ] **SK-4 The right tool for the problem:** one table the fix engine and Copilot share: a constant tone problem gets static EQ, a resonance that comes and goes gets a dynamic band, many moving ones a resonance suppressor, sibilance a de-esser, one swinging region multiband. Say why the others were not chosen.
- [ ] **SK-5 Make room for the vocal only on request:** carving is offered, never automatic. Keep it only if the vocal gains 1 to 3 dB of clarity (2 to 5 kHz), the beat loses under 1 dB and the instrumental still sounds full alone; check phase before ducking.
- [ ] **SK-6 Staged loudness:** spread peak control over several small steps (1 to 3 dB each) before the limiter, never clip the lead vocal, show PLR after each step, and flag an 8 to 16 kHz rise over 1 dB as possible aliasing.
- [ ] **SK-7 Reverb and delay check:** low-mid build-up (150 to 500 Hz) added by the returns, tempo-based pre-delay and decay, and reverb ducked under the lead.
- [ ] **SK-8 Ear-candy planner:** suggest effects, throws and fills only in gaps between sung lines (needs ML-15), with a limit on how many, and remember which kinds the user keeps or rejects.
- [ ] **SK-9 Measure what a processor really did:** gain reduction, width and tone from its input and output, not from its settings. One bus compressor in the notes took about 6.8 dB at a threshold of 0.
- [ ] **SK-10 Release package check:** master, instrumental, TV, a cappella, clean, stems and 15/30/60-second clips cut from just before the hook, all with the same start and length, plus one metadata sheet (credits, ISRC, key, tempo, explicit flag, AI involvement) and lyrics for streaming.
- [ ] **SK-11 Atmos preparation:** check a stem set before Dolby work: stems sum to the master in time and polarity, no limiter left on, returns separate, no silent stems; suggest beds and objects. Deliver at -18 LKFS or lower, -1 dBTP or lower, and within 50 ms of the stereo length.
- [ ] **SK-12 Vocal repair limits:** repair only problems marked before processing, start low, and reject a step that lowers any sung frame by more than 3 dB or moves a band it was not aimed at by more than 1 dB. De-clipping removes flat tops, not the sound of an overloaded recording: say "record again".

## Live music production review and overhaul

From a read-only review of the owner's production folder, its knowledge base, tools, FL Studio song notes and Gemini listening reviews (2026-12-18). Only what applies to any user's music is listed; songs, lyrics and release dates stay private. Numbers are one producer's working rules until tested on more music.

### How decisions are made

- [ ] **LIVE-1 One change at a time:** snapshot, change, render, level-matched measurement, second opinion, then keep or undo. Rounds that changed many things at once usually lost. Let Autopilot and "Fix all safe" split a plan into steps that can each be kept or undone, and move EQ by about half of a measured gap first.
- [ ] **LIVE-2 Blind picks that teach the taste profile:** compare 2 or 3 versions at matched loudness with names, numbers and notes hidden until the pick; ask for a short reason; on a near tie offer a blend. Save it in a decisions log per song and use it as the profile's strongest evidence.
- [ ] **LIVE-3 Who wins a disagreement:** the user's ears, then measurements, then model opinions, then book rules. Show the order in Copilot, and never let a model's comment alone create or close a finding.
- [ ] **LIVE-4 Fair use of AI listeners:** in the notes the model favoured a file's position over its sound, and once answered without having decoded the audio. Ask twice with the order swapped, do not say what changed, keep only points both runs make, check each against a measurement, and prove the clip was heard (ask for something only the audio shows). Never ask it about width, true peak, exact loudness or the top octave.
- [ ] **LIVE-5 Know when two renders are "the same":** free-running synths, sampled instruments and reverbs change a render by about 1 dB each time. Compare stems in pairs and answer "identical", "same level", "changed" or "only in one version", with a noise floor per stem, instead of reporting random change as an edit.

### Mix and low end

- [ ] **LIVE-6 Low-end rule per song:** ask or suggest who owns the sub (the bass or 808 with a high-passed kick, or a full kick over a ducked bass), save it with the song and judge kick and bass findings against it.
- [ ] **LIVE-7 Kick and bass timing:** `drum_analyzer` picks onsets on a 512-sample grid (about 11 ms). The toolkit's walk-back method was up to 19.5 ms wrong, while the first threshold crossing or a 2 to 6 kHz click band had a median error of 0.3 ms and a worst of 4.1 ms. Test the app's times on known signals before any timing or phase advice relies on them. Order of work: tune, then timing and polarity (only for a gain of 1 dB or more), then ducking.
- [ ] **LIVE-8 Lead vocal margin:** measure the lead against the other vocal layers in the centre channel (150 Hz to 5 kHz). Narrowing the doubles hid 0.9 to 1.4 dB of lead at unchanged loudness, so "the lead got quieter" can mean masking, not level.
- [ ] **LIVE-9 Balance by section:** measure each stem against the lead per section, not once per song or from faders. Starting points in the notes: doubles about 16 LU under the lead, backing vocals about 19, transition effects 8 to 14. Let the user set their own.
- [ ] **LIVE-10 Name the real cause of phone loss:** `translation_analyzer` reports new collisions per device, not how much level is lost or why. Add the loss in LU and split it into sub, missing bass harmonics, low mids and top end. In the notes the sub was blamed when bright top end and a mid dip were the cause.
- [ ] **LIVE-11 Low-mid build-up when a part is added:** flag a 250 to 400 Hz rise between versions and name the new stem.
- [ ] **LIVE-12 Missing sub or long decay:** a low sub level and a "booming" 808 can both be true. Measure decay and level separately and tighten the decay before adding level.

### Energy, drops and arrangement

- [ ] **LIVE-13 Drop report:** loudness lift over 3 seconds, crest on the downbeat, depth of the silence before it, kick and bass overlap on the hit, and contrast between sections. A rebuild measured within 2 dB by band still felt flat because every section sat at the same level.
- [ ] **LIVE-14 Transition suggestions that follow taste:** for example soft tonal risers, sub drops, wide pads and chops of the singer's own voice against crashes, booms and hat rolls. Learn it from picks (LIVE-2); do not hard-code it. Never cut a chop in the middle of a word or place a layer on top of a sung line.

### Vocals

- [ ] **LIVE-15 Recording check before comping:** peak level (aim for -10 to -6 dBFS), clipped samples, 50/60 Hz hum and its harmonics, headphone bleed, sample rate and bit depth, for every take. Offer a 10-second loudest-line and silence test before a session. In one session every usable take had clipped, which no repair fully fixed.
- [ ] **LIVE-16 Take index:** a table of takes by lyric line with missing or swallowed words (ML-15), clipping and level, joins placed only where both takes are quiet, and no take used twice on one line of a stack.
- [ ] **LIVE-17 Tuning report:** label a vocal natural, polished, over-tuned, out of key or stylised, with the evidence: share of dead-flat notes, transition time, vibrato kept, flips between two notes. Save the tuning style per song, aim at that style, and list clearly wrong notes with bar and time.
- [ ] **LIVE-18 Whose voice is it:** sort vocals into own recordings, generated guides and unknown, and warn when a guide vocal or reference stem is still audible in a mix, a comp or a release package. The user confirms the label; a file name is only a hint.

### Session and chain health

- [ ] **LIVE-19 Chain order and routing check (FL Studio and Reaper bridges):** flag a limiter before EQ or tuning, reverb or delay in front of tuning, tape on a reverb return, the same colour plug-in stacked on track and bus, a channel that skips its bus, and guide tracks that reach the master. All of these were found in real projects. Read only; a fix goes through the normal plan and confirm steps.
- [ ] **LIVE-20 Tempo and grid check:** compare the project tempo with the audio's over the whole song. One project was 1 BPM off and drifted a bar; another's generated stems ran from 101.0 to 102.2 BPM. Report the first downbeat, steady drift and late parts, and offer a tempo map.
- [ ] **LIVE-21 FL Studio bridge limits:** no renaming over the live link (it froze FL once), read every write back after a pause, one client at a time, a time limit on each call and no automatic retry of a write. Say what the link cannot see, such as some limiter and imager switches. Read arrangement data from a copy of the project file and never write one.
- [ ] **LIVE-22 Rebuild from stems:** stems to tempo, key, a draft MIDI part per stem and a level target per section, with the original muted as a reference and a report of how far the rebuild is from it by band and section.

### Finishing an album

- [ ] **LIVE-23 One album reference song:** compare every song with the approved one and with the set, not with its neighbour, and re-check the first songs after the last is done, because a set drifts. In the notes eight drafts shared one bright, scooped tone, so one shared correction came before the per-song fixes.
- [ ] **LIVE-24 Suggest less processing:** warn when a version adds density or upper-mid edge without gaining anything measured, and offer 0.5 to 1 dB less limiting. Listening reviews kept naming this after loudness pushes.
- [ ] **LIVE-25 Version clean-up:** list old renders by size and by what still uses them, keep approved versions and everything a project references, and move the rest to the Recycle Bin with a list, only after the user confirms.

## Platform and release

- [ ] **macOS release:** get Apple Developer ID Application and Installer certificates, add the 7 signing/notary GitHub Actions secrets, run `release-macos.yml`, and check the signed `.pkg`/`.dmg` on an Intel and an Apple Silicon Mac (steps in [docs/architecture.md](docs/architecture.md#macos-universal-packaging-intel--apple-silicon)).
- [ ] **Windows installer signing:** get a code-signing certificate and signtool, then check a signed installer and its plug-ins.

## DAW and plugin checks

- [ ] **FL Studio 2026.2 bridge:** create the `Khensu to FL` and `FL to Khensu` loopMIDI ports and turn the script (v1.1.0, installed on this workstation) on for them in FL's MIDI settings. Check that:
  - a track set to -6, 0 and +3 dB reads that in FL;
  - a third-party plugin's full parameter list arrives;
  - setting a parameter by display text works in a native and a VST3 plugin (FL has to update the text at once);
  - levels 3 and 4 plan while playing, and one Undo reverts the applied plan.
- [ ] **Reaper bridge:** check the `reaper_*` commands against a live Web Interface.
- [ ] **Screen control:** try it on a third-party plugin window docked in a DAW, and on a scaled second monitor.
- [ ] **Hosted plugin state:** in a DAW that saves from a background thread, change a hosted plugin's settings, save and reopen the project.
- [ ] **ARA:** check playback and rendering, source removal during analysis, several instances, and capture in a working ARA host. Nuendo 15 did not finish its license/plugin scan on this workstation.
- [ ] **Mix Hub:** check CLAP and ARA2 instances sharing frames and Unmask requests, and behavior in bridged or sandboxed hosts.
- [ ] **Timeline automation:** record fix automation in Write, Touch and Latch modes in Reaper and a second DAW, then check playback, seek, loop and stop/restart.

## Research and external checks

- [ ] **Listener study:** collect ratings from 30-50 listeners for Hooks, Memorability, Heaviness and time-based Emotional Arc, then score them with `scripts/listener_study.py`. No ratings have been collected; synthetic scores are not results.
- [ ] **Section evaluation:** mark boundaries for about 20 songs and score them with `scripts/eval_sections.py`.
- [ ] **Spatial audio evaluation:** render the prepared 2.0 and binaural cases through Nuendo's Dolby renderer, then compare them with `scripts/eval_immersive.py`.
- [ ] **Listening room:** check synchronized playback with a second physical device.
- [ ] **Hosted reference profiles:** choose an HTTPS host (GitHub Pages returns 404 for this private repository), publish reviewed profiles, and check browse and fetch in the app.
