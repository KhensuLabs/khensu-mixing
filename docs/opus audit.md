# Opus audit - Khensu Copilot plugin, commercial release readiness

Date: 2026-11-29. Scope: the Khensu Copilot plug-in (`plugin-copilot/`) and the shared-core DSP it links,
at private `main` a10f6298 plus the working tree (the uncommitted TD-16 ports in
`plugin-copilot/Source/ui/SuggestionFeed*` were audited as they are). Every finding is tracked in
`TODO.md` section 18 as `OA-<ID>`.

**How this was produced.** A static, read-only review by four parallel reviewers (audio/DSP; state and
IPC; concurrency and UI; host compatibility, supply chain and security), assembled and de-duplicated
here. JUCE behaviour was checked against the fetched JUCE 8.0.14 sources in `build/_deps/juce-src`. Two
findings were re-checked by hand during assembly: the desktop-pushed values that are not saved (the raw
atomic store makes the APVTS adapter's `parameterValueChanged` return before `needsUpdate`, so
`copyState` keeps the old value - confirmed) and the ARA controller destructor (it ignores
`removeAllJobs`' result, while `cancelAnalysis` releases the job on the same timeout - confirmed as
written; whether a job is still running at that point needs the runtime test given).

**Nothing was built or run for this audit.** No pluginval, auval, sanitizer or DAW result is claimed.
Every "Verification" below is a test to run; section 5 has the commands.

## Inputs (inferred from the repo)

| Input | Value | Evidence |
|---|---|---|
| Framework | JUCE 8.0.14, pinned commit | `cmake/FetchJUCE.cmake` (`GIT_TAG 8.0.14`), `cmake/VerifyPin.cmake` |
| Formats | VST3; AU on macOS; CLAP (clap-juce-extensions); ARA2 variant `KhensuCopilotARA`; no Standalone. **AAX not in scope** (not built) | `plugin-copilot/CMakeLists.txt` (`KHENSU_COPILOT_FORMATS`, the `juce_add_plugin` blocks) |
| Platforms | Windows 10/11 (shipped); macOS Intel + Apple Silicon built in CI, not verified on hardware; Linux not shipped | CI matrix, CLAUDE.md |
| Plugin type | Effect (`IS_SYNTH FALSE`, no MIDI in or out) | `plugin-copilot/CMakeLists.txt` 125-127 |
| UI stack | JUCE Components (no OpenGL, no WebView) | `PluginEditor.*`, `ui/*` |
| Sidecar / ML | Local Python analysis service over localhost HTTP (HMAC-proved, bearer token); third-party VST3s hosted in process | `HttpServiceBridge`, `HostedPluginChainManager` |
| Target hosts | Ableton Live, FL Studio, Logic Pro, Reaper (Pro Tools only if AAX is added) | |
| Release bar | pluginval strictness 10, auval (AU), no dropouts, clicks or crashes | |

## 1. Repo map and lifecycle trace (Phase 0)

**Build targets** (`plugin-copilot/CMakeLists.txt`)
- `KhensuCopilot` (juce_add_plugin, VST3; +AU on Apple; `IS_SYNTH FALSE`, no MIDI in/out, code `KCop`, v1.0.6).
- `KhensuCopilot_CLAP` via `clap_juce_extensions_plugin` when the SDK fetched (features `audio-effect analyzer`).
- `KhensuCopilotARA` (same sources, `IS_ARA_EFFECT TRUE`, `kARAPlaybackTransformationNoChanges`, code `KCoA`) when the ARA SDK fetched.
- Links `KhensuSharedCore` + juce modules; defines `JUCE_PLUGINHOST_VST3=1`, `JUCE_PLUGINHOST_AU=1` (hosts third-party plugins). Binary data `KhensuCopilotGenreData`.

**Entry points**: `createPluginFilter()` (PluginProcessor.cpp:2275) -> `KhensuCopilotProcessor`; `createEditor()` (943) -> `KhensuCopilotEditor`.

**Lifecycle**
- ctor (99-298): APVTS layout (state v6), raw param pointers, param listeners, factory-preset tables, `correctiveDsp_.bindParameters`, starts `transportController_` thread, starts 500 ms reaper `Timer`.
- `prepareToPlay` (729-764): telemetry, corrective DSP (allocates oversamplers/buffers), output stage (oversampler, detector-delay probe, dry lines), `hostedPlugins_.prepareToPlay` (re-prepares hosted instances under `mutex_`), MixHub tap, monitor solo, reference player, track stats, reference re-decode (message thread only), `updateLatency()`, ARA prepare, `liveAnalyzer_.start()`.
- `releaseResources` (766-772): hosted instances + ARA only.
- `reset()`: not overridden (JUCE default no-op).
- `processBlock` (787) / `processBlockBypassed` (792) -> `processBlockInternal(buffer, bypass)`.
- `getBypassParameter` = own `bypass` param; `isBusesLayoutSupported` = mono/mono or stereo/stereo only; no sidechain.
- `getStateInformation` (945-1025) / `setStateInformation` (1093-1232): APVTS XML + custom props + hosted-chain node; hosted chain restored asynchronously on the message thread.
- Latency: `updateLatency()` (1531-1554) = output-stage (lookahead + detector align) + hosted active latency + corrective-chain oversampling latency. Tail: hosted slots only (`hostedTailSeconds_`).

**Thread model**
- Audio thread: `processBlockInternal` and everything below; also `setNonRealtime` (VST3 wrapper calls it per block), `parameterValueChanged` for host automation.
- Message thread: editor + 5-30 Hz UI timers, processor reaper `timerCallback` (500 ms: hosted reap, dry-line/reference reap, MixHub commands, tail publish), `handleAsyncUpdate`, `fixAutomationTimer_` (30 Hz while armed), hosted editors, hosted chain mutations/restores.
- Owned threads: `CopilotTransportController` (5 Hz HTTP sync), `CopilotLiveAnalyzer` (low priority, wakes every 50 ms), `MixHub` publisher (process-wide), `backgroundPool_` (2), `shortJobPool_` (1), process-wide `PluginWorkerPool` (2, never torn down), ARA analysis `ThreadPool{1}` + 4 Hz timer.
- No OpenGL in the plugin.

**processBlock call graph** (all on the audio thread)
```
processBlock / processBlockBypassed
 └ processBlockInternal                         ScopedNoDenormals
    ├ CopilotRealtimeTelemetry::captureHostTransport   (playhead->getPosition, atomics)
    ├ CaptureRecorder::process                         (copy raw input into pre-armed buffer)
    ├ [ARA] processBlockForARA -> KhensuAraPlaybackRenderer::processBlock (no-op)
    └ split into preparedBlockSize_ chunks -> processChunk
       ├ CopilotOutputStage::captureDry               (copy input to abDryBuffer_)
       ├ CopilotCorrectiveDsp::process                (32-sample control sub-blocks)
       │   ├ delayChainDry / DryWetMixer::pushDrySamples
       │   ├ processSubBlock: readStageTargets, advanceSmoothers -> updateCoefficients
       │   │   HPF/LPF (IIR), 6x dsp::RealtimeEqBand, de-esser, juce::dsp::Compressor
       │   │   or LinkwitzRileyCrossover3Band + 3 compressors, RealtimeTransientShaper,
       │   │   RealtimeSaturation (ADAA) or juce::dsp::Oversampling 2x/4x path,
       │   │   RealtimeBassMono, RealtimeStereoWidth, juce::dsp::Gain
       │   ├ DryWetMixer::mixWetSamples, oversampling-switch gate
       │   └ triggerAsyncUpdate() if pending != reported chain latency   <- see F2
       ├ HostedPluginChainManager::processBlock        (raw snapshot ptr, epoch/readers atomics,
       │   per slot: setPlayHead/setNonRealtime, adoptPending dry line, runInstance ->
       │   third-party processBlock, GrowableDelayLine dry comp, smoothed wet)
       ├ isBlockFinite -> clear + correctiveDsp_.reset + outputStage_.resetState (AUDIT-025)
       ├ CopilotOutputStage::process                   (4x oversampled detector, align ring,
       │   LookaheadBrickwallLimiter::processPerChannel, GrowableDelayLine A/B dry line,
       │   K-weighted level match, A/B / Delta / Blind / blend / bypass crossfades)
       ├ CopilotRealtimeTelemetry::process             (peaks, true peak, BS.1770 bins,
       │   integrated histogram, EMA corr/width, AudioRingBuffer, StereoSampleRing)
       ├ MixHubTap::pushBlock                          (AbstractFifo mono downmix)
       ├ CopilotLiveAnalyzer::pushBlock -> LiveAnalysisFifo::push
       ├ LoudnessStats::process (trackStats_)
       ├ ReferencePlayer::process                       (atomic pending/retired holder swap)
       └ dsp::MonitorSolo::process                      (LinkwitzRileyFilter x3)
parameterValueChanged (any thread)  -> setAiFlag / markNonParameterStateChanged / triggerAsyncUpdate
setNonRealtime (audio thread, per block) -> atomics only
```

## 2. Scorecard

| Domain | Rating | CRIT | HIGH | MED | LOW | Confidence labels used |
|---|---|---|---|---|---|---|
| 1. Audio thread and DSP | CRITICAL | 1 | 1 | 4 | 6 | Confirmed, Probable, Suspected |
| 2. State, parameters, bridges | CRITICAL | 1 | 1 | 6 | 3 | Confirmed, Probable, Suspected |
| 3. Architecture and concurrency | CRITICAL | 1 | 1 | 2 | 2 | Confirmed, Probable |
| 4. UI and rendering | NEEDS WORK | 0 | 0 | 2 | 6 | Confirmed, Probable |
| 5. Features and host compatibility | NEEDS WORK | 0 | 1 | 5 | 6 | Confirmed, Probable, Suspected |
| 6. Supply chain, licensing, security | CRITICAL | 1 | 0 | 2 | 4 | Confirmed |

Total after de-duplication: 56 findings - 4 CRIT, 4 HIGH, 21 MED, 27 LOW.

## 3. Findings

| ID | Severity | Title | Confidence | Domain | TODO |
|---|---|---|---|---|---|
| [CRIT-01](#crit-01) | CRIT | Hosted VST3 re-prepare inside our `prepareToPlay` takes JUCE's MessageManagerLock while holding the chain mutex - deadlock when the host prepares off the message thread | Probable | Domain 1 | OA-CRIT-01 |
| [CRIT-02](#crit-02) | CRIT | A crafted state blob can overflow the stack in the XML parser and crash the host | Probable | Domain 2 | OA-CRIT-02 |
| [CRIT-03](#crit-03) | CRIT | ARA document controller frees a running analysis job and its reader on teardown | Probable | Domain 3 | OA-CRIT-03 |
| [CRIT-04](#crit-04) | CRIT | Opening a project or state blob makes the plugin load any DLL path stored in it, including UNC/network paths | Confirmed (code path) | Domain 6 | OA-CRIT-04 |
| [HIGH-01](#high-01) | HIGH | ARA variant: the playback renderer is a pass-through no-op, so an ARA-bound track may render silence | Suspected | Domain 1 | OA-HIGH-01 |
| [HIGH-02](#high-02) | HIGH | Desktop-pushed parameter values after the first one are not saved in the plugin state | Confirmed | Domain 2 | OA-HIGH-02 |
| [HIGH-03](#high-03) | HIGH | Processor unload can block the host message thread ~18 s and then force-kill pool threads | Confirmed | Domain 3 | OA-HIGH-03 |
| [HIGH-04](#high-04) | HIGH | Capture: an unbounded allocation on the message thread can throw `std::bad_alloc` into the host | Probable | Domain 5 | OA-HIGH-04 |
| [MED-01](#med-01) | MED | `triggerAsyncUpdate()` is called from the audio thread (takes a CriticalSection and may allocate) | Confirmed | Domain 1 | OA-MED-01 |
| [MED-02](#med-02) | MED | A non-finite input reaches the hosted plugins (and the capture) before containment; a poisoned hosted plugin mutes the plugin for good | Probable | Domain 1 | OA-MED-02 |
| [MED-03](#med-03) | MED | Live analysis (CE-DAW-3) drops audio at small block sizes / high sample rates and never completes a window | Probable | Domain 1 | OA-MED-03 |
| [MED-04](#med-04) | MED | After a sample-rate change prepared off the message thread, the reference track is silently unplayable | Confirmed (conditional on host thread) | Domain 1 | OA-MED-04 |
| [MED-05](#med-05) | MED | An older build re-stamps a newer state with its own version, so a later load migrates it again and overrides explicit settings | Probable | Domain 2 | OA-MED-05 |
| [MED-06](#med-06) | MED | A/B snapshots, user presets and factory programs skip three user-facing DSP controls (`eq_vintage`, `sat_oversampling`, `lim_link`) | Confirmed | Domain 2 | OA-MED-06 |
| [MED-07](#med-07) | MED | Desktop parameter pushes are dropped after the service restarts | Probable | Domain 2 (IPC) | OA-MED-07 |
| [MED-08](#med-08) | MED | Hosted-chain restore loads third-party modules synchronously, in process, on the message thread, one slot after another | Probable | Domain 2 | OA-MED-08 |
| [MED-09](#med-09) | MED | Every analysis load starts a deep service job, and 16 instances queue behind 2 shared workers | Suspected | Domain 2 (IPC backpressure) | OA-MED-09 |
| [MED-10](#med-10) | MED | Transport polling multiplies per instance with no coalescing: 16 instances send about 240 localhost requests per second | Suspected | Domain 2 (IPC) | OA-MED-10 |
| [MED-11](#med-11) | MED | Process-wide unhandled-exception filter can dangle after the module unloads | Probable | Domain 3 | OA-MED-11 |
| [MED-12](#med-12) | MED | High-contrast palette is process-global but saved per instance | Confirmed | Domain 3 | OA-MED-12 |
| [MED-13](#med-13) | MED | Ctrl+Z / Ctrl+Y are always swallowed, even with nothing to undo | Confirmed | Domain 4 | OA-MED-13 |
| [MED-14](#med-14) | MED | Hidden-tab timer gating does not work for views inside sub-tabs; Chain view polls at 30 Hz forever | Confirmed | Domain 4 | OA-MED-14 |
| [MED-15](#med-15) | MED | Host bypass is not transparent: Reference listening and monitor Solo still change the output | Confirmed | Domain 5 | OA-MED-15 |
| [MED-16](#med-16) | MED | A finished capture is only sent while the editor is open | Confirmed | Domain 5 | OA-MED-16 |
| [MED-17](#med-17) | MED | `fix_amount` automation (and parameter writes from the live fix) are applied asynchronously on the message thread, so offline bounces are not deterministic | Probable | Domain 5 | OA-MED-17 |
| [MED-18](#med-18) | MED | AU readiness: parameters have no version hint, and auval runs nowhere | Confirmed | Domain 5 | OA-MED-18 |
| [MED-19](#med-19) | MED | ARA: removing a source can block the host message thread for 5 s, and the controller destructor can reach ThreadPool's force-kill | Probable | Domain 5 | OA-MED-19 |
| [MED-20](#med-20) | MED | The reference path from a project is decoded with no path checks; a UNC path leaks NTLM credentials | Confirmed | Domain 6 | OA-MED-20 |
| [MED-21](#med-21) | MED | THIRD_PARTY_NOTICES does not cover every library compiled into the plugin binary | Confirmed | Domain 6 | OA-MED-21 |
| [LOW-01](#low-01) | LOW | Tail length ignores the plugin's own latency and release tails | Probable | Domain 1 | OA-LOW-01 |
| [LOW-02](#low-02) | LOW | Leaving global bypass fades in a corrective chain with stale pre-bypass state | Probable | Domain 1 | OA-LOW-02 |
| [LOW-03](#low-03) | LOW | Choice/switch parameters re-design or reset filters instantly (clicks under automation) | Probable | Domain 1 | OA-LOW-03 |
| [LOW-04](#low-04) | LOW | Oversampling switch: dry paths jump while the wet path is gated; the gate also mutes offline renders | Confirmed | Domain 1 | OA-LOW-04 |
| [LOW-05](#low-05) | LOW | Monitor-solo crossover at 4 kHz is at/over Nyquist at 8 kHz | Confirmed | Domain 1 | OA-LOW-05 |
| [LOW-06](#low-06) | LOW | A grown dry-compensation line starts silent | Confirmed | Domain 1 | OA-LOW-06 |
| [LOW-07](#low-07) | LOW | A host gesture stays open if the editor is destroyed mid-drag, and the undo history stops recording | Suspected | Domain 2 | OA-LOW-07 |
| [LOW-08](#low-08) | LOW | A cancel during recording can be overwritten by the audio thread | Suspected | Domain 2 (audio→UI handoff) | OA-LOW-08 |
| [LOW-09](#low-09) | LOW | Service-pushed values are not checked for being finite before they reach the DSP atomics | Suspected | Domain 2 | OA-LOW-09 |
| [LOW-10](#low-10) | LOW | PluginWorkerPool is shared by all instances with two threads; capture/reference jobs queue behind session loads | Probable | Domain 3 | OA-LOW-10 |
| [LOW-11](#low-11) | LOW | Docs claim the minidump holds none of the host's data | Confirmed | Domain 3 | OA-LOW-11 |
| [LOW-12](#low-12) | LOW | No opaque panels; meter/viz repaints re-render gradient parents at vblank rate | Probable | Domain 4 | OA-LOW-12 |
| [LOW-13](#low-13) | LOW | Load Session menu opens SQLite on the message thread | Confirmed | Domain 4 | OA-LOW-13 |
| [LOW-14](#low-14) | LOW | Focused knobs/combos/segmented tabs consume arrow keys meant for the host | Probable | Domain 4 | OA-LOW-14 |
| [LOW-15](#low-15) | LOW | Each wheel notch is a separate host gesture | Confirmed | Domain 4 | OA-LOW-15 |
| [LOW-16](#low-16) | LOW | Free resize is not persisted; compact view keeps a resizer | Confirmed | Domain 4 | OA-LOW-16 |
| [LOW-17](#low-17) | LOW | SuggestionRow state marker is mouse-only (uncommitted edit, audited as-is) | Confirmed | Domain 4 | OA-LOW-17 |
| [LOW-18](#low-18) | LOW | Self-hosting guard misses the ARA variant and renamed builds | Confirmed | Domain 5 | OA-LOW-18 |
| [LOW-19](#low-19) | LOW | Mix hub is per binary: VST3, CLAP and ARA instances in one project do not see each other | Probable | Domain 5 | OA-LOW-19 |
| [LOW-20](#low-20) | LOW | Fix automation is clocked by a 30 Hz message-thread timer, not the audio timeline | Confirmed | Domain 5 | OA-LOW-20 |
| [LOW-21](#low-21) | LOW | `setCurrentProgram` claims it is safe on any thread but fires every parameter listener | Suspected | Domain 5 | OA-LOW-21 |
| [LOW-22](#low-22) | LOW | Parameters show no units in host automation lanes | Confirmed | Domain 5 | OA-LOW-22 |
| [LOW-23](#low-23) | LOW | "View full reasoning on Desktop" does nothing visible when the service is down | Confirmed | Domain 5 | OA-LOW-23 |
| [LOW-24](#low-24) | LOW | Crash handler loads dbghelp.dll by bare name (DLL search order) | Confirmed | Domain 6 | OA-LOW-24 |
| [LOW-25](#low-25) | LOW | The SBOM generator misses the plugin's real C++ components and records no licences | Confirmed | Domain 6 | OA-LOW-25 |
| [LOW-26](#low-26) | LOW | Signing script: stale scope comment, and the PFX password on the signtool command line | Confirmed | Domain 6 | OA-LOW-26 |
| [LOW-27](#low-27) | LOW | The pin check only warns when git is missing or the source is not a checkout | Confirmed | Domain 6 | OA-LOW-27 |

### Critical

#### CRIT-01

**[CRIT-01] Hosted VST3 re-prepare inside our `prepareToPlay` takes JUCE's MessageManagerLock while holding the chain mutex - deadlock when the host prepares off the message thread** | Probable | Domain 1

- **Location**: `plugin-copilot/Source/PluginProcessor.cpp` `prepareToPlay` 743; `HostedPluginChainManager.cpp` `prepareToPlay` 233-248, `prepareSlotLocked` 197-210, `reap` 653-657; `PluginProcessor.cpp` `timerCallback` 1567-1569; JUCE `juce_audio_processors_headless/format_types/juce_VST3PluginFormatImpl.h` 2295-2300.
- **Evidence**:
  ```cpp
  // HostedPluginChainManager::prepareToPlay
  const juce::ScopedLock sl(mutex_);
  ...
  for (const auto& slot : *activeChainOwner_) if (slot != nullptr) prepareSlotLocked(*slot);
  // prepareSlotLocked
  instance.prepareToPlay(sampleRate_, blockSize_);
  // JUCE VST3PluginInstance::prepareToPlay
  JUCE_ASSERT_MESSAGE_THREAD
  MessageManagerLock lock;
  // KhensuCopilotProcessor::timerCallback (message thread, every 500 ms)
  hostedPlugins_.reap();            // -> const juce::ScopedLock sl(mutex_);
  ```
- **Failure scenario**: a DAW calls our `prepareToPlay` (VST3 `setActive`/`setupProcessing`, AU initialise, a sample-rate or buffer change) on an engine/worker thread, with at least one hosted VST3 in the chain. That thread takes `mutex_`, then blocks in `MessageManagerLock` until the message thread services it. If the message thread meanwhile enters the reaper timer (or any editor poll: `getHostedPluginSlots`, `getNumPlugins`, `getTailLengthSeconds` all take `mutex_`), it blocks on `mutex_` and never services the lock request: both threads wait forever - host hang. Even without our mutex, a host whose UI thread is waiting for that engine thread deadlocks the same way. In Debug, `JUCE_ASSERT_MESSAGE_THREAD` fires.
- **Fix** (behaviour change: hosted plugins are re-prepared asynchronously when the host prepares off the message thread; they are skipped - dry, latency-aligned - until then):
  ```cpp
  // HostedPluginChainManager: never call into hosted instances under mutex_, and
  // only from the message thread.
  void HostedPluginChainManager::prepareToPlay(double sr, int block, int ch, bool offline)
  {
      std::vector<std::shared_ptr<Slot>> slots;
      {
          const juce::ScopedLock sl(mutex_);
          sampleRate_ = sr > 0.0 ? sr : 44100.0; blockSize_ = juce::jmax(1, block);
          preparedChannels_ = juce::jlimit(1, 2, ch); nonRealtime_.store(offline);
          partialWetDry_.setSize(preparedChannels_, blockSize_); midi_.ensureSize(kMidiReserveBytes);
          slots.assign(activeChainOwner_->begin(), activeChainOwner_->end());
          for (auto& s : slots) if (s) s->needsPrepare.store(true);   // new std::atomic<bool> in Slot
      }
      auto prepareAll = [this, slots] { for (auto& s : slots) if (s) prepareSlotUnlocked(*s); };
      if (juce::MessageManager::existsAndIsCurrentThread()) prepareAll();
      else juce::MessageManager::callAsync(prepareAll);   // owner lifetime: capture a weak ref in real code
  }
  // processBlock: `if (slot->needsPrepare.load(std::memory_order_acquire)) continue;`
  // (dry line sizing stays under the lock; instance.prepareToPlay outside it.)
  ```
  RT-safe (one atomic load per slot on the audio thread); compiles on JUCE 8.0.14. Note that a hosted prepare running while the audio thread runs that slot would contend on JUCE's per-instance `processMutex` SpinLock; the `needsPrepare` skip avoids that.
- **Verification**: new Catch2 case in `tests/plugin/HostedChainManagerTest.cpp`: add a `FakeHostedInstances` instance whose `prepareToPlay` does `juce::MessageManagerLock`; start a 50 ms message-thread `Timer` that calls `getNumPlugins()`; call `proc.prepareToPlay(96000, 256)` from a `std::thread`; run the dispatch loop for 2 s and require the thread to have finished. Also try it in Bitwig/Ableton with a sample-rate change while a hosted VST3 is loaded and the editor is open. Not covered by existing tests (all prepares run on the test's main thread).

#### CRIT-02

**[CRIT-02] A crafted state blob can overflow the stack in the XML parser and crash the host** | Probable | Domain 2

- **Location:** `PluginProcessor.cpp`, `validatedStateTree`, lines 1027-1091. `getXmlFromBinary(data, sizeInBytes)` (line 1052) runs before any structural check. The size cap is `kMaxStateBytes = 256 * 1024 * 1024` (`PluginProcessor.h:238`).
- **Evidence:** in JUCE `juce_XmlDocument.cpp`, `readNextElement` (line 404) calls `readChildElements` (line 453), which calls `readNextElement (true)` again (line 562). This recursion has no depth limit. `ValueTree::fromXml` and `~XmlElement` also recurse.
- **Failure scenario:** a preset or project blob of a few MB holding `<KhensuCopilotState><a><a><a>...` nested hundreds of thousands deep passes the magic/length checks. `setStateInformation` then overflows the host's message-thread stack (1 MB on Windows), and the DAW crashes on load. Random-byte fuzzing (`PluginPersistenceTest.cpp:163`) never produces deep nesting, so the existing test cannot catch it.
  - Severity by consequence (crash). It needs adversarial input, not a corrupt file.
- **Fix:** before `getXmlFromBinary`, run a linear pass over the UTF-8 payload:
  - track `<` / `</` / `/>` depth, ignoring CDATA, comments and quoted attributes;
  - reject above a small depth (the real state is 3 deep: root → PARAM / KhensuHostedChain → slot; 16 is generous) or above, say, 4096 elements.
  - Also lower `kMaxStateBytes`, or exempt only the base64 `pluginState` attributes.
  - No state-format change.
- **Verification:** extend the invalid-blob test. Build `copyXmlToBinary` with a 200 000-deep chain of `<a>` under the correct root and assert `lastStateRejection()` is non-empty with no crash. On the current code this test crashes the test runner, which confirms the bug.

#### CRIT-03

**[CRIT-03] ARA document controller frees a running analysis job and its reader on teardown** | Probable | Domain 3

- **Location:** `Source/ara/KhensuAraDocumentController.cpp`, `~KhensuAraDocumentController()` lines 158-167; compare `cancelAnalysis()` lines 255-280; `AnalysisJob::runJob()` lines 52-142; header `pool_{1}` line 95.
- **Evidence:**
  ```cpp
  for (auto& [source, record] : sources_)
      if (record.result) record.result->cancelled.store(true);
  pool_.removeAllJobs(true, kCancelWaitMs);   // kCancelWaitMs = 5000, return value ignored
  sources_.clear();                           // destroys record.job (unique_ptr) and record.reader
  ```
  Jobs are added with `pool_.addJob(record.job.get(), false)` (not owned by the pool). `cancelAnalysis()` handles the same timeout correctly ("Keep job + reader alive ... `record.job.release(); record.reader.release();`"), the destructor does not. `runJob()` stage 2 calls `AudioAnalyzer::analyze(ref, {})` on up to 30 min of audio (`kMaxAnalysedSeconds = 30*60`) with no cancel check inside it.
- **Failure scenario:** user closes the project / removes the ARA document while a long source is in `analyzer.analyze` (or a host `reader_.read` blocks). `removeAllJobs` times out after 5 s, `sources_.clear()` deletes the `AnalysisJob` and `ARAAudioSourceReader` while the pool thread still executes `runJob()` on them (use-after-free: `finish` lambda touches `this->result_`, stage 1 touches `reader_`). Then `~ThreadPool` (member) waits another 5 s and `Thread::stopThread(500)` force-kills the worker (`killThread()`, confirmed in `juce_Thread.cpp` lines 248-276) - a `TerminateThread` inside the DAW, possibly while holding the CRT heap lock. Message thread is also blocked ~10.5 s.
- **Fix:** mirror `cancelAnalysis()`: if `removeAllJobs(...)` returns false, `release()` every record's job/reader/result instead of destroying them, call `khensu::pinPluginModuleForProcessLifetime()`, and do not let `~ThreadPool` kill the thread (hold the pool in a `std::unique_ptr` and `release()` it on overrun). Longer term, thread a cancel callback into `AudioAnalyzer::analyze`. Compiles on JUCE 8.0.14 (no API change). Behaviour change: on overrun the module stays mapped and a few MB leak instead of a crash.
- **Verification:** Catch2 test with a fake `AnalysisJob` stage that sleeps 7 s, destroy the controller, run under ASan / Debug CRT; today expect a UAF report. No existing ARA teardown test found in `tests/plugin`.

#### CRIT-04

**[CRIT-04] Opening a project or state blob makes the plugin load any DLL path stored in it, including UNC/network paths** | Confirmed (code path) | Domain 6  
_Found independently by the Domain 2 and Domain 6 reviews._

- **Location:** `Source/PluginProcessor.cpp`:
  - `setStateInformation` L1174-1198, L1231.
  - `restoreNextHostedSlotAsync` L1390-1414.
  - `resolvePluginDescription` L1265-1274.
- **Evidence:**
  - `slot.filePath = child.getProperty("filePath").toString(); ... if (slot.filePath.isNotEmpty()) hostedSlots.push_back(...)`.
  - The restore then calls `format->findAllTypesForFile(types, filePath)` and `createPluginInstanceAsync(...)`.
  - Nothing checks the path against a scanned/known plugin list, a standard plugin folder, a local drive, or a signature.
  - `findAllTypesForFile` loads the module, which runs its DllMain and static initialisers.
- **Failure scenario:**
  - A shared DAW project, a track template or a preset carries a Copilot state whose hosted chain points to `\\attacker\share\x.vst3` or to a DLL shipped beside the project.
  - Opening it executes attacker code inside the DAW without any prompt. Also through WebDAV over the internet.
  - DAWs normally only load plugins from the user's own scan; this bypasses that boundary.
- **Fix:**
  1. On restore, load only paths that resolve on a local fixed drive, are not UNC (`\\`) or device paths, and lie under the standard VST3/AU folders or folders the user has used before. Keep that list in the plugin's data dir. Or require a matching `PluginDescription` (`uniqueId` + `fileOrIdentifier`) already present in a KnownPluginList the user built.
  2. Otherwise keep the slot as a placeholder (that path already exists: `addPlaceholder`) with a "Load <path>?" button that asks the user.
  3. Never call `findAllTypesForFile` on an unapproved path.
- **Compat note:** Projects that host plugins from non-standard folders restore as placeholders until the user approves the folder once. The state format does not change.
- **Verification:** Build a state blob whose hosted slot `filePath` is a test VST3 outside the allowed roots, call `setStateInformation`, and assert `getHostedPluginSlots()` shows a placeholder and the module was never loaded (check `GetModuleHandle`).

### High

#### HIGH-01

**[HIGH-01] ARA variant: the playback renderer is a pass-through no-op, so an ARA-bound track may render silence** | Suspected | Domain 1  
_Also raised in the Domain 5 review (rated MED there)._

- **Location**: `plugin-copilot/Source/ara/KhensuAraDocumentController.h` 19-31; `PluginProcessor.cpp` `processBlockInternal` 819-823.
- **Evidence**:
  ```cpp
  bool processBlock(juce::AudioBuffer<float>&, juce::AudioProcessor::Realtime,
                    const juce::AudioPlayHead::PositionInfo&) noexcept override
  { return true; }
  ```
- **Failure scenario**: in ARA2, once regions are assigned to a playback renderer, many hosts stop playing those regions themselves and expect the plug-in to render them from the audio source. The code assumes the host's audio still arrives on the input. If a host does not provide it, the Copilot chain, meters and live analysis all run on silence. I could not confirm which hosts behave this way from the code alone.
- **Fix** (behaviour change, ARA target only): render the assigned playback regions from `ARAAudioSourceReader`s, which the JUCE ARAPluginDemo playback renderer does. Readers are created in `prepareToPlay` (`didAddPlaybackRegion`) and read on the audio thread with a bounded timeout. Alternatively, stop assigning regions to the renderer and act as an editor renderer / analysis-only ARA client.
- **Verification**: load `KhensuCopilotARA` in Studio One / Reaper / Cubase / Logic (ARA2) on an audio track and compare the output level and the meters with the same track running the non-ARA `KhensuCopilot`.

#### HIGH-02

**[HIGH-02] Desktop-pushed parameter values after the first one are not saved in the plugin state** | Confirmed | Domain 2

- **Location:** `plugin-copilot/Source/PluginProcessor.cpp`, `KhensuCopilotProcessor::setParamThreadSafe`, lines 921-941. It is called from the transport worker via the `parameterSink` lambda in `PluginProcessor.h:867`. Also involved: JUCE `juce_AudioProcessorValueTreeState.cpp`, `ParameterAdapter::parameterValueChanged`, lines 148-159.
- **Evidence:**
  - Plugin:
    ```cpp
    rawValue->store(parameter->convertFrom0to1(normalized), std::memory_order_relaxed);
    ...
    juce::MessageManager::callAsync([weakProcessor, id, normalized]() { ...
        messageThreadParameter->setValueNotifyingHost(normalized); });
    ```
  - JUCE 8.0.14 adapter:
    ```cpp
    const auto newValue = denormalise (parameter.getValue());
    if (! listenersNeedCalling && approximatelyEqual ((float) unnormalisedValue, newValue))
        return;                       // needsUpdate is NOT set
    unnormalisedValue = newValue; ... listenersNeedCalling = false; needsUpdate = true;
    ```
  - `getRawParameterValue` *is* the adapter's `unnormalisedValue`. The plugin stores the new value there first, so when the message-thread `setValueNotifyingHost` arrives the adapter sees "no change" and returns early. `needsUpdate` stays false, `flushParameterValuesToValueTree()` (called by `copyState()`) skips the parameter, and `getStateInformation` (line 947, `apvts_.copyState()`) saves the old PARAM value. `listenersNeedCalling` starts true, so the **first** change of each parameter after construction still works. Every later push to that parameter is lost from the state.
- **Failure scenario:**
  1. The desktop pushes EQ gain -3 dB, then -6 dB (or a session where the user already moved that knob once).
  2. The audio plays -6 dB, the host sees -6 dB, and the plugin's own state still holds -3 dB.
  3. The user saves the project and reopens it: the plugin restores -3 dB. The host's parameter cache and the plugin disagree, so pluginval-style "state not restored" appears in real use.
  - The same raw-first write races a user edit on the message thread: the queued `callAsync` later overwrites a knob move made in between.
- **Fix:** drop the direct `rawValue->store(...)` and let the message-thread `setValueNotifyingHost(normalized)` be the only write. Desktop pushes arrive at 5 Hz, so one message-loop hop costs nothing audible.
  - Alternative: after the `setValueNotifyingHost`, force the tree with `apvts_.state.getChildWithProperty("id", id).setProperty("value", plain, nullptr)`.
  - Add `if (!std::isfinite(plainValue)) return;` (see the LOW finding below).
  - No parameter-ID or state-format change.
- **Verification:** new case in `tests/plugin/PluginPersistenceTest.cpp`:
  1. `proc.setParamThreadSafe(eqGainDb, -3.0f)` from a `std::thread`, then `runDispatchLoopUntil(50)`.
  2. Repeat with `-6.0f`.
  3. `getStateInformation` → `getXmlFromBinary` → PARAM `eq_gain_db` value. Expect `-6`; on the current code it reads `-3`.
  4. Also load that blob into a fresh processor and check `getParamPlain(eqGainDb) == -6`.
  - The existing `[cxx05]` test only does one push on a fresh instance, which is exactly the case that still works.

#### HIGH-03

**[HIGH-03] Processor unload can block the host message thread ~18 s and then force-kill pool threads** | Confirmed | Domain 3

- **Location:** `Source/PluginProcessor.cpp` `~KhensuCopilotProcessor()` lines 300-338; constants lines 31-32; `PluginProcessor.h` lines 873-874 (`juce::ThreadPool backgroundPool_{2}; shortJobPool_{1};`); `CopilotAnalysisController.cpp` destructor lines 134-149 (`kShutdownWaitMs = 2500`).
- **Evidence:**
  ```cpp
  if (!backgroundPool_.removeAllJobs(true, kLongJobUnloadBudgetMs))   // 8000
      juce::Logger::writeToLog("... did not stop within the unload budget");
  if (!shortJobPool_.removeAllJobs(true, kShortJobUnloadBudgetMs))    // 4000
      ...
  transportController_.stopThread(4000);
  ```
  After a logged overrun nothing else happens; the members' `~ThreadPool` then runs `removeAllJobs(true, 5000); stopThreads();` and `stopThread(500)` kills by force (`juce_ThreadPool.cpp` 130-143, `juce_Thread.cpp` 264-276). `CopilotAnalysisController` pins the module on overrun; the two `juce::ThreadPool`s do not.
- **Failure scenario:** a job that ignores `shouldExit()` (e.g. `FeedbackManager` SQLite write on a locked `khensu.db`, or a WinINet connect that does not honour the read deadline) keeps running. Removing the plugin freezes the DAW UI for up to 8 + 4 + 5 + 4 + 2.5 s, then `TerminateThread` kills a thread that may hold a heap/WinINet/SQLite lock -> later host deadlock or corrupted `khensu.db` WAL.
- **Fix:** on budget overrun, do not let `~ThreadPool` kill: hold the pools in `std::unique_ptr<juce::ThreadPool>`, and when `removeAllJobs` fails call `pinPluginModuleForProcessLifetime()` and `release()` the pool (intentional leak, same pattern as `PluginWorkerPool`). Reduce the budgets (signal both pools and the transport thread first, then a single shared deadline). Compiles on 8.0.14. Behaviour change: overrun leaks threads instead of killing them.
- **Verification:** extend `tests/plugin/CopilotBackgroundWorkTest.cpp` "Processor unload asks running pool jobs to exit instead of killing them" (line 161, credited: covers the cooperative path) with a job that ignores `shouldExit()` for 15 s; assert the destructor returns within a bounded time and no "!! killing thread by force !!" log line appears.

#### HIGH-04

**[HIGH-04] Capture: an unbounded allocation on the message thread can throw `std::bad_alloc` into the host** | Probable | Domain 5

- **Location:**
  - `Source/PluginEditor.cpp` `onCaptureClicked` L918-939.
  - `Source/CaptureRecorder.h` `arm` L24-33.
  - `shared-core/include/khensu/session/PluginCapture.h` `samplesForBeats` L103-107.
- **Evidence:**
  - `samplesForBeats` returns `llround(beats * 60.0 / bpm * sampleRate)` with no upper bound.
  - `arm` only clamps the count: `buffer_.setSize(channels, jmin(samples, 1 << 30), false, true, false);`. That is up to 2^30 × 2 channels × 4 B = 8.6 GB, zero-filled.
  - When the capture finishes, `updateCapture` copies the whole buffer again (`std::make_shared<juce::AudioBuffer<float>>(capture.buffer())`, L954).
  - No try/catch anywhere on this path.
- **Failure scenario:**
  - "The loop region" with a long loop, or a slow tempo at 96-192 kHz, needs gigabytes. A 512-bar loop at 60 BPM and 48 kHz is about 786 MB, then about 1.5 GB with the copy.
  - The allocation and memset freeze the host UI. If it fails, `std::bad_alloc` escapes a JUCE popup callback and terminates the DAW.
- **Fix:**
  - Cap captures, for example `kMaxCaptureSeconds = 600`, in `samplesForBeats`/`samplesForBars` or in `arm`.
  - Allocate inside `try { ... } catch (const std::bad_alloc&) { return false; }`.
  - Move the buffer into the writer job instead of copying it, for example by swapping it with an empty buffer under the Done state.
- **Compat note:** Very long loop captures will be refused with a message.
- **Verification:** Unit test: `arm(samplesForBeats(4096, 60, 192000), 2)` returns false. Manual test in Reaper: a 2-hour loop, then Capture → Loop region.

### Medium

#### MED-01

**[MED-01] `triggerAsyncUpdate()` is called from the audio thread (takes a CriticalSection and may allocate)** | Confirmed | Domain 1

- **Location**: `PluginProcessor.cpp` `processChunk` 861; `parameterValueChanged` 598-612 -> `triggerAsyncUpdate` 605 and `markNonParameterStateChanged` 614-624; ctor 133 (hosted latency callback, which can run on the audio thread through `HostedPluginChainManager::notifyLatencyChanged` 157-162). JUCE `juce_events/native/juce_Messaging_windows.cpp` 91-100; `juce_AsyncUpdater.h` 72-73.
- **Evidence**:
  ```cpp
  if (correctiveDsp_.pendingLatencySamples() != reportedChainLatency) triggerAsyncUpdate();   // 861, audio thread
  // parameterValueChanged: "Any thread (host automation arrives on the audio thread)"
  pendingFixReapply_.store(true, ...); triggerAsyncUpdate();                                  // 604-605
  // JUCE Windows InternalMessageQueue::postMessage
  const ScopedLock sl (lock); ... messageQueue.add (message);   // + PostMessage
  ```
  JUCE's own doc: "beware of calling it from a real-time (e.g. audio) thread, because it involves posting a message to the system queue, which means it may block".
- **Failure scenario**: host automation of `sat_oversampling`, of `fix_amount` while a live fix is held, or of any AI-set DSP parameter, plus a hosted plugin that reports a latency change from its own process call. Each posts a message from the audio callback, which contends on JUCE's queue lock with the message thread (priority inversion) and can grow a `ReferenceCountedArray`. The `shouldDeliver` CAS limits this to one post per message cycle, so the result is an occasional xrun, not a constant load. Existing allocation tests set parameters through `setParamThreadSafe` (raw atomics), so they never drive the listener or async path under `AllocationGuard`.
- **Fix** (no state/ID change; the async work is delayed by up to one timer period): replace audio-thread posts with flags polled by a message-thread timer.
  ```cpp
  std::atomic<bool> asyncWorkPending_{false};
  void requestAsyncWork() noexcept {   // audio-thread safe
      if (juce::MessageManager::existsAndIsCurrentThread()) triggerAsyncUpdate();
      else asyncWorkPending_.store(true, std::memory_order_release);
  }
  // in timerCallback() - and run the reaper Timer at ~30 Hz (startTimerHz(30)), reaping every 15th tick:
  if (asyncWorkPending_.exchange(false, std::memory_order_acq_rel)) handleAsyncUpdate();
  ```
  Use `requestAsyncWork()` at lines 133, 605, 624 and 861.
- **Verification**: extend `PluginAllocationTest.cpp` with a case that arms `AllocationGuard` and calls `apvts.getParameter("sat_oversampling")->setValue(...)`, `setValueNotifyingHost` on `fix_amount` (after `applyLiveFix`), and on an AI-set parameter from inside the guarded processBlock thread. Also stress it with a `MessageManager` busy loop.

#### MED-02

**[MED-02] A non-finite input reaches the hosted plugins (and the capture) before containment; a poisoned hosted plugin mutes the plugin for good** | Probable | Domain 1

- **Location**: `PluginProcessor.cpp` `processBlockInternal` 815-817, `processChunk` 850-876.
- **Evidence**:
  ```cpp
  capture_.process(buffer, transport.playing);                 // raw input recorded
  ...
  const int activeHostedLatency = hostedPlugins_.processBlock(buffer, skipChain, getPlayHead());
  if (!isBlockFinite(buffer)) {                                // only AFTER the hosted chain
      buffer.clear(); correctiveDsp_.reset(); outputStage_.resetState();
  }
  ```
- **Failure scenario**: one NaN/Inf block from upstream (a broken instrument or a bad automation curve in another plugin) passes into the third-party instances. A hosted IIR/reverb whose state goes NaN keeps emitting NaN. From then on every block fails `isBlockFinite` and is cleared, so the track is silent until the hosted plugin is removed, with nothing in the UI saying why. Resetting a hosted VST3 on the audio thread is not an option, because JUCE's `VST3PluginInstance::reset` toggles `setActive`. Smaller effect: `CaptureRecorder` writes NaN into the capture WAV sent to the desktop. Existing test `PluginRealtimeStressTest.cpp:234` covers a hosted plugin that stops emitting NaN by itself, but not an input NaN poisoning a stateful hosted plugin.
- **Fix** (behaviour: a non-finite input block becomes silence before any processing; RT-safe, no allocation):
  ```cpp
  void KhensuCopilotProcessor::processBlockInternal(juce::AudioBuffer<float>& buffer, bool globalBypass)
  {
      juce::ScopedNoDenormals noDenormals;
      const int nSamples = buffer.getNumSamples();
      if (nSamples <= 0) return;
      if (!isBlockFinite(buffer)) { buffer.clear(); nonFiniteInputBlocks_.fetch_add(1, std::memory_order_relaxed); }
      ...
  ```
  Keep the post-chain check for NaN that a hosted plugin produces itself, and publish an atomic "hosted output non-finite" counter the editor can show next to the slot.
- **Verification**: add a `FakeHostedInstances` one-pole filter (state persists); feed 1 block containing a NaN and then 100 clean blocks; require that the output is non-silent after the NaN block. It fails today.

#### MED-03

**[MED-03] Live analysis (CE-DAW-3) drops audio at small block sizes / high sample rates and never completes a window** | Probable | Domain 1

- **Location**: `live/LiveAnalysisFifo.h` 32 (`numSlots = 192`, `kSlotSamples = 512`); `live/LiveAnalysisFifo.cpp` 19-24; `live/CopilotLiveAnalyzer.cpp` 54-55; `live/WindowIssueScanner.h` 35-38, `.cpp` 144.
- **Evidence**:
  ```cpp
  for (int offset = 0; offset < numSamples; offset += kSlotSamples) {
      fifo_.prepareToWrite(1, ...);            // one 512-sample slot per host block, however small
      if (size1 + size2 < 1) { dropped_.fetch_add(1); complete = false; continue; }
  // worker
  while (!threadShouldExit()) { wait(50); ... drainOnce(); }
  // scanner
  static constexpr double kJumpToleranceSec = 0.010;   // a drop > 10 ms closes the window
  WindowIssueScanner(..., double windowSec = 4.0, double minWindowSec = 1.5);
  ```
- **Failure scenario**: the FIFO holds 192 *blocks*, not 192x512 samples. The worker drains every 50 ms. The FIFO overflows once there are more than 192 blocks per 50 ms, that is block size < sampleRate/3840: 48 kHz below 12.5 samples, 192 kHz below 50 samples (for example 32-sample low-latency tracking at 192 kHz). It also overflows when a host prepares with a tiny maximum block and the processor splits every callback into tiny chunks (`processBlockInternal` 830-841). Each overflow leaves a gap of more than 10 ms, which closes the window before the 1.5 s minimum, so no live findings are ever produced. The audio itself is unaffected.
- **Fix** (no behaviour change for normal blocks; RT-safe): pack consecutive contiguous blocks into the current open slot instead of one slot per block. Keep a producer-side "open slot" index and fill level, and publish the slot only when it is full or the timeline is discontinuous. Or size the FIFO in samples (192x512 frames) and wake the worker with `notify()` from a counter rather than a 50 ms poll.
- **Verification**: new case in `CopilotLiveAnalysisTest.cpp`: 192 kHz, 32-sample blocks, play 6 s with a clipped passage, then `drainOnce()` every 50 ms of simulated time; require `droppedSlots() == 0` and one live window published.

#### MED-04

**[MED-04] After a sample-rate change prepared off the message thread, the reference track is silently unplayable** | Confirmed (conditional on host thread) | Domain 1

- **Location**: `PluginProcessor.cpp` `prepareToPlay` 749-756; `reference/ReferenceTrack.cpp` `ReferencePlayer::process` 241.
- **Evidence**:
  ```cpp
  if (path.isNotEmpty() && rate > 0.0 && std::abs(rate - sampleRate) > 0.5
      && juce::MessageManager::existsAndIsCurrentThread())
      loadReferenceAsync(juce::File(path));
  // ReferencePlayer::process
  ... && std::abs(ref->sampleRate - sampleRate_) < 0.5;   // playable only at the decoded rate
  ```
- **Failure scenario**: with the host at 44.1 kHz the user loads a reference, then switches the project to 48 kHz. If the host prepares on a non-message thread, no re-decode is scheduled. `playable_` stays false, so "listen to reference" plays nothing and the loudness comparison is stale, until the user reloads the file. Nothing retries.
- **Fix** (RT-safe; prepare is not the audio thread): always defer the re-decode.
  ```cpp
  if (path.isNotEmpty() && rate > 0.0 && std::abs(rate - sampleRate) > 0.5) {
      const auto weak = weakThis_;
      juce::MessageManager::callAsync([weak, path] { if (auto* p = weak.get()) p->loadReferenceAsync(juce::File(path)); });
  }
  ```
- **Verification**: in `CopilotReferenceMonitorTest.cpp`: `setReferenceForTesting` at 44.1k, call `prepareToPlay(48000, 512)` from a `std::thread`, pump the message loop and the worker, and require `referencePlayer().hasPlayableReference()` after one processBlock.

#### MED-05

**[MED-05] An older build re-stamps a newer state with its own version, so a later load migrates it again and overrides explicit settings** | Probable | Domain 2

- **Location:** `PluginProcessor.cpp`:
  - `getStateInformation` line 948: `state.setProperty(kStateVersionId, kStateVersion, nullptr);`
  - `setStateInformation` lines 1119-1123: `if (savedVersion > kStateVersion) ... "loading the parts this version understands"`.
  - `migrateState` lines 695-714: `vintage.setProperty("value", 1.0f, nullptr);` and `autoGain.setProperty("value", 0.0f, nullptr);` run unconditionally when the node already exists.
- **Evidence:**
  - `replaceState` keeps unknown PARAM children and properties in the APVTS tree, and `copyState()` writes them back.
  - So a v6 project opened and saved by a v5 build carries the v6 `eq_vintage` / `sat_auto_gain` nodes with their real values, but is stamped `khensuStateVersion=5`.
  - When v6 opens it again, `migrateState(…, 5)` forces `eq_vintage = 1` and `sat_auto_gain = 0` over the user's saved choices.
  - The same pattern will hit every future migration that rewrites a value (v6 saving a v7 state).
- **Failure scenario:** collaborators on different Copilot versions, or a user who downgrades:
  - the EQ silently switches from the matched to the cookbook design (audible curve change near Nyquist);
  - saturation drops auto gain, causing a level jump.
- **Fix:**
  1. In `migrateState`, only write the migration value when the PARAM node is absent: `if (!vintage.isValid()) { create; set 1 }`. A genuine v5 build never wrote these nodes.
  2. In `getStateInformation`, stamp `max(kStateVersion, versionLoaded_)` when the loaded state was newer, or write the loaded "newest seen" version in a separate property. A newer build then never re-migrates.
  - Neither change touches parameter IDs. Change 2 alters the version property semantics for downgraded states only.
- **Verification:**
  1. Take a v6 blob with `eq_vintage=0` and `sat_auto_gain=1`.
  2. Rewrite only `khensuStateVersion` to 5. This is exactly what a v5 build re-saves, given unknown-node passthrough.
  3. `setStateInformation` the result. Expect `eq_vintage` 0 and `sat_auto_gain` 1; the current code gives 1 and 0.

#### MED-06

**[MED-06] A/B snapshots, user presets and factory programs skip three user-facing DSP controls (`eq_vintage`, `sat_oversampling`, `lim_link`)** | Confirmed | Domain 2

- **Location:**
  - `PluginProcessor.cpp` lines 198-200: `for (const char* id : kDspParamIds) ... snapshotParams_.push_back(parameter); ... chainMix`.
  - `kDspParamIds` is built at `PluginProcessor.h` 502-506 from the legacy, v5 and `kV6DspParamIds` lists. `kV6DspParamIds` holds only `satCurve`, `satSoftClip` and `satAutoGain` (`PluginProcessor.h` ~line 70).
  - `saveUserPreset`, line 2120: `for (auto* parameter : snapshotParams_) preset.params[...]`.
  - `loadUserPreset`, lines 2143-2151.
  - `captureSnapshot` / `loadSnapshot`.
  - `programValues_`, lines 201-211.
- **Evidence:** `CopilotPresets.h:5-6` states the contract: "A preset sets EVERY built-in DSP parameter: what it does not name returns to the parameter's default". `eq_vintage` (MH-1), `sat_oversampling` and `lim_link` are not in `snapshotParams_`, yet they are user controls: `DspControlGridPanel.cpp:79` (Link knob), `:123-125` (Vintage EQ toggle), `:170` (oversampling).
- **Failure scenario:**
  - A user sets Limiter Link 0 % on snapshot B to compare it with linked A. Switching A/B does not change it, so the comparison is meaningless.
  - A user preset saved with Vintage EQ on reloads, in another project, with the matched EQ: a different sound.
  - "Bypass (flat)" leaves oversampling and link wherever they were.
- **Fix:**
  - Add `ParamIDs::eqVintage`, `satOversampling` and `limLink` to `snapshotParams_` explicitly, after `chainMix`. Do not put them in `kDspParamIds`, which also drives AI dots and Apply-all.
  - `snapshotFromString` already fills absent ids with defaults, so old snapshots and presets load.
  - Factory programs then reset them to defaults (link 100 %, matched EQ, oversampling off).
  - No parameter-ID change. The `khensuSnapOther` string grows by three entries, and older builds ignore unknown ids (line 2240 loop).
- **Verification:** extend `PluginPresetStateTest.cpp` "A/B snapshots keep two parameter sets":
  1. Set `lim_link=0.3` and `eq_vintage=1` on A.
  2. Switch to B and set `lim_link=1` and `eq_vintage=0`.
  3. Switch back and assert A's values return.
  - Also run a user-preset round trip with `lim_link=0.25`.

#### MED-07

**[MED-07] Desktop parameter pushes are dropped after the service restarts** | Probable | Domain 2 (IPC)

- **Location:** `CopilotTransportController.cpp`, `pollOnce`, lines 101-118. On the service side, `local-services/khensu_services/analysis/router_transport.py:226` sets `self.params_generation = 0` per process, and line 451 increments it.
- **Evidence:**
  ```cpp
  if (!paramBaselineSet_) { paramBaselineSet_ = true; lastParamGeneration_.store(generation); return; }
  if (generation != lastParamGeneration_.load(...) && !params.value().params.empty()) { ... apply ... }
  ```
  - The baseline is taken once per plugin instance lifetime. A restarted service starts from generation 0, and its first push is generation 1.
  - If the plugin's last applied generation was 1 (common: a single push earlier), the new push compares equal and is ignored.
  - More generally, any push whose new generation equals the stale one is dropped.
  - The empty generation-0 reply after the restart is skipped by the `!params.empty()` guard, so it never re-baselines.
- **Failure scenario:** the desktop app restarts the service (`ServiceHealthMonitor::restartWedged`, or an app restart while the DAW stays open). The user clicks "send to plugin" and nothing happens on that instance, with no error.
- **Fix:**
  - Re-baseline when the generation goes backwards or the health tracker reports a reconnect: `if (generation < lastParamGeneration_) lastParamGeneration_ = 0;` (generation 0 means no push yet).
  - Better: have the service return a per-process `epoch` (UUID at start) beside `generation` and reset the baseline when it changes. This needs a `SERVICE_VERSION` bump.
  - The same reasoning applies to `lastSeekGeneration_` (line 84). Seeks only move forward when `>` is true, so after a restart every seek with generation at or below the old one is ignored until the counter passes it.
- **Verification:** `CopilotTransportControllerTest.cpp` with the fake bridge:
  1. Poll gen 1 → baseline.
  2. Poll gen 2 with params → applied.
  3. Poll gen 0 with empty params (restart).
  4. Poll gen 1 with params → expect the sink to be called (currently not).
  5. Poll gen 2 with params → expect it called too (currently not, because 2 equals the stale `lastParamGeneration_`).

#### MED-08

**[MED-08] Hosted-chain restore loads third-party modules synchronously, in process, on the message thread, one slot after another** | Probable | Domain 2  
_Also raised in the Domain 6 review._

- **Location:** `PluginProcessor.cpp`, `restoreNextHostedSlotAsync`, lines 1390-1437:
  - `juce::addDefaultFormatsToManager(*formatManager)` creates a new format manager per slot;
  - `resolvePluginDescription` (`findAllTypesForFile`);
  - `createPluginInstanceAsync` (instantiates on the message thread for VST3).
  - Also `HostedPluginChainManager::addPluginInstance`, lines 428-460: the third-party `setStateInformation` runs under `mutex_`.
- **Evidence:**
  - "async" here only means one `callAsync` hop. All module loading and `setStateInformation` of hosted plugins happen on the message thread.
  - The desktop app scans plugins in a worker process (CLAUDE.md CORE-07). The plugin does not; `PluginScanner::setWorkerExecutable` is not used here.
- **Failure scenario:**
  - A project with 16 Copilot instances × 3 hosted slots does 48 module loads and state restores on the DAW's UI thread during project open, leaving the UI frozen for many seconds.
  - A hosted plugin that crashes or hangs in its factory or `setStateInformation` takes the DAW down, and does so every time the project opens. The plugin has no dead-man's-pedal.
- **Fix:**
  - Cache one `AudioPluginFormatManager` per processor.
  - Defer slot restoration across message-loop turns (already sequential, so yield with `Timer`/`callAsync` between slots).
  - Keep a per-machine "last module being loaded" crash marker (like JUCE's dead-man's-pedal, written before load and cleared after). On the next start, leave a slot whose load crashed last time as a placeholder.
  - No state change.
- **Verification:** a test with a fake format/instance whose `setStateInformation` sleeps 300 ms. Restore a state with 3 slots across 4 processors and assert that the message thread services a `callAsync` probe within one slot's time (it gets turns between slots). The crash-marker logic gets its own unit test.

#### MED-09

**[MED-09] Every analysis load starts a deep service job, and 16 instances queue behind 2 shared workers** | Suspected | Domain 2 (IPC backpressure)

- **Location:** `CopilotAnalysisController.cpp`:
  - `loadSession`, lines 268-276: `enrichFromService(...)` runs even when `snapshot.fromStoredResult` is true.
  - `enrichFromService`, lines 27-75: starts an Advanced job and polls it every 100 ms for up to 180 s.
  - `PluginWorkerPool.cpp`: `kWorkers` threads (2, per CLAUDE.md ENG-9) shared by all instances.
- **Evidence:** WF-8's comment says stored measurements mean "no decode, no second analysis". The service enrichment is still requested on every load, and nothing deduplicates across instances in the plugin.
- **Failure scenario:**
  - Reopening a 16-instance project during playback queues 16 loads onto 2 workers.
  - If the service result is not cached (first run, or a cache bump), the last instance shows findings minutes later. Worst case is 8 × 180 s.
  - Meanwhile any other `PluginWorkerPool::submit` work (the editor's capture send, `PluginEditor.cpp:964`) waits behind them.
- **Fix:**
  - Skip `enrichFromService` when `fromStoredResult` and the stored result already has `python_analysis_ran`.
  - Otherwise share one in-flight enrichment per `(session, file)` across instances (a process-wide map of futures).
  - No state change.
- **Verification:** a test with an injected `Loader`/bridge fake counting `startAnalysisJob`. Sixteen controllers bound to the same session with a stored measured result should give 0 (or 1) job starts. Measure wall time with a fake job that takes 2 s.

#### MED-10

**[MED-10] Transport polling multiplies per instance with no coalescing: 16 instances send about 240 localhost requests per second** | Suspected | Domain 2 (IPC)  
_Also raised in the Domain 3 review (5 Hz thread, 3 requests per tick)._

- **Location:** `CopilotTransportController.cpp`, `run`: `wait(200)` then `pollOnce`. `pollOnce` makes three requests: `postPlayhead`, `pollSeek`, `pollPluginParams`. Each processor owns one thread (`PluginProcessor.h:849`).
- **Evidence:**
  - 5 Hz × 3 requests × N instances, each with a 1 s timeout (`kTransportRequestMs`).
  - On top of that, each processor has `backgroundPool_{2}` + `shortJobPool_{1}` (`PluginProcessor.h:873-874`) plus the transport thread: 64 plugin-owned threads at 16 instances, before the shared pools.
- **Failure scenario:** while the service is busy (Demucs, intake), the 1 s transport requests time out across all 16 instances. Health flips to "Disconnected" in every editor, and the WinINet per-server limit (raised to 32, CLAUDE.md) is shared by 48 concurrent transport requests, so analysis requests queue behind them.
- **Fix:**
  - Use one process-wide transport poller, a `SharedResourcePointer` like MixHub, that posts all instances' playheads in one request and fans seek/params out by `instance_id`.
  - Or lower the rate for instances whose host is stopped.
  - Coalescing into one request needs a new route and a `SERVICE_VERSION` bump. Lowering the rate for stopped hosts does not.
- **Verification:** a benchmark with 16 processors prepared and a counting fake bridge factory: expect at most about 15 requests/s total after the fix. Plus a manual check in the app with 16 instances while a Demucs job runs (health label stays Connected).

#### MED-11

**[MED-11] Process-wide unhandled-exception filter can dangle after the module unloads** | Probable | Domain 3  
_Also raised in the Domain 6 review._

- **Location:** `Source/PluginCrashHandler.cpp` `acquire()` 161-172, `release()` 174-185, `filter()` 110-120; called from `PluginProcessor.cpp` ctor line 112 and dtor line 302. Module pin happens only in `PluginWorkerPool.cpp` line 75 and `CopilotAnalysisController.cpp` line 147.
- **Evidence:**
  ```cpp
  g_previous = ::SetUnhandledExceptionFilter(&filter);
  ...
  auto current = ::SetUnhandledExceptionFilter(g_previous);
  if (current != &filter) ::SetUnhandledExceptionFilter(current);   // someone chained after us: leave it
  ```
- **Failure scenario:** (a) the host or another plugin installs its own filter after the first Copilot instance and saves `&filter` as its "previous". The last Copilot instance goes, `release()` sees `current != &filter` and leaves it; if no worker-pool job ever ran, the module is not pinned and the host `FreeLibrary`s it. The next crash anywhere in the process calls the other filter, which chains into unmapped `filter` -> second fault inside the crash handler, the host's own crash report is lost. (b) symmetric case: `g_previous` belongs to another plugin DLL that is unloaded while Copilot is loaded; our filter then calls into unmapped code. Also: the filter is installed in every processor ctor, i.e. during DAW plugin scans; `release()` runs first in the dtor, so a crash during Copilot teardown is not recorded.
- **Fix:** pin the module in `acquire()` (`pinPluginModuleForProcessLifetime()`) the first time the filter is installed - a pinned module makes (a) safe; for (b) there is no safe fix short of not chaining (consider using `AddVectoredExceptionHandler(0, ...)` that only writes the dump when the address is in this module and returns `EXCEPTION_CONTINUE_SEARCH`, removed with `RemoveVectoredExceptionHandler`, which does not form a chain). Move `release()` to the end of the destructor. Compiles on 8.0.14 (Win32 only). Behaviour change: module stays mapped for the process once any instance was created.
- **Verification:** manual: load Copilot in a test host, install a second filter from the host after instance creation, destroy the instance, `FreeLibrary` the module, then raise an exception and check the process dies in the host's handler, not with an access violation at the old module range. `tests/plugin/PluginCrashHandlerTest.cpp` (credited) covers refcount balance and record writing, not chaining/unload.

#### MED-12

**[MED-12] High-contrast palette is process-global but saved per instance** | Confirmed | Domain 3

- **Location:** `Source/ui/PluginLookAndFeel.cpp` statics lines 12-24, `setPalette()` 77-106; `PluginEditor.h` `PaletteScope` lines 77-83; `PluginEditor.cpp` `setHighContrast()` lines 357-364.
- **Evidence:** `PaletteScope` calls `PluginLookAndFeel::setPalette(p.getUiPalette() == 1 ? HighContrast : Dark)` on every editor construction, and `setPalette` remaps every registered root (`registeredRoots()`).
- **Failure scenario:** instance A saved High contrast, instance B saved Dark. Open A's editor (HC), then open B's: every open editor, including A's, switches to Dark while A's state still says 1; A's "High contrast" menu tick is now wrong. Re-opening A flips everything back.
- **Fix:** make the palette a process-wide preference (one setting file, not per-instance state), or apply it per editor via each editor's own LookAndFeel instance and stop mutating statics. Behaviour change either way; document which.
- **Verification:** test with two processors + two editors: set A to HC, construct B's editor, assert A's editor still paints HC tokens. `PluginPaletteTest.cpp` / `PluginEditorAccessibilityTest.cpp` lines 235/260 (credited) cover single-instance save/restore only.

#### MED-13

**[MED-13] Ctrl+Z / Ctrl+Y are always swallowed, even with nothing to undo** | Confirmed | Domain 4

- **Location:** `Source/PluginEditor.cpp` `keyPressed()` lines 474-505 (file offsets as read; function starts after `selectTabByShortcut`), `CopilotUndoHistory.h` lines 70-73.
- **Evidence:**
  ```cpp
  if (code == 'Z' || code == 'z') {
      if (mods.isShiftDown()) processor_.undoHistory().redo();
      else processor_.undoHistory().undo();
      presetBar_.refresh();
      return true;           // regardless of canUndo()/undo()'s bool result
  }
  ```
- **Failure scenario:** with the Copilot editor focused, the DAW's own Ctrl+Z / Ctrl+Y (track edits, clip moves) stops working; unconsumed keys would otherwise be forwarded to the host window (`juce_Windowing_windows.cpp` 3935-3955 `forwardMessageToParent`). Ctrl+B (bypass) and Ctrl+Tab similarly shadow host shortcuts.
- **Fix:** `return processor_.undoHistory().undo();` (and `redo()`), i.e. consume only when the plugin history had a step. Optionally make plugin shortcuts opt-in. Compiles on 8.0.14. Behaviour change: Ctrl+Z with an empty plugin history reaches the host.
- **Verification:** `PluginEditorAccessibilityTest.cpp` (credited: line 130 already checks plain keys go to the host) - add `CHECK_FALSE(ed.keyPressed(KeyPress('Z', cmd, 0)))` on a fresh processor.

#### MED-14

**[MED-14] Hidden-tab timer gating does not work for views inside sub-tabs; Chain view polls at 30 Hz forever** | Confirmed | Domain 4

- **Location:** `ui/DspControlGridPanel.cpp` `visibilityChanged()` 214-221 and `timerCallback()` 311-335; `ui/HostedChainMiniPanel.cpp` 186-195; `ui/EqCurveMiniPanel.cpp` 55-62; `ui/PluginSubTabs.h` 32-41; `ui/PluginSegmentedTabs.cpp` line 116; `ui/IssueTimelinePanel.cpp` line 98 (unconditional 5 Hz).
- **Evidence:** the gate is `if (isVisible()) startTimerHz(30); else stopTimer();`. The top-level `PluginSegmentedTabs` hides the *page* (`pages_[i]->setVisible(i == index)`), i.e. `dspTab_`, not `dspGridPanel_`, whose own visible flag stays true and whose `visibilityChanged()` is never called (same trap CLAUDE.md documents for desktop step pages). Each tick allocates a `std::vector<bool>`, does ~60 `isAiSet()` lookups each a linear `strcmp` over all DSP ids (`PluginProcessor.cpp` 536-541, 718-722), `erase(begin())` on the history vectors, and a tooltip rebuild in `updateLinkSuggestion`.
- **Failure scenario:** every open Copilot editor burns a 30 Hz message-thread timer while the user sits on Issues/Chat/Mix Hub; with many editors open (or hosts that keep editors alive while hidden) this adds measurable UI-thread load. Repaints are culled by JUCE because a parent is hidden, so it is CPU, not overdraw. The comment "Only poll while the Chain tab is shown" is false.
- **Fix:** gate on `isShowing()` inside `timerCallback` (cheap early return), or have `PluginSegmentedTabs`/`PluginSubTabs` call a `setActive(bool)` hook on their views; cache `dspParamIndex` per row at bind time. Compiles on 8.0.14. No behaviour change visible to users.
- **Verification:** editor test: construct the editor, select the Issues tab, assert `!dspGridPanel_.isTimerRunning()` (needs a test accessor). No existing timer-gating test found.

#### MED-15

**[MED-15] Host bypass is not transparent: Reference listening and monitor Solo still change the output** | Confirmed | Domain 5

- **Location:** `Source/PluginProcessor.cpp`:
  - `processBlockBypassed` L792-798 → `processBlockInternal(buffer, true)` L807 → `processChunk` L900-912.
  - `ReferencePlayer::process` is in `Source/reference/ReferenceTrack.cpp` L232-262.
- **Evidence:**
  - The host bypass reuses the full path: `processBlockInternal(buffer, true);`.
  - At the end of `processChunk`, regardless of `globalBypass`: `referencePlayer_.process(buffer, host); monitorSolo_.process(buffer, offline);`.
  - The reference player replaces the signal when `wantRef = playable && !host.offline && listening_`. MonitorSolo filters it unless the mode is Off.
- **Failure scenario:** The user leaves "Hear reference" or "Solo: Side/Sub" on and bypasses the plugin from the DAW. They still hear the reference, or a filtered signal. Host bypass should be bit-transparent apart from latency alignment. Capture, the Mix hub tap and live analysis also keep running in bypass. Those are harmless, but they are not expected either.
- **Fix:** Add a `hostBypassed` flag to `processChunk`. Set it from `processBlockBypassed` only, not from the bypass parameter used for A/B. When it is set, skip `referencePlayer_` and `monitorSolo_`, for example by passing `offline = true` to both. This compiles on 8.0.14.
- **Compat note:** It only changes how the plugin sounds while bypassed. No IDs or state change.
- **Verification:** Plugin test: set listening on with a reference installed via `setReferenceForTesting`, call `processBlockBypassed`, and assert the output equals the latency-delayed input.

#### MED-16

**[MED-16] A finished capture is only sent while the editor is open** | Confirmed | Domain 5

- **Location:** `Source/PluginEditor.cpp` `timerCallback` L988-990 → `updateCapture` L946-975.
- **Evidence:** The only code that turns `State::Done` into a WAV and manifest is the editor's timer (`if (state == State::Done) { ... capture_to_desktop::write ... }`). The processor has no equivalent.
- **Failure scenario:** The user arms "8 bars", closes the plugin window and presses play. The capture completes, but nothing reaches the desktop app until the window is opened again. If the project is closed first, the capture is silently lost. This is a silent no-op on the normal workflow.
- **Fix:** Move the Done→write step into the processor's existing 500 ms reaper timer (`timerCallback`, PluginProcessor.cpp L1567), and post the result to the editor if one exists.
- **Compat note:** None.
- **Verification:** Plugin test: arm, close the editor, feed blocks with `playing=true` until Done, run `timerCallback`, and assert a `*.pending` manifest appears in `capturesDirectory()`.

#### MED-17

**[MED-17] `fix_amount` automation (and parameter writes from the live fix) are applied asynchronously on the message thread, so offline bounces are not deterministic** | Probable | Domain 5

- **Location:** `Source/PluginProcessor.cpp`:
  - `parameterValueChanged` L602-607.
  - `handleAsyncUpdate` L1556-1561.
  - `reapplyLiveFix` L1771-1792.
- **Evidence:**
  - When `fix_amount` changes while a live fix is active, the code only sets a flag and calls `triggerAsyncUpdate()`.
  - The message thread later rewrites up to dozens of DSP parameters through `setParamFromAI` → `setValueNotifyingHost`.
  - None of this checks `isNonRealtime()`.
- **Failure scenario:**
  - In Ableton Freeze, Reaper's offline render, or FL export, render runs faster than real time.
  - The re-applied EQ/comp values land at arbitrary sample positions, and two renders of the same project can differ.
  - The host may also record those writes as new automation, or fight existing automation on those parameters.
- **Fix:**
  - While `isNonRealtime()`, either leave `fix_amount` out of the audio-relevant path (document it as a UI-only control), or apply the live fix inside `processBlock` from a preallocated table of base and target values.
  - At minimum, keep `fix_amount` non-automatable: subclass `AudioParameterFloat` and override `isAutomatable()`. This changes host-visible automatability but not the ID.
- **Compat note:** Making it non-automatable drops existing `fix_amount` lanes from saved projects. The ID and the saved value stay.
- **Verification:** Render the same project with a `fix_amount` ramp twice in Reaper offline (or in the `KhensuPluginTests` automation fuzz with `setNonRealtime(true)`) and null-test the files.

#### MED-18

**[MED-18] AU readiness: parameters have no version hint, and auval runs nowhere** | Confirmed | Domain 5  
_Also raised in the Domain 2 review (LOW there)._

- **Location:**
  - `Source/PluginProcessor.cpp` `createParameterLayout` L340-512: every parameter is built from a bare `const char*` ID.
  - JUCE `modules/juce_audio_processors_headless/processors/juce_AudioProcessor.cpp` `validateParameter` L438-452.
  - `packaging/macos/build_and_package.sh` and `.github`: no `auval` anywhere (grep found 0 matches).
- **Evidence:**
  - JUCE: `#if JucePlugin_Build_AU ... if (wrapperType != wrapperType_Undefined && param->getVersionHint() == 0) std::call_once (flag, [] { jassertfalse; });`.
  - The layout has already been extended by appending parameters in state versions v3, v5 and v6.
- **Failure scenario:** The first AU build asserts in Debug. In Logic and GarageBand, parameters added in a later version can be missing, or automation can be misassigned, without version hints. The AU target is also untested: `build_and_package.sh` signs `Khensu Copilot.component` without ever validating it.
- **Fix:**
  - Before the first AU release, construct every parameter with `juce::ParameterID{ id, 1 }`.
  - Use hint 2 or higher for any parameter appended after the first AU release.
  - Add `auval -strict -v aufx KCop KhMx` to `build_and_package.sh` and fail the build on error.
- **Compat note:** The string IDs do not change, so VST3 and CLAP IDs and the saved state stay stable. The VST3 hash is derived from the string; the version hint does not affect it.
- **Verification:** On a Mac, build the AU in Debug, run `auval -strict`, and load it in Logic.

#### MED-19

**[MED-19] ARA: removing a source can block the host message thread for 5 s, and the controller destructor can reach ThreadPool's force-kill** | Probable | Domain 5

- **Location:** `Source/ara/KhensuAraDocumentController.cpp`:
  - `cancelAnalysis` L255-280.
  - Destructor L158-167.
  - `AnalysisJob::runJob` L123-137.
- **Evidence:**
  - `pool_.removeJob(record.job.get(), true, kCancelWaitMs /*5000*/)` runs on the message thread from `willDestroyAudioSource`.
  - The job polls for cancellation only between reads and around the service call. `AudioAnalyzer analyzer; analyzer.analyze(ref, {});` runs over up to 30 minutes of audio (`kMaxAnalysedSeconds`) without polling.
  - The destructor does `pool_.removeAllJobs(true, 5000)`, after which `~ThreadPool` stops the threads.
- **Failure scenario:**
  - Deleting a long clip, or closing a project, mid-analysis freezes the DAW for up to 5 s per source.
  - If the analyzer is still running, `~ThreadPool` falls back to killing the thread inside the host. That can leave locks held in the CRT or the analyzer.
  - Each job also writes a temporary 24-bit WAV of up to 30 minutes (about 500 MB per stereo source at 48 kHz) into `%TEMP%\KhensuARA`.
- **Fix:**
  - Pass the cancel predicate into `AudioAnalyzer::analyze`, or analyse in chunks.
  - Do not wait on the message thread: set the flag, move the record into a "dying" list reaped by the timer, and have the destructor hand jobs to the pinned `PluginWorkerPool` instead of joining them.
- **Compat note:** None.
- **Verification:** In Reaper's ARA mode, load a 60-minute file, delete the item one second after insertion, and time the UI stall.

#### MED-20

**[MED-20] The reference path from a project is decoded with no path checks; a UNC path leaks NTLM credentials** | Confirmed | Domain 6

- **Location:**
  - `Source/PluginProcessor.cpp` L1147-1168 (restore → `loadReferenceAsync(juce::File(restoredPath))`).
  - `Source/reference/ReferenceTrack.cpp` L119-135.
- **Evidence:** `khensuReferencePath` is taken verbatim from the state and opened with `AudioFormatManager::createReaderFor(file)`. The decode itself is bounded (`kMaxReferenceSeconds` = 15 min).
- **Failure scenario:**
  - A crafted project sets the reference to `\\host\share\a.wav`. Windows authenticates to the remote host over SMB and leaks the user's NetNTLM hash.
  - The project also exposes local absolute paths (user name, folder structure) when shared. The hosted-chain `filePath` has the same privacy issue.
- **Fix:** On restore, reject UNC and device paths and do not load automatically when the file is outside the user's own drives; show "Reference not found, choose again". Consider storing the reference relative to the project, or by hash.
- **Compat note:** None. Network-share references would need re-selecting by hand.
- **Verification:** Unit test that a state with `khensuReferencePath="\\\\127.0.0.1\\x\\a.wav"` never calls `loadReference`.

#### MED-21

**[MED-21] THIRD_PARTY_NOTICES does not cover every library compiled into the plugin binary** | Confirmed | Domain 6

- **Location:** `THIRD_PARTY_NOTICES.md` L17-26. Compare JUCE `LICENSE.md` (dependency list).
- **Evidence:**
  - The notices list JUCE, the VST3 SDK 3.8 (MIT), "ARA SDK 2.x", "clap-juce-extensions / CLAP -" with no version, SQLiteCpp and SQLite.
  - JUCE's modules that the plugin links compile in more libraries:
    - zlib (juce_core);
    - libpng (zlib licence) and IJG jpeglib, which require "based in part on the work of the Independent JPEG Group";
    - HarfBuzz (Old MIT) and SheenBidi (Apache-2.0) (juce_graphics);
    - FLAC (BSD) and Ogg Vorbis (BSD) (juce_audio_formats, used by `registerBasicFormats` for the reference decode).
  - CLAP 1.2.7 (MIT) and clap-helpers (MIT) are compiled in. ARA is pinned to 2.3.0 at commit 0005c532.
  - The BSD, MIT, zlib-style and IJG terms require reproducing the notices with binary distributions. The installer ships only `THIRD_PARTY_NOTICES.md` and `LICENSE` (`khensu-installer.iss` L120-121).
- **Failure scenario:** A binary-only redistribution, for example the macOS `Khensu-Copilot-<ver>-macos-universal.zip` of plugins only, is not licence-compliant. The DMG/zip in `build_and_package.sh` L82 contains just the bundles.
- **Fix:**
  - List every embedded library with its exact version and SPDX ID.
  - Ship the licence texts: copy the JUCE dependency LICENSE files into `Contents/Resources/licenses/` of each bundle, in the same post-build step that already copies `feature_encyclopedia.json`.
  - Add LICENSE and the notices to the plugin zip and pkg.
  - Add the VST trademark attribution required by the VST3 Usage Guidelines (bundled at `VST3_SDK/VST3_Usage_Guidelines.pdf`).
- **Compat note:** None.
- **Verification:** Unzip the release artefacts and check each listed licence text is present.

### Low

#### LOW-01

**[LOW-01] Tail length ignores the plugin's own latency and release tails** | Probable | Domain 1

- **Location**: `PluginProcessor.h` 155; `PluginProcessor.cpp` `updateLatency` 1552-1553.
- **Evidence**: `double getTailLengthSeconds() const override { return hostedTailSeconds_.load(...); }`. Only hosted slots count. The built-in chain holds `lookahead + align + hosted + oversampling latency` samples in its delay lines, plus compressor (up to 1 s), dynamic EQ (up to 2 s) and de-esser release.
- **Failure scenario**: a host that stops calling a silent-input plugin after `tail` (Cubase "suspend VST3 processing", Live, CLAP sleep) can drop the last delayed samples and any compressor/limiter decay at a region end. The worst case is a hosted linear-phase plugin's latency, which is reported as latency but not as tail.
- **Fix** (no state change): `return hostedTailSeconds_.load() + (getLatencySamples() / juce::jmax(1.0, getSampleRate())) + 0.05;` (or include the active release times).
- **Verification**: in Reaper with "Track Performance > auto-bypass when silent", play a 10 ms burst followed by silence through a 3000-sample-latency hosted plugin, and check the burst is output in full.

#### LOW-02

**[LOW-02] Leaving global bypass fades in a corrective chain with stale pre-bypass state** | Probable | Domain 1

- **Location**: `CopilotCorrectiveDsp.cpp` `process` 726-728; `CopilotOutputStage.cpp` 251.
- **Evidence**: `if (bypassed || numSamples <= 0 ...) return;` - while bypass is settled nothing in the chain runs or resets. On exit only `bypassHold_ = latencySamples() + reportedHostedLatency` of dry is held (about 1.5 ms plus detector delay with no hosted latency).
- **Failure scenario**: after a long bypass, the compressor envelope, dynamic-EQ/de-esser envelopes and LR/IIR states still describe old audio. A compressor that was at -10 dB GR reduces the new audio and releases over up to 1 s, heard as a level dip in the first 15 ms fade and beyond. PLG-03 covers stale hosted/limiter audio, not the corrective envelopes.
- **Fix** (RT-safe; `reset()` is allocation-free): in `processChunk`, when `outputStage_.needsProcessedPath(globalBypass)` turns true after being false, call `correctiveDsp_.reset()` once (track the previous `skipChain` in a member).
- **Verification**: comp on at -30 dB threshold, process 2 s at 0 dBFS, bypass 5 s, unbypass on a -30 dBFS sine; the output RMS of the first 200 ms after the fade should be within 0.5 dB of steady state.

#### LOW-03

**[LOW-03] Choice/switch parameters re-design or reset filters instantly (clicks under automation)** | Probable | Domain 1

- **Location**: `shared-core/include/khensu/dsp/RealtimeStages.h` `RealtimeEqBand::setBand` 115-119; `CopilotCorrectiveDsp.cpp` `advanceSmoothers` 354-366.
- **Evidence**:
  ```cpp
  if (channels != channels_) { channels_ = channels; reset(); force = true; }   // state wiped mid-signal
  for (auto& band : bands_) band.setDesign(design);                          // eq_vintage: instant redesign
  if (type != bandType_[k] || mode != bandMode_[k]) { ...; filtersMoved = true; }  // shape/kind: instant
  ```
  The dynamic-EQ threshold/range (`bandDynamics`) and `tsAttackMs`/`tsReleaseMs` are read unsmoothed.
- **Failure scenario**: automating `eqN_mode` (Stereo/Mid/Side), `eqN_kind`/`eqN_type` or `eq_vintage` while a band with gain is on causes a discontinuity/click. Continuous parameters and stage on/off are correctly smoothed/crossfaded (PLG-14 test).
- **Fix** (no ID/state change): treat a band type/mode change like a stage switch. Fade the band out over `kStageFadeSeconds` with its `bandFades_` entry, adopt the new type/mode at zero, and fade back in (the same pattern `readStageTargets` already uses for `satShape_`).
- **Verification**: extend `PluginDspTest.cpp` "Switching a stage ... crossfades" to toggle `eq_mode` and `eq_vintage` on a +6 dB band under a sine, and require the max sample-to-sample step < 0.05.

#### LOW-04

**[LOW-04] Oversampling switch: dry paths jump while the wet path is gated; the gate also mutes offline renders** | Confirmed | Domain 1

- **Location**: `CopilotCorrectiveDsp.cpp` `process` 739-746, 769-779; `PluginProcessor.cpp` `processChunk` 859-883; `CopilotOutputStage.cpp` 233-237.
- **Evidence**: the corrective output is muted for `activeLatency + 64` samples plus two 10 ms fades. `dryDelaySamples = latencySamples() + activeHostedLatency` (which includes the new chain latency) moves in one step, and the A/B Original / blend / bypass dry line is not gated.
- **Failure scenario**: changing `sat_oversampling` during playback gives a deliberate ~25-30 ms dropout on the processed side and a read-pointer jump (click) on the A/B Original/blend side. If the parameter is automated in an offline bounce, the bounce contains the dropout and a latency change the host cannot compensate mid-render.
- **Fix**: gate the A/B dry line with the same `osGate_` value (expose it from the corrective DSP). Optionally ignore oversampling changes while `isNonRealtime()` (adopt at the next prepare). That last part changes behaviour.
- **Verification**: A/B mode 1, sine input, toggle `sat_oversampling` 0->2; measure the max step of the output.

#### LOW-05

**[LOW-05] Monitor-solo crossover at 4 kHz is at/over Nyquist at 8 kHz** | Confirmed | Domain 1

- **Location**: `shared-core/include/khensu/dsp/MonitorSolo.h` 30; `shared-core/src/dsp/MonitorSolo.cpp` 40; JUCE `juce_LinkwitzRileyFilter.cpp` 55.
- **Evidence**: `static constexpr float kMidHighHz = 4000.0f;` ... `highSplit_.setCutoffFrequency(kMidHighHz);` against JUCE `jassert (isPositiveAndBelow (newCutoffFrequencyHz, sampleRate * 0.5));`.
- **Failure scenario**: every prepare at 8 kHz hits a JUCE assertion in Debug builds (pluginval Debug, debug-capture). In Release the "High > 4 kHz" and "Mid" solos are degenerate (`g = tan(pi/2)`). All other stages clamp (0.45/0.49 x fs).
- **Fix**: `highSplit_.setCutoffFrequency(juce::jmin(kMidHighHz, static_cast<float>(spec.sampleRate * 0.45)));` (and likewise for the 250/120 Hz splits).
- **Verification**: `MonitorSolo` prepare at 8000 Hz in a Debug test build with assertions trapped; process all modes and require finite output.

#### LOW-06

**[LOW-06] A grown dry-compensation line starts silent** | Confirmed | Domain 1

- **Location**: `plugin-copilot/Source/GrowableDelayLine.h` `adoptPending` 66-76.
- **Evidence**: `/// The new line starts silent: the dry side is re-aligned anyway ...` with `active_ = next;` and no history copy.
- **Failure scenario**: when a hosted plugin raises its latency beyond the reserved line (more than 1 s, or more than the 0.25 s headroom), the A/B Original / bypass dry path (output stage) and that slot's partial-wet dry path output `delay` samples of silence. This is a dropout of up to the full latency, possibly seconds.
- **Fix**: on adoption, copy the old line's last `min(oldCap, newCap)` samples into the new one (bounded memcpy on the audio thread, once per growth), or crossfade from the old line for one block.
- **Verification**: `HostedChainManagerTest` "A latency raised past a slot's dry line..." - add an assertion that the dry output has no zero-run after the growth with partial wet.

#### LOW-07

**[LOW-07] A host gesture stays open if the editor is destroyed mid-drag, and the undo history stops recording** | Suspected | Domain 2

- **Location:**
  - `ui/EqCurveMiniPanel.cpp`, lines 27-47: `onBandDragStarted` calls `beginChangeGesture` on three parameters, and only `onBandDragEnded` ends them. The destructor at line 64 only stops the timer.
  - `CopilotUndoHistory.cpp`, `parameterGestureChanged`, lines 174-192: `gestureDepth_++`, and the step is only committed when the depth returns to 0.
- **Evidence:** nothing ends an open gesture when the panel or editor goes away. JUCE's `SliderParameterAttachment` (used by `DspControlGridPanel.cpp:250`, `TopFixControl.cpp:98`, `PluginEditor.cpp:202`) also does not end a gesture on destruction.
- **Failure scenario:** the host closes the plugin window (shortcut, project switch, track hidden) while the user is dragging an EQ node.
  - The host keeps those parameters "touched", so in Touch/Latch it keeps writing automation.
  - `gestureDepth_` stays above 0, so every later knob gesture nests inside it and no undo step is ever recorded, until a state load or "Clear history".
- **Fix:**
  - In `EqCurveMiniPanel::~EqCurveMiniPanel` (and in the knob wrapper), end any open gesture: track `draggingBand_`, and if it is at least 0 call `endChangeGesture` on its three parameters.
  - In `ParamUndoHistory`, reset `gestureDepth_` when a gesture-start arrives for a parameter whose previous gesture never ended, or expose `abandonGestures()` for the editor destructor to call.
  - No state change.
- **Verification:** a test that constructs the editor, simulates a drag start on the EQ curve (`onBandDragStarted` callback), destroys the editor, then does one knob gesture on a new editor. Assert one undo step was recorded, and that a counting `AudioProcessorParameter::Listener` saw a gesture end for each start.

#### LOW-08

**[LOW-08] A cancel during recording can be overwritten by the audio thread** | Suspected | Domain 2 (audio→UI handoff)

- **Location:** `CaptureRecorder.h`. `process` (lines 52-77) uses plain stores: `state_.store(written > 0 ? Done : Armed)` and `state_.store(Done)`. `cancel` (lines 36-42) moves Recording to Cancelling with a CAS.
- **Evidence:** the audio thread loads `s == Recording` at the top of `process` and later stores Done or Armed without a CAS. A UI `cancel()` that lands between the two is overwritten.
- **Failure scenario:** the user clicks Cancel as the capture fills (or as playback stops). The state ends up Done, so the capture may still be sent to the desktop, or the recorder re-arms when it was cancelled.
- **Fix:** use `compare_exchange_strong(expected = Recording, Done/Armed)` for the audio thread's transitions out of Recording. If the CAS fails because the state is now Cancelling, store Idle. No state change.
- **Verification:** a two-thread stress test: one thread calls `process` with `hostPlaying` toggling, the other calls `cancel()` at random points. After each `cancel()`, the state must never become Done.

#### LOW-09

**[LOW-09] Service-pushed values are not checked for being finite before they reach the DSP atomics** | Suspected | Domain 2

- **Location:** `PluginProcessor.cpp` lines 921-941 (`setParamThreadSafe`). The sink path is `CopilotTransportController.cpp` lines 113-116.
- **Evidence:** no `std::isfinite(plainValue)` check. `NormalisableRange::convertTo0to1` clamps with `jlimit`, which passes NaN through.
- **Failure scenario:** a malformed or hostile push (the token-authenticated service is local, so the realistic source is a bug) stores NaN in a coefficient source. `processChunk`'s NaN containment (lines 233-237) then clears and resets on every block, and the track goes silent until the parameter changes.
- **Fix:** add `if (!std::isfinite(plainValue)) return;` at the top of `setParamThreadSafe` (together with the HIGH fix above). No state change.
- **Verification:** call `setParamThreadSafe(eqGainDb, std::numeric_limits<float>::quiet_NaN())`, then process 4 blocks of a sine. Output stays non-silent and finite.

#### LOW-10

**[LOW-10] PluginWorkerPool is shared by all instances with two threads; capture/reference jobs queue behind session loads** | Probable | Domain 3

- **Location:** `Source/PluginWorkerPool.cpp` 47-66, `kWorkers = 2` in `PluginWorkerPool.h` line 19; users: `CopilotAnalysisController.cpp` 190, `PluginProcessor.cpp` 1837 (reference decode), `PluginEditor.cpp` 545 (capture write).
- **Evidence:** FIFO `std::deque<std::function<void()>>`, no per-instance fairness; header comment says "one instance's slow load does not hold up another's", which holds only for two instances.
- **Failure scenario:** two instances loading a bound session (SQLite + service enrich) occupy both workers; a third instance's "Capture" write or reference decode waits until they finish; the UI shows "Sending..." for the whole time.
- **Fix:** separate short-I/O queue (capture write) from long loads, or raise kWorkers to 3-4. No API change.
- **Verification:** extend "PluginWorkerPool runs queued jobs on its own threads" (`CopilotBackgroundWorkTest.cpp` line 329, credited) with two blocking jobs and assert a third short job is delayed.

#### LOW-11

**[LOW-11] Docs claim the minidump holds none of the host's data** | Confirmed | Domain 3

- **Location:** `Source/PluginCrashHandler.h` lines 17-18; `.cpp` lines 72-74.
- **Evidence:** `MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules` - MiniDumpNormal includes every thread's stack memory, which holds host and other-plugin data (paths, strings, audio fragments).
- **Fix:** reword the comment and any user-facing privacy text ("stack memory of all threads is included"). No code change required.
- **Verification:** open a test dump in WinDbg and inspect another thread's stack.

---

#### LOW-12

**[LOW-12] No opaque panels; meter/viz repaints re-render gradient parents at vblank rate** | Probable | Domain 4

- **Location:** `PluginEditor.cpp` `paint()` (radial + linear gradient over full bounds, lines 589-607 of the file); `ui/MeterSection.cpp` 10-13 and 48-55 (`drawGlassPanel`); shared-core `StudioMeters.cpp` `AnimatedMeter` ctor (`setOpaque(false)`, VBlankAttachment); `ui/DspControlGridPanel.cpp` `paint()` (fills `bgDark` then `drawGlassPanel`). `grep setOpaque|setBufferedToImage` in `plugin-copilot/Source` returns nothing.
- **Evidence:** meters repaint only on movement (> 0.01 dB, good), but every repaint of a non-opaque child repaints the region in MeterSection (gradient rounded-rect fills + gradient strokes) and the editor (radial gradient). `DspControlGridPanel` fills its full bounds opaquely but does not declare `setOpaque(true)`, so its parents are painted under it on every 30 Hz viz repaint.
- **Failure scenario:** while audio plays, per open editor ~60-144 partial repaints/s each re-rasterising 2-4 gradients over the dirty region; LG-16's "cheap enough for dozens of instances" holds per frame but not with this layering. Software renderer on Windows makes it CPU-bound on the host's UI thread.
- **Fix:** `setOpaque(true)` on components that fill their bounds (`DspControlGridPanel`, `IssueTimelinePanel`, `SuggestionFeedPanel` when it fills), and cache MeterSection's glass background in a `juce::Image` rebuilt in `resized()`/palette change (or `setBufferedToImage(true)` on a background-only child behind the meters). Behaviour change: none visual if bounds are fully filled.
- **Verification:** `--ui-bench`-style profiling is desktop-only; for the plugin, a JUCE `PerformanceCounter` around `MeterSection::paint` with audio playing, or Windows Performance Analyzer on the host UI thread.

#### LOW-13

**[LOW-13] Load Session menu opens SQLite on the message thread** | Confirmed | Domain 4

- **Location:** `PluginEditor.cpp` `onLoadClicked()` (`const auto sessions = CopilotAnalysisController::recentSessions();`), `CopilotAnalysisController.cpp` 106-118.
- **Evidence:** `SessionManager mgr(AppPaths::databaseFile(), SessionManager::OpenMode::ReadOnly); mgr.listSessions(limit);` runs synchronously in the click handler. Also called again automatically after a drag-drop intake completes (`filesDropped` -> `onLoadClicked()`), which pops a menu the user did not ask for.
- **Failure scenario:** a large/locked `khensu.db` (checkpoint, AV scan, slow disk) stalls the DAW UI on click; after a drop intake a popup appears unprompted.
- **Fix:** fetch the list on `runShortInBackground` and show the menu in the callback (SafePointer pattern already used); after intake call `startLoad()` instead of `onLoadClicked()`. Behaviour change: menu appears after a short delay.
- **Verification:** manual - hold an exclusive lock on khensu.db from sqlite3 CLI and click Load Session.

#### LOW-14

**[LOW-14] Focused knobs/combos/segmented tabs consume arrow keys meant for the host** | Probable | Domain 4

- **Location:** shared-core `KhensuKnob.cpp` ctor (`setWantsKeyboardFocus(true)`), `ui/PluginSegmentedTabs.cpp` 20-36, `ui/PresetBar.cpp` 72, `ui/PluginComparisonStrip.h` 45; JUCE `Slider::Pimpl::keyPressed` (consumes arrows), `ComboBox::keyPressed` (arrows/Return).
- **Evidence:** Space is NOT consumed (buttons only react to Return, `juce_Button.cpp` 665-674; unconsumed keys are forwarded to the host HWND), so Space-to-play works. But clicking a knob/combo gives it focus (`mouseClickGrabsKeyboardFocus` default true) and subsequent arrow keys nudge the parameter instead of the DAW's nudge/selection.
- **Fix:** `setMouseClickGrabsKeyboardFocus(false)` on knobs/combos/segment buttons (keyboard users still Tab to them), keeping Tab navigation. Behaviour change for mouse users only.
- **Verification:** manual in Reaper/Ableton: click a knob, press Left arrow, check whether the DAW cursor or the knob moves.

#### LOW-15

**[LOW-15] Each wheel notch is a separate host gesture** | Confirmed | Domain 4

- **Location:** shared-core `KhensuKnob.cpp` `mouseWheelMove()` (`const juce::Slider::ScopedDragNotification gesture(*this);` per event).
- **Failure scenario:** a two-second scroll creates dozens of host undo entries (Cubase, Reaper "undo on parameter change") and dozens of automation-write gesture boundaries.
- **Fix:** begin the gesture on the first wheel event and end it from a ~300 ms `juce::Timer` after the last one. Behaviour change: one undo step per scroll burst.
- **Verification:** test that counts `beginChangeGesture` calls on the APVTS parameter over 10 simulated wheel events.

#### LOW-16

**[LOW-16] Free resize is not persisted; compact view keeps a resizer** | Confirmed | Domain 4

- **Location:** `PluginEditor.cpp` ctor `setResizable(true, true)`; `setView()` (sets limits/size from `ViewSize` enum only); `PluginProcessor.cpp` `kViewSizeProp` stores the enum.
- **Failure scenario:** the user drags the window to 1100x800; on reopen it snaps back to Medium 960x720. In Compact the corner resizer is still drawn though limits are fixed.
- **Fix:** store the last free size (w,h) in the view state and use it when it is inside the limits; `setResizable(!compact, !compact)` in `setView`. State-format addition (bump `kStateVersion` or treat as optional property).
- **Verification:** `PluginEditorAccessibilityTest`-style test: resize, save state, new editor, compare size.

#### LOW-17

**[LOW-17] SuggestionRow state marker is mouse-only (uncommitted edit, audited as-is)** | Confirmed | Domain 4

- **Location:** `ui/SuggestionFeedPanel.cpp` `mouseUp()` 162-173, `paint()` 120-136.
- **Evidence:** the Done/Dismissed toggle is a painted ellipse hit-tested on `e.x >= getWidth() - kCheckW`; the row is not focusable and has no key handler, so keyboard/screen-reader users cannot mark a finding done (the a11y audit only checks names/tooltips). The new `textArea()` layout correctly keeps text clear of the buttons; `buildEnvelope` still emits non-monotonic times when `end_sec < start_sec + 0.1` (lines 102-109).
- **Fix:** make the marker a small `juce::Button` (or give the row `setWantsKeyboardFocus(true)` + Return/Space toggling and an accessibility toggle action); clamp `tEnd = max(tEnd, tStart + 0.2f)` in `buildEnvelope`.
- **Verification:** `SuggestionIssueStateTest.cpp` / `SuggestionFeedLogicTest.cpp` (credited) - add a keyboard toggle case and a zero-length time-range envelope case.

---

#### LOW-18

**[LOW-18] Self-hosting guard misses the ARA variant and renamed builds** | Confirmed | Domain 5

- **Location:** `Source/PluginProcessor.cpp` `isCopilotItself` L1329-1338.
- **Evidence:** `description.name == selfName` (`JucePlugin_Name`, which is "Khensu Copilot" or "Khensu Copilot ARA") or the file stem equals `selfName`. "Khensu Copilot" can therefore host "Khensu Copilot ARA" and the reverse.
- **Failure scenario:** The PLG-24 recursion and transport/Mix-hub feedback this guard exists to prevent comes back through the other variant.
- **Fix:** Compare the manufacturer code or manufacturer name ("Khensu") together with a name that starts with "Khensu Copilot", or compare `PluginDescription::uniqueId` against both KCop and KCoA.
- **Compat note:** None.
- **Verification:** Unit test with a `PluginDescription{name="Khensu Copilot ARA", manufacturerName="Khensu"}`.

#### LOW-19

**[LOW-19] Mix hub is per binary: VST3, CLAP and ARA instances in one project do not see each other** | Probable | Domain 5

- **Location:** `Source/mixhub/MixHub.h` L6-16, L65 (`juce::SharedResourcePointer<MixHub>` per module).
- **Evidence:** The hub is a static per loaded module. `.vst3`, `Khensu Copilot ARA.vst3` and `.clap` are three separate DLLs. The header only documents the sandboxed-process case.
- **Failure scenario:** A user mixing CLAP and VST3 instances (Bitwig, Reaper) sees an incomplete Mix tab, and Unmask does nothing between them.
- **Fix:** Document it in the Mix tab text, or move the hub to the service or a named shared-memory segment.
- **Verification:** In Reaper, put one VST3 and one CLAP instance on two tracks and check the Mix tab lists both.

#### LOW-20

**[LOW-20] Fix automation is clocked by a 30 Hz message-thread timer, not the audio timeline** | Confirmed | Domain 5

- **Location:**
  - `Source/PluginProcessor.cpp` `armFixAutomation` L1618-1638, `tickFixAutomation` L1646-1653.
  - `Source/automation/FixAutomation.cpp` L124-131, L175-210.
- **Evidence:**
  - `fixWriter_.tick(telemetry.position_sec, telemetry.is_playing, ...)` runs from `startTimerHz(30)`.
  - Lanes include the stage switches (`eq_on` etc.), and these ramp linearly from 0 to 1 over 0.25 s.
  - Only band 1 of the EQ is mapped (`eq_freq_hz` → `eq_freq`).
- **Failure scenario:**
  - Recorded automation lands late by the message-thread jitter, the block size and the reported latency.
  - It is very sparse at fast tempos.
  - Bool lanes get intermediate values.
  - It overwrites band 1 even when a live fix owns that band.
  - During an offline render the 30 Hz clock does not follow the render.
- **Fix:** Write step points for bool lanes. Stop the writer while `isNonRealtime()`. Optionally drive `tick` from the audio-thread position through an atomic, and pick a free EQ band the same way Unmask does.
- **Verification:** Arm a fix in Reaper with Write mode, play through, and inspect the envelope points against the finding's start time.

#### LOW-21

**[LOW-21] `setCurrentProgram` claims it is safe on any thread but fires every parameter listener** | Suspected | Domain 5

- **Location:** `Source/PluginProcessor.cpp` L2047-2059. Header comment L163-166: "No locks or allocation, so a host may call it from any thread."
- **Evidence:** It calls `setValueNotifyingHost` on about 110 parameters. That runs the APVTS listeners, `parameterValueChanged` → `markNonParameterStateChanged` → `triggerAsyncUpdate`, and the wrapper's host notification.
- **Failure scenario:** A host that sends program changes on the audio thread (a VST3 program-change parameter processed in `process`) gets about 110 host notifications from inside the callback.
- **Fix:** On a non-message thread, store the requested program atomically and apply it from `handleAsyncUpdate`.
- **Verification:** pluginval strictness 10 with `--validate-in-process` and program changes. Or call `setCurrentProgram` from a test thread while the RT-allocation guard in `KhensuPluginTests` is armed.

#### LOW-22

**[LOW-22] Parameters show no units in host automation lanes** | Confirmed | Domain 5

- **Location:** `Source/PluginProcessor.cpp` L354-510.
- **Evidence:**
  - No parameter has a label (`AudioParameterFloatAttributes().withLabel(...)`).
  - The log ranges print `juce::String(v, 2)`, for example "1000.00" with no "Hz".
  - Linear ranges use the default formatting, for example "EQ Gain" with no "dB".
- **Failure scenario:** Users see unit-less values in Reaper, Live and Bitwig lanes and in generic UIs.
- **Fix:** Add `.withLabel("Hz" / "dB" / "ms" / "%")`. Labels do not change IDs, ranges or state. Keep the string↔value functions round-trip safe, which the clap-validator check covers.
- **Verification:** clap-validator `param-conversions` and pluginval.

#### LOW-23

**[LOW-23] "View full reasoning on Desktop" does nothing visible when the service is down** | Confirmed | Domain 5

- **Location:** `Source/PluginEditor.cpp` L43-57.
- **Evidence:** `bridge.postEvent(sessionId, "show_reasoning", ...)` is fire-and-forget on the short pool. The result is ignored, and no status text is shown.
- **Fix:** When the call fails, post its result back and show "Khensu Mixing is not running".
- **Verification:** With the service stopped, click the button and observe that nothing happens.

---

#### LOW-24

**[LOW-24] Crash handler loads dbghelp.dll by bare name (DLL search order)** | Confirmed | Domain 6

- **Location:** `Source/PluginCrashHandler.cpp` `loadDbgHelp`.
- **Evidence:** `::LoadLibraryW(L"dbghelp.dll")` is called at `acquire()`, in the constructor of every first instance. dbghelp is not a KnownDLL, so the search starts in the host EXE's directory.
- **Failure scenario:** A per-user host install (portable REAPER, a host under `%LOCALAPPDATA%`) with a planted `dbghelp.dll` beside the EXE gets code execution when the Copilot is instantiated.
- **Fix:** `::LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)`.
- **Compat note:** None.
- **Verification:** Process Monitor: load the plugin in a host and check that dbghelp loads from `System32` only.

#### LOW-25

**[LOW-25] The SBOM generator misses the plugin's real C++ components and records no licences** | Confirmed | Domain 6

- **Location:** `scripts/generate_sbom.py` L85-110.
- **Evidence:**
  - It takes the raw token after `GIT_REPOSITORY` / `GIT_TAG`. In `FetchClapJuceExtensions.cmake` and `FetchARASDK.cmake` those are `"${_khensu_clap_url}"` / `"${KHENSU_CLAP_JUCE_EXT_COMMIT}"` and `"${_khensu_ara_url}"` / `"${KHENSU_ARA_SDK_TAG}"`, so those entries get no purl and an unresolved version.
  - There is no `licenses` field for any C++ component.
  - The JUCE-bundled libraries (VST3 SDK 3.8.0, zlib, libpng, jpeglib, FLAC, Vorbis, HarfBuzz, SheenBidi) and the CLAP submodules are absent.
  - Catch2 (test only) is included with no scope.
- **Fix:**
  - Emit a separate plugin SBOM (`khensu-copilot.cdx.json`) from the resolved `_deps` checkouts (`git rev-parse HEAD`, plus submodule status).
  - Add hand-maintained entries for the JUCE-vendored libraries, with SPDX licences.
  - Mark Catch2 `scope: excluded`.
  - Attach the SBOM to the release next to `local-services/runtime-sbom.cdx.json`.
- **Verification:** Run the generator and confirm the CLAP and ARA components carry purls and licences.

#### LOW-26

**[LOW-26] Signing script: stale scope comment, and the PFX password on the signtool command line** | Confirmed | Domain 6

- **Location:** `packaging/sign-artifacts.ps1`, the `$required` / `$optional` block and the `$certArgs` block.
- **Evidence:**
  - The comment says "The CLAP and ARA builds ... are not in the installer yet". The installer does ship them (`khensu-installer.iss` L110-116, L138-143). They are still signed when present, so this is a documentation problem only.
  - `$certArgs = @("/f", $PfxPath, "/p", $env:KHENSU_SIGN_PFX_PASSWORD)` puts the password in the command line, which other processes can read while signtool runs.
- **Fix:**
  - In `-Require` mode, make CLAP and ARA required whenever the installer will include them.
  - Prefer `/sha1` with a cert-store thumbprint, or an HSM / Azure Trusted Signing via `/dlib`, so no password goes on the command line.
- **Verification:** Run a `-Require` release with the ARA bundle present but unsigned, and check it fails.

#### LOW-27

**[LOW-27] The pin check only warns when git is missing or the source is not a checkout** | Confirmed | Domain 6

- **Location:** `cmake/VerifyPin.cmake` L11-17 and L24-27.
- **Evidence:** `message(WARNING "... cannot verify the pinned commit ...") return()`. A release machine without git on PATH builds from whatever is in `_deps`.
- **Fix:** Under `KHENSU_RELEASE=ON`, make both conditions `FATAL_ERROR`.
- **Verification:** Configure with git hidden from PATH and the release flag on; configure should fail.

## 4. Adversarial scenario log

### Scenarios 1 and 3 (sample-rate / block changes; hostile input)

| # | Scenario | Verdict | Responsible path | Exact test |
|---|----------|---------|------------------|-----------|
| 1a | Sample-rate change 44.1k -> 96k -> 8k -> 192k between prepares, editor closed, no hosted chain | **Likely Pass** (Debug: JUCE assertion at 8 kHz, see MonitorSolo LOW) | `prepareToPlay` re-prepares every stage; latency re-reported (lookahead scales with fs) | Processor-level loop: for fs in {44100, 96000, 8000, 192000}: `releaseResources(); prepareToPlay(fs, 512)`, 2 s of pink noise + full-scale impulses, assert finite output, `getLatencySamples() == outputStage latency + 0`, and impulse-response peak at the reported latency. No existing processor test covers 8k/192k or a rate change. |
| 1b | Same, with a hosted VST3 and the host preparing on a non-message thread | **Likely Fail** (hang) | `HostedPluginChainManager::prepareToPlay` -> JUCE `MessageManagerLock` under `mutex_` vs `timerCallback` -> `reap()` | See the CRIT verification (std::thread prepare + 50 ms message-thread timer). |
| 1c | Rate change with a reference loaded | **Likely Pass** on message-thread prepare; **Likely Fail** off it | `prepareToPlay` 749-756 | See the reference MED verification. |
| 1d | Variable host blocks 1..1024 each callback (random), prepared 512 | **Likely Pass** for audio (split at 512, 32-sample control blocks, per-block ramps); **Likely Fail** for live analysis at tiny blocks; CPU at 1-sample blocks: Cannot Determine | `processBlockInternal` 830-841, `CopilotCorrectiveDsp::process`, `LiveAnalysisFifo::push` | Feed a 10 s sine sweep through `processBlock` with random sizes in [1,1024] and with fixed 512, all stages on; require max abs difference < 1e-4 (block invariance), no allocation under `AllocationGuard`, and `getLiveAnalyzer().droppedSlots()==0` at 48k (fails for runs of blocks < 13 samples). |
| 1e | Host block larger than prepared (prepared 64, sends 4096) | **Likely Pass** (existing `[audit027]` tests) | split + hosted sub-split | `PluginAllocationTest.cpp:296/324` (existing). |
| 3a | DC (+0.5 constant), 30 s, all stages on, limiter on | **Likely Pass** | DC passes to the limiter (holds the ceiling); saturation DC-blocked; K-weighting removes DC from the meters/A/B match (match gain -> 1) | Constant 0.5 input; assert output finite, abs <= ceiling, `getMomentaryLufs()` < -60, `outputStage.matchGainDb()` finite. |
| 3b | Impulses: +1, -1, and +100 (+40 dBFS) single samples, sat drive 24 dB, limiter on/off | **Likely Pass** (stable ADAA `logCosh`, limiter `requiredFor` guards, comp/dyn finite recovery) | `RealtimeSaturation::process`, `LookaheadBrickwallLimiter::processImpl` | Impulse train every 4800 samples at the three amplitudes with every stage on; assert finite; with the limiter on assert abs(out) <= ceiling (sample peak). |
| 3c | NaN / +Inf / -Inf samples in the input, no hosted chain | **Likely Pass** (one block of silence, then states reset) | `processChunk` 872-876 | Inject NaN at sample 100 of block 3; assert all outputs finite and signal recovers by block 5 (mirror of `PluginRealtimeStressTest.cpp:234` with input NaN). |
| 3d | NaN in the input with a stateful hosted plugin | **Likely Fail** (permanent silence) | hosted chain runs before containment | See the NaN MED verification. |
| 3e | Ultrasonic: 30 kHz sine at 96k, and 21 kHz at 44.1k, 0 dBFS, limiter on at -1 dBTP | **Likely Pass** (filters clamped <= 0.45 fs; detector 4x oversampled; sample-peak ceiling exact) | `CopilotOutputStage::process` steps 1-2 | Assert sample peak <= ceiling; also measure true peak via `takeTruePeaks` and report the overshoot (expected small; the docs allow ISP overshoot on the A/B sides only). |
| 3f | 10 minutes of digital silence after loud material, then a signal | **Likely Pass** (FTZ/DAZ via ScopedNoDenormals covers float and double states; PeakHold and EMA floors; integrated histogram unaffected below -70 LUFS) | all stateful stages | Process 1 s of 0 dBFS noise, then 600 s of zeros in 512-blocks timing each block (assert no block > 5x the median CPU time), then a sine; assert output finite and level-correct within 50 ms (and after the compressor release). |

### Scenario 2: automation storm on all parameters while the editor is opened and closed rapidly

- **Verdict: Likely Pass**, with one residual (the open-gesture LOW finding).
- **Responsible path:**
  - Host automation calls `AudioProcessorParameter::setValue` (audio thread). Listeners are the processor's `parameterValueChanged`, `ParamUndoHistory::parameterValueChanged` (empty), and the editor's JUCE `ParameterAttachment`s, which `triggerAsyncUpdate` off the message thread.
  - Editor construction and destruction add and remove those listeners under the parameter's `listenerLock`. JUCE serialises this; the audio thread can briefly contend on it during open/close, which is the standard JUCE cost.
  - Every editor async callback is guarded by `SafePointer` (`PluginEditor.cpp` 406/519/537/878/928/963/1056) or by the processor's `weakThis_`.
  - Hosted editor windows are closed before their slots retire (PLG-06, `PluginControlTest.cpp:92`).
  - The `PluginLookAndFeel` root registry is unregistered in the editor destructor (`PluginEditor.cpp:353`).
- **Existing credit:** `PluginAutomationFuzzTest.cpp:25` and `:62`, `PluginRealtimeStressTest.cpp:135`, `PluginvalStateRestorationTest.cpp:80`, `PluginEditorAccessibilityTest.cpp`. None of them create and destroy editors while automation runs.
- **Exact test to add** (`tests/plugin/PluginEditorChurnTest.cpp`, `[plugin][stress]`):
  1. Prepare a processor at 48 kHz/256.
  2. Start `AudioThreadSimulator` (from `PluginRealtimeStressTest.cpp`).
  3. Start an automation thread that, every 0.5 ms, calls `p->setValue(rng.nextFloat())` on every `getParameters()` entry (host-style, no notify), and on every 10th pass `setValueNotifyingHost`.
  4. On the message thread, 300 times: `std::unique_ptr<juce::AudioProcessorEditor> e(proc.createEditor()); e->setSize(...); runDispatchLoopUntil(rng.nextInt(10)); e.reset(); runDispatchLoopUntil(1);`.
  5. Every 50 iterations, open an editor and simulate an EQ-curve drag start, then destroy it.
  6. Assert:
     - no crash;
     - `violationCount() == 0` (no audio-thread allocation);
     - `!audio.sawNonFinite()`;
     - one knob gesture afterwards produces exactly one undo step (this exposes the open-gesture LOW finding);
     - a final `getStateInformation` → `setStateInformation` → `getStateInformation` is byte-equal.

### Scenario 4: 16 instances, session save/reload during playback, corrupted preset data

- **Verdict:**
  - **Likely Pass** for crash-freedom and integrity under random corruption and a normal reload.
  - **Likely Fail** for:
    - values the desktop pushed (HIGH finding: the saved state holds stale values);
    - crafted preset data (the two CRIT findings: arbitrary module load / UNC access, and deep-nesting stack overflow).
  - **Cannot Determine** without a host for the load-time UI stall and the request load: hosted-chain modules load serially on the message thread, 16 instances × 3 transport requests run at 5 Hz, and analysis queues on 2 shared workers.
- **Responsible path:**
  - `setStateInformation` runs on the host's message thread (the JUCE VST3 wrapper asserts this). Parameters cross to the audio thread as APVTS atomics; strings cross under `presetLock_` / `referenceLock_`.
  - Hosted chain: rebuilt via `restoreHostedChainAsync`, swapped for the audio thread by snapshot plus epoch retirement.
  - Transport: per-instance `CopilotTransportController` threads.
  - Session refresh: `CopilotAnalysisController` on `PluginWorkerPool`.
  - Inter-instance traffic: MixHub (in-process only; sandboxed hosts give one hub per process, as documented).
  - Ids: the instance-id registry.
- **Existing credit:**
  - `PluginPersistenceTest.cpp:163` (random and invalid blobs);
  - the `PluginControlTest.cpp:385` (id uniqueness, migration) and `:184` (one load at a time) cases;
  - `CopilotMixHubTest.cpp:200`, `:262`, `:313` (multi-instance);
  - `CopilotTransportControllerTest.cpp:237` (per-instance targeting).
- **Exact test to add** (`tests/plugin/PluginMultiInstanceReloadTest.cpp`, `[plugin][stress][multi-instance]`):
  1. Create 16 `KhensuCopilotProcessor`s, each prepared and given distinct values on 10 random parameters. Each also gets a snapshot B, a user preset name, and one fake hosted slot through `addPluginInstanceToChain(preparedFake(...))`.
  2. Run one audio thread that round-robins `processBlock` over all 16.
  3. Ten times, while audio runs:
     - save all 16 blobs;
     - call `setStateInformation` on each with its own blob, then `runDispatchLoopUntil(20)`;
     - assert each re-save is byte-equal, instance ids are unique, `getMixHub().getNumRegistered() == 16`, there is no non-finite output, and `violationCount() == 0`.
  4. Desktop-push check:
     - on instance 0, `setParamThreadSafe(eq_gain_db, -3)` then `(-6)` from a worker thread;
     - dispatch, save, reload into a new processor;
     - expect -6. **This fails today.**
  5. Corrupted blobs (each must be rejected with state unchanged and no crash):
     - truncated at 50 %;
     - 1 % random bit flips after the header;
     - a PARAM with `value="1e999"`;
     - a 200 000-deep `<a>` nest under the right root. **This crashes today.**
  6. A blob whose slot `filePath` is `\\127.0.0.1\share\x.vst3`: expect a placeholder and no load attempt. **This fails today.**

## 5. Verification commands

None of these were run for this audit. Paths assume the Release build in `build/`.

**pluginval, strictness 10** (the repo's own runner downloads v1.0.4 and runs fixed then randomised order):

```powershell
pwsh scripts/verify_all.ps1 -Only pluginval
# or directly:
pluginval.exe --strictness-level 10 --validate-in-process --timeout-ms 600000 `
  --output-dir build\verify-logs\pluginval `
  "build\plugin-copilot\KhensuCopilot_artefacts\Release\VST3\Khensu Copilot.vst3"
pluginval.exe --strictness-level 10 --randomise --validate-in-process `
  "build\plugin-copilot\KhensuCopilot_artefacts\Release\VST3\Khensu Copilot.vst3"
```

Run it on the ARA variant (`Khensu Copilot ARA.vst3`) too, and with a hosted VST3 restored in the state
for CRIT-01 and CRIT-04 (pluginval does not exercise the hosted chain on its own).

**auval (macOS, AU)** - manufacturer `KhMx`, codes `KCop` / `KCoA`, type `aufx`:

```bash
auval -v aufx KCop KhMx
auval -strict -v aufx KCop KhMx
killall -9 AudioComponentRegistrar   # after reinstalling, so the new build is picked up
```

Expect JUCE's missing-version-hint assertion first (MED-18) in a Debug AU build.

**Sanitizers (Windows, MSVC):**

```powershell
pwsh scripts/verify_all.ps1 -Only asan          # ASan build + the three C++ suites, incl. KhensuPluginTests
pwsh scripts/verify_all.ps1 -Only debug-capture # Debug run with OutputDebugString captured (JUCE asserts, leaks)
```

MSVC has no UBSan or TSan. For data races (MED-01, LOW-08, CRIT-01) and RT-safety, build the plugin
tests with clang on macOS or Linux:

```bash
cmake -B build-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_FLAGS="-fsanitize=thread -g"
cmake --build build-tsan --target KhensuPluginTests -j4 && ./build-tsan/tests/KhensuPluginTests
cmake -B build-ubsan -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
cmake --build build-ubsan --target KhensuPluginTests -j4 && ./build-ubsan/tests/KhensuPluginTests
# RealtimeSanitizer (clang >= 20): mark processBlock [[clang::nonblocking]] and build with
#   -fsanitize=realtime  -> reports any allocation, lock or syscall reached from it (MED-01).
```

The repo's own guards to keep running: `KhensuPluginTests` (real-time allocation guard, automation
fuzz, state round trip, `[audit027]` block splitting) and `verify_all -Only clap-e2e`.

**DAW checks no tool covers:** Ableton freeze and export (offline render, MED-17, LOW-04), FL Studio
variable buffers with "Use fixed size buffers" off, Reaper with 16 instances and a project reload while
playing (MED-09, MED-10), Logic with the AU after auval, and an ARA host (Studio One or Reaper ARA) for
HIGH-01 and CRIT-03.

## 6. Remediation plan

Ordered by dependency: thread safety and lifecycle, then state and parameters, then DSP correctness,
then host compatibility, then UI, then cleanup. Effort: S under a day, M one to three days, L more.
"State" marks a fix that changes saved state, parameter IDs or behaviour users may rely on.

| # | Item | IDs | Effort | Notes |
|---|---|---|---|---|
| 1 | Hosted prepare outside the chain mutex, on the message thread only | CRIT-01 | M | Add a threaded-prepare test (std::thread prepare + message-thread timer). |
| 2 | ARA teardown: release the job and reader when `removeAllJobs` times out (as `cancelAnalysis` does); don't block the host 5 s per removed source | CRIT-03, MED-19 | S | |
| 3 | Bound processor teardown: one shared deadline across the waits; leak, don't kill, a pool that overruns | HIGH-03 | M | |
| 4 | No `triggerAsyncUpdate` from the audio thread: atomic flag polled by the message-thread timer | MED-01 | S | Then run RealtimeSanitizer on processBlock. |
| 5 | Crash filter: pin the module whenever the filter is installed, or don't install it in hosts | MED-11, LOW-24 | S | Load dbghelp from System32 by full path. |
| 6 | Restored hosted-chain paths: allow only paths in the user's scanned plugin list; anything else restores as a placeholder the user confirms; refuse UNC paths | CRIT-04 | M | State: an unknown path no longer auto-loads (security fix). |
| 7 | Same path rules for the restored reference track | MED-20 | S | |
| 8 | Bound the XML parse: reject nesting deeper than a fixed limit before `parseXML`, or parse the state as a ValueTree binary | CRIT-02 | S | |
| 9 | Desktop pushes: drop the raw atomic store and let `setValueNotifyingHost` set the value | HIGH-02 | S | Behaviour: the value lands after the async hop (one message-loop turn). |
| 10 | State versioning: never re-stamp a newer state with an older version; migrate only from below | MED-05 | S | State. |
| 11 | Presets / A-B / factory programs carry `eq_vintage`, `sat_oversampling`, `lim_link` | MED-06 | S | State: preset format gains three keys; old presets keep the defaults. |
| 12 | Service restart: reset the push generation on reconnect | MED-07 | S | |
| 13 | Parameter version hints (`ParameterID{id, 1}`) | MED-18 | S | Check that the CLAP and VST3 ids are unchanged before shipping (State/IDs). |
| 14 | Finite checks on the input before the hosted chain and on pushed values | MED-02, LOW-09 | S | |
| 15 | Capture: cap the length (and allocate off the message thread, catching `bad_alloc`); send finished captures without the editor | HIGH-04, MED-16 | M | |
| 16 | Host bypass fully transparent (reference listening and Solo off in `processBlockBypassed`) | MED-15 | S | Behaviour. |
| 17 | Offline render: apply `fix_amount` automation in the audio path, or flag it when `isNonRealtime()` | MED-17, LOW-20 | M | |
| 18 | Reference re-decode after an off-thread sample-rate change | MED-04 | S | |
| 19 | ARA renderer: render the analysed source, or stop declaring playback rendering | HIGH-01 | M | Confirm in an ARA host first (Suspected). |
| 20 | Service load: share one transport poller per process, back off when idle, reuse stored measurements before starting a deep job | MED-09, MED-10 | M | |
| 21 | Hosted-chain restore off the message thread, with crash quarantine | MED-08 | L | |
| 22 | Live analysis FIFO sized from block size and sample rate | MED-03 | S | |
| 23 | Undo keys pass to the host when there is nothing to undo; timers stop in hidden sub-tabs; palette per instance | MED-13, MED-14, MED-12 | S | |
| 24 | THIRD_PARTY_NOTICES and SBOM cover what the plugin binary compiles in; licence texts in the plugin zip | MED-21, LOW-25 | S | |
| 25 | DSP polish: tail length, bypass state reset, click-free switches, oversampling switch, 8 kHz crossover, dry line | LOW-01..06 | M | |
| 26 | State/IPC polish: open gesture on editor close, capture cancel race | LOW-07, LOW-08 | S | |
| 27 | Concurrency and UI polish | LOW-10..17 | M | |
| 28 | Host polish: self-hosting guard for the ARA variant, mix hub across formats, setCurrentProgram, units, reasoning button | LOW-18, LOW-19, LOW-21..23 | M | |
| 29 | Release tooling: signing script password, pin check strictness | LOW-26, LOW-27 | S | |


## Appendix A. Format guards, host notes, Pro Tools

- **Format guards:**
  - Every ARA call is behind `#if JucePlugin_Enable_ARA`: PluginProcessor.h L86-88 and L156-158, .cpp L10-12, L758-760, L769-771, L819-823 and L1582-1595.
  - `KhensuAraDocumentController.cpp` compiles to nothing without ARA.
  - No `wrapperType` checks are needed and none are present.
  - The CLAP render mode reaches `setNonRealtime` (`clap-juce-wrapper.cpp` L1591-1594).
- **FL Studio variable buffers:**
  - Blocks larger than prepared are split once (PluginProcessor.cpp L825-841) and again inside the hosted chain (HostedPluginChainManager.cpp L329-335).
  - Smaller blocks pass through.
  - Non-owning `AudioBuffer` views stay allocation-free for fewer than 32 channels.
- **Reaper multichannel and PDC:**
  - `isBusesLayoutSupported` accepts mono/mono or stereo/stereo only (L514-522), so multichannel tracks are refused rather than mis-indexed.
  - Latency = lookahead + corrective chain (oversampling) + hosted latency, reported from the message thread (`updateLatency` L1531-1554).
  - Bypass is latency-aligned (`processBlockBypassed` → aligned dry, CopilotOutputStage.cpp L230-244).
  - The tail tracks the longest hosted tail.
- **Ableton freeze / offline render:**
  - `setNonRealtime` is lock-free with an early-out (L774-785). The A/B mode, A/B blend, reference and solo are forced off offline (L111, L879, L903).
  - See the `fix_amount` finding above for what remains.
- **Pro Tools / AAX:** out of scope. `FORMATS` is VST3 (+AU on Apple) only. AAX appears only in the harden-link loop (`plugin-copilot/CMakeLists.txt`). Shipping AAX would need an Avid developer agreement, the AAX SDK (JUCE marks it "Proprietary Avid / GPLv3"; the GPLv3 option is combinable with AGPLv3) and PACE/wraptool signing, none of which exists in the repo.
- **Logic:** the AU is unverified (see the AU readiness finding). Hosting VST3 or AU inside an AU that Logic runs out of process (AUHostingService) is Suspected to hit sandbox or library-validation limits. Confirm on a Mac.

---

## Appendix B. Dependency inventory

| Component | Version / pin | Where it enters the plugin | Licence | Notes |
|---|---|---|---|---|
| JUCE | 8.0.14 @ 2cdfca8f (`cmake/FetchJUCE.cmake`, pin verified) | juce_audio_processors/basics/utils/dsp/gui_basics (+core, events, graphics, data_structures, audio_formats) | AGPLv3 / commercial dual; used under AGPLv3 | Combined binary is AGPLv3 (the project is AGPL-3.0-or-later). No JUCE splash requirement in JUCE 8. |
| Steinberg VST3 SDK | 3.8.0 (`vsttypes.h` "VST 3.8.0"), bundled in JUCE | VST3 wrapper and VST3 hosting (`JUCE_PLUGINHOST_VST3=1`) | MIT | Logo/trademark use per VST3_Usage_Guidelines.pdf |
| CLAP | 1.2.7 (submodule 29ffcc27) | .clap wrapper | MIT | Not listed with a version in the notices |
| clap-helpers | a61bcdf0 | .clap wrapper | MIT | Not listed |
| clap-juce-extensions | 6bde1083 (GIT_TAG = SHA, not passed through `khensu_verify_pin`) | .clap target | MIT | |
| ARA SDK (ARA_API, ARA_Library) | releases/2.3.0 @ 0005c532 (pin verified) | KhensuCopilotARA only | Apache-2.0 | Apache NOTICE obligations; the notices say "2.x" |
| SQLiteCpp | 3.3.1 @ fe6086c1 | KhensuData (SessionManager / FeedbackManager in the plugin: CopilotAnalysisController.cpp L111, PluginEditor.cpp L225) | MIT | |
| SQLite amalgamation | bundled with SQLiteCpp 3.3.1 | same | Public domain | Version not recorded |
| zlib | JUCE-vendored | juce_core | zlib | Missing from the notices |
| libpng | JUCE-vendored | juce_graphics | zlib/libpng | Missing |
| IJG jpeglib | JUCE-vendored | juce_graphics | IJG (attribution required) | Missing |
| HarfBuzz | JUCE-vendored | juce_graphics | Old MIT | Missing |
| SheenBidi | JUCE-vendored | juce_graphics | Apache-2.0 | Missing |
| FLAC | JUCE-vendored | juce_audio_formats (`registerBasicFormats`, reference decode) | BSD-3 | Missing |
| Ogg Vorbis | JUCE-vendored | juce_audio_formats | BSD-3 | Missing |
| Khensu shared-core (KhensuCommon / Dsp / ServiceClient / Data) | in-tree | all targets | AGPL-3.0-or-later | Self-written HMAC-SHA256 and SecureRandom |
| resources/genre_targets.json, feature_encyclopedia.json | in-tree | binary data / bundle resources | project | |
| Catch2 | 3.5.3 | tests only | BSL-1.0 | Not shipped |
| AAX SDK | not used | - | - | AAX not built |

**SBOM suggestion:** produce a CycloneDX 1.5 `khensu-copilot.cdx.json` per release:
- `metadata.component` set to the Copilot at 1.0.6, with VST3/CLAP/ARA as sub-components.
- Components from the resolved `_deps` HEADs and their submodules, plus the hand-listed JUCE-vendored libraries.
- SPDX `licenses` on every entry, and `hashes` of the signed `.vst3` and `.clap` binaries.

Publish it next to `local-services/runtime-sbom.cdx.json`.

---

## Appendix C. Reviewed, no findings

### Audio/DSP

(Including guards worth crediting.)
- `PluginProcessor.cpp` processBlock path (787-913): ScopedNoDenormals, oversized-block split with a non-owning view (AUDIT-027), offline forces A/B=Processed and blend=1 (PLG-12), `setNonRealtime` lock-free early-out (AUDIT-004), `processBlockBypassed` latency-aligned, bypass param exposed. `setCurrentProgram` (2047-2059): precomputed tables, the name is written only on the message thread (the VST3 wrapper calls it from the edit controller anyway). `isBusesLayoutSupported` is correct for the prepared 1-2 channel DSP.
- `CopilotOutputStage.cpp/.h`: all buffers sized in prepare; detector alignment measured (CORE-02); K-weighted match with non-finite recovery; per-sample crossfades for A/B, blend, bypass; bypass hold flushes stale latency audio (PLG-03); divisions are guarded (`ceiling/dryLevel` only when capped).
- `CopilotCorrectiveDsp.cpp/.h`: allocation only in prepare; `ArrayCoefficients` assignment into pre-sized `Coefficients` (8-slot storage, no growth); 32-sample control blocks give block-size-invariant smoothing; frequencies clamped to 0.45 fs; ADAA saturation with stable `logCosh` (no overflow at extreme drive); DC blocker; exact integer dry delay for oversampling.
- `shared-core` `LookaheadBrickwallLimiter.cpp/.h` (reset reuses vector storage; NaN detector -> unity), `LinkwitzRileyCrossover3Band.h` (clamped to 0.49 fs), `RealtimeStages.h` (EQ band, bass mono, width, saturation, transient shaper: clamps, finite-state recovery), `SaturationCurves.h`.
- `HostedPluginChainManager.cpp/.h` audio path: raw snapshot pointer + readers/epoch retirement (sound under seq_cst ordering), no shared_ptr refcount on the audio thread, sub-block split, MIDI reserve, mono-sum/wide scratch preallocated, per-sample wet smoothing, `setPlayHead`/`setNonRealtime` are plain atomic stores in JUCE 8 (`juce_AudioProcessor.h` 1634), checked.
- `GrowableDelayLine.h` (lock-free pending/retired handoff, apart from the silent-start LOW above).
- `CopilotRealtimeTelemetry.cpp/.h`: double-precision K-weighting, fixed histograms, non-finite recovery, CAS max accumulation.
- `CaptureRecorder.h` (pre-armed buffer, state CAS), `mixhub/MixHub.cpp` `MixHubTap::pushBlock/prepare`, `live/LiveAnalysisFifo.cpp` (lock-free; capacity issue above), `reference/LoudnessStats.cpp/.h`, `reference/ReferenceTrack.cpp` `ReferencePlayer` (holder swap, reaped on message thread), `shared-core/src/dsp/MonitorSolo.cpp` (offline bypass; 8 kHz issue above).
- `PluginProcessor.cpp` `updateLatency`/`handleAsyncUpdate`/`timerCallback` (message-thread side), `setParamThreadSafe` (raw atomic + callAsync from the worker, not audio).
- `ui/SuggestionFeedPanel.cpp/.h` (uncommitted) and `ui/SuggestionFeedLogic.h` (untracked): UI-only layout/clipboard/tooltip changes with no audio-thread access, so no Domain 1 findings.
- Tests credited: `tests/plugin/PluginAllocationTest.cpp` (steady state, automation via raw atomics, oversized split), `PluginRealtimeStressTest.cpp` (chain edits during playback, setNonRealtime lock, hosted NaN containment), `PluginAutomationFuzzTest.cpp`, `PluginDspTest.cpp` (PLG-01/02/03/08/13/14), `PluginLatencyCompTest.cpp`, `HostedChainManagerTest.cpp`, `CopilotOutputStageTest.cpp`, `PluginNeutralBypassTest.cpp`, `CopilotLiveAnalysisTest.cpp`.

### State/IPC

- **Appended parameters load at defaults from older states.** Verified in JUCE 8.0.14 `updateParameterConnectionsToChildTrees`: appending the missing child fires `valueTreeChildAdded` → `setNewState`, which applies `getDenormalisedDefaultValue()`. This is also covered by `PluginV5StagesTest.cpp:215` (the instance is dirtied first), `PluginPresetStateTest.cpp:242`, `CopilotLimiterLinkTest.cpp:63` and the MH-1 migration test (`PluginV5StagesTest.cpp:778`, `:964`).
  - Layout appends (v3, v5, v6, `ab_blend`, `lim_link`) never reorder or rename earlier ids, ranges or choice lists.
  - The `widthAmount` range change from x2 to x5 keeps the saved plain value, so it is safe for state.
  - Host automation recorded in normalised units on that one parameter does map to a different plain value. This is a known and documented trade-off (comment at line 470); flagged here only for awareness.
- **Malformed state rejection is thorough** (`validatedStateTree`): magic, declared length, size cap, root tag, version string, numeric/finite PARAM values, and at least one known parameter. A rejected blob leaves the state untouched. Credited to `PluginPersistenceTest.cpp:163` (64 random blobs, truncated, foreign root, NaN, bad version, no params) and `:250/:257` (FIX-18 rejection copy and race).
- **Custom properties are clamped on load:** view size, program, snapshot active, palette, match mode. `snapshotFromString` clamps to range and skips non-finite values.
- **Exact bool/choice raw values round-trip** without flipping a switch (lines 1209-1221). Credited to `PluginPersistenceTest.cpp:129` and `PluginvalStateRestorationTest.cpp:80` (real VST3 wrapper after a parameter fuzz).
- **Byte-stable round trip:** custom properties are stripped before `replaceState` and re-added in fixed order (`PluginPresetStateTest.cpp:202`).
- **Hosted-chain persistence:**
  - a pending restore is saved instead of a half-built chain (lines 997-1008);
  - a generation counter supersedes overlapping restores;
  - missing plugins round-trip as placeholders;
  - `wetMix` NaN or missing is sanitised;
  - third-party state is set after prepare.
  - Credited to `PluginPersistenceTest.cpp:33`, `:92` and `HostedChainManagerTest.cpp`.
- **Undo history:**
  - only message-thread gestures are recorded;
  - host automation and state restores never create steps;
  - `requestClear()` is lock-free from any thread and serviced on the next message-thread touch;
  - custom snapshot steps suppress nested recording.
  - Credited to `PluginUndoHistoryTest.cpp`.
- **Audio→worker queues:**
  - `LiveAnalysisFifo` is a correct `AbstractFifo` SPSC queue with preallocated slots, dropping and counting when full.
  - `MixHubTap::pushBlock` is single-producer `AbstractFifo` with atomics only; the publisher drains under `tapsLock_`, which the audio thread never takes.
  - Unmask requests go through locked queues on message threads.
  - Register/unregister has one lifecycle lock (PLG-17).
  - Credited to `CopilotMixHubTest.cpp:284`, `:313` and `PluginControlTest.cpp:277`.
- **The audio thread only touches atomics and `AsyncUpdater`:**
  - `parameterValueChanged` / `markNonParameterStateChanged` use atomics plus `triggerAsyncUpdate`;
  - `setNonRealtime` early-outs lock-free;
  - nothing registers an APVTS `Listener`, so the adapter's locked listener list is empty on the audio thread.
  - Credited to `PluginRealtimeStressTest.cpp:135`, `:188` and `PluginAllocationTest.cpp`.
- **Bridge identity gate (FIX-7):**
  - one probe at a time;
  - a failed proof stands for 1 s;
  - a proof expires after 10 s;
  - no token is sent before the HMAC proof (`HttpServiceBridge.cpp` 566-597, 678-686).
  - Every plugin request is bounded: 1 s transport, 2.5 s short, 3 s job.
  - A long job cancels its server-side job on every non-Finished outcome (PLG-16, `PluginControlTest.cpp:267`).
  - No bridge call is reachable from `processBlock`.
- **Transport worker:** the first param and seek polls are baseline-only (AUDIT-003), per-instance targeting works (PLG-04), and the worker is joined in the destructor. Credited to `CopilotTransportControllerTest.cpp:52`, `:134`, `:237` and `:278`. The restart case is a separate finding above.
- **Instance id registry:** a duplicated track keeps its own id, and the persisted id still round-trips (`PluginControlTest.cpp:385`).
- **Presets:**
  - The JSON loader drops non-finite values, and file names go through `createLegalFileName` (`shared-core/src/presets/ChainPreset.cpp:25`, `:109`).
  - The legacy XML migration is backup-first.
  - `setCurrentProgram` uses values resolved ahead of time and allocates nothing.
- **ARA archive:** findings are recomputed and never archived, and restore reads at most one int (`KhensuAraDocumentController.cpp:169-182`).
- **NaN containment** in `processChunk` (lines 233-237) is credited to `PluginRealtimeStressTest.cpp:234`.
- **Automation fuzz:** per-sub-block random automation over 3 rates × 5 block sizes produces no NaN (`PluginAutomationFuzzTest.cpp:25`). Sub-block and whole-block output are identical (`:62`).

### Concurrency/UI

- `PluginWorkerPool` (`PluginWorkerPool.cpp/.h`, `ModuleLifetime.cpp`): pinned before threads start, never joined, intentional-leak scope for Debug CRT, jobs catch-all. Jobs that post back use `callAsync` with `WeakReference`/`SafePointer`; `MessageBase::post()` safely drops messages if the MessageManager is gone.
- `CopilotAnalysisController`: shared `State` block, generation/supersede logic checked under lock, loader holds only a `weak_ptr<State>` (never `this`), bounded 2.5 s wait then module pin. Credited: `CopilotBackgroundWorkTest.cpp` lines 66-135.
- Processor async paths (`setParamThreadSafe`, state-restore reference reload, `addPluginToChainAsync`, `restoreHostedChainAsync`, hosted editor close): all capture the message-thread-created `weakThis_` copy; `JUCE_DECLARE_WEAK_REFERENCEABLE` clears at destruction. `AsyncUpdater` cancelled, `Timer` and `fixAutomationTimer_` stopped in the dtor; transport thread joined.
- Editor/panel async callbacks (`ChatConsoleMiniPanel`, `MixerChainMiniPanel`, `SystemBrainMiniPanel`, `IssueTimelinePanel` export, `HostedChainMiniPanel`, `ReferencePanel`, `PresetBar` menus/dialogs, `SuggestionRow` `callAfterDelay`): all use `SafePointer` checked on the message thread; long jobs poll `currentBackgroundJobShouldExit()`.
- `MixHub` / `MixHubTap`: lock-free audio-thread push, publisher holds `tapsLock_` across analysis so unregister waits correctly, lifecycle lock fixes start/stop race (PLG-17), normal-priority thread to avoid starvation kill. Credited: `CopilotMixHubTest.cpp` 200-313 (multi-instance, allocation-free push, churn).
- `HostedPluginChainManager::releaseOnMessageThread`: synchronous release on the message thread avoids post-unload callbacks.
- Instance-id registry (mutex-guarded static set) and `liveProcessorInstances` -> `HttpServiceBridge::shutdownBackgroundWorkers()` (lazy restart; credited `CopilotBackgroundWorkTest.cpp` line 181).
- Editor member order: `PaletteScope` then `editorLookAndFeel_` before all children, `TooltipWindow` last; `setLookAndFeel(nullptr)` and `unregisterRoot` in dtor; `PluginLookAndFeel` roots held as `SafePointer` and pruned.
- `ui::Palette::uiFont` returns a named family via `FontOptions` (cached typeface; no font loading in paint). No `ImageCache`/file I/O in any `paint()`.
- `PluginLookAndFeel` glass (LG-16): gradients and paths only, no blur, no offscreen buffers, no animation - claim holds per draw (see the layering finding above for the repaint multiplier).
- Meter ballistics (shared-core `StudioMeters.cpp`): dt-based from VBlank timestamps, clamped dt, repaint only on > 0.01 dB movement, `isShowing()` gated; true-peak max-hold between frames.
- KhensuKnob ergonomics: relative rotary drag, Shift fine (drag and wheel), Alt-click reset, double-click/Enter value entry, wheel respects `isReversed`; A/B blend slider double-click returns to B.
- Space key passes through to the host (verified against JUCE 8.0.14 `Button::keyPressed` and Windows `forwardMessageToParent`); plain keys tested in `PluginEditorAccessibilityTest.cpp` line 130.
- Editor 5 Hz timer: label/colour setters are change-guarded by JUCE; `PresetBar::refresh` and `TopFixControl::refresh` are cheap.
- TODO/FIXME/stub search over `plugin-copilot/Source`: none found.

### Host/security

- **State validation:** `validatedStateTree` checks size, magic, declared length, root tag, version and PARAM nodes (L1027-1091). Invalid blobs are left untouched. Newer versions are logged. Migration is in `migrateState` (v5→v6 vintage/auto-gain). Bool/choice raw values round-trip safely.
- **Parameter IDs:** append-only, documented per state version. `JUCE_VST3_CAN_REPLACE_VST2=0`. The bypass parameter is exposed through `getBypassParameter`.
- **Real-time safety of the hosted chain:** RCU-style snapshots, epoch reaper, preallocated scratch, MIDI cleared per slot, NaN wet clamps, `canRunAt` channel guards. Editor teardown calls `editorBeingDeleted`.
- **NaN/Inf containment** (`isBlockFinite`, L872-876). Output stage A/B, Blind and level matching: blind randomisation happens on the audio thread with no allocation.
- **Service access:**
  - Localhost only: the plugin sources contain no `juce::URL`; the bridge base is `http://127.0.0.1:47239`.
  - HMAC-SHA256 challenge (`HttpServiceBridge.cpp` L541-591) before any request carries the token. `/health` never sends the token. Token re-read on mtime change and on 401.
  - Transport-poll baselines (AUDIT-003) prevent a stale parameter push.
  - No update check, telemetry upload or other remote call in the plugin.
- **Database access:** the plugin opens khensu.db `ReadOnly` for sessions. Feedback is opened `NoProvision`, which writes issue states by design (CON-1).
- **Presets:** names go through `File::createLegalFileName` (ChainPreset.cpp L107-109), so there is no traversal. The reference decode is bounded (`kMaxReferenceSeconds`).
- **Capture output** goes only to `<data dir>/captures` with a non-existent child name, and the manifest is written last.
- **Versions** are consistent at 1.0.6 (Version.h, root `project()`, plugin and app CMake).
- **Signing pipeline:** `build_release.ps1` runs `sign-artifacts.ps1 -Require` and `scan_release_secrets.py`. The installer has `PrivilegesRequired=lowest`, standard per-user VST3/CLAP folders, and LICENSE + notices in the fixed `app` component. macOS: hardened runtime and notarization when credentials exist, ad hoc otherwise.
- **Module pinning and the worker pool:** no detached threads in the processor. Both pools have unload budgets.

## Appendix D. Files not reviewed

### Audio/DSP review

- `PluginEditor.cpp/.h` and all of `ui/*` beyond the uncommitted SuggestionFeed files (message-thread UI; no audio-path calls found by grep except atomics).
- `CopilotAnalysisController.*`, `CopilotServiceJobs.*`, `CopilotTransportController.*` (beyond the provider lambdas), `CopilotUndoHistory.*` (only its empty `parameterValueChanged` checked), `CopilotPresets.*`, `FixBatch.*`, `automation/FixAutomation.*`, `timeline/IssueTimeline.*`, `PluginCrashHandler.*`, `PluginWorkerPool.cpp`, `ModuleLifetime.*`, `HostedPluginEditorWindow.*`.
- `mixhub/MixHub.cpp` publisher thread and `MixHubAnalysis.*`; `live/WindowIssueScanner.cpp` measurement internals; `live/CopilotLiveAnalyzer` beyond push/run; `reference/ReferenceTrack.cpp` decode/analysis (worker side).
- `ara/KhensuAraDocumentController.cpp` analysis job (only the renderer and processBlockForARA path were read).
- shared-core: `IirDesign.*` (matched-design coefficients near Nyquist not verified numerically), `TruePeakOversampler.*`, `RealtimeChain.*`, `ExtendedChainStages.*`, `analysis/KWeighting` coefficient derivation.
- `clap_juce_extensions` threading of CLAP `process`/`activate` calls (not read).

### State/IPC review

- `plugin-copilot/Source/CopilotOutputStage.*`, `CopilotCorrectiveDsp.*`, `GrowableDelayLine.h`, `live/CopilotLiveAnalyzer.*`, `live/WindowIssueScanner.*`, `monitor/MonitorSolo.h`, `reference/*` beyond `setMatchMode`, `timeline/*`, `automation/FixAutomation.*` beyond the gesture sink. These are DSP and real-time internals (other domains).
- `HostedPluginChainManager.cpp` was read only for `addPluginInstance`, `captureState`, its locking and its process path. The epoch/retirement algorithm (lines 380-420, 650-681) was not verified.
- `PluginCrashHandler.*`, `ModuleLifetime.*`, `HostedPluginEditorWindow.*`, `CaptureToDesktop.h`, `FixBatch.*`, `CopilotRealtimeTelemetry.*`.
- Editor and UI panels other than `PluginEditor.cpp` (construction, destructor, timer), `PresetBar.cpp` (menu, save, history), `EqCurveMiniPanel.cpp` (gestures) and `DspControlGridPanel.cpp` (attachment sites only): `SuggestionFeedPanel`, `IssueTimelinePanel`, `HostedChainMiniPanel`, `MixHubPanel`, `ReferencePanel`, `ChatConsoleMiniPanel`, `MixerChainMiniPanel`, `SystemBrainMiniPanel`, `TopFixControl`, `MeterSection`.
- `ara/AraSession.h` and the ARA playback renderer (only store/restore was read).
- Shared-core bridge files other than the identity-gate and `openStream` section of `HttpServiceBridge.cpp`. `SessionManager` / `FeedbackManager` were read only for `busy_timeout`.
- clap-juce-extensions parameter-id derivation was not inspected. The CLAP-id-stability claim in the version-hint fix rests on the ids being string-derived, which was not verified in `clap_juce_extensions-src`.
- The test files were read only at the TEST_CASE / relevant-body level. No test was run.

### Concurrency/UI review

- DSP / audio-thread code (Domains 1-2): `CopilotCorrectiveDsp.*`, `CopilotOutputStage.*`, `GrowableDelayLine.h`, `CopilotRealtimeTelemetry.cpp` (header atomics skimmed only), `processBlock` body of `PluginProcessor.cpp`, `HostedPluginChainManager.cpp` beyond lines 1-60 and the reap/retire grep, `reference/*` (`ReferenceTrack`, `LoudnessStats`), `live/*` (`CopilotLiveAnalyzer`, `LiveAnalysisFifo`, `WindowIssueScanner`), `mixhub/MixHubAnalysis.*`, `CaptureRecorder.h`, `CaptureToDesktop.*`.
- State/presets/automation: `CopilotPresets.cpp`, `CopilotUndoHistory.cpp`, `automation/FixAutomation.*`, `timeline/IssueTimeline.*`, `FixBatch.*`, `CopilotServiceJobs.*`, `CopilotServiceClient.*`, state get/set in `PluginProcessor.cpp` beyond the async restore paths.
- UI bodies not read in full: `ui/MixHubPanel.cpp` (timer gating and fonts only), `ui/EqCurveMiniPanel.cpp` (timer gating only), `ui/HookIndicatorPanel.cpp`, `ui/PluginComparisonStrip.h`, `ui/PluginSegmentedTabs.cpp` (visibility and key handling only), `ui/TopFixControl.cpp` (refresh only), `ui/ChatConsoleMiniPanel.cpp` layout, `ui/SystemBrainMiniPanel.cpp` rows, `ui/MixerChainMiniPanel.cpp` cards, `ui/HostedChainMiniPanel.cpp` rows, `ui/DspControlGridPanel.cpp` build/layout and `paintViz`, `ara/KhensuAraDocumentController.cpp` lines 200-254 and 300-368 (scheduling/region queries), `ara/*PlaybackRenderer`.
- Shared-core widgets beyond `KhensuKnob.cpp` interaction code and `StudioMeters.cpp` ballistics (e.g. `EqCurveComponent`, `ChartKit`, `ExperimentalTag`).

### Host/security review

The following were not read, or only skimmed:
- `CopilotCorrectiveDsp.*`, `CopilotRealtimeTelemetry.*` (only via call sites), `CopilotOutputStage.cpp` L1-230.
- `CopilotAnalysisController.cpp` (except the DB open modes), `CopilotServiceJobs.*`, `CopilotPresets.*`.
- `GrowableDelayLine.h`, `FixBatch.*`, `live/*`, `timeline/*`, `mixhub/MixHub.cpp`, `mixhub/MixHubAnalysis.*`, `reference/LoudnessStats.*`.
- Most of `PluginEditor.cpp` and the `ui/*` panels (only the control wiring and the chat, capture, timeline and comparison handlers).
- `HostedPluginChainManager.cpp` L560-681, `HostedPluginEditorWindow.cpp` (except teardown), `PluginWorkerPool.cpp`, `ModuleLifetime.cpp` (pin only).
- `packaging/build-python-env.ps1`, `install-optional-stack.ps1`, `scripts/scan_release_secrets.py`, `.github/workflows/*`.
- JUCE's VST3, CLAP and ARA wrapper internals, beyond the specific lines cited.
