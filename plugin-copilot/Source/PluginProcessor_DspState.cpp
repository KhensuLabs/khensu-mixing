// plugin-copilot/Source/PluginProcessor_DspState.cpp
#include "PluginProcessorInternal.h"

namespace khensu {
using namespace processor_detail;

void KhensuCopilotProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    const int channels = juce::jlimit(1, 2, getTotalNumOutputChannels());
    const int maxBlock = juce::jmax(1, samplesPerBlock);
    currentSampleRate_.store(sampleRate, std::memory_order_release);
    preparedChannels_.store(channels, std::memory_order_release);
    preparedBlockSize_.store(maxBlock, std::memory_order_release);
    realtimeTelemetry_.prepareToPlay(sampleRate, channels);
    // LOW-04: a prepare adopts the current oversampling choice, also one held
    // back during an offline render.
    if (pSatOversampling_ != nullptr)
        satOversamplingForDsp_.store(pSatOversampling_->load(std::memory_order_relaxed), std::memory_order_relaxed);
    correctiveDsp_.prepareToPlay(sampleRate, samplesPerBlock, channels);
    chainWasSkipped_ = false;

    outputStage_.prepareToPlay(sampleRate, samplesPerBlock, channels);
    outputStage_.snapBypass(pBypass_->load(std::memory_order_relaxed) > 0.5f);

    // Re-prepares every hosted instance at the host's real rate/block size,
    // then reports lookahead + hosted latency (setting only the lookahead
    // here dropped the hosted latency until the next chain edit).
    hostedPlugins_.prepareToPlay(sampleRate, samplesPerBlock, channels, isNonRealtime());
    mixHubTap_.prepare(sampleRate);
    // ENH-10: monitoring solo, the reference player and the track's loudness.
    monitorSolo_.prepare(sampleRate, samplesPerBlock);
    referencePlayer_.prepare(sampleRate);
    trackStats_.prepare(sampleRate);
    {
        // A reference resampled for another rate is decoded again for this
        // one - always from the message thread (MED-04): a host that prepares
        // on another thread used to get no re-decode at all, leaving the
        // reference silently unplayable until it was loaded again.
        const auto path = getReferencePath();
        const double rate = referencePreparedRate_.load(std::memory_order_acquire);
        if (path.isNotEmpty() && rate > 0.0 && std::abs(rate - sampleRate) > 0.5) {
            const auto weakProcessor = weakThis_; // copy; created on the message thread
            juce::MessageManager::callAsync([weakProcessor, path] {
                auto* processor = weakProcessor.get();
                if (processor == nullptr || processor->getReferencePath() != path) return;
                const double loadedRate = processor->referencePreparedRate_.load(std::memory_order_acquire);
                const double hostRate = processor->currentSampleRate_.load(std::memory_order_acquire);
                // Already at this rate, or cleared. (A decode still in flight
                // at the old rate is superseded: loadReferenceAsync bumps the
                // generation, so its result is dropped.)
                if (loadedRate <= 0.0 || std::abs(loadedRate - hostRate) <= 0.5) return;
                processor->loadReferenceAsync(juce::File(path));
            });
        }
    }
    updateLatency();
#if JucePlugin_Enable_ARA
    prepareToPlayForARA(sampleRate, samplesPerBlock, getMainBusNumOutputChannels(), getProcessingPrecision());
#endif
    liveAnalyzer_->start(); // CE-DAW-3 worker; idle until the host plays

    preparedOnce_.store(true, std::memory_order_release);
}

void KhensuCopilotProcessor::releaseResources()
{
    hostedPlugins_.releaseResources();
#if JucePlugin_Enable_ARA
    releaseResourcesForARA();
#endif
}

void KhensuCopilotProcessor::setNonRealtime(bool isNonRealtime) noexcept
{
    // The JUCE VST3 wrapper calls this from the audio callback on EVERY
    // process call, so it must never lock (AUDIT-004). Early-out when the
    // flag is unchanged; the hosted chain only records it atomically and
    // applies it to its instances from processBlock (audit L9).
    if (nonRealtimeFlag_.exchange(isNonRealtime, std::memory_order_relaxed) == isNonRealtime &&
        AudioProcessor::isNonRealtime() == isNonRealtime)
        return;
    AudioProcessor::setNonRealtime(isNonRealtime);
    hostedPlugins_.setNonRealtime(isNonRealtime);
}

void KhensuCopilotProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midi*/)
{
    processBlockInternal(buffer, pBypass_->load(std::memory_order_relaxed) > 0.5f, false);
}

void KhensuCopilotProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midi*/)
{
    // Host bypass. JUCE's default passes audio through with ZERO delay while
    // the plugin reports lookahead + hosted latency, so bypassed audio came
    // out early. Run the latency-aligned bypass path instead - and leave the
    // monitoring (reference listening, solo) out of it, so a bypass is
    // transparent (MED-15).
    processBlockInternal(buffer, true, true);
}

juce::AudioProcessorParameter* KhensuCopilotProcessor::getBypassParameter() const
{
    // Hosts map their bypass button onto our own "bypass" parameter, instead
    // of the VST3 wrapper adding a second, unrelated bypass.
    return apvts_.getParameter(ParamIDs::bypass);
}

void KhensuCopilotProcessor::processBlockInternal(juce::AudioBuffer<float>& buffer, bool globalBypass,
                                                  bool hostBypassed)
{
    // THREAD_CONTEXT(AudioThread) - atomic writes; corrective DSP owns its
    // parameter smoothing and coefficient-update contract.
    juce::ScopedNoDenormals noDenormals;
    const int nSamples = buffer.getNumSamples();
    if (nSamples <= 0) return;

    // MED-02: a NaN/Inf from upstream becomes silence BEFORE anything sees
    // it. Contained only after the hosted chain (as before), it reached the
    // third-party plugins first, and a stateful one (an IIR, a reverb) kept
    // emitting NaN - every later block was then cleared, muting the track
    // for good. It also kept NaN out of a capture's WAV.
    if (!isBlockFinite(buffer)) {
        buffer.clear();
        nonFiniteInputBlocks_.fetch_add(1, std::memory_order_relaxed);
    }

    const auto transport = realtimeTelemetry_.captureHostTransport(*this);

#if JucePlugin_Enable_ARA
    // ARA (CE-DAW-1): the playback renderer REPLACES the buffer with the
    // rendered playback regions (silence where none plays) - it no longer
    // passes the host's audio through; the Copilot chain below then runs on
    // that audio as usual (ara/KhensuAraDocumentController.*).
    processBlockForARA(buffer, isRealtime(), getPlayHead());
#endif

    // FEAT-7: a capture records the track's audio before any processing -
    // after the ARA renderer, so an ARA instance captures its regions, not
    // the host input the renderer replaced.
    capture_.process(buffer, transport.playing);

    // A host block larger than prepareToPlay advertised is split ONCE here
    // into prepared-size chunks (AUDIT-027): every stage then runs on every
    // sample, instead of corrective DSP and the A/B / bypass alignment each
    // silently skipping the oversized block (a level jump and a misaligned
    // bypass). The non-owning views use AudioBuffer's inline channel table.
    const int preparedBlock = preparedBlockSize_.load(std::memory_order_acquire);
    const int maxBlock = preparedBlock > 0 ? preparedBlock : nSamples;
    if (nSamples <= maxBlock) {
        processChunk(buffer, globalBypass, transport, hostBypassed);
        return;
    }
    const double sr = juce::jmax(1.0, currentSampleRate_.load(std::memory_order_acquire));
    for (int start = 0; start < nSamples; start += maxBlock) {
        juce::AudioBuffer<float> chunk(buffer.getArrayOfWritePointers(), buffer.getNumChannels(), start,
                                       juce::jmin(maxBlock, nSamples - start));
        auto chunkTransport = transport;
        chunkTransport.timeSec += static_cast<double>(start) / sr;
        processChunk(chunk, globalBypass, chunkTransport, hostBypassed, start > 0);
    }
}

void KhensuCopilotProcessor::processChunk(juce::AudioBuffer<float>& buffer, bool globalBypass,
                                          const CopilotRealtimeTelemetry::HostTransport& transport, bool hostBypassed,
                                          bool accumulatePeak)
{
    const int nSamples = buffer.getNumSamples();
    const bool offline = isNonRealtime();
    // The fix writer follows the host's position for this exact block, rather
    // than sampling the playhead on a 30 Hz message-thread timer. UI arm/cancel
    // may briefly own the lock; skip this block instead of ever waiting here.
    if (transport.timeValid && !offline && fixWriterLock_.tryEnter()) {
        fixWriter_.tick(transport.timeSec, transport.playing, gestureMailbox_);
        fixWriterLock_.exit();
    }
    // LOW-04: follow the oversampling choice only while rendering in real
    // time; an offline render keeps the one it started with.
    if (!offline && pSatOversampling_ != nullptr)
        satOversamplingForDsp_.store(pSatOversampling_->load(std::memory_order_relaxed), std::memory_order_relaxed);
    // Offline renders always output the processed side (PLG-12).
    const int abMode = getEffectiveAbMode();
    outputStage_.captureDry(buffer, abMode);

    // Bypass crossfades (AUDIT-086): the chain keeps running until the fade
    // to the aligned dry signal has finished.
    const bool skipChain = !outputStage_.needsProcessedPath(globalBypass);
    // LOW-02: the chain neither ran nor reset while the bypass was settled,
    // so its compressor / dynamic-EQ / de-esser envelopes and filter states
    // still describe the audio from before. Start it clean when it fades back
    // in (reset() is allocation-free).
    if (!skipChain && chainWasSkipped_) correctiveDsp_.reset();
    chainWasSkipped_ = skipChain;

    correctiveDsp_.process(buffer, skipChain, nSamples);
    // State v6: the saturation's oversampling delays the corrective chain;
    // a new choice is reported to the host from the message thread (a flag
    // here, never a posted message - MED-01).
    const int chainLatency = correctiveDsp_.activeLatencySamples();
    const int reportedChainLatency = reportedChainLatency_.load(std::memory_order_relaxed);
    if (correctiveDsp_.pendingLatencySamples() != reportedChainLatency) requestAsyncWork();
    // LOW-04: the oversampling-switch gate also holds the output stage's
    // aligned dry line (A/B Original / blend / Delta) in step with the muted
    // processed side. Never in an offline render (which keeps its
    // oversampling choice, so no switch runs and nothing may be muted), and
    // not while the chain is skipped (its gate does not advance then).
    outputStage_.setOversamplingGate(offline || skipChain ? 1.0f : correctiveDsp_.oversamplingGateGain());

    // ---- Hosted third-party plugin chain -------------------------------------
    // The manager owns snapshot publication, partial-wet compensation, and
    // retirement. Return the latency of the path that actually ran for A/B.
    // Audit M-5: pass audio through while a state restore is waiting for the
    // message thread to replace the stale pre-restore hosted chain.
    const int activeHostedLatency = hostedRestoreSwapping_.load(std::memory_order_acquire)
                                        ? 0
                                        : hostedPlugins_.processBlock(buffer, skipChain, getPlayHead());

    // NaN/Inf containment (AUDIT-025): a misbehaving hosted plugin (the
    // input was already made finite, MED-02) would otherwise reach the host
    // and leave the recursive filter / limiter / level-match states poisoned
    // until the next prepare. Output silence for this block and restart
    // every state we own; the counter lets the editor say why.
    if (!isBlockFinite(buffer)) {
        buffer.clear();
        correctiveDsp_.reset();
        outputStage_.resetState();
        nonFiniteChainBlocks_.fetch_add(1, std::memory_order_relaxed);
    }

    // The A/B blend is monitoring: offline renders hear B, as with the switch.
    const float abBlend = isNonRealtime() || pAbBlend_ == nullptr ? 1.0f : pAbBlend_->load(std::memory_order_relaxed);
    outputStage_.process(buffer, globalBypass, pLimOn_->load(std::memory_order_relaxed) > 0.5f,
                         pLimThreshDb_->load(std::memory_order_relaxed), abMode, activeHostedLatency + chainLatency,
                         reportedHostedLatency_.load(std::memory_order_relaxed) + reportedChainLatency, abBlend,
                         pLimLink_ != nullptr ? pLimLink_->load(std::memory_order_relaxed) : 1.0f);

    realtimeTelemetry_.process(buffer, accumulatePeak);

    const auto meters = realtimeTelemetry_.snapshot(); // atomic loads
    mixHubTap_.pushBlock(buffer, meters.short_term_lufs, juce::jmax(meters.left_peak_db, meters.right_peak_db),
                         meters.width);

    // CE-DAW-3: hand what the host hears to the rolling analysis, stamped
    // with the host timeline position. Lock-free copy into a preallocated FIFO.
    liveAnalyzer_->pushBlock(buffer.getArrayOfReadPointers(), buffer.getNumChannels(), nSamples, transport.timeSec,
                             transport.timeValid, transport.playing,
                             currentSampleRate_.load(std::memory_order_acquire));

    // ENH-10: the track's loudness/dynamics for the reference comparison,
    // measured like the reference itself.
    trackStats_.process(buffer.getArrayOfReadPointers(), buffer.getNumChannels(), nSamples);

    // ENH-10 monitoring, LAST: the meters, the Mix hub and the live analysis
    // above always see the track itself, never the reference or a solo.
    // Offline renders hear neither (as with the A/B, PLG-12), and neither
    // does a host bypass, which must be transparent (MED-15): the reference
    // is not mixed in at all, and the solo is told "offline", so it drops to
    // plain signal (and fades back in when the bypass ends).
    if (hostBypassed) {
        monitorSolo_.process(buffer, true);
        return;
    }
    copilot::reference::ReferencePlayer::HostSide host;
    host.advance = transport.playing || !transport.timeValid;
    host.timeValid = transport.timeValid;
    host.timeSec = transport.timeSec;
    host.integratedLufs = trackStats_.integratedLufs();
    host.shortTermLufs = trackStats_.shortTermLufs();
    host.offline = offline;
    referencePlayer_.process(buffer, host);
    monitorSolo_.process(buffer, offline);
}

void KhensuCopilotProcessor::updateTrackProperties(const TrackProperties& properties)
{
    // Hosts call this on the message thread (JUCE VST3 wrapper: IInfoListener).
    mixHubTap_.setTrackName(properties.name.value_or(juce::String()));
}

void KhensuCopilotProcessor::setParamThreadSafe(const char* paramId, float plainValue)
{
    // LOW-09: NormalisableRange's clamp passes NaN through; a NaN would reach
    // the DSP and the block containment would then mute every block.
    if (!std::isfinite(plainValue)) return;
    auto* parameter = apvts_.getParameter(paramId);
    if (parameter == nullptr) return;
    const float normalized = parameter->convertTo0to1(plainValue);
    if (!std::isfinite(normalized)) return;

    // The raw APVTS value is the audio-side handoff and is atomic: the DSP
    // hears the push at once. setValueNotifyingHost is not called on the
    // transport worker (VST3 hosts may require that on the message thread).
    if (auto* rawValue = apvts_.getRawParameterValue(paramId))
        rawValue->store(parameter->convertFrom0to1(normalized), std::memory_order_relaxed);

    // HIGH-02: after the raw store the APVTS adapter sees "no change" when the
    // message-thread notification arrives, so it never flags the value for the
    // state tree and copyState() would save the previous value. Write the
    // plain value into the tree ourselves; the adapter then compares equal and
    // does nothing more.
    const juce::String id(paramId);
    const float plain = parameter->convertFrom0to1(normalized);
    const auto weakProcessor = weakThis_; // copy; never created off the message thread
    juce::MessageManager::callAsync([weakProcessor, id, normalized, plain]() {
        auto* processor = weakProcessor.get();
        if (processor == nullptr) return;
        if (auto* messageThreadParameter = processor->apvts_.getParameter(id))
            messageThreadParameter->setValueNotifyingHost(normalized);
        auto node = processor->apvts_.state.getChildWithProperty("id", id);
        if (node.isValid()) node.setProperty("value", plain, nullptr);
    });
}

juce::AudioProcessorEditor* KhensuCopilotProcessor::createEditor() { return new KhensuCopilotEditor(*this); }

void KhensuCopilotProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = apvts_.copyState();
    // MED-05: a state loaded from a newer build keeps that build's version,
    // so the newer build does not migrate (and reset) it again on reload.
    state.setProperty(kStateVersionId, juce::jmax(kStateVersion, loadedStateVersion_.load(std::memory_order_relaxed)),
                      nullptr);
    {
        const juce::ScopedLock sl(instanceIdLock_);
        state.setProperty(kInstanceIdProp, persistedInstanceId_.isNotEmpty() ? persistedInstanceId_ : instanceId_,
                          nullptr);
    }
    state.setProperty(kMixRoleProp, mixHubTap_.getRoleOverride(), nullptr);
    state.setProperty(kBoundSessionProp, juce::String(analysisController_.boundSessionId()), nullptr);
    state.setProperty(kViewCompactProp, viewCompact_.load(std::memory_order_relaxed) ? 1 : 0, nullptr);
    state.setProperty(kViewSizeProp, viewSize_.load(std::memory_order_relaxed), nullptr);
    state.setProperty(kViewTabProp, viewTab_.load(std::memory_order_relaxed), nullptr);
    if (const int w = viewWidth_.load(std::memory_order_relaxed), h = viewHeight_.load(std::memory_order_relaxed);
        w > 0 && h > 0) {
        state.setProperty(kViewWidthProp, w, nullptr);
        state.setProperty(kViewHeightProp, h, nullptr);
    }
    state.setProperty(kProgramProp, currentProgram_.load(std::memory_order_relaxed), nullptr);
    {
        const juce::ScopedLock sl(presetLock_);
        state.setProperty(kPresetNameProp, presetName_, nullptr);
        state.setProperty(kSnapActiveProp, activeSnapshot_.load(std::memory_order_relaxed), nullptr);
        state.setProperty(kSnapOtherProp, snapshotToString(otherSnapshot_), nullptr);
    }
    state.setProperty(kReferencePathProp, getReferencePath(), nullptr);
    state.setProperty(kReferenceMatchProp, static_cast<int>(referencePlayer_.matchMode()), nullptr);
    state.setProperty(kUiPaletteProp, uiPalette_.load(std::memory_order_relaxed), nullptr);

    // APVTS restores the full parent tree, so remove an older embedded
    // snapshot before writing the current hosted chain below.
    const juce::Identifier hostedChainType{"KhensuHostedChain"};
    const auto oldHostedChain = state.getChildWithName(hostedChainType);
    if (oldHostedChain.isValid()) state.removeChild(oldHostedChain, nullptr);

    // AI-set flags were previously in-memory only (lost every project
    // reload, even though the DSP values themselves persist via APVTS) -
    // stored here as a comma-separated list of param IDs currently AI-set.
    juce::StringArray aiSetIds;
    for (int i = 0; i < kNumDspParams; ++i)
        if (aiSetFlags_[(size_t)i].load(std::memory_order_relaxed)) aiSetIds.add(kDspParamIds[(size_t)i]);
    state.setProperty("khensuAiSetParams", aiSetIds.joinIntoString(","), nullptr);

    // APVTS stores a bool parameter as its snapped 0/1, but a host may write
    // any normalised value (0.55) and its own parameter cache keeps it - so a
    // reload left host and plugin disagreeing (pluginval strictness 10: "not
    // restored on setStateInformation"). Keep the exact raw values too.
    // The same holds for choice parameters (EQ shapes, OVH-8).
    juce::StringArray boolRaw;
    for (auto* parameter : getParameters())
        if (dynamic_cast<juce::AudioParameterBool*>(parameter) != nullptr ||
            dynamic_cast<juce::AudioParameterChoice*>(parameter) != nullptr)
            if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter))
                boolRaw.add(ranged->getParameterID() + "=" + juce::String((double)parameter->getValue(), 9));
    state.setProperty("khensuBoolRaw", boolRaw.joinIntoString(","), nullptr);

    // Until an async restore has put its placeholders in, the live chain is
    // not the restored one; save what is being restored instead (audit M5).
    // From then on the chain is saved: a slot still loading is a placeholder
    // that writes its saved state back unchanged (MED-08).
    std::vector<PersistedHostedPluginSlot> hostedSlots;
    bool restorePending = false;
    {
        const juce::ScopedLock sl(pendingHostedRestoreLock_);
        if (pendingHostedRestore_ != nullptr) {
            hostedSlots = *pendingHostedRestore_;
            restorePending = true;
        }
    }
    if (!restorePending) hostedSlots = hostedPlugins_.captureState();

    juce::ValueTree hostedChain(hostedChainType);
    hostedChain.setProperty("version", kHostedChainVersion, nullptr);
    for (const auto& slot : hostedSlots) {
        juce::ValueTree child("slot");
        child.setProperty("name", slot.name, nullptr);
        child.setProperty("filePath", slot.filePath, nullptr);
        child.setProperty("bypassed", slot.bypassed, nullptr);
        child.setProperty("wetMix", slot.wetMix, nullptr);
        child.setProperty("pluginState", juce::var(slot.pluginState), nullptr);
        hostedChain.addChild(child, -1, nullptr);
    }
    state.addChild(hostedChain, -1, nullptr);

    std::unique_ptr<juce::XmlElement> xml(state.createXml());
    copyXmlToBinary(*xml, destData);
}

juce::ValueTree KhensuCopilotProcessor::validatedStateTree(const void* data, int sizeInBytes,
                                                           juce::String& reason) const
{
    // The header copyXmlToBinary() writes: a little-endian magic number, then
    // the UTF-8 string's length, then the string.
    constexpr juce::uint32 kXmlMagic = 0x21324356;
    if (data == nullptr || sizeInBytes < 9) {
        reason = "state is empty or shorter than its header";
        return {};
    }
    if (sizeInBytes > kMaxStateBytes) {
        reason = "state is larger than " + juce::String(kMaxStateBytes / (1024 * 1024)) + " MB";
        return {};
    }
    const auto* bytes = static_cast<const juce::uint8*>(data);
    if (juce::ByteOrder::littleEndianInt(bytes) != kXmlMagic) {
        reason = "not a Khensu Copilot state (bad header)";
        return {};
    }
    const auto declared = juce::ByteOrder::littleEndianInt(bytes + 4);
    if (declared == 0 || declared > static_cast<juce::uint32>(sizeInBytes - 8)) {
        reason = "state header declares " + juce::String((juce::int64)declared) + " bytes but holds " +
                 juce::String(sizeInBytes - 8);
        return {};
    }
    // CRIT-02: the XML parser, ValueTree::fromXml and ~XmlElement all recurse
    // once per nesting level, so a crafted blob nested a few hundred thousand
    // deep overflowed the host's stack. Bound the shape before parsing.
    {
        const auto shape = checkStateXmlShape(reinterpret_cast<const char*>(bytes + 8), static_cast<size_t>(declared),
                                              kMaxStateXmlDepth, kMaxStateXmlElements);
        if (shape.isNotEmpty()) {
            reason = "state XML rejected before parsing: " + shape;
            return {};
        }
    }
    std::unique_ptr<juce::XmlElement> xml(getXmlFromBinary(data, sizeInBytes));
    if (xml == nullptr) {
        reason = "state XML does not parse";
        return {};
    }
    if (!xml->hasTagName(apvts_.state.getType())) {
        reason = "state root is <" + xml->getTagName() + ">, not <" + apvts_.state.getType().toString() + ">";
        return {};
    }
    auto tree = juce::ValueTree::fromXml(*xml);
    if (!tree.isValid()) {
        reason = "state XML is not a value tree";
        return {};
    }
    if (tree.hasProperty(kStateVersionId)) {
        const juce::String v = tree.getProperty(kStateVersionId).toString().trim();
        if (!v.containsOnly("0123456789") || v.isEmpty() || v.getIntValue() < 1) {
            reason = "state version '" + v + "' is not a positive integer";
            return {};
        }
    }
    int knownParams = 0;
    for (int i = 0; i < tree.getNumChildren(); ++i) {
        const auto child = tree.getChild(i);
        if (!child.hasType("PARAM")) continue;
        const juce::String id = child.getProperty("id").toString();
        const juce::String text = child.getProperty("value").toString().trim();
        const double v = text.getDoubleValue();
        if (id.isEmpty() || text.isEmpty() || !text.containsOnly("0123456789+-.eE") || !std::isfinite(v)) {
            reason = "state has a malformed PARAM node ('" + id + "')";
            return {};
        }
        if (apvts_.getParameter(id) != nullptr) ++knownParams;
    }
    if (knownParams == 0) {
        reason = "state holds none of this plugin's parameters";
        return {};
    }
    return tree;
}

void KhensuCopilotProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    // Validate everything first: an invalid blob (truncated, foreign, random
    // bytes) leaves the current state exactly as it was.
    juce::String rejection;
    auto tree = validatedStateTree(data, sizeInBytes, rejection);
    if (!tree.isValid()) {
        {
            const juce::ScopedLock lock(stateRejectionLock_);
            lastStateRejection_ = rejection;
        }
        juce::Logger::writeToLog("Khensu Copilot: ignored invalid state (" + rejection + ")");
        return;
    }
    undoHistory_.requestClear(); // a restored project starts a new history
    {
        const juce::ScopedLock lock(stateRejectionLock_);
        lastStateRejection_.clear();
    }
    restoringState_.store(true, std::memory_order_release);
    const struct RestoreScope {
        std::atomic<bool>& flag;
        ~RestoreScope() { flag.store(false, std::memory_order_release); }
    } restoreScope{restoringState_};

    // State versioning (PLG-23): a missing version is the legacy v1 layout.
    const int savedVersion = static_cast<int>(tree.getProperty(kStateVersionId, 1));
    if (savedVersion > kStateVersion)
        juce::Logger::writeToLog("Khensu Copilot: state saved by a newer version (" + juce::String(savedVersion) +
                                 "); loading the parts this version understands");
    // MED-05: remembered so a re-save keeps the newer version's stamp.
    loadedStateVersion_.store(juce::jlimit(kStateVersion, kStateVersion + 1000, savedVersion),
                              std::memory_order_relaxed);
    pendingProgram_.store(-1, std::memory_order_relaxed); // a loaded state wins over a queued program change
    if (savedVersion < kStateVersion) migrateState(tree, savedVersion);
    adoptInstanceId(tree.getProperty(kInstanceIdProp).toString());
    mixHubTap_.setRoleOverride(tree.getProperty(kMixRoleProp).toString());
    analysisController_.setBoundSessionId(tree.getProperty(kBoundSessionProp).toString().toStdString());
    // v3 (UI-8 / UI-9): out-of-range values fall back to the defaults.
    viewCompact_.store(static_cast<int>(tree.getProperty(kViewCompactProp, 0)) != 0, std::memory_order_relaxed);
    viewSize_.store(juce::jlimit(0, 2, static_cast<int>(tree.getProperty(kViewSizeProp, 1))),
                    std::memory_order_relaxed);
    viewTab_.store(juce::jmax(0, static_cast<int>(tree.getProperty(kViewTabProp, 0))), std::memory_order_relaxed);
    {
        // LOW-16: optional; missing or nonsense values mean "no saved size"
        // (the editor checks them against its own limits).
        const int w = static_cast<int>(tree.getProperty(kViewWidthProp, 0));
        const int h = static_cast<int>(tree.getProperty(kViewHeightProp, 0));
        const bool valid = w > 0 && h > 0 && w <= 16384 && h <= 16384;
        viewWidth_.store(valid ? w : 0, std::memory_order_relaxed);
        viewHeight_.store(valid ? h : 0, std::memory_order_relaxed);
    }
    currentProgram_.store(juce::jlimit(0, getNumPrograms() - 1, static_cast<int>(tree.getProperty(kProgramProp, 0))),
                          std::memory_order_relaxed);
    {
        const juce::ScopedLock sl(presetLock_);
        presetName_ = tree.getProperty(kPresetNameProp).toString();
        activeSnapshot_.store(juce::jlimit(0, 1, static_cast<int>(tree.getProperty(kSnapActiveProp, 0))),
                              std::memory_order_relaxed);
    }
    // Parsed after replaceState below (MED-06): a snapshot saved before the
    // late controls were in it takes their LOADED values, not stale ones.
    const auto otherSnapshotText = tree.getProperty(kSnapOtherProp).toString();
    // A loaded state is not the live fix's base any more.
    liveFixActive_.store(false, std::memory_order_release);
    // v4 (ENH-10 / VIS-9).
    referencePlayer_.setMatchMode(static_cast<int>(tree.getProperty(kReferenceMatchProp, 0)) == 1
                                      ? copilot::reference::ReferencePlayer::MatchMode::ShortTerm
                                      : copilot::reference::ReferencePlayer::MatchMode::Integrated);
    uiPalette_.store(juce::jlimit(0, 1, static_cast<int>(tree.getProperty(kUiPaletteProp, 0))),
                     std::memory_order_relaxed);
    {
        const auto restoredPath = tree.getProperty(kReferencePathProp).toString();
        bool changed = false;
        {
            const juce::ScopedLock sl(referenceLock_);
            changed = restoredPath != referencePath_;
            referencePath_ = restoredPath;
        }
        // Decoding (or clearing) happens on the message thread: hosts restore
        // state off it, and the reference itself belongs to it.
        if (changed) {
            const auto weakProcessor = weakThis_;
            juce::MessageManager::callAsync([weakProcessor, restoredPath] {
                auto* processor = weakProcessor.get();
                if (processor == nullptr || processor->getReferencePath() != restoredPath) return;
                if (restoredPath.isEmpty()) {
                    processor->clearReference();
                    return;
                }
                // MED-20: a path from a project is only opened when it is a
                // plain local path on a fixed drive. A UNC path would make
                // Windows authenticate to that host (NetNTLM hash leak). The
                // path stays in the state (a save round-trips it); the user
                // is asked to choose the file again.
                juce::String why;
                if (!copilot::state_paths::mayAutoLoadReference(restoredPath, copilot::state_paths::isOnLocalFixedDrive,
                                                                &why)) {
                    juce::Logger::writeToLog("Khensu Copilot: reference from the project not loaded (" + why +
                                             "): " + restoredPath);
                    processor->reference_.reset();
                    processor->referencePreparedRate_.store(0.0, std::memory_order_release);
                    processor->referencePlayer_.setReference(nullptr);
                    const juce::ScopedLock sl(processor->referenceLock_);
                    processor->referenceStatus_ =
                        TRANS("Reference not loaded from the project") + " (" + why + "). " + TRANS("Choose it again.");
                    return;
                }
                processor->loadReferenceAsync(juce::File(restoredPath));
            });
        }
    }
    for (const auto& id : {kStateVersionId, kInstanceIdProp, kMixRoleProp, kBoundSessionProp, kViewCompactProp,
                           kViewSizeProp, kViewTabProp, kViewWidthProp, kViewHeightProp, kProgramProp, kPresetNameProp,
                           kSnapActiveProp, kSnapOtherProp, kReferencePathProp, kReferenceMatchProp, kUiPaletteProp})
        tree.removeProperty(id, nullptr);

    std::vector<PersistedHostedPluginSlot> hostedSlots;
    const juce::Identifier hostedChainType{"KhensuHostedChain"};
    const auto hostedChain = tree.getChildWithName(hostedChainType);
    if (hostedChain.isValid()) {
        const int chainVersion = static_cast<int>(hostedChain.getProperty("version", 1));
        if (chainVersion > kHostedChainVersion)
            juce::Logger::writeToLog("Khensu Copilot: hosted chain saved by a newer version (" +
                                     juce::String(chainVersion) + ")");
        for (int index = 0; index < hostedChain.getNumChildren(); ++index) {
            const auto child = hostedChain.getChild(index);
            if (!child.hasType("slot")) continue;
            PersistedHostedPluginSlot slot;
            slot.name = child.getProperty("name").toString();
            slot.filePath = child.getProperty("filePath").toString();
            slot.bypassed = static_cast<bool>(child.getProperty("bypassed"));
            // A missing property used to restore as 0 (silent slot) and a NaN
            // passed jlimit (AUDIT-085): default to fully wet instead.
            const auto wetVar = child.getProperty("wetMix", 1.0);
            const float wet = static_cast<float>(static_cast<double>(wetVar));
            slot.wetMix = std::isfinite(wet) ? juce::jlimit(0.0f, 1.0f, wet) : 1.0f;
            if (const auto* state = child.getProperty("pluginState").getBinaryData()) slot.pluginState = *state;
            if (slot.filePath.isNotEmpty()) hostedSlots.push_back(std::move(slot));
        }
        tree.removeChild(hostedChain, nullptr);
    }

    const auto aiSetIds = tree.getProperty("khensuAiSetParams").toString();
    // Kept out of the APVTS tree: getStateInformation writes every custom
    // property in one fixed order, so a round-trip is byte-stable.
    tree.removeProperty("khensuAiSetParams", nullptr);

    const auto boolRaw = tree.getProperty("khensuBoolRaw").toString();
    tree.removeProperty("khensuBoolRaw", nullptr);
    apvts_.replaceState(tree);
    {
        auto restoredSnapshot = snapshotFromString(otherSnapshotText);
        const juce::ScopedLock sl(presetLock_);
        otherSnapshot_ = std::move(restoredSnapshot);
    }

    // Re-apply the exact raw bool values (see getStateInformation). Only when
    // the raw value agrees with the restored on/off state, so a hand-edited
    // or mismatched property can never flip a switch.
    for (const auto& entry : juce::StringArray::fromTokens(boolRaw, ",", "")) {
        const auto id = entry.upToFirstOccurrenceOf("=", false, false);
        const float raw = (float)entry.fromFirstOccurrenceOf("=", false, false).getDoubleValue();
        auto* parameter = apvts_.getParameter(id);
        const bool discrete = dynamic_cast<juce::AudioParameterBool*>(parameter) != nullptr ||
                              dynamic_cast<juce::AudioParameterChoice*>(parameter) != nullptr;
        if (!discrete || !std::isfinite(raw) || raw < 0.0f || raw > 1.0f) continue;
        if (sameDiscreteStep(*parameter, raw, parameter->getValue()) && raw != parameter->getValue())
            parameter->setValueNotifyingHost(raw);
    }

    // AI-set flags last: restoring the values above fires the parameter
    // listener, which clears flags on any value change (PLG-20).
    for (auto& flag : aiSetFlags_)
        flag.store(false, std::memory_order_relaxed);
    for (const auto& id : juce::StringArray::fromTokens(aiSetIds, ",", "")) {
        const int idx = dspParamIndex(id.toRawUTF8());
        if (idx >= 0) aiSetFlags_[(size_t)idx].store(true, std::memory_order_relaxed);
    }

    restoreHostedChainAsync(std::move(hostedSlots));
}

bool KhensuCopilotProcessor::hasAnalysis() const noexcept { return analysisController_.hasAnalysis(); }

void KhensuCopilotProcessor::getAnalysisSnapshot(AnalysisResult& outAnalysis,
                                                 std::vector<Recommendation>& outRecs) const
{
    analysisController_.getSnapshot(outAnalysis, outRecs);
}

void KhensuCopilotProcessor::loadLastSessionAsync(std::function<void()> onLoaded)
{
    analysisController_.loadLastSessionAsync(std::move(onLoaded));
}

void KhensuCopilotProcessor::setIssueState(const std::string& recId, issue_state::State state)
{
    analysisController_.setIssueState(recId, state);
}

issue_state::State KhensuCopilotProcessor::issueState(const std::string& recId) const
{
    return analysisController_.issueState(recId);
}

std::string KhensuCopilotProcessor::getSessionId() const { return analysisController_.getSessionId(); }

bool KhensuCopilotProcessor::resolvePluginDescription(juce::AudioPluginFormatManager& formatManager,
                                                      const juce::String& filePath, juce::PluginDescription& out)
{
    juce::OwnedArray<juce::PluginDescription> types;
    for (auto* format : formatManager.getFormats())
        if (format->fileMightContainThisPluginType(filePath)) format->findAllTypesForFile(types, filePath);
    if (types.isEmpty()) return false;
    out = *types.getFirst();
    return true;
}

void KhensuCopilotProcessor::addPluginToChainAsync(const juce::String& filePath, std::function<void(bool)> onComplete)
{
    const auto weakProcessor = weakThis_;
    // Only the creation hint: the chain manager re-prepares the instance at
    // the rate/block size current when it ARRIVES (audit M7).
    const double sampleRate = currentSampleRate_.load(std::memory_order_acquire);
    const int blockSize = getBlockSize() > 0 ? getBlockSize() : 512;
    juce::MessageManager::callAsync([weakProcessor, filePath, onComplete, sampleRate, blockSize]() {
        // The processor may have been unloaded while this task was queued.
        // In that case do not begin an asynchronous load whose completion
        // would otherwise have no valid owner.
        if (weakProcessor.get() == nullptr) {
            if (onComplete) onComplete(false);
            return;
        }
        auto formatManager = std::make_shared<juce::AudioPluginFormatManager>();
        juce::addDefaultFormatsToManager(*formatManager);

        // VST3 instantiation must match a class's name + uid inside the
        // module; a description with only fileOrIdentifier set never loads.
        juce::PluginDescription desc;
        if (!resolvePluginDescription(*formatManager, filePath, desc) || isCopilotItself(desc)) {
            // Hosting the Copilot inside itself is refused (PLG-24): it
            // would feed its own transport/Mix hub and can recurse.
            if (onComplete) onComplete(false);
            return;
        }

        formatManager->createPluginInstanceAsync(
            desc, sampleRate, blockSize,
            [weakProcessor, formatManager, filePath, onComplete](std::unique_ptr<juce::AudioPluginInstance> instance,
                                                                 const juce::String& error) {
                auto* processor = weakProcessor.get();
                if (processor == nullptr) {
                    // Let the callback-owned instance die on the message
                    // thread. The unloaded processor is never dereferenced.
                    if (onComplete) onComplete(false);
                    return;
                }
                if (instance != nullptr) {
                    // Not prepared here: addPluginInstance configures the bus
                    // layout first, then prepares (audits M3/M7).
                    const juce::String name = instance->getName();
                    const bool added = processor->addPluginInstanceToChain(std::move(instance), name, filePath);
                    // CRIT-04: the user chose this file; a project restored
                    // later on this machine may load it without asking.
                    if (added) approveHostedPluginPath(filePath);
                    if (onComplete) onComplete(added);
                } else {
                    juce::Logger::writeToLog("Failed to load plugin: " + error);
                    if (onComplete) onComplete(false);
                }
            });
    });
}

bool KhensuCopilotProcessor::isCopilotItself(const juce::PluginDescription& description)
{
    // LOW-18: every build and variant of the Copilot (VST3 / ARA / CLAP / AU,
    // renamed copies) - not only this binary's name.
    return hosting::isKhensuCopilot(description);
}

bool KhensuCopilotProcessor::addPluginInstanceToChain(std::unique_ptr<juce::AudioPluginInstance> instance,
                                                      const juce::String& name, const juce::String& filePath)
{
    if (instance == nullptr) return false;
    auto description = instance->getPluginDescription();
    if (description.fileOrIdentifier.isEmpty()) description.fileOrIdentifier = filePath;
    if (isCopilotItself(description)) {
        juce::Logger::writeToLog("Khensu Copilot: refusing to host Khensu Copilot inside itself");
        return false; // the instance is released here, on the message thread
    }
    hostedPlugins_.addPluginInstance(std::move(instance), name, filePath);
    updateLatency();
    markNonParameterStateChanged();
    return true;
}

void KhensuCopilotProcessor::setHostedRestoreLoaderForTesting(HostedRestoreLoader loader)
{
    hostedRestoreLoaderOverride() = std::move(loader);
}

juce::AudioPluginFormatManager& KhensuCopilotProcessor::restoreFormatManager()
{
    if (restoreFormatManager_ == nullptr) {
        restoreFormatManager_ = std::make_unique<juce::AudioPluginFormatManager>();
        juce::addDefaultFormatsToManager(*restoreFormatManager_);
    }
    return *restoreFormatManager_;
}

void KhensuCopilotProcessor::restoreHostedChainAsync(std::vector<PersistedHostedPluginSlot> slots)
{
    // MED-08: nothing is loaded here - setStateInformation() returns at once.
    // The slots are restored one per message-loop turn (see
    // setHostedRestoreLoaderForTesting in the header).
    auto job = std::make_shared<HostedRestoreJob>();
    job->slots = std::move(slots);
    job->generation = hostedRestoreGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    hostedRestoreSwapping_.store(true, std::memory_order_release);
    {
        // Until its placeholders are in the chain, getStateInformation()
        // saves this list.
        const juce::ScopedLock sl(pendingHostedRestoreLock_);
        pendingHostedRestore_ = std::shared_ptr<const std::vector<PersistedHostedPluginSlot>>(job, &job->slots);
        hostedRestoreActive_ = true;
    }
    const auto weakProcessor = weakThis_;
    juce::MessageManager::callAsync([weakProcessor, job]() {
        if (auto* processor = weakProcessor.get()) processor->beginHostedRestore(job);
    });
}

void KhensuCopilotProcessor::beginHostedRestore(const HostedRestoreJobPtr& job)
{
    if (!isCurrentHostedRestore(*job)) return; // a newer setStateInformation() took over
    closeAllHostedEditors();                   // windows go before their slots retire
    // One Loading placeholder per saved slot, in order, in one snapshot: slot
    // indices are final from here on, the audio passes each one through dry
    // until it loads, and a save writes each one's saved state unchanged.
    job->slotIds = hostedPlugins_.resetToPlaceholders(job->slots, HostedPluginChainManager::PlaceholderReason::Loading,
                                                      TRANS("Loading..."));
    hostedRestoreSwapping_.store(false, std::memory_order_release);
    updateLatency();
    {
        const juce::ScopedLock sl(pendingHostedRestoreLock_);
        if (isCurrentHostedRestore(*job)) pendingHostedRestore_.reset(); // the chain now holds every slot
    }
    scheduleHostedRestoreStep(job, 0);
}

void KhensuCopilotProcessor::scheduleHostedRestoreStep(const HostedRestoreJobPtr& job, size_t index)
{
    // Its own message-loop turn per slot: the host's UI thread runs between
    // two module loads instead of waiting for the whole chain.
    const auto weakProcessor = weakThis_;
    juce::MessageManager::callAsync([weakProcessor, job, index]() {
        auto* processor = weakProcessor.get();
        if (processor != nullptr && processor->isCurrentHostedRestore(*job))
            processor->restoreHostedSlotStep(job, index);
    });
}

void KhensuCopilotProcessor::finishHostedRestore(uint64_t generation)
{
    const juce::ScopedLock sl(pendingHostedRestoreLock_);
    if (hostedRestoreGeneration_.load(std::memory_order_acquire) != generation) return;
    pendingHostedRestore_.reset();
    hostedRestoreActive_ = false;
}

bool KhensuCopilotProcessor::isHostedRestorePending() const
{
    const juce::ScopedLock sl(pendingHostedRestoreLock_);
    return hostedRestoreActive_;
}

void KhensuCopilotProcessor::restoreHostedSlotStep(const HostedRestoreJobPtr& job, size_t index)
{
    using Reason = HostedPluginChainManager::PlaceholderReason;
    if (!isCurrentHostedRestore(*job)) return;
    if (index >= job->slots.size() || index >= job->slotIds.size()) {
        finishHostedRestore(job->generation);
        return;
    }
    const auto& saved = job->slots[index];
    const auto slotId = job->slotIds[index];
    // Removed by the user (or otherwise filled) while it waited: nothing to do.
    if (hostedPlugins_.getPlaceholderReason(slotId) != Reason::Loading) {
        scheduleHostedRestoreStep(job, index + 1);
        return;
    }

    // CRIT-04: a path from a project is data from whoever made it. Loading
    // the module runs its code inside the DAW, so only a path that passes
    // the policy (StatePathPolicy.h) is opened; any other slot is kept as a
    // placeholder - path, controls and state saved unchanged - and the
    // module is never touched (no findAllTypesForFile) until the user
    // confirms it (approveAndLoadHostedSlot).
    {
        const juce::StringArray approved = [] {
            auto& store = approvedPluginStore();
            const std::lock_guard<std::mutex> lock(store.mutex);
            loadApprovedPluginsLocked(store);
            return store.paths;
        }();
        using copilot::state_paths::HostedRestore;
        const auto decision = copilot::state_paths::decideHostedRestore(saved.filePath, standardPluginRoots(), approved,
                                                                        copilot::state_paths::isOnLocalFixedDrive);
        if (decision != HostedRestore::Load) {
            const bool refused = decision == HostedRestore::Refuse;
            const auto why = copilot::state_paths::describe(copilot::state_paths::classifyPathText(saved.filePath));
            juce::Logger::writeToLog(juce::String("Khensu Copilot: hosted plugin from the project not loaded (") +
                                     (refused ? why : juce::String("not a known plugin location")) +
                                     "): " + saved.filePath);
            if (refused)
                hostedPlugins_.setPlaceholderReason(slotId, Reason::Missing,
                                                    TRANS("Not loaded: the project names") + " " + why + ".");
            else
                hostedPlugins_.setPlaceholderReason(slotId, Reason::NeedsConfirmation,
                                                    TRANS("Load this plugin from") + " " + saved.filePath + "?");
            scheduleHostedRestoreStep(job, index + 1);
            return;
        }
    }

    // MED-08: a plugin whose load crashed or hung the host last time stays a
    // placeholder until the user confirms it (approveAndLoadHostedSlot).
    auto& quarantine = hosting::HostedLoadQuarantine::shared();
    if (quarantine.isQuarantined(saved.filePath)) {
        juce::Logger::writeToLog("Khensu Copilot: hosted plugin quarantined after a crash while loading: " +
                                 saved.filePath);
        hostedPlugins_.setPlaceholderReason(slotId, Reason::Quarantined,
                                            TRANS("Skipped: this plug-in crashed while loading last time."));
        scheduleHostedRestoreStep(job, index + 1);
        return;
    }
    // Marked before the module is touched (the description lookup loads it)
    // and cleared on every exit: here, or when the create callback ends -
    // whether it fills the slot, words it Missing, or finds the processor
    // gone / the restore superseded. The shared_ptr also clears it if the
    // callback is destroyed without ever running (the processor, and with it
    // the format manager that posted the creation, went first).
    auto loadMark = std::make_shared<hosting::HostedLoadQuarantine::ScopedLoad>(quarantine, saved.filePath);

    if (const auto& loader = hostedRestoreLoaderOverride()) {
        juce::String error;
        auto instance = loader(saved, error);
        completeHostedRestoreSlot(job, index, std::move(instance), error);
        loadMark->done();
        return;
    }

    auto& formatManager = restoreFormatManager();
    juce::PluginDescription description;
    if (!resolvePluginDescription(formatManager, saved.filePath, description) || isCopilotItself(description)) {
        loadMark->done();
        // Missing / unloadable plugin: the placeholder keeps its path, saved
        // state and controls, so a save on this machine round-trips it
        // instead of dropping it from the project (audit M5).
        juce::Logger::writeToLog("Hosted plugin not found, keeping placeholder: " + saved.filePath);
        hostedPlugins_.setPlaceholderReason(slotId, Reason::Missing);
        scheduleHostedRestoreStep(job, index + 1);
        return;
    }
    const double curSr = currentSampleRate_.load(std::memory_order_acquire);
    const double sampleRate = curSr > 0.0 ? curSr : 44100.0;
    const int blockSize = getBlockSize() > 0 ? getBlockSize() : 512;
    const auto weakProcessor = weakThis_;
    formatManager.createPluginInstanceAsync(
        description, sampleRate, blockSize,
        [weakProcessor, job, index, loadMark](std::unique_ptr<juce::AudioPluginInstance> instance,
                                              const juce::String& error) {
            auto* processor = weakProcessor.get();
            if (processor != nullptr && processor->isCurrentHostedRestore(*job))
                processor->completeHostedRestoreSlot(job, index, std::move(instance), error);
            // Otherwise the instance is released here, on the message thread.
            loadMark->done();
        });
}

void KhensuCopilotProcessor::completeHostedRestoreSlot(const HostedRestoreJobPtr& job, size_t index,
                                                       std::unique_ptr<juce::AudioPluginInstance> instance,
                                                       const juce::String& error)
{
    if (!isCurrentHostedRestore(*job) || index >= job->slots.size() || index >= job->slotIds.size()) return;
    const auto& saved = job->slots[index];
    const auto slotId = job->slotIds[index];
    if (instance != nullptr) {
        // In place, same id and position: buses configured, prepared at the
        // current rate, then the saved state restored (audits M3/M7) - all
        // inside the load mark. The placeholder's bypass and wet carry over,
        // so a change the user made while it loaded is kept. False (the
        // instance is released) when the user removed the slot meanwhile.
        const auto instanceName = instance->getName();
        if (hostedPlugins_.replacePlaceholder(slotId, std::move(instance),
                                              saved.name.isNotEmpty() ? saved.name : instanceName))
            updateLatency();
    } else {
        juce::Logger::writeToLog("Failed to restore hosted plugin '" + saved.filePath + "': " + error);
        hostedPlugins_.setPlaceholderReason(slotId, HostedPluginChainManager::PlaceholderReason::Missing);
    }
    scheduleHostedRestoreStep(job, index + 1);
}

void KhensuCopilotProcessor::removePluginFromChain(int slotIndex)
{
    // The slot's editor window is deleted before the slot is retired (PLG-06).
    const auto slots = hostedPlugins_.getSlotInfo();
    if (slotIndex >= 0 && slotIndex < static_cast<int>(slots.size()))
        closeHostedPluginEditor(slots[static_cast<size_t>(slotIndex)].id);
    hostedPlugins_.removePlugin(slotIndex);
    updateLatency();
    markNonParameterStateChanged();
}

void KhensuCopilotProcessor::clearHostedPluginChain()
{
    closeAllHostedEditors();
    hostedPlugins_.clear();
    updateLatency();
    markNonParameterStateChanged();
}

bool KhensuCopilotProcessor::moveHostedPlugin(int fromIndex, int toIndex)
{
    if (!hostedPlugins_.moveSlot(fromIndex, toIndex)) return false;
    updateLatency();
    markNonParameterStateChanged();
    return true;
}

bool KhensuCopilotProcessor::openHostedPluginEditor(int slotIndex)
{
    const auto slots = hostedPlugins_.getSlotInfo();
    if (slotIndex < 0 || slotIndex >= static_cast<int>(slots.size())) return false;
    const auto& info = slots[static_cast<size_t>(slotIndex)];
    if (auto it = hostedEditorWindows_.find(info.id); it != hostedEditorWindows_.end()) {
        it->second->toFront(true);
        return true;
    }
    auto instance = hostedPlugins_.getInstanceForSlotId(info.id);
    if (instance == nullptr) return false; // placeholder: nothing to edit
    const auto slotId = info.id;
    const auto weakProcessor = weakThis_;
    hostedEditorWindows_[slotId] = std::make_unique<HostedPluginEditorWindow>(
        std::move(instance), info.name + " - Khensu Copilot", [weakProcessor, slotId] {
            // Deferred: the window is still on the call stack of its own
            // close button.
            juce::MessageManager::callAsync([weakProcessor, slotId] {
                if (auto* processor = weakProcessor.get()) processor->closeHostedPluginEditor(slotId);
            });
        });
    return true;
}

void KhensuCopilotProcessor::closeHostedPluginEditor(uint64_t slotId)
{
    auto it = hostedEditorWindows_.find(slotId);
    if (it == hostedEditorWindows_.end()) return;
    auto window = std::move(it->second);
    hostedEditorWindows_.erase(it);
    window.reset(); // the editor is deleted here, before the instance can be
}

void KhensuCopilotProcessor::closeAllHostedEditors()
{
    auto windows = std::move(hostedEditorWindows_);
    hostedEditorWindows_.clear();
    windows.clear();
}

void KhensuCopilotProcessor::setHostedPluginBypass(int slotIndex, bool bypassed)
{
    hostedPlugins_.setBypass(slotIndex, bypassed);
    updateLatency();
    markNonParameterStateChanged();
}

void KhensuCopilotProcessor::setHostedPluginWetMix(int slotIndex, float wetMix)
{
    hostedPlugins_.setWetMix(slotIndex, wetMix);
    updateLatency();
    markNonParameterStateChanged();
}

int KhensuCopilotProcessor::getNumHostedPlugins() const noexcept { return hostedPlugins_.getNumPlugins(); }

std::vector<KhensuCopilotProcessor::HostedPluginSlotInfo> KhensuCopilotProcessor::getHostedPluginSlots() const
{
    return hostedPlugins_.getSlotInfo();
}

} // namespace khensu
