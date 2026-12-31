#pragma once
#include <JuceHeader.h>
#include <khensu/common/ThreadContext.h>
#include <khensu/analysis/AnalysisResult.h>
#include <khensu/recommendations/Recommendation.h>
#include <khensu/ipc/ServiceHealthTracker.h>
#include "HostedPluginChainManager.h"
#include "CopilotAnalysisController.h"
#include "CopilotTransportController.h"
#include "CopilotOutputStage.h"
#include "CopilotCorrectiveDsp.h"
#include "CaptureRecorder.h"
#include "CopilotRealtimeTelemetry.h"
#include "HostedPluginEditorWindow.h"
#include "mixhub/MixHub.h"
#include "timeline/IssueTimeline.h"
#include "live/CopilotLiveAnalyzer.h"
#include "automation/FixAutomation.h"
#include "ara/AraSession.h"
#include "CopilotPresets.h"
#include "CopilotUndoHistory.h"
#include "FixBatch.h"
#include "monitor/MonitorSolo.h"
#include "reference/ReferenceTrack.h"
#include <khensu/mixerchain/RecommendationDspMapper.h>
#include <atomic>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace khensu {

namespace copilot_params {
/// STU-10 (state v5): the parameters appended after fix_amount, in
/// kDspParamIds order - bands 4-6 (on, freq, gain, q, type), then every
/// band's kind, channels and dynamics, then the transient shaper,
/// saturation, bass mono and width.
inline constexpr int kNumV5DspParams = 3 * 5 + mixerchain::kNumEqBands * 7 + 14;
constexpr std::array<const char*, kNumV5DspParams> makeV5DspParamIds()
{
    std::array<const char*, kNumV5DspParams> ids{};
    size_t n = 0;
    for (int b = 3; b < mixerchain::kNumEqBands; ++b) {
        const auto& band = mixerchain::kEqBandParamIds[b];
        for (const char* id : {band.on, band.freq, band.gain, band.q, band.type}) ids[n++] = id;
    }
    for (const auto& band : mixerchain::kEqBandParamIds)
        for (const char* id : {band.kind, band.mode, band.dynOn, band.dynThreshDb, band.dynRangeDb, band.dynAttackMs,
                               band.dynReleaseMs})
            ids[n++] = id;
    using V5 = mixerchain::DspParamIdsV5;
    for (const char* id : {V5::tsOn, V5::tsAttackDb, V5::tsSustainDb, V5::tsAttackMs, V5::tsReleaseMs, V5::satOn,
                           V5::satDriveDb, V5::satWarmth, V5::satMix, V5::satTrimDb, V5::bassMonoOn, V5::bassMonoFreq,
                           V5::widthOn, V5::widthAmount})
        ids[n++] = id;
    return ids;
}

/// State v6: the saturation character the AI chain can set (not the
/// oversampling, a quality choice).
inline constexpr int kNumV6DspParams = 3;
inline constexpr std::array<const char*, kNumV6DspParams> kV6DspParamIds{
    {mixerchain::DspParamIdsV6::satCurve, mixerchain::DspParamIdsV6::satSoftClip,
     mixerchain::DspParamIdsV6::satAutoGain}};

template <size_t A, size_t B>
constexpr std::array<const char*, A + B> concatIds(const std::array<const char*, A>& a,
                                                   const std::array<const char*, B>& b)
{
    std::array<const char*, A + B> out{};
    for (size_t i = 0; i < A; ++i) out[i] = a[i];
    for (size_t i = 0; i < B; ++i) out[A + i] = b[i];
    return out;
}
} // namespace copilot_params

// THREAD_CONTEXT: processBlock → AudioThread
//                 createEditor, getStateInformation, loadLastSessionAsync → UIThread
//                 prepareToPlay → UIThread (called before playback starts)
//                 CopilotTransportController → owned worker, joined in the destructor
//                 timerCallback (retirement reaper, audit ARCH-04) → UIThread
class KhensuCopilotProcessor final : public juce::AudioProcessor,
#if JucePlugin_Enable_ARA
                                     public juce::AudioProcessorARAExtension,
#endif
                                     private juce::Timer,
                                     private juce::AsyncUpdater,
                                     private juce::AudioProcessorParameter::Listener {
  public:
    KhensuCopilotProcessor();
    ~KhensuCopilotProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void setNonRealtime(bool isNonRealtime) noexcept override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorParameter* getBypassParameter() const override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    int getAbMode() const noexcept { return abMode_.load(); }
    /// The A/B mode the audio path actually uses: always Processed (0) while
    /// the host renders offline (PLG-12), so a mode left on A or Delta never
    /// leaks into a bounce.
    int getEffectiveAbMode() const noexcept { return isNonRealtime() ? 0 : abMode_.load(std::memory_order_relaxed); }
    /// Blind mode: true when the hidden trial is the processed side (reveal).
    bool isBlindTrialProcessed() const noexcept { return outputStage_.blindIsProcessed(); }
    /// How far the heard side is turned down under the limiter ceiling, in
    /// dB (<= 0; FIX-12). Non-zero means the A/B is not level matched now.
    float getMonitorTrimDb() const noexcept { return outputStage_.monitorTrimDb(); }
    /// Blind mode: draw a new hidden side for the next trial.
    void nextBlindTrial() noexcept { outputStage_.requestBlindReshuffle(); }
    /// Runs LONG editor-side background work (intake, chat, chain generation)
    /// on a pool the processor owns and joins in its destructor, so no job can
    /// outlive the plugin DLL the way detached juce::Thread::launch threads
    /// could. Long jobs must poll ThreadPoolJob::shouldExit() between short
    /// requests (see CopilotServiceJobs).
    void runInBackground(std::function<void()> job) { backgroundPool_->addJob(std::move(job)); }
    /// Fire-and-forget SHORT work (feedback writes, telemetry events) on its
    /// own pool (AUDIT-029), so it is never queued behind a minutes-long job.
    /// Jobs must bound every request by kShortJobTimeoutMs.
    void runShortInBackground(std::function<void()> job) { shortJobPool_->addJob(std::move(job)); }
    static constexpr int kShortJobTimeoutMs = 2500;
    /// HIGH-03: the most the destructor ever waits on the host's message
    /// thread, across ALL its waits (live analysis, both pools, the transport
    /// worker, the analysis refresh). Every worker is signalled first and
    /// waited for against this one deadline; whatever is still running then
    /// is handed to the UnloadReaper (module pinned), never killed or joined.
    static constexpr int kUnloadBudgetMs = 500;
    /// Tests: a shorter unload budget (<= 0 restores kUnloadBudgetMs).
    static void setUnloadBudgetMsForTesting(int ms) noexcept;
    void setAbMode(int mode) noexcept { abMode_.store(mode); }
    bool isServiceHealthy() const noexcept
    {
        return transportController_->serviceHealthStatus() == ipc::ServiceHealthStatus::Connected;
    }
    /// Richer status than isServiceHealthy() (audit ARCH-05): distinguishes
    /// "never seen the service" (the desktop app was never launched this
    /// session - the right action is to start it) from "was connected, now
    /// isn't" (the desktop app or service went away mid-session). The plugin
    /// never spawns/stops the service itself - it is a best-effort client of
    /// a desktop-owned service, and this only makes that existing dependency
    /// legible rather than changing its ownership.
    ipc::ServiceHealthStatus serviceHealthStatus() const noexcept { return transportController_->serviceHealthStatus(); }
    int serviceHealthConsecutiveFailures() const noexcept
    {
        return transportController_->serviceHealthConsecutiveFailures();
    }

    const juce::String getName() const override { return "Khensu Copilot"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    /// The longest tail of the hosted plugins that carry signal (AUDIT-062),
    /// so hosts that suspend silent plugins don't cut reverb/delay tails,
    /// plus this plugin's own: the samples its delay lines still hold (the
    /// reported latency), the compressor's release when it is on, and a
    /// small margin (LOW-01). Lock-free; any thread.
    double getTailLengthSeconds() const override;
#if JucePlugin_Enable_ARA
    juce::AudioProcessorARAExtension* getARAClientExtensions() override { return this; }
#endif

    // ---- UI-9: factory presets as host programs ------------------------------
    int getNumPrograms() override { return copilot::presets::numFactoryPresets(); }
    int getCurrentProgram() override { return currentProgram_.load(std::memory_order_relaxed); }
    /// Loads factory preset `index` into every DSP parameter (the ones it
    /// does not name return to their defaults). On the message thread it
    /// applies at once; from any other thread (a host's program-change
    /// parameter processed in its audio callback) it only records the
    /// request, and the message thread applies it (LOW-21) - no parameter
    /// listener or host notification ever runs on the caller's thread.
    void setCurrentProgram(int index) override;
    const juce::String getProgramName(int index) override;
    void changeProgramName(int, const juce::String&) override {}

    /// Loads factory preset `index` as the user's choice: one undo step
    /// ("Preset: Club master"). THREAD_CONTEXT(UIThread).
    void loadProgramFromUi(int index);

    // ---- UI-9 / FN2-5: user presets (shared chain presets) and A/B snapshots --
    /// Name of the preset the parameters were last loaded from ("" = none).
    juce::String getCurrentPresetName() const;
    /// The shared per-user preset folder (<data dir>/presets, FN2-5), which
    /// the desktop rack reads too.
    juce::File getUserPresetDirectory() const;
    void setUserPresetDirectoryForTesting(const juce::File& dir) { userPresetDirOverride_ = dir; }
    /// Where pre-FN2-5 XML presets were kept (<data dir>/Copilot Presets).
    juce::File getLegacyUserPresetDirectory() const;
    void setLegacyUserPresetDirectoryForTesting(const juce::File& dir) { legacyPresetDirOverride_ = dir; }
    /// The user presets, re-read from the folder (after migrating any legacy
    /// ones), sorted by name. THREAD_CONTEXT(UIThread).
    std::vector<khensu::presets::ListedPreset> listUserPresets() const;
    /// Saves every DSP parameter as a user preset `name` (a desktop preset of
    /// that name keeps its desktop-only stages). THREAD_CONTEXT(UIThread).
    bool saveUserPreset(const juce::String& name, juce::String& error);
    /// Loads a user preset file (as host gestures, one undo step).
    /// Parameters it does not name return to their defaults; desktop-only
    /// stages are ignored. THREAD_CONTEXT(UIThread).
    bool loadUserPreset(const juce::File& file, juce::String& error);
    /// The two parameter snapshots: 0 = A, 1 = B. The active one IS the
    /// live parameters; the other is held until switched to.
    int getActiveSnapshot() const noexcept { return activeSnapshot_.load(std::memory_order_relaxed); }
    /// Keeps the live values as the active snapshot and loads the other one
    /// (one undo step; undo switches back). THREAD_CONTEXT(UIThread).
    void switchSnapshot(int slot);

    /// UX2-6b: the parameter undo history (message thread only).
    copilot::ParamUndoHistory& undoHistory() noexcept { return undoHistory_; }
    /// Copies the active snapshot over the other (A -> B when A is active).
    void copyActiveSnapshotToOther();

    // ---- UI-8: editor view, persisted per instance ----------------------------
    enum class ViewSize { Small = 0, Medium = 1, Large = 2 };
    struct EditorViewState {
        bool compact = false;
        ViewSize size = ViewSize::Medium;
        int tab = 0;
        /// LOW-16: the full view's free-resized window size (0 = none saved;
        /// the editor then uses `size`'s preset). Optional state properties:
        /// a state saved before them loads unchanged.
        int width = 0;
        int height = 0;
        bool operator==(const EditorViewState& o) const noexcept
        {
            return compact == o.compact && size == o.size && tab == o.tab && width == o.width
                   && height == o.height;
        }
    };
    EditorViewState getEditorViewState() const noexcept;
    void setEditorViewState(const EditorViewState& state);

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    /// Checks a state blob before anything is restored (clap-validator
    /// state-invalid-random): size bounds, the binary-XML header (magic and
    /// declared length), a parseable XML root of this plugin's state type, a
    /// sane version, and well-formed PARAM nodes (known id, finite value). An
    /// invalid ValueTree with `reason` filled in means "reject untouched".
    juce::ValueTree validatedStateTree(const void* data, int sizeInBytes, juce::String& reason) const;
    /// Why the most recent setStateInformation() call was ignored, or "" when
    /// it was applied. Any thread: hosts restore state off the message thread,
    /// so this hands out a copy taken under a lock (FIX-18).
    juce::String lastStateRejection() const
    {
        const juce::ScopedLock lock(stateRejectionLock_);
        return lastStateRejection_;
    }
    /// Largest state blob setStateInformation() accepts.
    static constexpr int kMaxStateBytes = 256 * 1024 * 1024;

    juce::AudioProcessorValueTreeState& getAPVTS() { return apvts_; }

    // THREAD_CONTEXT(AnyThread) - atomic reads
    float getLeftPeakDb() const noexcept { return realtimeTelemetry_.snapshot().left_peak_db; }
    float getRightPeakDb() const noexcept { return realtimeTelemetry_.snapshot().right_peak_db; }
    float getMomentaryLufs() const noexcept { return realtimeTelemetry_.snapshot().momentary_lufs; }
    float getShortTermLufs() const noexcept { return realtimeTelemetry_.snapshot().short_term_lufs; }
    float getCorrelation() const noexcept { return realtimeTelemetry_.snapshot().correlation; }
    float getStereoWidth() const noexcept { return realtimeTelemetry_.snapshot().width; }
    float getIntegratedLufs() const noexcept { return realtimeTelemetry_.snapshot().integrated_lufs; }
    /// UI-5: restarts the integrated loudness (any thread).
    void resetIntegratedLoudness() noexcept { realtimeTelemetry_.requestIntegratedReset(); }
    /// UI-5: the highest true peak per channel since the previous call (UI thread).
    void takeTruePeaks(float& leftDbtp, float& rightDbtp) noexcept { realtimeTelemetry_.takeTruePeaks(leftDbtp, rightDbtp); }
    /// UI-5: the output for the vectorscope (audio thread fills, UI drains).
    ui::StereoSampleRing& getScopeRing() noexcept { return realtimeTelemetry_.scopeRing(); }
    /// OVH-8: the de-esser's gain reduction in the last block (dB).
    float getDeessReductionDb() const noexcept { return correctiveDsp_.lastDeessReductionDb(); }
    /// VIZ-6b: live gain reduction for the DSP tab's module drawings.
    float getCompReductionDb() const noexcept { return correctiveDsp_.lastCompReductionDb(); }
    float getCompInputDb() const noexcept { return correctiveDsp_.lastCompInputDb(); }
    float getLimiterReductionDb() const noexcept { return outputStage_.lastLimiterReductionDb(); }
    float getBpm() const noexcept { return realtimeTelemetry_.getBpm(); }
    double getLoopBeats() const noexcept { return realtimeTelemetry_.getLoopBeats(); }
    bool isHostLooping() const noexcept { return realtimeTelemetry_.isLooping(); }
    /// FEAT-7: the capture to a desktop session.
    copilot::CaptureRecorder& capture() noexcept { return capture_; }
    /// MED-16: the processor's own timer sends a finished capture to the
    /// desktop (a WAV and manifest written on PluginWorkerPool), whether or
    /// not the editor is open. `label` names the session ("8 bars", "loop");
    /// set it when arming. THREAD_CONTEXT(UIThread).
    void setCaptureLabel(const juce::String& label) { captureLabel_ = label; }
    /// The last capture's progress for the editor ("Sending...", "Sent to
    /// Khensu Mixing", "Capture failed"), and a serial that changes with it.
    /// THREAD_CONTEXT(UIThread).
    juce::String getCaptureStatus() const { return captureStatus_; }
    int getCaptureStatusSerial() const noexcept { return captureStatusSerial_; }
    /// Tests: replaces the capture writer (default: capture_to_desktop::write
    /// into <data dir>/captures). Called on a PluginWorkerPool thread.
    using CaptureWriter = std::function<juce::Result(const juce::AudioBuffer<float>& audio, juce::int64 samples,
                                                     double sampleRate, double bpm, const juce::String& sessionId,
                                                     const juce::String& label)>;
    void setCaptureWriterForTesting(CaptureWriter writer) { captureWriter_ = std::move(writer); }
    /// MED-16: turns a finished capture into a write job (the 500 ms timer
    /// calls it; tests may call it directly). THREAD_CONTEXT(UIThread).
    void sendFinishedCapture();

    /// MED-02: blocks whose INPUT held a NaN/Inf (replaced by silence before
    /// any processing, so they never reach the hosted plugins or a capture),
    /// and blocks the chain itself turned non-finite (a hosted plugin's
    /// output; silenced and every owned state reset). Any thread.
    juce::uint64 getNonFiniteInputBlocks() const noexcept { return nonFiniteInputBlocks_.load(std::memory_order_relaxed); }
    juce::uint64 getNonFiniteChainBlocks() const noexcept { return nonFiniteChainBlocks_.load(std::memory_order_relaxed); }

    // Expose ring buffer for real-time metering and visualizations
    int readRingBuffer(juce::AudioBuffer<float>& dest) { return realtimeTelemetry_.readRingBuffer(dest); }

    int getRingBufferAvailable() const noexcept { return realtimeTelemetry_.getRingBufferAvailable(); }

    // ---- Cross-instance Mix hub (the "Mix" tab) ---------------------------------
    /// Host track name/colour changes: forwarded to this instance's hub frame.
    void updateTrackProperties(const TrackProperties& properties) override;
    /// This instance's id in the process-wide MixHub (stable for its lifetime).
    juce::uint64 getMixHubInstanceId() const noexcept { return mixHubTap_.getInstanceId(); }
    mixhub::MixHub& getMixHub() noexcept { return mixHubTap_.getHub(); }
    juce::String getHostTrackName() const { return mixHubTap_.getTrackName(); }
    /// The user's role choice for this instance in the Mix tab (PLG-18);
    /// empty = guessed. Persisted in the plugin state.
    juce::String getMixHubRoleOverride() const { return mixHubTap_.getRoleOverride(); }
    void setMixHubRoleOverride(const juce::String& role);
    /// EQ-FIT: what this instance's fixes are applied to. Master when its
    /// Mix-hub role is "Mix bus" - chosen in the Mix tab, or guessed from the
    /// host track's name (Master / Mix Bus / 2-Bus / Stereo Out) - so a fix
    /// keeps the master guard rails (EQ within +/-4 dB, Q at most 1.5).
    mixerchain::FixTarget fixTarget() const;

    /// Stable per-instance id (a GUID) that keys every /transport route
    /// (PLG-04). Persisted in the plugin state so it survives a project
    /// reload; a restored id already used by another live instance in this
    /// process (a duplicated track) is not adopted.
    juce::String getInstanceId() const;

    // THREAD_CONTEXT(UIThread)
    bool hasAnalysis() const noexcept;
    void getAnalysisSnapshot(AnalysisResult& outAnalysis, std::vector<Recommendation>& outRecs) const;

    // Dispatches background load; calls onLoaded on UIThread when complete (success or fail).
    void loadLastSessionAsync(std::function<void()> onLoaded);
    /// WF-8: the desktop session this instance follows ("" = the newest);
    /// saved with the plugin state.
    void setBoundSessionId(const std::string& id) { analysisController_.setBoundSessionId(id); }
    std::string boundSessionId() const { return analysisController_.boundSessionId(); }
    /// T3-C: the loaded session's loudness window (-14 +/- 1 LUFS until one loads).
    CopilotAnalysisController::LoudnessTarget loudnessTarget() const { return analysisController_.loudnessTarget(); }

    /// A finding's issue-queue state, shared with the desktop (CON-1).
    void setIssueState(const std::string& recId, issue_state::State state);
    issue_state::State issueState(const std::string& recId) const;
    std::string getSessionId() const;

    /// Last seek position requested by the desktop app via /transport/seek.
    /// VST3 gives plugins no way to move the host transport, so this is
    /// surfaced for the editor UI (e.g. drawing a seek marker) instead.

    using HostedPluginSlot = HostedPluginChainManager::Slot;
    using PersistedHostedPluginSlot = HostedPluginChainManager::PersistedSlot;

    void addPluginToChainAsync(const juce::String& filePath, std::function<void(bool)> onComplete = nullptr);
    /// Publishes an already-created instance as the last chain slot. The tail
    /// of addPluginToChainAsync after the format-manager load, exposed so
    /// deterministic tests can inject a mock instance (latency-bearing,
    /// destructor-counting) without touching the plugin-scanning path.
    /// THREAD_CONTEXT(UIThread). The chain manager configures the instance's
    /// buses and prepares it at the current rate/block size.
    /// Returns false (and drops the instance) for a Khensu Copilot instance:
    /// hosting the Copilot inside itself is refused (PLG-24).
    bool addPluginInstanceToChain(std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& name,
                                  const juce::String& filePath = {});
    /// True when `description` names this plugin (Khensu Copilot) itself.
    static bool isCopilotItself(const juce::PluginDescription& description);
    void removePluginFromChain(int slotIndex);
    /// Reorders the hosted chain (PLG-06). THREAD_CONTEXT(UIThread).
    bool moveHostedPlugin(int fromIndex, int toIndex);
    /// Opens (or brings to front) the editor window of hosted slot
    /// `slotIndex` (PLG-06). False for a placeholder / invalid index.
    /// THREAD_CONTEXT(UIThread).
    bool openHostedPluginEditor(int slotIndex);
    /// Closes the editor window of the slot with `slotId`, if open.
    void closeHostedPluginEditor(uint64_t slotId);
    int getNumOpenHostedEditors() const noexcept { return static_cast<int>(hostedEditorWindows_.size()); }
    bool isHostedEditorOpen(uint64_t slotId) const { return hostedEditorWindows_.count(slotId) > 0; }
    void clearHostedPluginChain();
    void setHostedPluginBypass(int slotIndex, bool bypassed);
    void setHostedPluginWetMix(int slotIndex, float wetMix);
    int getNumHostedPlugins() const noexcept;
    using HostedPluginSlotInfo = HostedPluginChainManager::SlotInfo;
    /// THREAD_CONTEXT(UIThread). Per-slot name/bypass/wet/latency for the
    /// editor's hosted-chain panel; takes the chain manager's control lock
    /// only (the audio thread never does), so it cannot stall processBlock.
    std::vector<HostedPluginSlotInfo> getHostedPluginSlots() const;
    /// True from setStateInformation() until every saved hosted slot has
    /// been restored (or replaced by a placeholder).
    bool isHostedRestorePending() const;

    /// MED-08: how a restore works. setStateInformation() only records the
    /// saved slots and returns. On the next message-loop turn the chain is
    /// replaced by one "Loading" placeholder per saved slot - same order,
    /// controls and saved state; the audio thread passes a placeholder
    /// through dry, and getStateInformation() saves it unchanged. Then each
    /// later turn loads ONE slot (path policy, crash quarantine, module
    /// lookup with the processor's one format manager, instantiation) and
    /// swaps its placeholder in place, so the host's UI thread gets a turn
    /// between modules. A newer setStateInformation() supersedes a restore
    /// in progress (generation counter); destruction cancels it.
    ///
    /// Tests: replaces the module lookup and instantiation of a restored
    /// slot that passed the path policy and the quarantine. Returns the
    /// instance, or null with `error` set. Empty restores the real loader.
    using HostedRestoreLoader = std::function<std::unique_ptr<juce::AudioPluginInstance>(
        const HostedPluginChainManager::PersistedSlot& saved, juce::String& error)>;
    static void setHostedRestoreLoaderForTesting(HostedRestoreLoader loader);

    // ---- CRIT-04: which restored hosted-plugin paths load by themselves ------
    /// A restored slot loads its plugin only when the path is a plain local
    /// path on a fixed drive inside a standard plugin folder, or one the user
    /// has loaded (addPluginToChainAsync) or confirmed on this machine
    /// (StatePathPolicy.h). Any other slot restores as a placeholder that
    /// keeps its path and state; the editor offers to load it.
    /// True for such a placeholder (a network / device path is never
    /// offered: it stays a placeholder). THREAD_CONTEXT(UIThread).
    bool isHostedSlotAwaitingApproval(int slotIndex) const;
    /// The user confirmed the placeholder at `slotIndex`: its path is
    /// remembered as approved and the plugin is loaded into the same position
    /// with its saved state. False (and nothing loads) for a slot that is
    /// not awaiting approval. `onComplete(ok)` runs on the message thread.
    /// THREAD_CONTEXT(UIThread).
    bool approveAndLoadHostedSlot(int slotIndex, std::function<void(bool)> onComplete = nullptr);
    /// Remembers `path` as a plugin the user chose (process-wide, saved in
    /// <data dir>/copilot_approved_plugins.txt). THREAD_CONTEXT(UIThread).
    static void approveHostedPluginPath(const juce::String& path);
    static bool isHostedPluginPathApproved(const juce::String& path);
    /// Tests: keep the approved list in `file` instead of the data dir (and
    /// forget what was loaded from the old one).
    static void setApprovedPluginListFileForTesting(const juce::File& file);

    // Parameter IDs for the built-in corrective DSP chain. Exposed so the
    // editor and MixerChainMiniPanel can set them by name.
    struct ParamIDs {
        static constexpr const char* hpfOn = "hpf_on";
        static constexpr const char* hpfFreq = "hpf_freq";
        static constexpr const char* lpfOn = "lpf_on";
        static constexpr const char* lpfFreq = "lpf_freq";
        static constexpr const char* eqOn = "eq_on";
        static constexpr const char* eqFreq = "eq_freq";
        static constexpr const char* eqGainDb = "eq_gain_db";
        static constexpr const char* eqQ = "eq_q";
        // Bands 2 and 3 of the corrective EQ stage - added so a generated or
        // approximated plugin recipe naming multiple EQ moves (e.g. a Pultec's
        // low boost + high boost, or a 3-band match-EQ) can land on 3 real
        // parametric bands instead of being collapsed onto a single one.
        static constexpr const char* eq2On = "eq2_on";
        static constexpr const char* eq2Freq = "eq2_freq";
        static constexpr const char* eq2GainDb = "eq2_gain_db";
        static constexpr const char* eq2Q = "eq2_q";
        static constexpr const char* eq3On = "eq3_on";
        static constexpr const char* eq3Freq = "eq3_freq";
        static constexpr const char* eq3GainDb = "eq3_gain_db";
        static constexpr const char* eq3Q = "eq3_q";
        static constexpr const char* compOn = "comp_on";
        static constexpr const char* compThreshDb = "comp_thresh_db";
        static constexpr const char* compRatio = "comp_ratio";
        static constexpr const char* compAttackMs = "comp_attack_ms";
        static constexpr const char* compReleaseMs = "comp_release_ms";
        static constexpr const char* compMultiband = "comp_multiband";
        static constexpr const char* compLowThreshDb = "comp_low_thresh_db";
        static constexpr const char* compMidThreshDb = "comp_mid_thresh_db";
        static constexpr const char* compHighThreshDb = "comp_high_thresh_db";
        static constexpr const char* crossoverLowFreq = "crossover_low_freq";
        static constexpr const char* crossoverHighFreq = "crossover_high_freq";
        static constexpr const char* outGainDb = "out_gain_db";
        static constexpr const char* limOn = "lim_on";
        static constexpr const char* limThreshDb = "lim_thresh_db";
        static constexpr const char* chainMix = "chain_mix";
        static constexpr const char* bypass = "bypass";
        // OVH-8 (state v3): appended to the layout, so v2 projects load with
        // these at their defaults. Same strings as mixerchain::DspParamIdsV3.
        static constexpr const char* eqType = "eq_type";   ///< 0 bell, 1 low shelf, 2 high shelf
        static constexpr const char* eq2Type = "eq2_type";
        static constexpr const char* eq3Type = "eq3_type";
        static constexpr const char* deessOn = "deess_on";
        static constexpr const char* deessFreq = "deess_freq";
        static constexpr const char* deessThreshDb = "deess_thresh_db";
        static constexpr const char* deessRangeDb = "deess_range_db";
        /// The Apply-top-fix Amount, 0..1: re-applies the live fix as it moves.
        static constexpr const char* fixAmount = "fix_amount";
        // STU-10 (state v5): appended after fix_amount, so a v4 project
        // loads them at their defaults. Every band's ids (bands 1-3's kind,
        // channels and dynamics too) are mixerchain::kEqBandParamIds.
        static constexpr const char* eq4On = "eq4_on";
        static constexpr const char* eq4Freq = "eq4_freq";
        static constexpr const char* eq4GainDb = "eq4_gain_db";
        static constexpr const char* eq4Q = "eq4_q";
        static constexpr const char* eq4Type = "eq4_type";
        static constexpr const char* eq5On = "eq5_on";
        static constexpr const char* eq5Freq = "eq5_freq";
        static constexpr const char* eq5GainDb = "eq5_gain_db";
        static constexpr const char* eq5Q = "eq5_q";
        static constexpr const char* eq5Type = "eq5_type";
        static constexpr const char* eq6On = "eq6_on";
        static constexpr const char* eq6Freq = "eq6_freq";
        static constexpr const char* eq6GainDb = "eq6_gain_db";
        static constexpr const char* eq6Q = "eq6_q";
        static constexpr const char* eq6Type = "eq6_type";
        static constexpr const char* tsOn = mixerchain::DspParamIdsV5::tsOn;
        static constexpr const char* tsAttackDb = mixerchain::DspParamIdsV5::tsAttackDb;
        static constexpr const char* tsSustainDb = mixerchain::DspParamIdsV5::tsSustainDb;
        static constexpr const char* tsAttackMs = mixerchain::DspParamIdsV5::tsAttackMs;
        static constexpr const char* tsReleaseMs = mixerchain::DspParamIdsV5::tsReleaseMs;
        static constexpr const char* satOn = mixerchain::DspParamIdsV5::satOn;
        static constexpr const char* satDriveDb = mixerchain::DspParamIdsV5::satDriveDb;
        static constexpr const char* satWarmth = mixerchain::DspParamIdsV5::satWarmth;
        static constexpr const char* satMix = mixerchain::DspParamIdsV5::satMix;
        static constexpr const char* satTrimDb = mixerchain::DspParamIdsV5::satTrimDb;
        static constexpr const char* bassMonoOn = mixerchain::DspParamIdsV5::bassMonoOn;
        static constexpr const char* bassMonoFreq = mixerchain::DspParamIdsV5::bassMonoFreq;
        static constexpr const char* widthOn = mixerchain::DspParamIdsV5::widthOn;
        static constexpr const char* widthAmount = mixerchain::DspParamIdsV5::widthAmount;
        static constexpr const char* eqVintage = "eq_vintage"; ///< MH-1: 1 = the RBJ cookbook bands
        // State v6: the saturation character (SaturationCurves.h) and the
        // live stage's oversampling.
        static constexpr const char* satCurve = mixerchain::DspParamIdsV6::satCurve;
        static constexpr const char* satSoftClip = mixerchain::DspParamIdsV6::satSoftClip;
        static constexpr const char* satAutoGain = mixerchain::DspParamIdsV6::satAutoGain;
        static constexpr const char* satOversampling = mixerchain::DspParamIdsV6::satOversampling;
        /// Continuous A/B blend at the B position, 0 = A (level-matched
        /// original) .. 1 = B (processed, the default). Monitoring only:
        /// appended to the layout, never in presets/snapshots, and offline
        /// renders always hear 1 (CopilotOutputStage). State v6.
        static constexpr const char* abBlend = "ab_blend";
        /// The output limiter's stereo link, 0..1 (1 = fully linked, the
        /// default and how every earlier state sounded). Appended to the
        /// layout after the v6 saturation parameters; a state without it
        /// loads 1. Not an AI-written DSP parameter.
        static constexpr const char* limLink = "lim_link";
    };

    // The built-in DSP-chain params that the AI mixer-chain generator or
    // suggestion auto-apply can write. chain_mix and bypass are chain-level
    // controls, not individual DSP stages, so they're excluded and never get
    // an AI-set dot.
    // STU-10: the v1-v4 ones, then the v5 ones (copilot_params).
    static constexpr int kNumLegacyDspParams = 37;
    static constexpr std::array<const char*, kNumLegacyDspParams> kLegacyDspParamIds{{ParamIDs::hpfOn,
                                                                          ParamIDs::hpfFreq,
                                                                          ParamIDs::lpfOn,
                                                                          ParamIDs::lpfFreq,
                                                                          ParamIDs::eqOn,
                                                                          ParamIDs::eqFreq,
                                                                          ParamIDs::eqGainDb,
                                                                          ParamIDs::eqQ,
                                                                          ParamIDs::eq2On,
                                                                          ParamIDs::eq2Freq,
                                                                          ParamIDs::eq2GainDb,
                                                                          ParamIDs::eq2Q,
                                                                          ParamIDs::eq3On,
                                                                          ParamIDs::eq3Freq,
                                                                          ParamIDs::eq3GainDb,
                                                                          ParamIDs::eq3Q,
                                                                          ParamIDs::compOn,
                                                                          ParamIDs::compThreshDb,
                                                                          ParamIDs::compRatio,
                                                                          ParamIDs::compAttackMs,
                                                                          ParamIDs::compReleaseMs,
                                                                          ParamIDs::compMultiband,
                                                                          ParamIDs::compLowThreshDb,
                                                                          ParamIDs::compMidThreshDb,
                                                                          ParamIDs::compHighThreshDb,
                                                                          ParamIDs::crossoverLowFreq,
                                                                          ParamIDs::crossoverHighFreq,
                                                                          ParamIDs::outGainDb,
                                                                          ParamIDs::limOn,
                                                                          ParamIDs::limThreshDb,
                                                                          ParamIDs::eqType,
                                                                          ParamIDs::eq2Type,
                                                                          ParamIDs::eq3Type,
                                                                          ParamIDs::deessOn,
                                                                          ParamIDs::deessFreq,
                                                                          ParamIDs::deessThreshDb,
                                                                          ParamIDs::deessRangeDb}};
    static constexpr int kNumDspParams =
        kNumLegacyDspParams + copilot_params::kNumV5DspParams + copilot_params::kNumV6DspParams;
    static constexpr std::array<const char*, kNumDspParams> kDspParamIds = copilot_params::concatIds(
        copilot_params::concatIds(kLegacyDspParamIds, copilot_params::makeV5DspParamIds()),
        copilot_params::kV6DspParamIds);

    // ---- OVH-8: the live top fix ------------------------------------------------
    struct LiveFixResult {
        mixerchain::MappedFix mapped; ///< what the fix maps to at the current amount
        bool applied = false;         ///< false when blocked or nothing mapped
        juce::String blockedReason;   ///< why it was not applied ("" when applied)
    };
    /// Why `rec` is not applied automatically ("" when safe_to_auto_apply).
    static juce::String autoApplyBlockReason(const Recommendation& rec);
    /// Applies `rec` to the built-in chain at the current fix_amount (as host
    /// gestures) and keeps it live: moving fix_amount re-applies it over the
    /// values the parameters had before the fix. With `requireSafe`, a finding
    /// not marked safe_to_auto_apply is only mapped, not applied.
    /// THREAD_CONTEXT(UIThread).
    LiveFixResult applyLiveFix(const Recommendation& rec, bool requireSafe = true);
    /// Re-applies the live fix at the current fix_amount. THREAD_CONTEXT(UIThread).
    void reapplyLiveFix();
    /// Forgets the live fix (the parameters stay as they are).
    void clearLiveFix();
    bool hasLiveFix() const noexcept { return liveFixActive_.load(std::memory_order_acquire); }
    /// The (first) live fix's finding id; "" when none.
    std::string getLiveFixId() const;
    /// True when `recId` is one of the live fixes (Apply all keeps several).
    bool isLiveFix(const std::string& recId) const;
    /// How many findings the live fix holds (0, 1, or more after Apply all).
    size_t getLiveFixCount() const;

    // ---- ENH-10 (3): Apply all safe fixes --------------------------------------
    struct ApplyAllResult {
        copilot::FixBatchResult batch; ///< what went in, and what was skipped and why
        bool applied = false;
    };
    /// Applies every finding in `recs` that is safe to apply automatically
    /// and maps onto the built-in chain, at the current fix_amount, as ONE
    /// undo step, and keeps them live under the Amount knob (moving it
    /// re-applies all of them). `recs` should be the open findings, most
    /// severe first: on a clash the earlier one wins. THREAD_CONTEXT(UIThread).
    ApplyAllResult applyAllSafeFixes(const std::vector<Recommendation>& recs);

    // ---- ENH-10 (1): reference track ---------------------------------------------
    /// Decodes `file` on a worker, resampled to the host rate, and makes it the
    /// reference; `onDone(ok, message)` runs on the message thread. The path
    /// is saved with the plugin state. THREAD_CONTEXT(UIThread or a host's
    /// state-restore thread).
    void loadReferenceAsync(const juce::File& file, std::function<void(bool, juce::String)> onDone = nullptr);
    void clearReference();
    /// The loaded reference (nullptr while none / loading). THREAD_CONTEXT(UIThread).
    copilot::reference::ReferencePtr getReference() const;
    juce::String getReferencePath() const;
    /// "" when idle; "Loading..." or the last error otherwise.
    juce::String getReferenceStatus() const;
    bool isReferenceLoading() const noexcept { return referenceLoading_.load(std::memory_order_acquire); }
    /// Hear the reference (loudness matched) instead of the track. Not a
    /// parameter, not saved; never in an offline render.
    void setReferenceListening(bool on) noexcept { referencePlayer_.setListening(on); }
    bool isReferenceListening() const noexcept { return referencePlayer_.isListening(); }
    void setReferenceMatchMode(copilot::reference::ReferencePlayer::MatchMode mode);
    copilot::reference::ReferencePlayer::MatchMode getReferenceMatchMode() const noexcept
    {
        return referencePlayer_.matchMode();
    }
    const copilot::reference::ReferencePlayer& referencePlayer() const noexcept { return referencePlayer_; }
    /// This track's loudness and dynamics (the host signal after the chain),
    /// measured the same way as the reference.
    copilot::reference::LoudnessStats::Result getTrackStats() const noexcept { return trackStats_.result(); }
    void resetTrackStats() noexcept { trackStats_.requestReset(); }
    /// Tests: installs an analysed reference synchronously.
    void setReferenceForTesting(copilot::reference::ReferencePtr data);

    // ---- ENH-10 (2): monitoring solo -----------------------------------------------
    void setMonitorSolo(copilot::MonitorSolo::Mode mode) noexcept { monitorSolo_.setMode(mode); }
    copilot::MonitorSolo::Mode getMonitorSolo() const noexcept { return monitorSolo_.mode(); }

    // ---- ENH-10 (4): Mix Hub Unmask ------------------------------------------------
    /// Asks the other instance of `conflict` (the one that is not this one) to
    /// cut the shared band (mixhub::unmaskCutFor). False with `message` when
    /// this instance is not part of the pair. THREAD_CONTEXT(UIThread).
    bool requestUnmask(const mixhub::MaskingConflict& conflict, juce::String& message);
    /// Asks `target` to take this instance's cut out again.
    void requestRemoveUnmask(juce::uint64 target);
    /// Applies the Unmask requests other instances sent this one (the reaper
    /// timer calls it; tests call it directly). THREAD_CONTEXT(UIThread).
    void processMixHubCommands();
    /// EQ band (1..3) holding the cut `source` asked for here; 0 = none.
    int unmaskBandFor(juce::uint64 source) const;

    // ---- VIS-9: editor palette (saved per instance) ----------------------------------
    /// 0 = Dark, 1 = High contrast.
    int getUiPalette() const noexcept { return uiPalette_.load(std::memory_order_relaxed); }
    void setUiPalette(int palette);
    float getFixAmount() const noexcept { return pFixAmount_ != nullptr ? pFixAmount_->load(std::memory_order_relaxed) : 1.0f; }

    /// Set a parameter by ID from the UI thread (normalises and notifies host).
    void setParamFromUi(const char* paramId, float plainValue);

    /// Set a parameter from any thread. The value is written ONCE, on the
    /// message thread, through setValueNotifyingHost (no change gesture), so
    /// the host, the audio thread and the saved state all see every push
    /// (HIGH-02: a raw write first made the APVTS adapter skip the state for
    /// every push after the first). The audio thread hears it one message-
    /// loop turn later. A non-finite value is ignored (LOW-09). Used by the
    /// sync worker applying desktop-pushed params.
    void setParamThreadSafe(const char* paramId, float plainValue);

    /// Applies a complete AI-generated parameter set (Mixer Chain "Apply",
    /// PLG-19). Every stage switch the set does not mention is turned OFF and
    /// the output gain returns to 0 dB unless the set names it, so stages
    /// from a previous Apply no longer stay on. THREAD_CONTEXT(UIThread).
    void applyAiParameterSet(const std::map<std::string, float>& params);

    /// Moves the output gain by `deltaDb` relative to its current value
    /// (suggestion keys reduce_gain_db / increase_gain_db / makeup are
    /// relative, PLG-19) and marks it AI-set. THREAD_CONTEXT(UIThread).
    void adjustOutGainFromAi(float deltaDb);

    /// Set a parameter from the UI thread AND mark it as AI-authored (lights
    /// the "AI-set" dot in DspControlGridPanel until the user manually edits
    /// that same control). Used by MixerChainMiniPanel::applyChainToProcessor()
    /// and the suggestion-feed auto-apply path - never by direct user input.
    void setParamFromAI(const char* paramId, float plainValue);

    /// True if paramId's current value was last written by setParamFromAI
    /// and hasn't been manually edited since. False for any ID not in
    /// kDspParamIds (i.e. chain_mix, bypass never report true).
    bool isAiSet(const char* paramId) const noexcept;

    /// Clears the AI-set flag for paramId. Also cleared automatically by ANY
    /// value change that did not come from setParamFromAI (keyboard, typed
    /// value, host automation, a desktop push - PLG-20).
    void clearAiSet(const char* paramId) noexcept;

    // ---- Timed findings, host seeking and fixes as automation (CE-DAW-1/3/4) ----
    /// Live findings of this instance (rolling analysis of its output).
    timeline::IssueTimeline& getIssueTimeline() noexcept { return *issueTimeline_; }
    live::CopilotLiveAnalyzer& getLiveAnalyzer() noexcept { return *liveAnalyzer_; }
    void setLiveAnalysisEnabled(bool enabled) noexcept { liveAnalyzer_->setEnabled(enabled); }
    bool isLiveAnalysisEnabled() const noexcept { return liveAnalyzer_->isEnabled(); }

    /// The ARA document this instance is bound to (KhensuCopilotARA in an ARA
    /// host), else nullptr. THREAD_CONTEXT(UIThread).
    ara::IAraSession* getAraSession() noexcept;

    /// How seekHostTo() moved (or asked to move) the host playhead.
    enum class SeekPath { Ara, ServiceMmc };
    /// THREAD_CONTEXT(UIThread). Jump-to-issue: through the ARA playback
    /// controller when the host provides one, else through the service's
    /// /transport/seek, which polls into every instance and sends an MMC
    /// Locate on the Khensu MIDI port (the host must follow MMC).
    SeekPath seekHostTo(double timeSec);

    /// THREAD_CONTEXT(UIThread). Arms "Write fix as automation": the issue's
    /// suggested parameters become ramped curves over its time span, played
    /// on this plugin's own parameters inside change gestures while the host
    /// plays through it (put the host's automation in write/touch/latch).
    /// False (with `message`) when nothing in the fix maps to a parameter.
    bool armFixAutomation(const timeline::TimedIssue& issue, juce::String& message);
    void cancelFixAutomation();
    automation::FixAutomationWriter::State getFixAutomationState() const noexcept { return fixWriter_.state(); }
    const automation::FixCurve& getFixAutomationCurve() const noexcept { return fixWriter_.curve(); }
    double getFixAutomationProgress() const noexcept { return fixWriter_.progress(); }
    /// Plain value of a parameter by id (0 for an unknown id).
    float getParamPlain(const std::string& paramId) const;

    /// Root plugin-state version written by getStateInformation (PLG-23).
    /// 1 = legacy (no version property); 2 = adds instance id and Mix role;
    /// 3 = adds the EQ shapes, the de-esser and fix_amount (new parameters,
    /// default when absent), the editor view, the program / preset name and
    /// the A/B snapshot (UI-8, UI-9, OVH-8).
    /// 4 = adds the reference path and its match mode (ENH-10) and the editor
    /// palette (VIS-9); optional properties, default when absent.
    /// 5 = STU-10: six EQ bands with kinds, channels and dynamics, and the
    /// transient shaper, saturation, bass mono and width stages - appended
    /// parameters only; a v4 state loads them at their defaults (off).
    /// 6 = MH-1 and the Metric Halo follow-ups: eq_vintage (a v5 state is
    /// migrated to 1, the curve it was mixed with), the A/B blend and the
    /// saturation curve / auto gain / oversampling - appended parameters;
    /// then the limiter's stereo link (lim_link, appended, default 1 = the
    /// fully linked limiter every earlier state ran).
    static constexpr int kStateVersion = 6;
    /// CRIT-02: a state's XML deeper than this, or with more elements, is
    /// rejected before it is parsed (the parser recurses per level). The real
    /// state is 3 deep: root -> PARAM / KhensuHostedChain -> slot.
    static constexpr int kMaxStateXmlDepth = 16;
    static constexpr int kMaxStateXmlElements = 1 << 16;
    /// The newest state version this instance has loaded (never below
    /// kStateVersion); getStateInformation stamps it, so a state from a newer
    /// build re-saved here is not migrated again by that build (MED-05).
    int getSavedStateVersion() const noexcept { return loadedStateVersion_.load(std::memory_order_relaxed); }
    /// Version of the embedded hosted-chain node.
    static constexpr int kHostedChainVersion = 1;
    /// Upgrades a state tree saved by an older version, in place. The single
    /// migration hook every future state change goes through.
    static void migrateState(juce::ValueTree& state, int fromVersion);

    /// Tells the host the project changed outside the parameters (hosted
    /// chain edits, AI flags, role, ...) so it prompts to save (PLG-05).
    /// Any thread: off the message thread it is deferred to it.
    void markNonParameterStateChanged() noexcept;

  private:
    juce::AudioProcessorValueTreeState apvts_;
    /// UX2-6b: after apvts_, whose parameters it listens to.
    copilot::ParamUndoHistory undoHistory_{*this};
    CopilotRealtimeTelemetry realtimeTelemetry_;
    copilot::CaptureRecorder capture_; ///< FEAT-7

    // ---- Built-in corrective DSP chain ----------------------------------------
    CopilotCorrectiveDsp correctiveDsp_;
    // Audit L-9: atomic so processBlock and async callbacks never race with prepareToPlay.
    std::atomic<double> currentSampleRate_{44100.0};
    std::atomic<int> preparedChannels_{2};

    // ---- Post-chain output stage (lookahead limiter + A/B/Delta) --------------
    CopilotOutputStage outputStage_;

    // Cached raw parameter pointers (owned by apvts_)
    std::atomic<float>* pBypass_ = nullptr;
    std::atomic<float>* pChainMix_ = nullptr;
    std::atomic<float>* pHpfOn_ = nullptr;
    std::atomic<float>* pHpfFreq_ = nullptr;
    std::atomic<float>* pLpfOn_ = nullptr;
    std::atomic<float>* pLpfFreq_ = nullptr;
    std::atomic<float>* pEqOn_ = nullptr;
    std::atomic<float>* pEqFreq_ = nullptr;
    std::atomic<float>* pEqGainDb_ = nullptr;
    std::atomic<float>* pEqQ_ = nullptr;
    std::atomic<float>* pEq2On_ = nullptr;
    std::atomic<float>* pEq2Freq_ = nullptr;
    std::atomic<float>* pEq2GainDb_ = nullptr;
    std::atomic<float>* pEq2Q_ = nullptr;
    std::atomic<float>* pEq3On_ = nullptr;
    std::atomic<float>* pEq3Freq_ = nullptr;
    std::atomic<float>* pEq3GainDb_ = nullptr;
    std::atomic<float>* pEq3Q_ = nullptr;
    std::atomic<float>* pCompOn_ = nullptr;
    std::atomic<float>* pCompThreshDb_ = nullptr;
    std::atomic<float>* pCompRatio_ = nullptr;
    std::atomic<float>* pCompAttackMs_ = nullptr;
    std::atomic<float>* pCompReleaseMs_ = nullptr;
    std::atomic<float>* pCompMultiband_ = nullptr;
    std::atomic<float>* pCompLowThreshDb_ = nullptr;
    std::atomic<float>* pCompMidThreshDb_ = nullptr;
    std::atomic<float>* pCompHighThreshDb_ = nullptr;
    std::atomic<float>* pCrossoverLowFreq_ = nullptr;
    std::atomic<float>* pCrossoverHighFreq_ = nullptr;
    std::atomic<float>* pOutGainDb_ = nullptr;
    std::atomic<float>* pLimOn_ = nullptr;
    std::atomic<float>* pLimThreshDb_ = nullptr;
    std::atomic<float>* pEqType_ = nullptr;
    std::atomic<float>* pEq2Type_ = nullptr;
    std::atomic<float>* pEq3Type_ = nullptr;
    std::atomic<float>* pDeessOn_ = nullptr;
    std::atomic<float>* pDeessFreq_ = nullptr;
    std::atomic<float>* pDeessThreshDb_ = nullptr;
    std::atomic<float>* pDeessRangeDb_ = nullptr;
    std::atomic<float>* pFixAmount_ = nullptr;
    std::atomic<float>* pAbBlend_ = nullptr;
    std::atomic<float>* pLimLink_ = nullptr;
    int fixAmountParamIndex_ = -1;

    // ---- OVH-8 live fix (message thread, except the flags) ----
    std::vector<Recommendation> liveFixes_; ///< one (Apply top fix) or several (Apply all)
    std::map<std::string, float> liveFixBase_; ///< plain values before the fix
    std::atomic<bool> liveFixActive_{false};
    std::atomic<bool> pendingFixReapply_{false};
    float readPlain(const char* paramId) const noexcept;
    /// Makes `recs` the live fix over `base` (one undo step named `stepName`).
    void startLiveFixes(std::vector<Recommendation> recs, std::map<std::string, float> base, const juce::String& stepName);

    // ---- ENH-10 monitoring and reference ----
    copilot::MonitorSolo monitorSolo_;
    copilot::reference::ReferencePlayer referencePlayer_;
    copilot::reference::LoudnessStats trackStats_;
    copilot::reference::ReferencePtr reference_; ///< message thread
    juce::String referencePath_;                 ///< guarded by referenceLock_
    juce::String referenceStatus_;               ///< guarded by referenceLock_
    mutable juce::CriticalSection referenceLock_;
    std::atomic<bool> referenceLoading_{false};
    std::atomic<juce::uint64> referenceGeneration_{0};
    std::shared_ptr<std::atomic<bool>> referenceCancel_ = std::make_shared<std::atomic<bool>>(false);
    std::atomic<double> referencePreparedRate_{0.0}; ///< the rate the loaded reference was resampled to

    // ---- ENH-10 Unmask cuts other instances asked for (message thread) ----
    struct UnmaskSlot {
        int band = 0;                 ///< 1..6
        std::array<float, 8> before{}; ///< on, freq, gain, q, type, kind, mode, dyn_on before the cut
    };
    std::map<juce::uint64, UnmaskSlot> unmaskSlots_;
    void applyUnmaskRequest(const mixhub::UnmaskRequest& request);

    std::atomic<int> uiPalette_{0};

    // ---- UI-9 programs / presets / snapshots ----
    std::atomic<int> currentProgram_{0};
    /// Per factory preset, every snapshot parameter's normalised value -
    /// resolved in the constructor so setCurrentProgram never allocates.
    std::vector<std::vector<std::pair<juce::RangedAudioParameter*, float>>> programValues_;
    /// The parameters a preset or snapshot covers: every DSP id + chain mix.
    std::vector<juce::RangedAudioParameter*> snapshotParams_;
    /// MED-06: index in snapshotParams_ of the first control added after the
    /// snapshot string format existed (eq_vintage, sat_oversampling,
    /// lim_link). A snapshot string saved before them keeps their live value
    /// on load (snapshots never switched them then), not their default.
    size_t firstLateSnapshotParam_ = 0;
    juce::String presetName_;
    mutable juce::CriticalSection presetLock_; ///< guards presetName_ and otherSnapshot_
    std::atomic<int> activeSnapshot_{0};
    std::vector<float> otherSnapshot_; ///< plain values of snapshotParams_; empty = not taken yet
    juce::File userPresetDirOverride_;
    juce::File legacyPresetDirOverride_;
    void switchSnapshotNow(int slot);
    std::vector<float> captureSnapshot() const;
    void loadSnapshot(const std::vector<float>& plainValues);
    juce::String snapshotToString(const std::vector<float>& plainValues) const;
    std::vector<float> snapshotFromString(const juce::String& text) const;

    // ---- UI-8 editor view ----
    std::atomic<bool> viewCompact_{false};
    std::atomic<int> viewSize_{1};
    std::atomic<int> viewTab_{0};
    std::atomic<int> viewWidth_{0};  ///< LOW-16, 0 = not saved
    std::atomic<int> viewHeight_{0}; ///< LOW-16, 0 = not saved

    // One flag per entry in kDspParamIds - true while that param's current
    // value was set by the AI (chain-gen or suggestion auto-apply) and has
    // not been manually edited since. Persisted via getStateInformation/
    // setStateInformation as a comma-separated list of param IDs (a JUCE
    // APVTS ValueTree property, not part of the parameter tree itself), so
    // it now survives a project reload. Atomic (AUDIT-085): the UI writes
    // them, but hosts may call get/setStateInformation off the message
    // thread. Explicitly initialised in the constructor - a value-initialised
    // std::array of atomics is not guaranteed zeroed in C++17.
    std::array<std::atomic<bool>, kNumDspParams> aiSetFlags_;
    /// AudioProcessor parameter index -> kDspParamIds index (or -1); built in
    /// the constructor so the parameter listener never allocates.
    std::vector<int> parameterToDspIndex_;
    std::atomic<bool> pendingNonParameterChange_{false};
    /// MED-01: work requested off the message thread (the audio thread, a
    /// host's state thread). Never triggerAsyncUpdate() there - it takes
    /// JUCE's message-queue lock and may allocate; this flag is polled by
    /// asyncPollTimer_ on the message thread instead.
    std::atomic<bool> asyncWorkPending_{false};
    void requestAsyncWork() noexcept;
    void pollAsyncWork();
    /// LOW-21: a program change asked for off the message thread (-1 = none).
    std::atomic<int> pendingProgram_{-1};
    void applyProgramNow(int index);
    /// MED-05: see getSavedStateVersion().
    std::atomic<int> loadedStateVersion_{kStateVersion};
    juce::String lastStateRejection_; ///< see lastStateRejection(); guarded by stateRejectionLock_
    mutable juce::CriticalSection stateRejectionLock_;
    std::atomic<bool> restoringState_{false}; ///< inside setStateInformation: no dirty marking

    static int dspParamIndex(const char* paramId) noexcept;
    void parameterValueChanged(int parameterIndex, float newValue) override;
    void parameterGestureChanged(int, bool) override {}
    bool setAiFlag(int index, bool value) noexcept; ///< true when it changed

    mutable juce::CriticalSection instanceIdLock_;
    juce::String instanceId_;
    juce::String persistedInstanceId_; ///< id a restored state carried (written back verbatim)
    void adoptInstanceId(const juce::String& restoredId);

    std::atomic<bool> preparedOnce_{false}; // gates transport sync until real audio use

    // ---- Transport sync worker ------------------------------------------------
    // Owned thread (stopped in the processor destructor). Replaces
    // the previous Timer + detached juce::Thread::launch pattern, which had a
    // check-then-use race on `alive_` and could write freed processor memory.
    // One bridge instance for the thread's lifetime also means the auth token
    // is read from disk once, not once per tick.
    // ---- Transport sync worker ------------------------------------------------
    // The controller owns the thread, bridge, health state, and polling
    // cadence. These providers keep audio state in the processor without
    // exposing the processor as the worker's broad dependency.
    // HIGH-03: held by pointer so an unload that cannot wait for an HTTP call
    // in flight detaches the providers below and hands the worker to the
    // UnloadReaper instead of joining it on the host's message thread.
    std::unique_ptr<CopilotTransportController> transportController_ = std::make_unique<CopilotTransportController>(
        [this] { return preparedOnce_.load(std::memory_order_acquire); },
        [this] {
            const auto telemetry = realtimeTelemetry_.snapshot();
            ipc::HttpServiceBridge::PlayheadState state;
            state.position_sec = telemetry.position_sec;
            state.is_playing = telemetry.is_playing;
            state.left_peak_db = telemetry.left_peak_db;
            state.right_peak_db = telemetry.right_peak_db;
            state.momentary_lufs = telemetry.momentary_lufs;
            state.short_term_lufs = telemetry.short_term_lufs;
            state.correlation = telemetry.correlation;
            state.width = telemetry.width;
            return state;
        },
        // No seek sink: a plugin cannot move the host's playhead, and the
        // value it used to keep was never read (CLN-1).
        CopilotTransportController::SeekSink{},
        [this](const juce::String& paramId, float value) { setParamThreadSafe(paramId.toRawUTF8(), value); });

    std::atomic<int> abMode_{0};
    /// Hosted plugin editor windows by slot id (PLG-06). Message thread only.
    std::map<uint64_t, std::unique_ptr<HostedPluginEditorWindow>> hostedEditorWindows_;
    void closeAllHostedEditors();
    /// Held by pointer so the destructor can leak (never kill) a pool whose
    /// job overran the unload budget (HIGH-03).
    std::unique_ptr<juce::ThreadPool> backgroundPool_ = std::make_unique<juce::ThreadPool>(2);
    std::unique_ptr<juce::ThreadPool> shortJobPool_ = std::make_unique<juce::ThreadPool>(1);
    std::atomic<int> reportedHostedLatency_{0}; ///< hosted latency included in getLatencySamples()
    std::atomic<int> reportedChainLatency_{0};  ///< corrective chain (saturation oversampling) latency in it
    std::atomic<double> hostedTailSeconds_{0.0};
    /// Last flag passed to setNonRealtime (early-out; the VST3 wrapper calls it every block).
    std::atomic<bool> nonRealtimeFlag_{false};
    /// Prepared maximum block size; larger host blocks are split (AUDIT-027).
    std::atomic<int> preparedBlockSize_{0};
    /// `hostBypassed`: the host's own bypass (processBlockBypassed), which
    /// must be transparent - no reference listening, no monitor solo
    /// (MED-15). The bypass PARAMETER alone (an A/B tool) keeps them.
    void processBlockInternal(juce::AudioBuffer<float>& buffer, bool globalBypass, bool hostBypassed = false);
    void processChunk(juce::AudioBuffer<float>& buffer, bool globalBypass,
                      const CopilotRealtimeTelemetry::HostTransport& transport, bool hostBypassed,
                      bool accumulatePeak = false);
    /// LOW-02: audio thread only - true while the corrective chain was
    /// skipped (settled bypass); it is reset once when it runs again.
    bool chainWasSkipped_ = false;
    /// MED-02 counters (see getNonFiniteInputBlocks()).
    std::atomic<juce::uint64> nonFiniteInputBlocks_{0};
    std::atomic<juce::uint64> nonFiniteChainBlocks_{0};
    /// LOW-04: the oversampling choice the corrective DSP reads. Follows
    /// sat_oversampling on every realtime block; during an offline render a
    /// change is held until the next prepare (or the render ends), so a
    /// bounce never carries the switch's dropout or a latency change the host
    /// cannot compensate mid-render.
    std::atomic<float> satOversamplingForDsp_{0.0f};
    std::atomic<float>* pSatOversampling_ = nullptr;
    void handleAsyncUpdate() override;
    static bool resolvePluginDescription(juce::AudioPluginFormatManager& formatManager,
                                         const juce::String& filePath, juce::PluginDescription& out);

    void updateLatency();
    /// MED-08: one restore in progress (see setHostedRestoreLoaderForTesting).
    /// Message thread only after creation.
    struct HostedRestoreJob {
        std::vector<PersistedHostedPluginSlot> slots;
        /// The "Loading" placeholder standing in for slots[i]; filled when
        /// the placeholders go in (the first turn).
        std::vector<uint64_t> slotIds;
        uint64_t generation = 0;
    };
    using HostedRestoreJobPtr = std::shared_ptr<HostedRestoreJob>;
    void restoreHostedChainAsync(std::vector<PersistedHostedPluginSlot> slots);
    /// First turn: the chain becomes one Loading placeholder per saved slot.
    void beginHostedRestore(const HostedRestoreJobPtr& job);
    /// Posts slot `index` to its own message-loop turn.
    void scheduleHostedRestoreStep(const HostedRestoreJobPtr& job, size_t index);
    /// Restores slot `index` (or decides it stays a placeholder).
    void restoreHostedSlotStep(const HostedRestoreJobPtr& job, size_t index);
    /// Swaps the slot's placeholder for `instance` (or words it Missing),
    /// then schedules the next slot.
    void completeHostedRestoreSlot(const HostedRestoreJobPtr& job, size_t index,
                                   std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& error);
    bool isCurrentHostedRestore(const HostedRestoreJob& job) const noexcept
    {
        return hostedRestoreGeneration_.load(std::memory_order_acquire) == job.generation;
    }
    void finishHostedRestore(uint64_t generation);
    /// MED-08: one format manager per processor for restores, made on the
    /// message thread on first use (it was one per slot).
    juce::AudioPluginFormatManager& restoreFormatManager();

    HostedPluginChainManager hostedPlugins_;
    std::atomic<uint64_t> hostedRestoreGeneration_{0};
    /// Audit M-5: true between setStateInformation() and beginHostedRestore()
    /// swapping out the old chain, so audio blocks arriving before the message
    /// loop turns never run through the stale pre-restore hosted plugins.
    std::atomic<bool> hostedRestoreSwapping_{false};
    /// The slots an in-flight restore is working from, saved verbatim by
    /// getStateInformation() until its placeholders are in the chain (audit
    /// M5); from then on the chain itself (placeholders included) is saved.
    std::shared_ptr<const std::vector<PersistedHostedPluginSlot>> pendingHostedRestore_;
    /// From setStateInformation() until the restore's last slot is done.
    bool hostedRestoreActive_ = false;
    juce::CriticalSection pendingHostedRestoreLock_; ///< guards the two above
    std::unique_ptr<juce::AudioPluginFormatManager> restoreFormatManager_;
    /// CRIT-04: where a restored hosted slot may load from without asking.
    static juce::StringArray standardPluginRoots();

    // ---- MED-16: finished captures (message thread) ----
    juce::String captureLabel_;
    juce::String captureStatus_;
    int captureStatusSerial_ = 0;
    CaptureWriter captureWriter_;
    void setCaptureStatus(const juce::String& status);
    CopilotAnalysisController analysisController_;

    // CE-DAW-3: the timeline outlives the live worker that writes it - also
    // when an unload hands a still-running worker to the UnloadReaper
    // (HIGH-03), which then shares the timeline until the worker is gone.
    std::shared_ptr<timeline::IssueTimeline> issueTimeline_ = std::make_shared<timeline::IssueTimeline>();
    std::unique_ptr<live::CopilotLiveAnalyzer> liveAnalyzer_ =
        std::make_unique<live::CopilotLiveAnalyzer>(*issueTimeline_);

    // CE-DAW-4: the message thread stages a curve; processChunk advances it at
    // the host's audio-block timestamp. The audio thread only try-locks this
    // short critical section, so UI arm/cancel can never stall the callback.
    // The gestures reach the host from the message thread only (AUD-PLUG-001):
    // processChunk writes gestureMailbox_, gestureTimer_ delivers it.
    struct GestureSink final : automation::IGestureSink {
        explicit GestureSink(KhensuCopilotProcessor& p) : owner(p) {}
        /// Pre-resolves every lane's parameter pointer before arm().
        void prepareForCurve(const automation::FixCurve& curve);
        bool beginGesture(const std::string& paramId) override;
        void setValue(const std::string& paramId, float plainValue) override;
        void endGesture(const std::string& paramId) override;
        juce::RangedAudioParameter* findResolved(const std::string& paramId) const noexcept;
        KhensuCopilotProcessor& owner;
        std::vector<std::pair<std::string, juce::RangedAudioParameter*>> resolved_;
    };
    GestureSink gestureSink_{*this};
    automation::GestureMailbox gestureMailbox_;
    void deliverGestures();
    juce::TimedCallback gestureTimer_{[this] { deliverGestures(); }};
    static constexpr int kGestureHz = 60; ///< only while a fix is armed or playing
    automation::FixAutomationWriter fixWriter_;
    juce::CriticalSection fixWriterLock_;
    /// MED-01: polls asyncWorkPending_ at ~30 Hz on the message thread.
    juce::TimedCallback asyncPollTimer_{[this] { pollAsyncWork(); }};
    static constexpr int kAsyncPollHz = 30;
    /// Publishes this track's band/loudness frame to the in-process MixHub.
    /// Audio thread: FIFO write + atomics only (see mixhub/MixHub.h).
    mixhub::MixHubTap mixHubTap_;

    // ---- Retirement reaper (audit ARCH-04) ------------------------------------
    // Retired chain snapshots used to be reclaimed only inside the NEXT chain
    // mutation, so repeated add/remove/clear while the transport was stopped
    // (epoch frozen) could retain full third-party instances indefinitely.
    // A message-thread timer now frees them on two independent conditions:
    //   1. the audio epoch has advanced past the entry's releaseAfterEpoch
    //      (a processBlock has completed since retirement), or
    //   2. quiescence: the epoch has not moved across a full reaper period AND
    //      the entry was retired before the previous tick - no audio callback
    //      ran in that window, so nothing can still be executing the snapshot.
    // Destruction happens on the message thread (the reaper's own thread).
    // The manager owns the design occupancy bound and release policy; this
    // timer only gives it its message-thread execution point.
    static constexpr int kReaperPeriodMs = 500;
    void timerCallback() override;
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    /// Created once in the constructor on the message thread and copied by
    /// every async path (audit L12) - see the constructor.
    juce::WeakReference<KhensuCopilotProcessor> weakThis_;

    JUCE_DECLARE_WEAK_REFERENCEABLE(KhensuCopilotProcessor)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(KhensuCopilotProcessor)
};

} // namespace khensu
