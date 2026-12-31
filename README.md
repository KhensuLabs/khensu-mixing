<p align="center"><img src="resources/icons/khensu_icon_256.png" width="112" alt="Khensu Mixing icon"></p>

# Khensu Mixing

<p align="center"><strong>A local-first mixing and mastering workspace that measures a mix, explains its findings, renders safe fixes, and verifies the result.</strong></p>

<p align="center">
  <img alt="Version 1.0.9" src="https://img.shields.io/badge/version-1.0.9-2dd4bf">
  <img alt="License AGPL 3.0 or later" src="https://img.shields.io/badge/license-AGPL--3.0%2B-blue">
  <img alt="Windows 10 or later and experimental macOS 12 or later" src="https://img.shields.io/badge/platform-Windows%2010%2B%20%7C%20macOS%2012%2B%20experimental-555">
  <img alt="VST3, CLAP, and ARA2" src="https://img.shields.io/badge/plugin-VST3%20%7C%20CLAP%20%7C%20ARA2-7b61a8">
  <img alt="C++17 and JUCE 8" src="https://img.shields.io/badge/C%2B%2B17-JUCE%208-00599c">
  <img alt="Python 3.11 to 3.13" src="https://img.shields.io/badge/python-3.11--3.13-3776ab">
</p>

<p align="center">
  <img src="resources/readme/dashboard.png" width="49%" alt="Finished analysis of the song Bruise Bloom as Dark Pop, with readiness, tonal balance, loudness metrics, and the song timeline">
  <img src="resources/readme/issues.png" width="49%" alt="Issue queue for Bruise Bloom after a fix check that measured no change, with the open findings below">
</p>

<p align="center"><sub>The complete analysis of a finished master, "Bruise Bloom", with the genre set to Dark Pop.</sub></p>

Khensu Mixing is a JUCE desktop app and DAW plugin backed by a local Python analysis service. Its main loop is **measure → understand → fix → re-measure**: findings carry evidence and confidence, fixes are rendered through safety checks, and the app compares the result with the original at matched loudness.

The repository is private. The project is licensed under [AGPL-3.0-or-later](LICENSE); access to this checkout and any release artifacts is managed by the repository maintainers.

## What it does

- **Analyzes mixes and masters:** loudness, true peak, dynamics, tone, stereo and phase, musical structure, vocals, artifacts, and more.
- **Explains findings:** shows the measurement, why it matters, a suggested action, its evidence, and relevant trade-offs. When there is nothing to measure it says so: a silent or too-short file gets one finding and no fix, a dead channel is named instead of reported as width, and tuning, tempo and genre are left unread for audio with no pitch or beat.
- **Renders and checks fixes:** preview and stack safe changes. Every render passes the post-render guardrail; the app then re-measures the result, and each fix gets a card with the number before and after, its target, any side effects, the file, and Hear A/B and Undo. An issue the fix did not solve stays open.
- **Supports delivery:** prepare platform masters, review compliance, build delivery packages, and work across album tracks.
- **Works in a DAW:** the Khensu Copilot plugin builds as VST3, CLAP, and ARA2 VST3. Its Mix Hub shares track state and masking requests among instances in the same host process.
- **Controls FL Studio and Reaper (optional):** bridges reach FL Studio over loopMIDI (`packaging/fl/device_KhensuBridge.py`) and Reaper over its local Web Interface. Copilot > Autopilot runs the level chosen in Settings: *Suggest*, *Auto-render*, *Write to DAW* or *Full DAW clean-up* (track names, colors, buses and gain staging in FL Studio). Levels 3 and 4 show a plan and write nothing until it is confirmed. The level in Settings is a limit the engine enforces, for agents as well as the app. The same tools are available to MCP clients through `khensu-mcp` (write tools are dry runs by default). The bridges are tested against simulated DAWs; live-host checks are in [TODO.md](TODO.md).
- **Keeps core audio work local:** analysis and rendering run on the computer. Optional online features (including the opt-in Gemini second listener for ≤ 30 s advisory clips), model downloads, and update checks are controlled in Settings; a master switch turns them all off. An update is never downloaded or installed on its own: the notice lists what changed, grouped by kind of work, and you choose to skip it or install it.

## Planned

None of this is in a release yet; details and order are in [TODO.md](TODO.md).

- **Better models (1.3):** RoFormer separation in place of Demucs, a stronger vocal pitch tracker, MuQ and music-trained CLAP for reference matching, and a listening-quality score for codec previews.
- **Albums, EPs and LPs (1.4):** scores for a whole set (mix, master, energy and mood), song orders offered as suggestions (your order is never marked wrong), and which songs to release first. You can add lyric files beside the songs; they are optional, and they help the vocal checks.
- **Production workflow (1.5):** stages for each song, blind picks that teach the taste profile, and reports on takes, tuning, drops and session routing.

## Quick start

### Windows

Use an authorized release artifact if one has been provided by the maintainers. To build from source, follow the Windows steps below. The desktop app creates its local service environment on first run; the service can also be installed manually as shown below.

### macOS (experimental)

The repository includes a macOS build and packaging workflow. Treat it as experimental until it has been installed and exercised on both Intel and Apple Silicon Macs; see [TODO.md](TODO.md) for the remaining platform checks.

## Build from source

### Requirements

- Windows 10 or 11, or macOS 12 or later (experimental)
- CMake 3.24 or newer
- Visual Studio 2022 Build Tools on Windows; Xcode command-line tools on macOS
- Python 3.11–3.13

CMake fetches JUCE and the other pinned C++ dependencies during configuration.

### Windows

```powershell
git clone https://github.com/KhensuLabs/Khensunian-Mixing.git
cd Khensunian-Mixing
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel 3

cd local-services
python -m venv .venv
.venv\Scripts\python -m pip install -e .
cd ..

& "build\desktop-app\KhensuDesktop_artefacts\Release\Khensu Mixing.exe"
```

Keep build parallelism at 2–4 on memory-constrained machines. Release builds produce the desktop app and the configured plugin formats under `build/`.

### macOS

```bash
cmake -B build -G Xcode
cmake --build build --config Release
cd local-services
python3.13 -m venv .venv
.venv/bin/python -m pip install --require-hashes -r requirements-hashed.txt
.venv/bin/python -m pip install --no-deps -e .
cd ..
open "build/desktop-app/KhensuDesktop_artefacts/Release/Khensu Mixing.app"
```

Mac packaging and host validation are not yet complete; check [the open work list](TODO.md) before relying on a packaged build.

## Use the app

1. **Load audio** on Intake, confirm the detected genre and target, and create a session.
2. **Review findings** on Analysis or Issues. Select a finding to see its evidence and available fix.
3. **Preview and apply** a fix. Each render starts from the current version and is checked for regressions.
4. **Compare** original and processed audio with level-matched A/B, Delta, or Blind listening.
5. **Export** a master or delivery package from the Export workflow.

The sidebar screens are Intake, Issues, Analysis, Mix / Master, Vocal, Export, Copilot, Provenance & Source, References, Help, and Settings. Press `Ctrl+K` to search screens and commands. See the [user manual](docs/manual.md) for screen-by-screen instructions and shortcuts.

### Headless use

The installed service package also exposes a command-line interface for analysis and rendering:

```powershell
cd local-services
.venv\Scripts\khensu analyze mix.wav --report mix.html
.venv\Scripts\khensu analyze bounces/ --recursive --json results.json
.venv\Scripts\khensu fix mix.wav --out mix_fixed.wav
.venv\Scripts\khensu master mix.wav --style warm --strength 0.6
```

The native analysis and safe-fix path can run without the Python service. Cloud models, online identification, and optional model downloads require their configured providers and permissions.

## Verify changes

```powershell
cmake --build build --config Release --target KhensuCoreTests KhensuTests KhensuPluginTests --parallel 3
ctest --test-dir build -C Release --output-on-failure

cd local-services
.venv\Scripts\python -m pytest -q
.venv\Scripts\ruff check .
cd ..

local-services\.venv\Scripts\python scripts\check_doc_drift.py
pwsh scripts/verify_all.ps1
```

On a shared or slow machine, `-TimeoutScale 2` doubles every step's deadline (the self-hosted runner uses it), and C++ builds wait for other compilers to finish before starting. For focused desktop UI coverage, run `pwsh scripts/verify_all.ps1 -Only app-smoke,app-loop`. The loop uses a generated synthetic session to exercise visible actions, capture screens, verify a fix, and simulate an Intake drop. The app’s `--screenshot`, `--a11y-audit`, and `--ui-bench` options provide additional diagnostics.

## Documentation

- [User manual](docs/manual.md) — setup, screens, plugin, settings, and troubleshooting
- [Architecture](docs/architecture.md) — application components, service lifecycle, and data flow
- [Frontend](docs/frontend.md) — desktop and plugin UI, state, and interaction patterns
- [Backend](docs/backend.md) — service routes, jobs, authentication, and online features
- [DSP and math](docs/dsp-and-math.md) — measurements, findings, fixes, and safety gates
- [Machine learning](docs/ml-models.md) — model inventory, training data, and validation limits
- [Open work](TODO.md) — unresolved owner, research, platform, and host-integration tasks
- [Security policy](SECURITY.md) and [third-party notices](THIRD_PARTY_NOTICES.md)

## Contributing

This is a private repository. Coordinate access with the maintainers. For a code change, update the relevant docs and tests, run the focused checks above, and include host-specific evidence when a change depends on DAW behavior. See [CLAUDE.md](CLAUDE.md) for repository conventions.

## License

Khensu Mixing is licensed under the GNU Affero General Public License, version 3 or later. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for dependency terms. Some optional research models have separate non-commercial licenses and are not bundled.
