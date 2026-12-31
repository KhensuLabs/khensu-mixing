# Khensu Mixing audit: open items

Audit of commit `e4c1598e` (service 0.2.114, app 1.0.8) on 2026-12-16, trimmed on 2026-12-21 to what is still open. Fixed and closed findings are in Git history (`04972303` and later) and in `CHANGELOG.md`; their IDs (`AUD-*`) still appear in code comments, where each comment says what it is for.

Paths are relative to the repo root; `<config>` is `%APPDATA%/KhensuMixing`. Every entry here is also a line in `TODO.md`.

## 1. Where things stand

The measuring core is sound: loudness, gating, true peak, tempo, key, tuning and mono compatibility matched known signals on 2026-12-16, every service route except `GET /health` needs the token, and the plug-in's audio callback is well guarded. All 34 defects of the audit have a fix in the code. What is left is:

1. **Checks that need a real run:** a normal-profile run for the taste profile, a full self-hosted verify, a Touch-mode recording in a real host, a real release for the update digest check, a green `installer-smoke` step.
2. **Four small defects and decisions:** timestamps and foreign keys (AUD-DB-004), the macOS secret names (AUD-CI-003), the installer signature (AUD-SEC-001), large files (AUD-CODE-002).
3. **The redesigns and product ideas** in section 4, none started except the fix result card and the plug-in status chip.

## 2. Not covered

What the audit could not exercise, and why. Each is a gap, not a finding.

- **A DAW or a plug-in host:** live DAW control, screen control, the plug-in inside a host, ARA and pluginval were not driven (a running DAW was not to be controlled). FL Studio and Reaper bridges were read only.
- **Installer, silent upgrade and uninstall:** they would change the real install state; the `installer-smoke` step is the check.
- **macOS:** no Mac.
- **Online features:** cloud copilot, AcoustID, model downloads, Gemini listener, reference index, listening room; nothing was to be sent to outside services.
- **Real songs:** only generated signals and the app's demo song, so musical judgement (hooks, sections, genre fit) is out of scope. Accuracy of the learned and open-research analyzers (hook, memorability, heaviness, emotional arc, section, spatial) has no ground truth here.
- **Screens and windows the harness cannot reach:** window sizes other than 1440 x 900 (the harness now takes `--window-size`, but it was not re-run at 1024 x 640 and 2560 x 1440), OS scaling, a second monitor, the Copilot tabs Client feedback, Mastering, Auto-mix, Generated chain and Hosted plugins, Settings below the captured area, and most dialogs (command palette, ABX trial, chain reasoning, model download, reference ritual, album master, macro mapping, docked panels).
- **Dashboard cards not captured by the harness:** arrangement, benchmark, chords, depth ladder, drum pattern, genre fit, hook, memorability, mix craft, performance, recreate sound, reference compare, section contrast, translation, tuning reference, vocal info, waveform editor and others; their analyzers ran in pytest only.
- **Upgrade from an old database on disk** (migrations 001 to 017 run in the test suites only).
- **Other runs:** Debug build with `OutputDebugString` capture, soak and stress scripts, long files, large multitrack sessions, GPU use, engine memory peak during a deep pass, licences, notices and the SBOM.

## 3. Open defects and checks

<a id="aud-false-001"></a>
### AUD-FALSE-001: Fixing "too quiet" findings moved every later loudness target louder
- Severity: High
- Status: Fixed and unit-tested (`04972303`): a fix no longer teaches the taste profile, and a shifted window is named as one. **Open:** one hand check in a normal run.
- Why a check is needed: a diagnostics run never learns, so the harness cannot show it. The real profile held `recommendation_prefs.pref_lufs_offset = 4.0` (the clamp) from 20 accepted `lufs_too_quiet` fixes on 2026-11-12 to 2026-11-16, probably from automated runs against the real profile (AUD-DB-001).
- Done when: in a normal run, fixing a "too quiet" finding leaves Copilot > Taste profile unchanged. Decide whether the stored +4 LU offset on this workstation is reset.

<a id="aud-db-001"></a>
### AUD-DB-001: Tests, `verify_all.ps1`, the self-hosted job and the screenshot harness wrote to the real user profile
- Severity: High
- Status: Fixed (`KHENSU_DATA_DIR`, honoured by `AppPaths`, `config_dir()` and the plug-in); confirmed 2026-12-17 for a full pytest run and `verify_all.ps1 -Fast` (the real profile's 33,435 files kept their sizes and times). **Open:** the same check for a full self-hosted run.
- Done when: a full self-hosted run leaves `<config>` byte-for-byte unchanged (a file listing with hashes before and after).

<a id="aud-db-004"></a>
### AUD-DB-004: Timestamps and foreign keys do not match what the schema says
- Severity: Low
- Status: Open (confirmed by reading and in the data)
- Where: migrations under `storage/schema/` (the comment says `created_at` is UTC `...Z`); rows hold local time with an offset (`2026-11-12T21:51:13.518-05:00`); `render_versions`, `render_branches`, `session_comments`, `project_tracks.session_id` and `provenance_events` have no foreign key to `sessions`.
- What happens: nothing today (0 orphans apart from test rows, `integrity_check` ok). Sorting by text across a daylight-saving change or a travel day can misorder sessions, and cleanliness depends on `deleteSession` listing every table by hand.
- Fix: write UTC everywhere (convert on read), and add the foreign keys with `ON DELETE CASCADE` in one migration.
- Effort: S
- Done when: a migration test asserts every `session_id` column has a foreign key and new rows end in `Z`.

<a id="aud-plug-001"></a>
### AUD-PLUG-001: Fix automation reached the host from the audio callback
- Severity: Medium
- Status: Fixed 2026-12-18 (`GestureMailbox`; `CopilotFixAutomationTest.cpp` checks that the audio thread makes no host call). **Open:** the effect in a real host.
- Done when: fix automation is recorded and released in Write, Touch and Latch modes in Reaper and a second DAW, and playback, seek, loop and stop/restart behave (also "Timeline automation" in `TODO.md`).

<a id="aud-sec-001"></a>
### AUD-SEC-001: A downloaded update is installed silently when the app closes, with no signature check
- Severity: Medium
- Status: Partly fixed. The digest is required and the app shows an update panel instead of installing on every close (`04972303`). **Open:** a check with a real release, and the signature.
- Where: `local-services/khensu_services/updates/downloader.py`, `updates/checker.py` (`updates.releases_url` may be any https URL), `desktop-app/Source/UpdateInstaller.cpp` (`/VERYSILENT /SUPPRESSMSGBOXES`).
- What is left: trust rests on the GitHub account and TLS, and nothing verifies a publisher signature before running the installer, because the installer is not signed yet.
- Fix: once the certificate exists ("Windows installer signing"), verify the Authenticode signer before `setPending` and before launch.
- Done when: a real release's digest check is seen in the app, and `update_installer` refuses an unsigned or wrongly signed file.

<a id="aud-sec-002"></a>
### AUD-SEC-002: A silent update while a DAW has the plug-in loaded could leave the app and the plug-in on different versions
- Severity: Medium
- Status: Fixed 2026-12-18 (the app asks for the DAW to be closed; the installer installs nothing while a plug-in binary is in use). **Open:** a green `installer-smoke` step, which runs the installer with the VST3 held open. The runner's app and plug-in are still stamped 1.0.2.
- Done when: `installer-smoke` is green on the self-hosted runner.

<a id="aud-code-002"></a>
### AUD-CODE-002: Sixteen files are over 1,000 lines
- Severity: Low
- Status: Open
- Where: `shared-core/src/session/SessionManager.cpp` (1,334), `desktop-app/Source/ui/SessionIntake/IntakeScreen.cpp` (1,280), `ui/Copilot/MixerChainPanel.cpp` (1,277), `ui/shared/KhensuLookAndFeel.cpp` (1,245), `ui/shared/IssueQueuePanel.cpp` (1,225), `ui/Copilot/ChatConsolePanel.cpp` (1,213), `plugin-copilot/Source/PluginEditor.cpp` (1,212), `ui/shared/HeroSpectrumView.cpp` (1,179), `shared-core/src/ipc/HttpServiceBridge_Analysis.cpp` (1,151), `shared-core/src/dsp/ExtendedChainStages.cpp` (1,145), `plugin-copilot/Source/PluginProcessor.h` (1,144), `ui/Dashboard/DashboardScreen_Layout.cpp` (1,115); `local-services/khensu_services/analysis/models.py` (1,334), `analysis/reference_scan.py` (1,230), `copilot/llm_provider.py` (1,147), `analysis/router_audio.py` (1,082). Counts of 2026-12-16.
- Fix: split only where a defect is being fixed anyway: the Intake drop worker out of `IntakeScreen.cpp`, the start route's pre-work out of `router_audio.py`, session delete and backup out of `SessionManager.cpp`.
- Effort: M, opportunistic

<a id="aud-ci-001"></a>
### AUD-CI-001: Nothing green covers current work on the private repository
- Severity: Medium
- Status: Decided 2026-12-18: the self-hosted verify is the release gate. It passed on `main` on 2026-12-17 (`26f75474`). GitHub-hosted runs on the private repository are blocked by the billing hold (`self-hosted.yml:3-4`, since 2026-07-24) and gate nothing; the public mirror's Nightly runs on the last published snapshot only. **Open:** a green self-hosted run on the 1.0.9 commit.
- Done when: the self-hosted verify has passed five times in a row on current commits and a failing commit turns it red.

<a id="aud-ci-003"></a>
### AUD-CI-003: The macOS jobs read two different sets of secret names
- Severity: Low
- Status: Open. `.github/workflows/ci.yml` reads `KHENSU_MACOS_CODESIGN_IDENTITY` and `KHENSU_APPLE_*`; `release-macos.yml` reads `MACOS_*` and `APPLE_*`. When the certificates arrive, one of the two will not find its secrets.
- Fix: one set of names. Settle it with "macOS release" in `TODO.md`.
- Done when: both workflows reference the same secrets.

<a id="aud-ux-002"></a>
### AUD-UX-002: The result card for a fix
- Status: Built 2026-12-17 (before, after, target, side effects, processing, file, Hear A/B, Undo; in ten launches the After value equalled a new measurement of the render). **Open:** a finding the fix check still raises reopens its issue; that half is proven by unit tests, not yet seen in the app.

## 4. Improvements and overhauls

These are not defects. 4.1 walks the journeys as a first-time user and as a working engineer; 4.2 is product direction. Entries use Impact instead of Severity. Screenshots cited in the audit were kept in its scratchpad, not in the repo.

### 4.1 The journeys

<a id="aud-ux-001"></a>
### AUD-UX-001: Import a song and understand the result: make the drop the session, and show results as they arrive
- Impact: High
- Status: Open
- Where: `desktop-app/Source/ui/SessionIntake/IntakeScreen.cpp` (drop, confirm genre, Create Session); `desktop-app/Source/ui/shared/AnalysisPendingOverlay.*`; `desktop-app/Source/ui/Dashboard/DashboardScreen*.cpp`.
- What happens: a first-time user drops a file, waits about 24 s for "Create Session" to enable, is asked to confirm a genre they may not know, presses Create Session, then waits again behind a full-screen overlay (4.5 to 100 s on 2026-12-16; shorter since AUD-PERF-001 and AUD-FEAT-001) before seeing anything. The instant loudness tiles were still "..." at that moment. The result page then offers a score, a chart, five tiles, top findings, a timeline and about sixty cards. A working engineer re-importing a new bounce gets a second session each time: one song appeared up to nine times in the real database.
- Cause: Intake was built as a form in front of the analysis; the overlay was added to stop half-filled screens being read as final.
- Fix (redesign): the drop creates and opens the session at once. Remove the Create Session step and the blocking overlay; the genre becomes a chip on the result that can be changed later ("Judged as Synthpop - change"), and findings that depend on the genre wait for it rather than everything waiting. Cards fill in by group with their own progress. Dropping a file whose name or fingerprint matches an open song offers "Add as a new version of <song>". Merge Intake's trend and recurring-issue panels into a Home view; keep Intake's advanced options behind "Advanced".
  ```
  +--------------------------------------------------------------+
  | demo-song.wav   3:44  44.1 kHz  24-bit      [Reference: none]|
  | Judged as: Synthpop (72 %)  [change]   Target: Streaming     |
  +--------------------------------------------------------------+
  | -14.4 LUFS   -0.6 dBTP   LRA 6.0   Crest 14.3   Width 17 %   |  <- native, under 2 s
  +--------------------------------------------------------------+
  | What to do first                          checking 3 of 7... |
  |  1  True peak 0.4 dB over the ceiling        [Fix] [Why]     |
  |  ...deeper checks appear here as they finish                 |
  +--------------------------------------------------------------+
  | Tone  |  Loudness  |  Stereo  |  Stems (on demand)  |  More  |
  +--------------------------------------------------------------+
  ```
- Effort: L. Builds on the engine staying responsive (done) and separation on demand (done).
- Done when: on a warm engine the five native numbers are on screen within 2 s of a drop with no click, and no full-screen overlay appears in the app loop.

<a id="aud-ux-003"></a>
### AUD-UX-003: Compare versions: one Versions strip instead of five places
- Impact: Medium
- Status: Open
- Where: top bar (`Version`, `Open`, `Fix check`, `A`, `B`, delta, `Blind`); transport (`Undo`, `Redo`, "Start from current version"); Analysis header (`Compare`, `Snapshots`, `Timeline (5)`); Mix / Master > Versions tab (`RenderTreePanel`, `SnapshotHistoryPanel`, `AbPins`).
- What happens: version state is spread over the top bar, the transport, the Analysis header and a tab. The words differ (version, snapshot, render, A/B, pin). A first-time user cannot tell which control changes what they hear and which changes what the next fix starts from; "B is 0.0 dB vs A (matched)" is shown with no version to compare.
- Cause: each feature added its control where it was built.
- Fix (redesign): one strip under the top bar, shown once a second version exists. Each chip is a version with its three headline numbers; click to make it current, A and B to pin, and the tree opens from the strip. Remove "Start from current version" from the transport (the current chip is the start), fold Snapshots into versions, and keep Undo/Redo as shortcuts for moving along the strip.
  ```
  Versions:  [Original  -14.4 | -0.6]  [v1 true peak  -14.4 | -1.0]*  [+]   A: Original  B: v1   [Blind]  [Tree]
  ```
- Effort: M
- Done when: the transport has no version control, and a UI test switches, pins and branches from the strip alone.

<a id="aud-ux-004"></a>
### AUD-UX-004: Match a reference: one reference slot and one Match card
- Impact: Medium
- Status: Open
- Where: `desktop-app/Source/ui/ReferenceLibrary/*`; Intake's "Match reference track" source; the Analysis `Compare` button; the reference cards in the Tone group.
- What happens: the References screen has two "Use as reference" buttons, two "All references" controls, two "Experimental" badges, a folder scanner, profile import and export, a sound search and a genre-fit chart, but no single obvious "pick a track and match it". The reference can also be set on Intake and through onboarding. For the demo song the chart ranked Ambient Dub first while the session was judged as Synthpop, with no line connecting the two.
- Cause: the library, the comparison and the genre norms share one screen.
- Fix (redesign): a Reference slot in the top bar next to Target ("Reference: none" -> choose a file or pick from the library). One Match card on Analysis shows the differences and offers the two actions that exist ("Match tone", "Match loudness"), each producing a version with a result card (AUD-UX-002). The References screen becomes the library only; move "Closest genre fit" to the genre chip's popover.
  ```
  Reference: [ my-favourite-master.wav  x ]        Match:  Tone +2.1 dB at 8 kHz, -1.5 dB at 200 Hz   [Match tone]
                                                           Loudness -1.8 LU                              [Match loudness]
  ```
- Effort: M
- Done when: a first-run test sets a reference and applies a match without opening the References screen.

<a id="aud-ux-005"></a>
### AUD-UX-005: Export a master: a preflight that says what will be written and whether it is ready
- Impact: High
- Status: Open
- Where: `desktop-app/Source/ui/ExportDelivery/*` (steps Finish, Export, Delivery, Album).
- What happens: the Finish step shows "Master it", "Render with these macros", "Accept this master", "Export for platforms..." and, top right, "Export Audio", with five sliders, a style menu, a strength slider, saved sets and "Apply to all tracks in project". The order of the five actions is not stated and nothing on the page says which version will be exported, in which format, to where, or whether it meets the target. An engineer who only wants the checked file out has to read the whole page.
- Cause: the mastering assistant and the export share a step.
- Fix (redesign): make Export a three-line preflight with one primary button; move the mastering assistant to Mix / Master as another way to make a version.
  ```
  Export
   Version   v1 true peak (current)                              [change]
   Format    WAV 24-bit 44.1 kHz  ->  Documents/Khensu Mixing/demo-song/   [change]
   Checks    Loudness -14.4 LUFS  ok for Streaming
             True peak -1.0 dBTP  ok
             Clipping none, DC none, tails clean
                                                      [ Export ]   More: platforms, delivery package, album
  ```
  A failing check names the fix and links to it; Export stays possible with "Export anyway".
- Effort: M. The checks must describe the version being exported (AUD-FALSE-002 is fixed, so they can).
- Done when: exporting the current version takes one click from the Export screen, and the preflight numbers equal the written file's measurements in a test.

<a id="aud-ux-006"></a>
### AUD-UX-006: The plug-in says what works without the desktop app and offers to start it
- Impact: Medium
- Status: Built 2026-12-18: one status chip in the editor (standalone, connected, disconnected) with an action that opens the app; it does not compare versions, because the installer keeps the app and the plug-in together (AUD-SEC-002). `EngineStatusChipTest.cpp` covers the states and the launch action. **Open:** the chip has not been seen in a host.
- Done when: the chip is confirmed in FL Studio and Reaper.

### 4.2 Product direction

<a id="aud-idea-001"></a>
### AUD-IDEA-001: Ship the proven core by default and put the rest behind a Labs switch
- Impact: High
- Status: Open
- Where: Analysis (about 60 panels), Copilot (8 tabs), Vocal (20 panels), Provenance & Source, References, System Brain; "Research and external checks" in `TODO.md`.
- What happens: the app presents measured facts (loudness, true peak, tone, stereo, the fix check, delivery targets), which this audit found accurate, at the same level as scores that have no validation yet: hooks, memorability, heaviness and emotional arc have no listener ratings, section and spatial evaluation are open, and AI detection, the Gemini listener, hosted plugins, DAW autopilot and screen control are unverified in the field. A user cannot tell which numbers to stake a release on.
- Cause: breadth grew faster than proof.
- Fix: a default set that earns its place (Intake/Home, Issues, Analysis with Tone, Loudness, Stereo and Delivery, Mix / Master versions, Export), and a Labs switch in Settings that reveals everything else with an "unvalidated" badge until its TODO check is done. Cut or merge: System Brain into Help; the three reference-delta cards into the Match card; Snapshots into versions; Client Summary into the export package. Keep all code; change only what is shown by default.
- Effort: M
- Done when: a fresh install shows the default set only, and each Labs feature names the evidence it is waiting for.

<a id="aud-idea-002"></a>
### AUD-IDEA-002: A built-in self-test that proves the meters on the user's machine
- Impact: High
- Status: Open (the audit did this by hand: EBU tones, gated steps, inter-sample peaks, click tracks, cadences and antiphase signals all take seconds to generate and check)
- Where: new; reuses `--write-demo-song` style signal generation and the headless `--fix` path.
- Fix: "Help > Verify this install": generate the signals, run them through the native and engine paths, and show a pass/fail table with tolerances; include the table in the export report ("measured with an engine that passed its self-test on <date>"). The same suite becomes a CI gate.
- Effort: M
- Done when: the command runs in under a minute and fails when a meter is deliberately broken in a test build.

<a id="aud-idea-003"></a>
### AUD-IDEA-003: A bounce folder: compare each new bounce with the last one automatically
- Impact: High
- Status: Open
- Where: new; builds on the versions model (`render_versions`) and Intake.
- What happens: the working loop is bounce from the DAW, check, adjust, bounce again. Today each bounce is a new session with no link to the previous one, which is why the same song appeared up to nine times in the database.
- Cause: sessions are keyed by import, not by song.
- Fix: let a song watch a folder or a file path. A new or changed bounce becomes the next version automatically, and the first thing shown is "Since the last bounce: true peak fixed, low end +1.2 dB, vocal 0.8 dB quieter, two new findings". This is the product's strongest daily use and needs no DAW bridge.
- Effort: L. Depends on AUD-UX-003.
- Done when: saving a new file over the watched path adds a version and shows the change summary without any click.

<a id="aud-idea-004"></a>
### AUD-IDEA-004: Native first: make the Python engine optional for the core loop
- Impact: High
- Status: Open (a headless native analysis, fix and re-check of a 3:44 song took 26 s with no engine)
- Where: `desktop-app/Source/HeadlessCli.cpp` (native path); `shared-core` native metrics and recommenders; the engine for deep and learned features.
- What happens: the defects that cost the most time in this audit (start timeouts, the engine reported as starting, 3 GB of memory, the blocking overlay, the exact-version handshake) all came from the core loop waiting on the engine, while the native path already measures loudness, true peak, tone and width accurately and renders fixes.
- Cause: the interactive app was built engine-first; the native path came later for the headless tool.
- Fix: the interactive app uses the native path for the first result, the issue queue and the fix check, and treats engine results as additions that arrive later.
- Effort: L. This is the larger form of AUD-UX-001.
- Done when: with the engine disabled, a song can be opened, fixed, checked and exported.

<a id="aud-idea-005"></a>
### AUD-IDEA-005: Keep each song's data with the song
- Impact: Medium
- Status: Open
- Where: `shared-core/src/session/SessionManager.cpp`; one global `khensu.db`, generated audio beside sources.
- What happens: a song's sessions, versions and findings live in one global database while its stems and renders are scattered beside source files. Moving a project to another disk or machine loses the link, and one damaged database affects every song.
- Fix: a `<song>.khensu/` folder (or the existing `.khensu` bundle used as the live format) holding that song's versions, renders, stems and a small database; the global database becomes an index that can be rebuilt by scanning. Backup becomes copying a folder.
- Effort: L. A decision for after the core loop is stable.
- Done when: a song folder copied to another machine opens with its versions and findings intact.

## 5. Suggested order

Small batches, each shippable on its own.

**1. Close the checks** (1.0.9 and 1.0.10): the self-hosted verify green on the release commit (AUD-CI-001, AUD-DB-001, AUD-SEC-002 `installer-smoke`), the taste-profile hand check (AUD-FALSE-001), the Touch-mode recording (AUD-PLUG-001, with "Timeline automation"), the update digest check on a real release (AUD-SEC-001), the plug-in chip in FL Studio and Reaper (AUD-UX-006), the fix reopening an issue in the app (AUD-UX-002).

**2. Small defects:** AUD-DB-004 (one migration), AUD-CI-003 (with "macOS release").

**3. Redesigns, in dependency order:** AUD-UX-005 (export preflight) -> AUD-UX-003 (versions strip) -> AUD-UX-004 (reference slot) -> AUD-UX-001 (the drop is the session) -> AUD-IDEA-001 (default set and Labs).

**4. Later, larger:** AUD-IDEA-002 (self-test), AUD-IDEA-003 (bounce folder, after AUD-UX-003), AUD-IDEA-004 (native first), AUD-IDEA-005 (per-song data). AUD-CODE-002 only while touching those files. AUD-SEC-001's signature check follows "Windows installer signing".
