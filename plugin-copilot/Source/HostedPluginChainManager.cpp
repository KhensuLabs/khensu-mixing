#include "HostedPluginChainManager.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace khensu {

namespace {

/// Hosted instances are destroyed on the message thread. When we already are
/// on it (the normal case, and always during plugin unload) release right
/// here: a callAsync-deferred release could run after the host has unloaded
/// this module, or never run at all, leaking the instances (audit M6).
template <typename Resources>
void releaseOnMessageThread(Resources&& resources)
{
    if (juce::MessageManager::existsAndIsCurrentThread()) {
        auto dying = std::forward<Resources>(resources);
        juce::ignoreUnused(dying);
        return; // destroyed here, synchronously
    }
    juce::MessageManager::callAsync([held = std::forward<Resources>(resources)]() {
        juce::ignoreUnused(held); // released on the message thread
    });
}

/// Drops temporary slot references taken to call hosted instances outside
/// the control lock (CRIT-01). Only a reference that turned out to be the
/// last one (the slot was removed meanwhile) is handed to the message thread;
/// the rest are just released, so a host-thread state save posts nothing in
/// the normal case.
template <typename T>
void dropSlotRefs(std::vector<std::shared_ptr<T>>& refs)
{
    std::vector<std::shared_ptr<T>> lastOwners;
    for (auto& ref : refs)
        if (ref != nullptr && ref.use_count() == 1) lastOwners.push_back(std::move(ref));
    refs.clear();
    if (!lastOwners.empty()) releaseOnMessageThread(std::move(lastOwners));
}

int channelsNeeded(const juce::AudioPluginInstance& instance)
{
    return juce::jmax(instance.getTotalNumInputChannels(), instance.getTotalNumOutputChannels());
}

/// AudioBuffer keeps a non-owning channel table inline only for FEWER than
/// 32 channels; 32 or more heap-allocate (AUDIT-085).
constexpr int kMaxInlineChannels = 32;

/// A mono-only plugin on a multi-channel block runs on the mono sum.
bool runsOnMonoSum(int needed, int numChannels) noexcept
{
    return needed == 1 && numChannels > 1;
}

/// The single fit test shared by the audio path (runInstance) and the
/// latency/tail reports: an instance runs directly on a block of
/// `numChannels`, on the slot's preallocated mono scratch (a mono-only
/// plugin on a stereo block), or on its preallocated wide scratch.
bool canRunAt(const HostedPluginChainManager::Slot& slot, int numChannels, int numSamples)
{
    if (slot.instance == nullptr) return false;
    const int needed = channelsNeeded(*slot.instance);
    if (runsOnMonoSum(needed, numChannels))
        return slot.monoScratch.getNumChannels() >= 1 && slot.monoScratch.getNumSamples() >= numSamples;
    if (needed <= numChannels) return true;
    const auto& wide = slot.wideScratch;
    return needed < kMaxInlineChannels && wide.getNumChannels() >= needed && wide.getNumSamples() >= numSamples;
}

/// The latency the chain reports for a slot: the instance's own, up to the
/// capacity reserved for its dry line (FIX-14: the two used to differ above
/// one second, and a latency raised after insert stayed clamped until the
/// host re-prepared).
int compensatedLatency(const HostedPluginChainManager::Slot& slot) noexcept
{
    if (slot.instance == nullptr) return 0;
    return juce::jlimit(0, slot.dryCompDelay.reservedCapacity(), slot.instance->getLatencySamples());
}

/// Audio thread: the latency the slot's dry line can apply this block - the
/// reported one once the line reserveDryLines() grew has been adopted.
int audioCompensatedLatency(const HostedPluginChainManager::Slot& slot) noexcept
{
    if (slot.instance == nullptr) return 0;
    return juce::jlimit(0, slot.dryCompDelay.activeCapacity(), slot.instance->getLatencySamples());
}

/// A NaN/Inf wet amount (a corrupt project, a bad automation value) would
/// pass straight through jlimit; treat it as the fully-wet default.
float sanitizeWetMix(float wetMix) noexcept
{
    return std::isfinite(wetMix) ? juce::jlimit(0.0f, 1.0f, wetMix) : 1.0f;
}

/// Runs one hosted instance over `block`. When the instance needs more
/// channels than the block has, it runs on the slot's preallocated wide
/// scratch and only the block's channels are copied back; with no scratch big
/// enough it is skipped rather than handed a channel table it would read
/// past. Returns false when skipped.
bool runInstance(HostedPluginChainManager::Slot& slot, juce::AudioBuffer<float>& block, juce::MidiBuffer& midi)
{
    auto& instance = *slot.instance;
    const int numChannels = block.getNumChannels();
    const int numSamples = block.getNumSamples();
    if (!canRunAt(slot, numChannels, numSamples)) return false;
    const int needed = channelsNeeded(instance);
    if (runsOnMonoSum(needed, numChannels)) {
        // Sum to mono, process, and give every channel the result (FIX-14).
        juce::AudioBuffer<float> mono(slot.monoScratch.getArrayOfWritePointers(), 1, 0, numSamples);
        mono.copyFrom(0, 0, block, 0, 0, numSamples);
        for (int c = 1; c < numChannels; ++c) mono.addFrom(0, 0, block, c, 0, numSamples);
        mono.applyGain(1.0f / static_cast<float>(numChannels));
        instance.processBlock(mono, midi);
        for (int c = 0; c < numChannels; ++c) block.copyFrom(c, 0, mono, 0, 0, numSamples);
        return true;
    }
    if (needed <= numChannels) {
        instance.processBlock(block, midi);
        return true;
    }

    // Main-bus inputs the block lacks (a stereo-only plugin in a mono
    // session) get the session signal duplicated, so M/S and linked
    // processing see a centred source instead of a dead right channel
    // (AUDIT-028). Only auxiliary (sidechain) inputs are silent.
    const int mainInputs = instance.getMainBusNumInputChannels();
    juce::AudioBuffer<float> view(slot.wideScratch.getArrayOfWritePointers(), needed, 0, numSamples);
    for (int c = 0; c < needed; ++c) {
        if (c < numChannels)
            view.copyFrom(c, 0, block, c, 0, numSamples);
        else if (c < mainInputs && numChannels > 0)
            view.copyFrom(c, 0, block, c % numChannels, 0, numSamples);
        else
            view.clear(c, 0, numSamples);
    }
    instance.processBlock(view, midi);
    for (int c = 0; c < numChannels; ++c) block.copyFrom(c, 0, view, c, 0, numSamples);
    return true;
}

} // namespace

/// Runs on whichever thread changes the plugin, the audio thread included:
/// only counts edits and forwards latency changes.
class HostedPluginChainManager::InstanceListener final : public juce::AudioProcessorListener {
  public:
    InstanceListener(HostedPluginChainManager& owner, Slot& slot) : owner_(owner), slot_(slot) {}

    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override { countEdit(); }
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& details) override
    {
        if (details.latencyChanged) owner_.notifyLatencyChanged();
        if (details.programChanged || details.nonParameterStateChanged) countEdit();
    }

    /// Set around a state read: some plugins report a change from their own
    /// save, which would ask for the next read forever.
    void setReading(bool reading) noexcept
    {
        readingThread_.store(reading ? juce::Thread::getCurrentThreadId() : nullptr);
    }

  private:
    void countEdit() noexcept
    {
        if (readingThread_.load() != juce::Thread::getCurrentThreadId()) slot_.stateEdits.fetch_add(1);
    }

    HostedPluginChainManager& owner_;
    Slot& slot_;
    std::atomic<juce::Thread::ThreadID> readingThread_{nullptr};
};

HostedPluginChainManager::Slot::Slot() = default;

HostedPluginChainManager::Slot::~Slot()
{
    if (instance != nullptr && listener != nullptr) instance->removeListener(listener.get());
}

HostedPluginChainManager::HostedPluginChainManager() : alive_(std::make_shared<AliveToken>())
{
    alive_->owner = this;
}

void HostedPluginChainManager::setLatencyChangedCallback(std::function<void()> callback)
{
    const juce::ScopedLock sl(mutex_);
    latencyChanged_ = std::move(callback);
}

void HostedPluginChainManager::notifyLatencyChanged()
{
    // May run on the audio thread (a hosted plugin re-reporting latency from
    // its process call): only invoke the pre-set, real-time-safe callback.
    if (latencyChanged_) latencyChanged_();
}

HostedPluginChainManager::~HostedPluginChainManager()
{
    {
        // A prepare posted by an off-thread prepareToPlay() (CRIT-01) finds
        // the manager gone; one already running finishes first.
        const juce::ScopedLock al(alive_->lock);
        alive_->owner = nullptr;
    }

    std::shared_ptr<Chain> chainToClear;
    std::vector<RetiredChain> retiredToClear;
    {
        const juce::ScopedLock sl(mutex_);
        activeChain_.store(nullptr);
        chainToClear = std::move(activeChainOwner_);
        retiredToClear = std::move(retiredChains_);

        // Instances may outlive this manager (released on the message thread
        // later); they must not call back into it.
        const auto detach = [](const std::shared_ptr<Chain>& chain) {
            if (chain == nullptr) return;
            for (const auto& slot : *chain)
                if (slot != nullptr && slot->instance != nullptr && slot->listener != nullptr)
                    slot->instance->removeListener(slot->listener.get());
        };
        detach(chainToClear);
        for (const auto& retired : retiredToClear) detach(retired.chain);
    }

    if ((chainToClear != nullptr && !chainToClear->empty()) || !retiredToClear.empty()) {
        struct Held {
            std::shared_ptr<Chain> chain;
            std::vector<RetiredChain> retired;
        };
        releaseOnMessageThread(Held{std::move(chainToClear), std::move(retiredToClear)});
    }
}

HostedPluginChainManager::PrepareParams HostedPluginChainManager::prepareParamsLocked() const
{
    PrepareParams params;
    params.sampleRate = sampleRate_.load(std::memory_order_relaxed);
    params.blockSize = blockSize_.load(std::memory_order_relaxed);
    params.channels = preparedChannels_.load(std::memory_order_relaxed);
    params.generation = prepareGeneration_;
    return params;
}

void HostedPluginChainManager::prepareSlotUnlocked(Slot& slot, const PrepareParams& params)
{
    // CRIT-01: never under mutex_, and only on the message thread - a VST3
    // instance's prepareToPlay takes JUCE's MessageManagerLock.
    jassert(juce::MessageManager::getInstanceWithoutCreating() == nullptr
            || juce::MessageManager::getInstanceWithoutCreating()->isThisTheMessageThread());

    // Hosted instances must run at the host's real rate and block size (a
    // restore before the first prepare left them at 44.1k/512, and a larger
    // host block then overran what they were prepared for). The bus layout
    // is configured BEFORE prepareToPlay (audit M3) - a plugin sizes its
    // internal state for the channel count it is prepared with.
    if (slot.instance != nullptr) {
        auto& instance = *slot.instance;
        configureHostedLayout(instance, params.channels);
        instance.setNonRealtime(nonRealtime_.load(std::memory_order_relaxed));
        instance.setRateAndBufferSizeDetails(params.sampleRate, params.blockSize);
        instance.prepareToPlay(params.sampleRate, params.blockSize);
    }
    // Room for the instance's latency, so a plugin reporting more than a
    // second is compensated (and reported) in full (FIX-14). Capped: a
    // plugin reporting an absurd latency gets kMaxCompensatedLatencySeconds.
    const int reported = slot.instance != nullptr ? juce::jmax(0, slot.instance->getLatencySamples()) : 0;
    const int cap = static_cast<int>(std::ceil(params.sampleRate * kMaxCompensatedLatencySeconds));
    slot.dryCompDelay.prepare(params.sampleRate, params.blockSize, params.channels,
                              juce::jmin(cap, juce::jmax(static_cast<int>(std::ceil(params.sampleRate)), reported)));
    slot.wetSmoothed.reset(params.sampleRate, 0.02);
    slot.wetSmoothed.setCurrentAndTargetValue(
        slot.bypassed.load(std::memory_order_relaxed) ? 0.0f : slot.wetMix.load(std::memory_order_relaxed));

    const int needed = slot.instance != nullptr ? channelsNeeded(*slot.instance) : 0;
    if (needed > params.channels)
        slot.wideScratch.setSize(needed, params.blockSize);
    else
        slot.wideScratch.setSize(0, 0);
    if (runsOnMonoSum(needed, params.channels))
        slot.monoScratch.setSize(1, params.blockSize);
    else
        slot.monoScratch.setSize(0, 0);
}

void HostedPluginChainManager::prepareToPlay(double sampleRate, int samplesPerBlock, int preparedChannels,
                                             bool nonRealtime)
{
    {
        // The control lock guards the chain walk against a concurrent
        // add/remove (audit L10); the audio thread never takes it. No hosted
        // instance is called while it is held (CRIT-01).
        const juce::ScopedLock sl(mutex_);
        const double sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        const int bs = juce::jmax(1, samplesPerBlock);
        const int ch = juce::jlimit(1, 2, preparedChannels);
        sampleRate_.store(sr, std::memory_order_release);
        blockSize_.store(bs, std::memory_order_release);
        preparedChannels_.store(ch, std::memory_order_release);
        nonRealtime_.store(nonRealtime, std::memory_order_relaxed);
        partialWetDry_.setSize(ch, bs);
        midi_.ensureSize(kMidiReserveBytes);
        ++prepareGeneration_;
        released_ = false;

        // The host does not process while it prepares, so no callback is
        // running these slots; from here the audio thread skips them until
        // the message thread has prepared them at the new settings.
        for (const auto& slot : *activeChainOwner_)
            if (slot != nullptr && slot->instance != nullptr) slot->needsPrepare.store(true, std::memory_order_release);
    }
    // On the message thread this prepares them before returning (the caller
    // reports latency right after); from an engine thread it is posted.
    prepareOnMessageThread(false);
}

void HostedPluginChainManager::prepareOnMessageThread(bool notifyWhenDone)
{
    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm == nullptr || mm->isThisTheMessageThread()) {
        // No MessageManager means no message thread to deadlock against (and
        // no VST3 instance - they cannot exist without one).
        if (runPendingPrepares() && notifyWhenDone) notifyLatencyChanged();
        return;
    }
    if (preparePosted_.exchange(true)) return; // one queued prepare covers every slot
    const std::weak_ptr<AliveToken> weak = alive_;
    const bool posted = juce::MessageManager::callAsync([weak] {
        const auto token = weak.lock();
        if (token == nullptr) return;
        const juce::ScopedLock al(token->lock);
        if (token->owner != nullptr) token->owner->preparePendingSlots();
    });
    if (!posted) preparePosted_.store(false);
}

void HostedPluginChainManager::preparePendingSlots()
{
    preparePosted_.store(false);
    // A deferred prepare changes what runs (and so the latency): tell the
    // processor, which re-reports it to the host.
    if (runPendingPrepares()) notifyLatencyChanged();
}

bool HostedPluginChainManager::runPendingPrepares()
{
    bool preparedAny = false;
    // Bounded: a host re-preparing from another thread while this runs moves
    // the generation; prepare again at its settings, and leave the rest to the
    // prepare that host call posted.
    for (int attempt = 0; attempt < 4; ++attempt) {
        PrepareParams params;
        std::vector<std::shared_ptr<Slot>> pending;
        {
            const juce::ScopedLock sl(mutex_);
            if (released_) return preparedAny;
            params = prepareParamsLocked();
            for (const auto& slot : *activeChainOwner_)
                if (slot != nullptr && slot->instance != nullptr && slot->needsPrepare.load(std::memory_order_acquire))
                    pending.push_back(slot);
        }
        if (pending.empty()) return preparedAny;

        for (const auto& slot : pending) prepareSlotUnlocked(*slot, params);
        preparedAny = true;

        const juce::ScopedLock sl(mutex_);
        if (params.generation == prepareGeneration_ && !released_)
            for (const auto& slot : pending) slot->needsPrepare.store(false, std::memory_order_release);
    }
    return preparedAny;
}

bool HostedPluginChainManager::hasPendingPrepare() const
{
    const juce::ScopedLock sl(mutex_);
    for (const auto& slot : *activeChainOwner_)
        if (slot != nullptr && slot->instance != nullptr && slot->needsPrepare.load(std::memory_order_acquire))
            return true;
    return false;
}

void HostedPluginChainManager::releaseResources()
{
    std::vector<std::shared_ptr<Slot>> slots;
    {
        const juce::ScopedLock sl(mutex_);
        ++prepareGeneration_; // a prepare still queued must not re-activate them
        released_ = true;
        slots.assign(activeChainOwner_->begin(), activeChainOwner_->end());
    }
    // Outside the lock (CRIT-01): a hosted plugin's release may block.
    for (const auto& slot : slots)
        if (slot != nullptr && slot->instance != nullptr) slot->instance->releaseResources();
    dropSlotRefs(slots);
}

void HostedPluginChainManager::setNonRealtime(bool nonRealtime) noexcept
{
    // Never lock here (AUDIT-004): the VST3 wrapper calls this on the audio
    // thread every block, while the control lock can be held for seconds
    // across a hosted plugin's prepare / state calls. processBlock() pushes
    // the flag to the instances it runs; prepareSlotUnlocked() to new ones.
    nonRealtime_.store(nonRealtime, std::memory_order_relaxed);
}

int HostedPluginChainManager::getPreparedBlockSize() const noexcept
{
    return blockSize_.load(std::memory_order_acquire);
}

double HostedPluginChainManager::getPreparedSampleRate() const noexcept
{
    return sampleRate_.load(std::memory_order_acquire);
}

bool configureHostedLayout(juce::AudioPluginInstance& instance, int channels)
{
    // Some VST3s come up with every bus disabled (0-in/0-out) and would be
    // silently skipped. Enable the main buses only (enabling sidechains
    // would demand more channels than the buffer has) and ask for the
    // session's channel count; keep the plugin's default if it refuses.
    const auto set = channels >= 2 ? juce::AudioChannelSet::stereo() : juce::AudioChannelSet::mono();
    const auto current = instance.getBusesLayout();
    auto layout = current;
    if (layout.inputBuses.size() > 0) layout.inputBuses.getReference(0) = set;
    if (layout.outputBuses.size() > 0) layout.outputBuses.getReference(0) = set;
    auto withoutAux = layout;
    for (int i = 1; i < withoutAux.inputBuses.size(); ++i)
        withoutAux.inputBuses.getReference(i) = juce::AudioChannelSet::disabled();
    for (int i = 1; i < withoutAux.outputBuses.size(); ++i)
        withoutAux.outputBuses.getReference(i) = juce::AudioChannelSet::disabled();
    // Prefer the layout with sidechains off; a plugin that insists on them
    // keeps them and runs through the slot's wide scratch instead.
    for (const auto& candidate : {withoutAux, layout}) {
        if (candidate == current) return false;
        if (instance.checkBusesLayoutSupported(candidate) && instance.setBusesLayout(candidate)) return true;
    }
    return false;
}

int HostedPluginChainManager::processBlock(juce::AudioBuffer<float>& buffer, bool bypassed,
                                           juce::AudioPlayHead* playHead)
{
    int activeLatency = 0;
    // Increment before loading the raw snapshot. Along with the sequentially
    // consistent publication/reap operations, this prevents a reaper from
    // retiring a snapshot while a callback could still observe it.
    audioReaders_.fetch_add(1);
    const auto* chain = bypassed ? nullptr : activeChain_.load();
    const int totalSamples = buffer.getNumSamples();
    if (chain != nullptr && !chain->empty() && totalSamples > 0) {
        // Hosted plugins see the host's transport (audit L9) and offline flag
        // (AUDIT-004: applied here from the snapshot, never under the control
        // lock). Both are plain stores in JUCE's AudioProcessor; only write
        // them when they changed.
        const bool nonRealtime = nonRealtime_.load(std::memory_order_relaxed);
        for (const auto& slot : *chain) {
            if (slot == nullptr || slot->instance == nullptr) continue;
            // CRIT-01: a slot waiting for its message-thread prepare is
            // skipped for this whole callback (one atomic load per slot).
            slot->audioSkip = slot->needsPrepare.load(std::memory_order_acquire);
            if (slot->audioSkip) continue;
            if (slot->instance->getPlayHead() != playHead) slot->instance->setPlayHead(playHead);
            if (slot->instance->isNonRealtime() != nonRealtime) slot->instance->setNonRealtime(nonRealtime);
        }

        const int numChannels = buffer.getNumChannels();
        const int maxBlock = juce::jmax(1, blockSize_.load(std::memory_order_acquire));
        const int mixChans = juce::jmin(numChannels, preparedChannels_.load(std::memory_order_acquire),
                                        partialWetDry_.getNumChannels(), 2);

        // A host block larger than the prepared size is split into sub-blocks
        // of at most blockSize_ (audit M4): hosted instances must never see
        // more samples than they were prepared for. The non-owning view uses
        // AudioBuffer's inline channel table - no allocation for < 32 chans.
        for (int start = 0; start < totalSamples; start += maxBlock) {
            const int numSamples = juce::jmin(maxBlock, totalSamples - start);
            juce::AudioBuffer<float> block(buffer.getArrayOfWritePointers(), numChannels, start, numSamples);
            const bool firstBlock = start == 0;

            for (const auto& slot : *chain) {
                // A bypassed slot still runs (FIX-14): its wet ramps to 0, so
                // it crossfades to the dry signal, which stays delayed by the
                // slot's latency - the audio and the reported latency stay put.
                if (slot == nullptr || slot->instance == nullptr || slot->audioSkip) continue;
                if (!canRunAt(*slot, numChannels, numSamples)) continue;
                if (firstBlock) slot->dryCompDelay.adoptPending(); // FIX-14: a grown line
                const bool slotBypassed = slot->bypassed.load(std::memory_order_relaxed);

                // Each slot starts from an empty MIDI buffer: one plugin's
                // MIDI output must not feed the next (audit L8).
                midi_.clear();

                // (A dry scratch smaller than the sub-block only happens
                // before the first prepare; run fully wet then, or not at
                // all when bypassed - there is no dry line to fade to.)
                if (numSamples > partialWetDry_.getNumSamples() || mixChans <= 0) {
                    if (!slotBypassed && runInstance(*slot, block, midi_) && firstBlock)
                        activeLatency += audioCompensatedLatency(*slot);
                    continue;
                }

                for (int c = 0; c < mixChans; ++c)
                    partialWetDry_.copyFrom(c, 0, block, c, 0, numSamples);

                if (!runInstance(*slot, block, midi_)) continue;

                // The dry side is ALWAYS fed and delayed by the slot latency
                // (AUDIT-061): skipping it near 0 % / 100 % wet replayed stale
                // history when the control moved back, and made the reported
                // latency jump mid-drag.
                const int slotLatency = audioCompensatedLatency(*slot);
                for (int c = 0; c < mixChans; ++c)
                    slot->dryCompDelay.process(c, partialWetDry_.getWritePointer(c), numSamples, slotLatency);

                // Per-sample smoothed wet: a moving control no longer steps
                // once per block (zipper), and bypass fades rather than
                // switching (FIX-14).
                auto& wet = slot->wetSmoothed;
                wet.setTargetValue(slotBypassed ? 0.0f : slot->wetMix.load(std::memory_order_relaxed));
                if (wet.isSmoothing() || wet.getCurrentValue() < 1.0f) {
                    float* out[2] = {block.getWritePointer(0), mixChans > 1 ? block.getWritePointer(1) : nullptr};
                    const float* dryIn[2] = {partialWetDry_.getReadPointer(0),
                                             mixChans > 1 ? partialWetDry_.getReadPointer(1) : nullptr};
                    for (int i = 0; i < numSamples; ++i) {
                        const float w = wet.getNextValue();
                        for (int c = 0; c < mixChans; ++c) out[c][i] = dryIn[c][i] + w * (out[c][i] - dryIn[c][i]);
                    }
                }
                if (firstBlock) activeLatency += slotLatency;
            }
        }
    }

    // Any snapshot retired before this increment can no longer be executing
    // on the audio thread.
    audioReaders_.fetch_sub(1);
    epoch_.fetch_add(1, std::memory_order_release);
    return activeLatency;
}

void HostedPluginChainManager::pruneCompletedRetirements(uint64_t completedEpoch)
{
    if (audioReaders_.load() != 0) return;

    retiredChains_.erase(
        std::remove_if(retiredChains_.begin(), retiredChains_.end(),
                       [completedEpoch](const RetiredChain& retired) {
                           return completedEpoch >= retired.releaseAfterEpoch;
                       }),
        retiredChains_.end());
}

void HostedPluginChainManager::publishReplacement(std::shared_ptr<Chain> replacement, uint64_t completedEpoch)
{
    retiredChains_.push_back({std::move(activeChainOwner_), completedEpoch + 1, reaperTick_});
    activeChainOwner_ = std::move(replacement);
    activeChain_.store(activeChainOwner_.get());
}

void HostedPluginChainManager::appendSlot(std::shared_ptr<Slot> slot)
{
    const juce::ScopedLock sl(mutex_);
    const auto completedEpoch = epoch_.load(std::memory_order_acquire);
    pruneCompletedRetirements(completedEpoch);
    auto replacement = std::make_shared<Chain>(*activeChainOwner_);
    replacement->push_back(std::move(slot));
    publishReplacement(std::move(replacement), completedEpoch);
}

void HostedPluginChainManager::addPluginInstance(std::unique_ptr<juce::AudioPluginInstance> instance,
                                                 const juce::String& name, const juce::String& filePath,
                                                 bool bypassed, float wetMix,
                                                 const juce::MemoryBlock* pluginState)
{
    if (instance == nullptr) return;

    auto slot = std::make_shared<Slot>();
    slot->name = name;
    slot->filePath = filePath;
    slot->instance = std::move(instance);
    slot->bypassed.store(bypassed, std::memory_order_relaxed);
    slot->wetMix.store(sanitizeWetMix(wetMix), std::memory_order_relaxed);
    {
        const juce::ScopedLock sl(mutex_);
        slot->id = nextSlotId_++;
    }

    // Always prepared here, at the CURRENT prepared rate/block size: an
    // async load was created with the values captured at request time, and
    // prepareToPlay() only re-prepares slots already in the chain (audit M7).
    // Outside the control lock (CRIT-01); a host prepare that lands meanwhile
    // is caught by the generation check when publishing.
    const auto generation = readyNewSlot(*slot, pluginState);

    bool stale = false;
    {
        const juce::ScopedLock sl(mutex_);
        stale = generation != prepareGeneration_;
        // Flagged before it is published, so the audio thread never runs it
        // at the settings it was prepared for when they are no longer current.
        if (stale) slot->needsPrepare.store(true, std::memory_order_release);
        appendSlot(std::move(slot));
    }
    if (stale) prepareOnMessageThread(true);
}

uint64_t HostedPluginChainManager::readyNewSlot(Slot& slot, const juce::MemoryBlock* pluginState)
{
    PrepareParams params;
    {
        const juce::ScopedLock sl(mutex_);
        params = prepareParamsLocked();
    }
    prepareSlotUnlocked(slot, params);
    slot.listener = std::make_unique<InstanceListener>(*this, slot);
    slot.instance->addListener(slot.listener.get());

    // A hosted plugin owns its opaque state contract. It must be restored only
    // after prepareToPlay(), and only from the message/control thread.
    if (pluginState != nullptr && pluginState->getSize() != 0)
        slot.instance->setStateInformation(pluginState->getData(), static_cast<int>(pluginState->getSize()));

    // Audit L-1: seed the message-thread state cache right after load/restore
    // so an off-thread getStateInformation() always has a valid snapshot.
    readState(slot);
    return params.generation;
}

void HostedPluginChainManager::readState(Slot& slot)
{
    // Counted before the read: an edit made while it runs asks for another.
    const auto edits = slot.stateEdits.load();
    juce::MemoryBlock state;
    if (slot.listener != nullptr) slot.listener->setReading(true);
    slot.instance->getStateInformation(state);
    if (slot.listener != nullptr) slot.listener->setReading(false);
    {
        const juce::SpinLock::ScopedLockType stateLock(slot.cachedStateLock);
        slot.cachedState.swapWith(state);
    }
    slot.cachedEdits.store(edits);
    slot.editedSinceRead = false;
    slot.lastStateReadMs = juce::Time::getMillisecondCounter();
}

void HostedPluginChainManager::refreshEditedState()
{
    if (nonRealtime_.load(std::memory_order_relaxed)) return; // a bounce: nothing is edited by hand
    std::vector<std::shared_ptr<Slot>> slots;
    {
        const juce::ScopedLock sl(mutex_);
        for (const auto& slot : *activeChainOwner_)
            if (slot != nullptr && slot->instance != nullptr) slots.push_back(slot);
    }
    bool hasRead = false;
    for (const auto& slot : slots) {
        const bool paused = slot->stateEdits.load() == slot->editsAtLastTick;
        if (!paused) slot->editedSinceRead = true;
        // Not every plugin reports what its own window changes: with the
        // window open it counts as being edited, until one read after it closes.
        const bool editorOpen = slot->instance->getActiveEditor() != nullptr;
        if (editorOpen || slot->editorWasOpen) slot->stateEdits.fetch_add(1);
        slot->editorWasOpen = editorOpen;
        slot->editsAtLastTick = slot->stateEdits.load();

        if (hasRead || !slot->hasUnsavedEdits()) continue;
        const bool ready = paused && (slot->editedSinceRead || !editorOpen);
        if (!ready && juce::Time::getMillisecondCounter() - slot->lastStateReadMs < kBusyStateReadMs) continue;
        readState(*slot);
        hasRead = true;
    }
}

void HostedPluginChainManager::addPlaceholder(const PersistedSlot& saved)
{
    addPlaceholderSlot(saved, PlaceholderReason::Missing);
}

uint64_t HostedPluginChainManager::addPlaceholderSlot(const PersistedSlot& saved, PlaceholderReason reason,
                                                      const juce::String& detail)
{
    auto slot = std::make_shared<Slot>();
    slot->name = saved.name.isNotEmpty() ? saved.name : juce::File(saved.filePath).getFileNameWithoutExtension();
    slot->filePath = saved.filePath;
    slot->placeholderState = saved.pluginState;
    slot->placeholderReason = reason;
    slot->placeholderDetail = detail;
    slot->bypassed.store(saved.bypassed, std::memory_order_relaxed);
    slot->wetMix.store(sanitizeWetMix(saved.wetMix), std::memory_order_relaxed);

    const juce::ScopedLock sl(mutex_);
    const auto id = nextSlotId_++;
    slot->id = id;
    appendSlot(std::move(slot));
    return id;
}

std::shared_ptr<HostedPluginChainManager::Slot> HostedPluginChainManager::findSlotLocked(uint64_t slotId) const
{
    for (const auto& slot : *activeChainOwner_)
        if (slot != nullptr && slot->id == slotId) return slot;
    return nullptr;
}

std::optional<HostedPluginChainManager::PlaceholderLoadRequest>
HostedPluginChainManager::confirmPlaceholder(int slotIndex)
{
    const juce::ScopedLock sl(mutex_);
    if (slotIndex < 0 || slotIndex >= static_cast<int>(activeChainOwner_->size())) return std::nullopt;
    const auto& slot = (*activeChainOwner_)[static_cast<size_t>(slotIndex)];
    if (slot == nullptr || !slot->isPlaceholder() || slot->placeholderLoadRequested) return std::nullopt;
    // MED-08: the restore already has this one queued.
    if (slot->placeholderReason == PlaceholderReason::Loading) return std::nullopt;
    slot->placeholderLoadRequested = true;

    PlaceholderLoadRequest request;
    request.slotId = slot->id;
    request.reason = slot->placeholderReason;
    request.saved.name = slot->name;
    request.saved.filePath = slot->filePath;
    request.saved.bypassed = slot->bypassed.load(std::memory_order_relaxed);
    request.saved.wetMix = slot->wetMix.load(std::memory_order_relaxed);
    request.saved.pluginState = slot->placeholderState;
    return request;
}

bool HostedPluginChainManager::setPlaceholderReason(uint64_t slotId, PlaceholderReason reason,
                                                    const juce::String& detail)
{
    const juce::ScopedLock sl(mutex_);
    const auto slot = findSlotLocked(slotId);
    if (slot == nullptr || !slot->isPlaceholder()) return false;
    slot->placeholderReason = reason;
    slot->placeholderDetail = detail;
    slot->placeholderLoadRequested = false;
    return true;
}

std::optional<HostedPluginChainManager::PlaceholderReason>
HostedPluginChainManager::getPlaceholderReason(uint64_t slotId) const
{
    const juce::ScopedLock sl(mutex_);
    const auto slot = findSlotLocked(slotId);
    if (slot == nullptr || !slot->isPlaceholder()) return std::nullopt;
    return slot->placeholderReason;
}

bool HostedPluginChainManager::replacePlaceholder(uint64_t slotId, std::unique_ptr<juce::AudioPluginInstance> instance,
                                                  const juce::String& name)
{
    if (instance == nullptr) return false;

    auto slot = std::make_shared<Slot>();
    juce::MemoryBlock savedState;
    {
        const juce::ScopedLock sl(mutex_);
        const auto placeholder = findSlotLocked(slotId);
        if (placeholder == nullptr || !placeholder->isPlaceholder()) return false; // instance released here
        slot->id = placeholder->id;
        slot->name = name.isNotEmpty() ? name : placeholder->name;
        slot->filePath = placeholder->filePath;
        slot->bypassed.store(placeholder->bypassed.load(std::memory_order_relaxed), std::memory_order_relaxed);
        slot->wetMix.store(placeholder->wetMix.load(std::memory_order_relaxed), std::memory_order_relaxed);
        savedState = placeholder->placeholderState;
    }
    slot->instance = std::move(instance);

    // Layout, prepare, then the saved state - outside the lock (CRIT-01).
    const auto generation = readyNewSlot(*slot, &savedState);

    bool published = false;
    bool stale = false;
    {
        const juce::ScopedLock sl(mutex_);
        const auto completedEpoch = epoch_.load(std::memory_order_acquire);
        for (size_t i = 0; i < activeChainOwner_->size(); ++i) {
            const auto& current = (*activeChainOwner_)[i];
            if (current == nullptr || current->id != slotId || !current->isPlaceholder()) continue;
            stale = generation != prepareGeneration_;
            if (stale) slot->needsPrepare.store(true, std::memory_order_release);
            pruneCompletedRetirements(completedEpoch);
            auto replacement = std::make_shared<Chain>(*activeChainOwner_);
            (*replacement)[i] = slot;
            publishReplacement(std::move(replacement), completedEpoch);
            published = true;
            break;
        }
    }
    if (!published) {
        // Removed (or filled) while the instance was being prepared.
        releaseOnMessageThread(std::move(slot));
        return false;
    }
    if (stale) prepareOnMessageThread(true);
    return true;
}

void HostedPluginChainManager::removePlugin(int slotIndex)
{
    std::shared_ptr<Slot> slotToDelete;
    {
        const juce::ScopedLock sl(mutex_);
        const auto completedEpoch = epoch_.load(std::memory_order_acquire);
        pruneCompletedRetirements(completedEpoch);
        if (slotIndex >= 0 && slotIndex < static_cast<int>(activeChainOwner_->size())) {
            auto replacement = std::make_shared<Chain>(*activeChainOwner_);
            slotToDelete = (*replacement)[static_cast<size_t>(slotIndex)];
            replacement->erase(replacement->begin() + slotIndex);
            publishReplacement(std::move(replacement), completedEpoch);
        }
    }

    if (slotToDelete != nullptr) releaseOnMessageThread(std::move(slotToDelete));
}

bool HostedPluginChainManager::moveSlot(int fromIndex, int toIndex)
{
    const juce::ScopedLock sl(mutex_);
    const int size = static_cast<int>(activeChainOwner_->size());
    if (fromIndex < 0 || fromIndex >= size || toIndex < 0 || toIndex >= size || fromIndex == toIndex) return false;
    const auto completedEpoch = epoch_.load(std::memory_order_acquire);
    pruneCompletedRetirements(completedEpoch);
    auto replacement = std::make_shared<Chain>(*activeChainOwner_);
    auto moved = (*replacement)[static_cast<size_t>(fromIndex)];
    replacement->erase(replacement->begin() + fromIndex);
    replacement->insert(replacement->begin() + toIndex, std::move(moved));
    publishReplacement(std::move(replacement), completedEpoch);
    return true;
}

std::shared_ptr<juce::AudioPluginInstance> HostedPluginChainManager::getInstanceForSlotId(uint64_t slotId) const
{
    const juce::ScopedLock sl(mutex_);
    for (const auto& slot : *activeChainOwner_)
        if (slot != nullptr && slot->id == slotId) return slot->instance;
    return nullptr;
}

void HostedPluginChainManager::clear()
{
    std::shared_ptr<Chain> chainToClear;
    {
        const juce::ScopedLock sl(mutex_);
        // Nothing to retire: every state restore calls clear(), and retiring
        // an empty snapshot each time piled past kMaxRetiredChains when a host
        // restored state repeatedly without processing audio (pluginval's
        // state-restoration test; caught by PluginvalStateRestorationTest in Debug).
        if (activeChainOwner_->empty()) return;
        const auto completedEpoch = epoch_.load(std::memory_order_acquire);
        chainToClear = std::move(activeChainOwner_);
        activeChainOwner_ = std::make_shared<Chain>();
        activeChain_.store(activeChainOwner_.get());
        retiredChains_.push_back({chainToClear, completedEpoch + 1, reaperTick_});
    }

    if (chainToClear != nullptr && !chainToClear->empty()) releaseOnMessageThread(std::move(chainToClear));
}

std::vector<uint64_t> HostedPluginChainManager::resetToPlaceholders(const std::vector<PersistedSlot>& saved,
                                                                    PlaceholderReason reason,
                                                                    const juce::String& detail)
{
    // Built (allocated) before the lock; published as ONE snapshot, so a
    // save on another thread never sees half of the restored chain and the
    // retirement list grows by one entry, not one per slot.
    auto replacement = std::make_shared<Chain>();
    replacement->reserve(saved.size());
    for (const auto& entry : saved) {
        auto slot = std::make_shared<Slot>();
        slot->name = entry.name.isNotEmpty() ? entry.name : juce::File(entry.filePath).getFileNameWithoutExtension();
        slot->filePath = entry.filePath;
        slot->placeholderState = entry.pluginState;
        slot->placeholderReason = reason;
        slot->placeholderDetail = detail;
        slot->bypassed.store(entry.bypassed, std::memory_order_relaxed);
        slot->wetMix.store(sanitizeWetMix(entry.wetMix), std::memory_order_relaxed);
        replacement->push_back(std::move(slot));
    }

    std::vector<uint64_t> ids;
    ids.reserve(saved.size());
    std::shared_ptr<Chain> previous;
    {
        const juce::ScopedLock sl(mutex_);
        for (auto& slot : *replacement) {
            slot->id = nextSlotId_++;
            ids.push_back(slot->id);
        }
        const auto completedEpoch = epoch_.load(std::memory_order_acquire);
        if (activeChainOwner_->empty() && replacement->empty()) return ids;
        if (activeChainOwner_->empty()) {
            // Nothing to retire (see clear()).
            activeChainOwner_ = std::move(replacement);
            activeChain_.store(activeChainOwner_.get());
        } else {
            pruneCompletedRetirements(completedEpoch);
            previous = activeChainOwner_;
            publishReplacement(std::move(replacement), completedEpoch);
        }
    }
    if (previous != nullptr) releaseOnMessageThread(std::move(previous));
    return ids;
}

void HostedPluginChainManager::setBypass(int slotIndex, bool bypassed)
{
    const juce::ScopedLock sl(mutex_);
    if (slotIndex >= 0 && slotIndex < static_cast<int>(activeChainOwner_->size())
        && (*activeChainOwner_)[static_cast<size_t>(slotIndex)] != nullptr)
        (*activeChainOwner_)[static_cast<size_t>(slotIndex)]->bypassed.store(bypassed, std::memory_order_relaxed);
}

void HostedPluginChainManager::setWetMix(int slotIndex, float wetMix)
{
    if (!std::isfinite(wetMix)) return; // a NaN control value is not a request
    const juce::ScopedLock sl(mutex_);
    if (slotIndex >= 0 && slotIndex < static_cast<int>(activeChainOwner_->size())
        && (*activeChainOwner_)[static_cast<size_t>(slotIndex)] != nullptr)
        (*activeChainOwner_)[static_cast<size_t>(slotIndex)]->wetMix.store(sanitizeWetMix(wetMix),
                                                                           std::memory_order_relaxed);
}

int HostedPluginChainManager::getNumPlugins() const noexcept
{
    const juce::ScopedLock sl(mutex_);
    return static_cast<int>(activeChainOwner_->size());
}

void HostedPluginChainManager::reserveDryLines()
{
    const juce::ScopedLock sl(mutex_);
    if (activeChainOwner_ == nullptr) return;
    const int cap = static_cast<int>(std::ceil(sampleRate_.load(std::memory_order_acquire) * kMaxCompensatedLatencySeconds));
    for (const auto& slot : *activeChainOwner_)
        if (slot != nullptr && slot->instance != nullptr && !slot->needsPrepare.load(std::memory_order_acquire))
            slot->dryCompDelay.reserve(juce::jmin(cap, juce::jmax(0, slot->instance->getLatencySamples())));
}

int HostedPluginChainManager::getActiveLatency() const noexcept
{
    const juce::ScopedLock sl(mutex_);
    int totalLatency = 0;
    for (const auto& slot : *activeChainOwner_) {
        // A slot waiting for its message-thread prepare runs dry (CRIT-01).
        if (slot != nullptr && !slot->needsPrepare.load(std::memory_order_acquire)
            && canRunAt(*slot, preparedChannels_.load(std::memory_order_acquire), blockSize_.load(std::memory_order_acquire)))
            totalLatency += compensatedLatency(*slot);
    }
    return totalLatency;
}

double HostedPluginChainManager::getTailLengthSeconds() const
{
    // VST3's kInfiniteTail arrives as UINT32_MAX samples (hours); anything
    // this long is treated as "infinite".
    constexpr double kInfiniteThresholdSeconds = 600.0;
    const juce::ScopedLock sl(mutex_);
    double tail = 0.0;
    for (const auto& slot : *activeChainOwner_) {
        if (slot == nullptr || slot->bypassed.load(std::memory_order_relaxed)
            || slot->needsPrepare.load(std::memory_order_acquire)
            || !canRunAt(*slot, preparedChannels_.load(std::memory_order_acquire), blockSize_.load(std::memory_order_acquire)))
            continue;
        const double slotTail = slot->instance->getTailLengthSeconds();
        if (!std::isfinite(slotTail) || slotTail > kInfiniteThresholdSeconds) return kInfiniteTailFallbackSeconds;
        tail = juce::jmax(tail, slotTail);
    }
    return tail;
}

std::vector<HostedPluginChainManager::PersistedSlot> HostedPluginChainManager::captureState() const
{
    // Hosts call getStateInformation from worker threads too. A VST3
    // instance's getStateInformation takes JUCE's MessageManagerLock, so the
    // hosted state calls run OUTSIDE the control lock (CRIT-01): holding it
    // there deadlocked against the message thread's reaper waiting for it.
    std::vector<std::shared_ptr<Slot>> slots;
    {
        const juce::ScopedLock sl(mutex_);
        slots.assign(activeChainOwner_->begin(), activeChainOwner_->end());
    }

    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    const bool canQueryLive = (mm == nullptr || mm->currentThreadHasLockedMessageManager());
    if (!canQueryLive) {
        // Audit L-1: never a hosted state call on this thread. The message
        // thread reads what was edited since it last did.
        struct Request {
            std::vector<std::shared_ptr<Slot>> slots;
            juce::WaitableEvent done;
        };
        const auto request = std::make_shared<Request>();
        for (const auto& slot : slots)
            if (slot != nullptr && slot->instance != nullptr && slot->hasUnsavedEdits()) request->slots.push_back(slot);
        if (!request->slots.empty() && juce::MessageManager::callAsync([request] {
                for (const auto& slot : request->slots)
                    if (slot->hasUnsavedEdits()) readState(*slot);
                request->slots.clear();
                request->done.signal();
            }))
            request->done.wait(kSaveWaitMs);
    }

    std::vector<PersistedSlot> result;
    result.reserve(slots.size());
    for (const auto& slot : slots) {
        if (slot == nullptr) continue;

        PersistedSlot persisted;
        persisted.name = slot->name;
        persisted.filePath = slot->filePath;
        persisted.bypassed = slot->bypassed.load(std::memory_order_relaxed);
        persisted.wetMix = slot->wetMix.load(std::memory_order_relaxed);
        // A placeholder keeps the state it was saved with (audit M5): saving
        // on a machine that lacks the plugin must not drop it from the project.
        if (slot->instance != nullptr) {
            if (canQueryLive) readState(*slot);
            const juce::SpinLock::ScopedLockType stateLock(slot->cachedStateLock);
            persisted.pluginState = slot->cachedState;
        } else {
            persisted.pluginState = slot->placeholderState;
        }
        result.push_back(std::move(persisted));
    }
    // Our references may be the last ones to a slot removed meanwhile; hosted
    // instances die on the message thread.
    dropSlotRefs(slots);
    return result;
}

std::vector<HostedPluginChainManager::SlotInfo> HostedPluginChainManager::getSlotInfo() const
{
    std::vector<SlotInfo> result;
    const juce::ScopedLock sl(mutex_);
    result.reserve(activeChainOwner_->size());
    // One entry per chain element (null slots included) so a row index always
    // matches the slotIndex removePlugin()/setBypass()/setWetMix() take.
    for (const auto& slot : *activeChainOwner_) {
        SlotInfo info;
        if (slot != nullptr) {
            info.id = slot->id;
            info.name = slot->name;
            info.filePath = slot->filePath;
            info.bypassed = slot->bypassed.load(std::memory_order_relaxed);
            info.wetMix = slot->wetMix.load(std::memory_order_relaxed);
            info.missing = slot->isPlaceholder();
            if (info.missing) {
                info.quarantined = slot->placeholderReason == PlaceholderReason::Quarantined;
                info.needsConfirmation = slot->placeholderReason == PlaceholderReason::NeedsConfirmation;
                info.loading = slot->placeholderReason == PlaceholderReason::Loading;
                info.loadRequested = slot->placeholderLoadRequested;
                info.placeholderDetail = slot->placeholderDetail;
            } else {
                info.preparing = slot->needsPrepare.load(std::memory_order_acquire);
            }
            if (slot->instance != nullptr) info.latencySamples = slot->instance->getLatencySamples();
        }
        result.push_back(std::move(info));
    }
    return result;
}

size_t HostedPluginChainManager::getNumRetiredChains() const
{
    const juce::ScopedLock sl(mutex_);
    return retiredChains_.size();
}

void HostedPluginChainManager::reap()
{
    std::vector<RetiredChain> toFree;
    {
        const juce::ScopedLock sl(mutex_);
        // Dry lines the audio thread replaced with bigger ones (FIX-14).
        if (activeChainOwner_ != nullptr)
            for (const auto& slot : *activeChainOwner_)
                if (slot != nullptr) slot->dryCompDelay.reapRetired();
        const auto epochNow = epoch_.load(std::memory_order_acquire);
        const bool noAudioReader = audioReaders_.load() == 0;
        const bool quiescent = (epochNow == reaperLastSeenEpoch_);
        const uint32_t tickNow = reaperTick_;
        auto releasable = [epochNow, noAudioReader, quiescent, tickNow](const RetiredChain& retired) {
            return noAudioReader
                   && (epochNow >= retired.releaseAfterEpoch || (quiescent && retired.retiredAtTick < tickNow));
        };
        auto it = std::stable_partition(retiredChains_.begin(), retiredChains_.end(),
                                        [&releasable](const RetiredChain& retired) { return !releasable(retired); });
        toFree.assign(std::make_move_iterator(it), std::make_move_iterator(retiredChains_.end()));
        retiredChains_.erase(it, retiredChains_.end());
        reaperLastSeenEpoch_ = epochNow;
        ++reaperTick_;
        jassert(retiredChains_.size() <= kMaxRetiredChains);
    }
    toFree.clear();
    refreshEditedState();
}

} // namespace khensu
