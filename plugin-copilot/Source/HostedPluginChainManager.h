#pragma once

#include <JuceHeader.h>
#include "GrowableDelayLine.h"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace khensu {

/// Enables a hosted instance's main buses at `channels` (1 or 2) and
/// disables its auxiliary (sidechain) buses, which the chain has no audio
/// for. Returns true when the instance's layout actually changed.
bool configureHostedLayout(juce::AudioPluginInstance& instance, int channels);

/// Owns the immutable hosted-plugin snapshots and their control/audio-thread
/// handoff. The processor only needs to prepare it, process one block, and
/// consume the latency of the path that actually ran.
class HostedPluginChainManager final {
  public:
    /// Why a slot is a placeholder (no live instance). The audio thread skips
    /// every placeholder; the UI words each reason differently.
    enum class PlaceholderReason {
        /// The plugin could not be found or failed to load (audit M5).
        Missing,
        /// Loading it crashed or hung the host last time (MED-08 crash
        /// quarantine, hosting/HostedLoadQuarantine.h). Loads only when the
        /// user confirms it.
        Quarantined,
        /// Restored state names a plugin the processor will not load without
        /// the user's say-so (a path outside the plugin path policy: UNC,
        /// unknown folder).
        NeedsConfirmation,
        /// A restored slot whose plugin is queued to load on a later
        /// message-loop turn (MED-08). Passes audio through until it loads;
        /// cannot be confirmed by the user meanwhile.
        Loading,
    };

    /// Portable data captured in the parent VST3 state. `pluginState` is
    /// opaque to Khensu and is passed back verbatim to the hosted plugin after
    /// it has been recreated and prepared on the message thread.
    struct PersistedSlot {
        juce::String name;
        juce::String filePath;
        bool bypassed = false;
        float wetMix = 1.0f;
        juce::MemoryBlock pluginState;
    };

    class InstanceListener;

    struct Slot {
        /// Unique per manager - lets the UI tell two copies of one plugin apart.
        uint64_t id = 0;
        juce::String name;
        juce::String filePath;
        /// Listener registered on `instance` (latency and edits); removed in
        /// the destructor so a retired instance never calls back. Declared
        /// first: it outlives the slot's hold on the instance.
        std::unique_ptr<InstanceListener> listener;
        /// Null for a placeholder: a saved slot whose plugin could not be
        /// restored (missing VST3, load failure). The audio thread skips it;
        /// its saved state is persisted unchanged so nothing is lost.
        std::shared_ptr<juce::AudioPluginInstance> instance;
        juce::MemoryBlock placeholderState;
        /// Placeholder bookkeeping; guarded by the manager's control lock.
        PlaceholderReason placeholderReason = PlaceholderReason::Missing;
        juce::String placeholderDetail;
        /// Set once confirmPlaceholder() has handed this slot out for a load.
        bool placeholderLoadRequested = false;
        /// CRIT-01: true while the instance waits to be (re-)prepared on the
        /// message thread. The audio thread skips the slot (dry) meanwhile;
        /// the latency and tail reports leave it out. Only the message-thread
        /// preparer clears it.
        std::atomic<bool> needsPrepare{false};
        /// Audio thread only: needsPrepare as read once at the start of the
        /// current callback, so a prepare landing mid-callback cannot make a
        /// slot run for some sub-blocks and not others.
        bool audioSkip = false;
        std::atomic<bool> bypassed{false};
        std::atomic<float> wetMix{1.0f};
        /// Audio-thread ramp toward `wetMix`, or toward 0 while bypassed
        /// (AUDIT-061: no per-block zipper; FIX-14: bypass crossfades).
        juce::LinearSmoothedValue<float> wetSmoothed{1.0f};

        // The audio thread uses this preallocated line to align the dry side
        // of the slot with the hosted instance's reported latency. It is fed
        // on every block (whatever the wet amount, bypassed or not), so moving
        // the wet control never replays stale history. Sized at prepare for
        // the instance's latency (at least one second); a plugin that raises
        // its latency later gets a bigger line from reserveDryLines()
        // (FIX-14), up to kMaxCompensatedLatencySeconds. See
        // compensatedLatency().
        copilot::GrowableDelayLine dryCompDelay;

        /// Audit L-1: the plugin's state as last read on the message thread.
        /// A save from a host worker thread uses it, because a hosted VST3's
        /// state call takes JUCE's MessageManagerLock. `stateEdits` counts
        /// the edits made to the plugin (any thread), `cachedEdits` is the
        /// count `cachedState` was read at: see refreshEditedState().
        mutable juce::SpinLock cachedStateLock;
        juce::MemoryBlock cachedState;
        std::atomic<uint32_t> stateEdits{0};
        std::atomic<uint32_t> cachedEdits{0};
        bool hasUnsavedEdits() const noexcept { return stateEdits.load() != cachedEdits.load(); }
        // Message thread only, for refreshEditedState().
        uint32_t editsAtLastTick = 0;
        uint32_t lastStateReadMs = 0;
        bool editedSinceRead = false; ///< reported edits only
        bool editorWasOpen = false;

        // A plugin that keeps more channels than the host buffer carries (a
        // sidechain bus it refuses to disable) is processed through this
        // preallocated, wider buffer instead of reading past the host's
        // channel table. Empty when the plugin fits the host buffer.
        juce::AudioBuffer<float> wideScratch;

        // A mono-only plugin on a stereo track runs on this preallocated
        // one-channel buffer: the two channels are summed into it and the
        // result is written back to both (FIX-14). Handed the stereo buffer,
        // it processed the left channel and left the right dry and undelayed.
        juce::AudioBuffer<float> monoScratch;

        bool isPlaceholder() const noexcept { return instance == nullptr; }

        Slot();
        ~Slot();
        JUCE_DECLARE_NON_COPYABLE(Slot)
    };

    /// Lightweight per-slot view for the editor's hosted-chain panel. Unlike
    /// captureState() it never calls the hosted plugin's state APIs, so it is
    /// cheap enough to poll from a UI timer.
    struct SlotInfo {
        uint64_t id = 0;
        juce::String name;
        juce::String filePath;
        bool bypassed = false;
        float wetMix = 1.0f;
        int latencySamples = 0;
        bool missing = false;           ///< any placeholder (no live instance)
        bool quarantined = false;       ///< placeholder: PlaceholderReason::Quarantined
        bool needsConfirmation = false; ///< placeholder: PlaceholderReason::NeedsConfirmation
        bool loadRequested = false;     ///< placeholder: confirmPlaceholder() already handed it out
        bool loading = false;           ///< placeholder: PlaceholderReason::Loading (restore queued, MED-08)
        bool preparing = false;         ///< live slot waiting for its message-thread prepare (CRIT-01)
        juce::String placeholderDetail; ///< why it is a placeholder, for the UI (may be empty)

        bool operator==(const SlotInfo& o) const noexcept
        {
            return id == o.id && name == o.name && filePath == o.filePath && bypassed == o.bypassed
                   && std::abs(wetMix - o.wetMix) < 1.0e-4f && latencySamples == o.latencySamples
                   && missing == o.missing && quarantined == o.quarantined
                   && needsConfirmation == o.needsConfirmation && loadRequested == o.loadRequested
                   && loading == o.loading && preparing == o.preparing && placeholderDetail == o.placeholderDetail;
        }
        bool operator!=(const SlotInfo& o) const noexcept { return !(*this == o); }
    };

    HostedPluginChainManager();
    ~HostedPluginChainManager();

    /// Any thread. Records the host's rate/block size/channels and marks every
    /// hosted instance for a re-prepare (buses configured for
    /// `preparedChannels`, then prepareToPlay). CRIT-01: hosted instances are
    /// only ever prepared on the message thread and never under the control
    /// lock - a VST3 instance's prepareToPlay takes JUCE's MessageManagerLock,
    /// which deadlocked against any message-thread call waiting on the lock.
    /// Called on the message thread (or with no MessageManager at all) the
    /// instances are prepared before this returns, as before; called from a
    /// host engine thread, they are prepared on the next message-loop turn
    /// and processBlock() runs them dry (skipped, latency not counted) until
    /// then. The latency callback fires once a deferred prepare lands.
    void prepareToPlay(double sampleRate, int samplesPerBlock, int preparedChannels, bool nonRealtime = false);
    /// Any thread. Releases every hosted instance's resources (host stopped
    /// playback); a deferred prepare still queued is dropped. Instances are
    /// called outside the control lock.
    void releaseResources();

    /// THREAD_CONTEXT(UIThread). Prepares every slot still marked by an
    /// off-message-thread prepareToPlay(), outside the control lock, then lets
    /// the audio thread run them again and fires the latency callback.
    /// Normally scheduled by prepareToPlay() itself; public for callers that
    /// want it done now (tests, a processor about to report latency).
    void preparePendingSlots();
    /// True while any active slot waits for its message-thread prepare.
    bool hasPendingPrepare() const;
    /// Records the host's offline-render flag. Lock-free and allocation-free
    /// (AUDIT-004): the JUCE VST3 wrapper calls this from the audio callback
    /// on every block. processBlock() forwards it to the hosted instances it
    /// is about to run, and instances added later inherit it.
    void setNonRealtime(bool nonRealtime) noexcept;

    /// Called (from whatever thread the hosted plugin reports on - possibly
    /// the audio thread) when a hosted instance's latency changes. Must be
    /// real-time safe; the processor triggers an AsyncUpdater. Set once,
    /// before any instance is added.
    void setLatencyChangedCallback(std::function<void()> callback);

    /// THREAD_CONTEXT(UIThread). The longest tail among the slots that carry
    /// signal (a bypassed slot plays its dry signal, so its tail is not heard),
    /// in seconds; `kInfiniteTailFallbackSeconds` when any of them
    /// reports an infinite (or absurdly long) tail.
    double getTailLengthSeconds() const;
    static constexpr double kInfiniteTailFallbackSeconds = 30.0;
    /// Longest per-slot latency the dry line compensates. A slot reporting
    /// more is compensated, and reported, at this much.
    static constexpr double kMaxCompensatedLatencySeconds = 30.0;

    /// Processes the hosted chain and advances the retirement epoch. Returns
    /// the latency of the slots that ran this block. A bypassed slot still
    /// runs and counts: it crossfades to its dry signal, delayed by the same
    /// latency, so bypass never moves the audio or the host's compensation
    /// (FIX-14).
    /// Host blocks larger than the prepared block size are split, so hosted
    /// instances never see more than they were prepared for. `playHead` is
    /// forwarded to the hosted instances.
    int processBlock(juce::AudioBuffer<float>& buffer, bool bypassed, juce::AudioPlayHead* playHead = nullptr);

    /// THREAD_CONTEXT(UIThread). Configures the instance's bus layout, then
    /// prepares it at the CURRENT prepared rate/block size (an async load may
    /// have been created at a stale rate), then restores `pluginState`. The
    /// instance is called outside the control lock (CRIT-01).
    void addPluginInstance(std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& name,
                           const juce::String& filePath = {}, bool bypassed = false, float wetMix = 1.0f,
                           const juce::MemoryBlock* pluginState = nullptr);
    /// THREAD_CONTEXT(UIThread). Appends a placeholder for a saved slot whose
    /// plugin could not be restored, keeping its position, controls and state.
    /// Same as addPlaceholderSlot(saved, PlaceholderReason::Missing).
    void addPlaceholder(const PersistedSlot& saved);

    /// THREAD_CONTEXT(UIThread). Appends a placeholder slot carrying `saved`
    /// (name, path, bypass, wet, opaque state - all persisted unchanged by
    /// captureState()), with the reason it was not loaded and an optional
    /// user-facing detail. The audio thread skips it. Returns its slot id.
    uint64_t addPlaceholderSlot(const PersistedSlot& saved, PlaceholderReason reason,
                                const juce::String& detail = {});

    /// What confirmPlaceholder() hands back: the slot to fill and everything
    /// saved with it (pluginState is the state replacePlaceholder() restores
    /// into the new instance).
    struct PlaceholderLoadRequest {
        uint64_t slotId = 0;
        PersistedSlot saved; ///< current name/path/bypass/wet + the saved plugin state
        PlaceholderReason reason = PlaceholderReason::Missing;
    };

    /// THREAD_CONTEXT(UIThread). The user confirmed loading the placeholder at
    /// `slotIndex` (any reason). Returns what to load and marks the slot as
    /// requested, so a second click does not start a second load; nullopt for
    /// an out-of-range index, a live slot, or a request already handed out.
    /// The caller loads the plugin (format manager, path policy, crash
    /// quarantine) and then calls replacePlaceholder(), or
    /// setPlaceholderReason() when the load failed.
    std::optional<PlaceholderLoadRequest> confirmPlaceholder(int slotIndex);

    /// THREAD_CONTEXT(UIThread). Swaps the placeholder with `slotId` for
    /// `instance` in place: same position, id, bypass and wet; layout and
    /// prepare first, then the saved state restored (as addPluginInstance()).
    /// Returns false (the instance is released) when the slot is gone or is
    /// no longer a placeholder. An empty `name` keeps the placeholder's name.
    bool replacePlaceholder(uint64_t slotId, std::unique_ptr<juce::AudioPluginInstance> instance,
                            const juce::String& name = {});

    /// THREAD_CONTEXT(UIThread). Re-words a placeholder (e.g. a confirmed load
    /// that failed becomes Missing with the loader's error) and clears its
    /// requested flag, so it can be confirmed again. False if `slotId` is not
    /// a placeholder in the active chain.
    bool setPlaceholderReason(uint64_t slotId, PlaceholderReason reason, const juce::String& detail = {});
    /// Any thread. The reason of the placeholder with `slotId` in the active
    /// chain; nullopt when it is gone or holds a live instance.
    std::optional<PlaceholderReason> getPlaceholderReason(uint64_t slotId) const;
    /// THREAD_CONTEXT(UIThread). Replaces the whole chain, in one snapshot,
    /// with one placeholder per `saved` slot (same order, controls and saved
    /// state), each with `reason` and `detail`. Returns their slot ids in
    /// order. The previous slots are released on the message thread. MED-08:
    /// a restore puts its Loading placeholders in with this, then swaps each
    /// for its instance (replacePlaceholder) on later message-loop turns.
    std::vector<uint64_t> resetToPlaceholders(const std::vector<PersistedSlot>& saved, PlaceholderReason reason,
                                              const juce::String& detail = {});
    void removePlugin(int slotIndex);
    /// THREAD_CONTEXT(UIThread). Moves slot `fromIndex` to `toIndex` (PLG-06)
    /// with the same copy-and-publish snapshot handoff as add/remove: the
    /// audio thread switches to the reordered chain at a block boundary, and
    /// the slots (instances, delay lines, smoothers) move with their state.
    /// Returns false for an out-of-range index or a no-op move.
    bool moveSlot(int fromIndex, int toIndex);
    void clear();
    void setBypass(int slotIndex, bool bypassed);
    void setWetMix(int slotIndex, float wetMix);

    /// THREAD_CONTEXT(UIThread). Grows each active slot's dry line to its
    /// plugin's current latency (capped at kMaxCompensatedLatencySeconds),
    /// so a plugin that raised its latency after insert is compensated in
    /// full without waiting for the host to re-prepare (FIX-14). Allocates
    /// off the audio thread; also frees lines the audio thread replaced.
    void reserveDryLines();

    int getNumPlugins() const noexcept;
    /// Sum of the latencies of every slot processBlock() actually runs: not a
    /// placeholder, and able to run at the prepared channel count (the same
    /// fit test the audio path uses). Neither the wet amount nor bypass
    /// matters - the dry side is always delayed to match (AUDIT-061, FIX-14).
    int getActiveLatency() const noexcept;

    /// The chain as saved in the project, placeholders with their saved
    /// state. Any thread but the audio thread. Hosted state is read on the
    /// message thread only: a save from another thread asks it for the slots
    /// edited since they were last read and waits a moment; if the host is
    /// blocking the message thread on this very save, it takes what
    /// refreshEditedState() read last.
    std::vector<PersistedSlot> captureState() const;

    /// THREAD_CONTEXT(UIThread). Snapshot of the active chain's slots in
    /// processing order (index == the slotIndex the mutators take).
    std::vector<SlotInfo> getSlotInfo() const;

    /// THREAD_CONTEXT(UIThread). The live instance of the slot with `slotId`
    /// (null for a placeholder or an unknown id). Used to open its editor; the
    /// returned owner keeps the instance alive while its window exists.
    std::shared_ptr<juce::AudioPluginInstance> getInstanceForSlotId(uint64_t slotId) const;

    /// Runs the message-thread retirement policy, and keeps the saved state
    /// of edited plugins current. Destruction of retired third-party
    /// instances happens after the lock is released.
    void reap();

    /// Retired snapshots still waiting for the reaper (bounded by design).
    size_t getNumRetiredChains() const;

    int getPreparedBlockSize() const noexcept;
    double getPreparedSampleRate() const noexcept;

  private:
    using Chain = std::vector<std::shared_ptr<Slot>>;

    struct RetiredChain {
        std::shared_ptr<Chain> chain;
        uint64_t releaseAfterEpoch = 0;
        uint32_t retiredAtTick = 0;
    };

    void pruneCompletedRetirements(uint64_t completedEpoch);
    void publishReplacement(std::shared_ptr<Chain> replacement, uint64_t completedEpoch);
    void appendSlot(std::shared_ptr<Slot> slot);
    std::shared_ptr<Slot> findSlotLocked(uint64_t slotId) const;

    /// The prepare parameters, copied under the control lock so a hosted
    /// instance can be prepared without holding it (CRIT-01).
    struct PrepareParams {
        double sampleRate = 44100.0;
        int blockSize = 512;
        int channels = 2;
        uint64_t generation = 0;
    };
    PrepareParams prepareParamsLocked() const;
    /// Message thread, control lock NOT held: configures, prepares and sizes
    /// `slot` for `params`. The slot is either unpublished or flagged
    /// needsPrepare, so the audio thread is not using it.
    void prepareSlotUnlocked(Slot& slot, const PrepareParams& params);
    /// Message thread: prepares, then restores `pluginState` into, a slot that
    /// is not yet published; returns the generation it was prepared for.
    uint64_t readyNewSlot(Slot& slot, const juce::MemoryBlock* pluginState);
    /// Runs the pending prepares now when on the message thread (or when no
    /// MessageManager exists), else posts them once to the message thread.
    void prepareOnMessageThread(bool notifyWhenDone);
    /// Prepares every flagged slot; returns true when any was prepared.
    bool runPendingPrepares();
    void notifyLatencyChanged();
    /// Message thread, once per reap(): reads the state of one edited slot
    /// again - as soon as its edits pause or its window closes, and every
    /// kBusyStateReadMs while they go on or the window is open (reading can
    /// be slow in some plugins).
    void refreshEditedState();
    static void readState(Slot& slot);
    static constexpr uint32_t kBusyStateReadMs = 10000;
    /// How long a save from another thread waits for the message thread.
    static constexpr int kSaveWaitMs = 500;

    /// Lets a posted prepare find out that the manager is gone.
    struct AliveToken {
        juce::CriticalSection lock;
        HostedPluginChainManager* owner = nullptr;
    };
    std::shared_ptr<AliveToken> alive_;
    std::atomic<bool> preparePosted_{false};
    uint64_t prepareGeneration_ = 0; ///< bumped by every prepare/release; under mutex_
    bool released_ = false;          ///< releaseResources() since the last prepare; under mutex_

    std::function<void()> latencyChanged_;

    // Audit L-9: atomic so audio-thread processBlock() and off-thread queries
    // never race with prepareToPlay().
    std::atomic<double> sampleRate_{44100.0};
    std::atomic<int> blockSize_{512};
    std::atomic<int> preparedChannels_{2};
    std::atomic<bool> nonRealtime_{false};
    juce::AudioBuffer<float> partialWetDry_;
    /// One MIDI buffer reused per slot (cleared before each): no slot's MIDI
    /// output leaks into the next. clear() keeps the capacity, and the
    /// reserve is sized well above any realistic per-block hosted MIDI output
    /// so the audio thread never grows it (AUDIT-085).
    juce::MidiBuffer midi_;
    static constexpr size_t kMidiReserveBytes = 64 * 1024;

    // The audio callback only acquires a raw immutable snapshot pointer. It
    // never increments a shared_ptr reference count, whose implementation may
    // take an internal lock. Control-thread publication retains the old owner
    // until readers have left the callback; see processBlock() and reap().
    std::shared_ptr<Chain> activeChainOwner_{std::make_shared<Chain>()};
    std::atomic<Chain*> activeChain_{activeChainOwner_.get()};
    std::vector<RetiredChain> retiredChains_;
    std::atomic<uint32_t> audioReaders_{0};
    std::atomic<uint64_t> epoch_{0};
    mutable juce::CriticalSection mutex_;
    uint64_t nextSlotId_ = 1;

    static constexpr size_t kMaxRetiredChains = 8;
    uint32_t reaperTick_ = 0;
    uint64_t reaperLastSeenEpoch_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HostedPluginChainManager)
};

} // namespace khensu
