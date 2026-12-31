// plugin-copilot/Source/PluginProcessor_Host.cpp
#include "PluginProcessorInternal.h"

namespace khensu {
using namespace processor_detail;

void KhensuCopilotProcessor::updateLatency()
{
    // Mirrors processBlock's routing exactly (audit CQ-02): only slots the
    // audio path actually runs count (not a placeholder, fits the channel
    // table). Neither the wet amount nor a slot's bypass matters - the dry
    // side is always delayed to match (AUDIT-061, FIX-14) - so dragging wet
    // or bypassing a slot never moves it.
    // FIX-14: grow each slot's dry line to its plugin's current latency
    // first (a plugin can raise it after insert), then the A/B Original line
    // to the whole chain, so what is reported is what is compensated.
    hostedPlugins_.reserveDryLines();
    const int hosted = hostedPlugins_.getActiveLatency();
    // State v6: the corrective chain's latency (the saturation's
    // oversampling) sits in front of the hosted chain; the A/B and bypass
    // dry lines cover both, so the line is reserved for its maximum.
    const int chain = correctiveDsp_.pendingLatencySamples();
    outputStage_.reserveHostedLatency(hosted + CopilotCorrectiveDsp::kMaxChainLatency);
    reportedChainLatency_.store(chain, std::memory_order_relaxed);
    // The audio thread needs this for latency-aligned bypass and must not
    // take the chain manager's lock, so publish it atomically.
    reportedHostedLatency_.store(hosted, std::memory_order_relaxed);
    hostedTailSeconds_.store(hostedPlugins_.getTailLengthSeconds(), std::memory_order_relaxed);
    setLatencySamples(outputStage_.latencySamples() + hosted + chain);
}

void KhensuCopilotProcessor::handleAsyncUpdate()
{
    // A hosted instance changed its latency after it was inserted.
    updateLatency();
    // LOW-21: a program change a host asked for off the message thread.
    if (const int program = pendingProgram_.exchange(-1, std::memory_order_acq_rel); program >= 0)
        applyProgramNow(program);
    // OVH-8: fix_amount moved (UI, host automation) - re-apply the live fix.
    // MED-17: not while the host renders offline - the message thread's
    // writes would land at arbitrary positions of a faster-than-real-time
    // bounce (and could be recorded as automation). The render keeps the
    // values it started with; the re-apply runs when it ends (pollAsyncWork).
    if (!isNonRealtime() && pendingFixReapply_.exchange(false, std::memory_order_acq_rel)) reapplyLiveFix();
    // A non-parameter change made off the message thread (PLG-05).
    if (pendingNonParameterChange_.exchange(false, std::memory_order_acq_rel))
        updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
}

void KhensuCopilotProcessor::timerCallback()
{
    hostedPlugins_.reap();
    outputStage_.reapRetired();
    referencePlayer_.reapRetired(); // ENH-10
    processMixHubCommands();        // ENH-10: Unmask cuts other instances asked for
    sendFinishedCapture();          // MED-16: with or without the editor
    // Hosted plugins can change their tail (e.g. a reverb's decay) without
    // any notification; keep the published value current.
    hostedTailSeconds_.store(hostedPlugins_.getTailLengthSeconds(), std::memory_order_relaxed);
}

double KhensuCopilotProcessor::getTailLengthSeconds() const
{
    // LOW-01: a host that stops calling a plugin once its input is silent
    // for the tail (Cubase's suspend, Live, CLAP sleep) must still get what
    // the delay lines hold - the reported latency (lookahead, detector
    // alignment, oversampling, hosted latency) - and the compressor's
    // release, not only the hosted plugins' own tails.
    const double rate = getSampleRate() > 0.0 ? getSampleRate() : 44100.0;
    double own = static_cast<double>(juce::jmax(0, getLatencySamples())) / rate + kOwnTailMarginSeconds;
    if (pCompOn_ != nullptr && pCompOn_->load(std::memory_order_relaxed) > 0.5f && pCompReleaseMs_ != nullptr)
        own += juce::jmax(0.0, static_cast<double>(pCompReleaseMs_->load(std::memory_order_relaxed))) / 1000.0;
    return hostedTailSeconds_.load(std::memory_order_relaxed) + own;
}

// ---- MED-16: finished captures ----------------------------------------------------

void KhensuCopilotProcessor::setCaptureStatus(const juce::String& status)
{
    captureStatus_ = status;
    ++captureStatusSerial_;
}

void KhensuCopilotProcessor::sendFinishedCapture()
{
    if (capture_.state() != copilot::CaptureRecorder::State::Done) return;
    const auto recorded = capture_.recordedSamples();
    // Moved out, not copied (HIGH-04): the recorder is Idle again at once and
    // may be re-armed while the worker writes this buffer.
    std::shared_ptr<juce::AudioBuffer<float>> audio;
    try {
        audio = std::make_shared<juce::AudioBuffer<float>>(capture_.takeRecording());
    } catch (const std::bad_alloc&) {
        audio.reset();
    }
    capture_.reset(); // in case the move above never ran
    const int samples =
        audio != nullptr ? static_cast<int>(juce::jlimit<juce::int64>(0, audio->getNumSamples(), recorded)) : 0;
    if (audio == nullptr || samples <= 0) {
        setCaptureStatus(audio == nullptr ? TRANS("Capture failed: not enough memory") : TRANS("Capture failed"));
        return;
    }
    const double sr = getSampleRate();
    const double bpm = static_cast<double>(getBpm());
    const juce::String sessionId(getSessionId());
    const auto label = captureLabel_.isNotEmpty()
                           ? captureLabel_
                           : juce::String(static_cast<double>(samples) / juce::jmax(1.0, sr), 1) + " s";
    auto writer = captureWriter_;
    if (!writer)
        writer = [](const juce::AudioBuffer<float>& buffer, juce::int64 n, double rate, double tempo,
                    const juce::String& session, const juce::String& name) {
            juce::File manifest;
            return copilot::capture_to_desktop::write(buffer, n, rate, tempo, session, name, manifest);
        };
    setCaptureStatus(TRANS("Sending..."));
    const auto weakProcessor = weakThis_;
    const auto total = static_cast<juce::int64>(samples);
    const bool queued =
        copilot::PluginWorkerPool::submitShort([weakProcessor, writer, audio, total, sr, bpm, sessionId, label] {
            const auto result = writer(*audio, total, sr, bpm, sessionId, label);
            if (!result.wasOk()) juce::Logger::writeToLog("Plugin capture: " + result.getErrorMessage());
            juce::MessageManager::callAsync([weakProcessor, ok = result.wasOk()] {
                if (auto* processor = weakProcessor.get())
                    processor->setCaptureStatus(ok ? TRANS("Sent to Khensu Mixing") : TRANS("Capture failed"));
            });
        });
    if (!queued) setCaptureStatus(TRANS("Capture failed"));
}

// ---- CRIT-04: approved hosted-plugin paths ----------------------------------------

juce::StringArray KhensuCopilotProcessor::standardPluginRoots()
{
    juce::StringArray roots;
#if JUCE_PLUGINHOST_VST3
    const auto vst3 = juce::VST3PluginFormat().getDefaultLocationsToSearch();
    for (int i = 0; i < vst3.getNumPaths(); ++i)
        roots.addIfNotAlreadyThere(vst3[i].getFullPathName());
#endif
#if JUCE_PLUGINHOST_AU && JUCE_MAC
    roots.addIfNotAlreadyThere("/Library/Audio/Plug-Ins/Components");
    roots.addIfNotAlreadyThere(juce::File("~/Library/Audio/Plug-Ins/Components").getFullPathName());
#endif
    return roots;
}

void KhensuCopilotProcessor::approveHostedPluginPath(const juce::String& path)
{
    const auto trimmed = path.trim();
    if (trimmed.isEmpty()) return;
    auto& store = approvedPluginStore();
    const std::lock_guard<std::mutex> lock(store.mutex);
    loadApprovedPluginsLocked(store);
    if (store.paths.contains(trimmed)) return;
    store.paths.add(trimmed);
    const auto file = approvedPluginListFile(store);
    if (!file.getParentDirectory().isDirectory()) file.getParentDirectory().createDirectory();
    if (!file.replaceWithText(store.paths.joinIntoString("\n") + "\n"))
        juce::Logger::writeToLog("Khensu Copilot: could not save the approved plugin list to " +
                                 file.getFullPathName());
}

bool KhensuCopilotProcessor::isHostedPluginPathApproved(const juce::String& path)
{
    auto& store = approvedPluginStore();
    const std::lock_guard<std::mutex> lock(store.mutex);
    loadApprovedPluginsLocked(store);
    return store.paths.contains(path.trim());
}

void KhensuCopilotProcessor::setApprovedPluginListFileForTesting(const juce::File& file)
{
    auto& store = approvedPluginStore();
    const std::lock_guard<std::mutex> lock(store.mutex);
    store.fileOverride = file;
    store.paths.clear();
    store.loaded = false;
}

bool KhensuCopilotProcessor::isHostedSlotAwaitingApproval(int slotIndex) const
{
    const auto slots = hostedPlugins_.getSlotInfo();
    return slotIndex >= 0 && slotIndex < static_cast<int>(slots.size()) &&
           slots[static_cast<size_t>(slotIndex)].needsConfirmation;
}

bool KhensuCopilotProcessor::approveAndLoadHostedSlot(int slotIndex, std::function<void(bool)> onComplete)
{
    const auto slots = hostedPlugins_.getSlotInfo();
    if (slotIndex < 0 || slotIndex >= static_cast<int>(slots.size()) || !slots[static_cast<size_t>(slotIndex)].missing)
        return false;
    // A network, device or malformed path is never loaded from a project,
    // even on request: the user adds such a plugin with Add... instead.
    const auto verdict = copilot::state_paths::classifyPathText(slots[static_cast<size_t>(slotIndex)].filePath);
    using copilot::state_paths::PathVerdict;
    if (verdict == PathVerdict::NetworkPath || verdict == PathVerdict::DevicePath || verdict == PathVerdict::Malformed)
        return false;
    auto request = hostedPlugins_.confirmPlaceholder(slotIndex);
    if (!request.has_value()) return false;
    const auto slotId = request->slotId;
    const auto saved = request->saved;
    approveHostedPluginPath(saved.filePath);

    // MED-08: the user chose to try again - lift a crash quarantine, then
    // mark this load like any other (cleared on every exit below).
    auto& quarantine = hosting::HostedLoadQuarantine::shared();
    quarantine.release(saved.filePath);
    auto loadMark = std::make_shared<hosting::HostedLoadQuarantine::ScopedLoad>(quarantine, saved.filePath);

    const double curSr = currentSampleRate_.load(std::memory_order_acquire);
    const double sampleRate = curSr > 0.0 ? curSr : 44100.0;
    const int blockSize = getBlockSize() > 0 ? getBlockSize() : 512;
    auto formatManager = std::make_shared<juce::AudioPluginFormatManager>();
    juce::addDefaultFormatsToManager(*formatManager);
    juce::PluginDescription description;
    if (!resolvePluginDescription(*formatManager, saved.filePath, description) || isCopilotItself(description)) {
        loadMark->done();
        hostedPlugins_.setPlaceholderReason(slotId, HostedPluginChainManager::PlaceholderReason::Missing,
                                            TRANS("Not found or not a loadable plugin:") + " " + saved.filePath);
        if (onComplete) onComplete(false);
        return true;
    }
    const auto weakProcessor = weakThis_;
    formatManager->createPluginInstanceAsync(
        description, sampleRate, blockSize,
        [weakProcessor, formatManager, slotId, saved, onComplete,
         loadMark](std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& error) {
            auto* processor = weakProcessor.get();
            if (processor == nullptr) {
                loadMark->done();
                if (onComplete) onComplete(false);
                return;
            }
            bool ok = false;
            if (instance != nullptr) {
                const auto name = saved.name.isNotEmpty() ? saved.name : instance->getName();
                ok = processor->hostedPlugins_.replacePlaceholder(slotId, std::move(instance), name);
            }
            loadMark->done();
            if (!ok)
                processor->hostedPlugins_.setPlaceholderReason(
                    slotId, HostedPluginChainManager::PlaceholderReason::Missing,
                    error.isNotEmpty() ? error : TRANS("The plugin could not be loaded."));
            processor->updateLatency();
            processor->markNonParameterStateChanged();
            if (onComplete) onComplete(ok);
        });
    return true;
}

// ---- CE-DAW-1/3/4 ---------------------------------------------------------------

ara::IAraSession* KhensuCopilotProcessor::getAraSession() noexcept
{
#if JucePlugin_Enable_ARA
    ARA::PlugIn::DocumentController* documentController = nullptr;
    if (auto* renderer = getPlaybackRenderer())
        documentController = renderer->getDocumentController();
    else if (auto* editorRenderer = getEditorRenderer())
        documentController = editorRenderer->getDocumentController();
    else if (auto* editorView = getEditorView())
        documentController = editorView->getDocumentController();
    if (documentController == nullptr) return nullptr;
    return juce::ARADocumentControllerSpecialisation::getSpecialisedDocumentController<
        ara::KhensuAraDocumentController>(documentController);
#else
    return nullptr;
#endif
}

KhensuCopilotProcessor::SeekPath KhensuCopilotProcessor::seekHostTo(double timeSec)
{
    timeSec = juce::jmax(0.0, timeSec);
    if (auto* session = getAraSession(); session != nullptr && session->requestPlaybackPosition(timeSec))
        return SeekPath::Ara;
    // Fallback: the service records the seek (every instance polls it) and
    // sends an MMC Locate to the Khensu MIDI port. Short pool, bounded.
    runShortInBackground([timeSec] {
        auto bridge = copilot::ServiceClient::bridge();
        bridge.seekTransport(static_cast<float>(timeSec));
    });
    return SeekPath::ServiceMmc;
}

float KhensuCopilotProcessor::getParamPlain(const std::string& paramId) const
{
    if (auto* raw = apvts_.getRawParameterValue(juce::String(paramId))) return raw->load(std::memory_order_relaxed);
    return 0.0f;
}

bool KhensuCopilotProcessor::armFixAutomation(const timeline::TimedIssue& issue, juce::String& message)
{
    auto curve = automation::curveFromFix(issue.suggestedParameters, issue.startSec, issue.endSec, 0.25,
                                          [this](const std::string& id) { return getParamPlain(id); });
    // Only lanes this plugin actually exposes.
    curve.lanes.erase(std::remove_if(curve.lanes.begin(), curve.lanes.end(),
                                     [this](const automation::Lane& lane) {
                                         return apvts_.getParameter(juce::String(lane.paramId)) == nullptr;
                                     }),
                      curve.lanes.end());
    if (curve.empty()) {
        message = TRANS("This finding has no parameter the Copilot can automate.");
        return false;
    }
    curve.label = issue.title;
    cancelFixAutomation(); // closes the previous curve's gestures in the host
    {
        const juce::ScopedLock lock(fixWriterLock_);
        gestureSink_.prepareForCurve(curve);
        gestureMailbox_.prepare(curve);
        fixWriter_.arm(std::move(curve), gestureMailbox_);
    }
    gestureTimer_.startTimerHz(kGestureHz);
    message = TRANS("Armed: put this track's automation in Write, Touch or Latch, then play through") + " " +
              juce::String(issue.startSec, 1) + "-" + juce::String(issue.endSec, 1) + " s.";
    return true;
}

void KhensuCopilotProcessor::cancelFixAutomation()
{
    {
        const juce::ScopedLock lock(fixWriterLock_);
        fixWriter_.cancel(gestureMailbox_);
    }
    deliverGestures();
}

void KhensuCopilotProcessor::deliverGestures()
{
    using State = automation::FixAutomationWriter::State;
    const auto state = fixWriter_.state(); // before the delivery: a finished pass has left its last edge
    if (!gestureMailbox_.deliver(gestureSink_) && (state == State::Idle || state == State::Finished))
        gestureTimer_.stopTimer();
}

void KhensuCopilotProcessor::GestureSink::prepareForCurve(const automation::FixCurve& curve)
{
    resolved_.clear();
    resolved_.reserve(curve.lanes.size());
    for (const auto& lane : curve.lanes)
        resolved_.emplace_back(lane.paramId, owner.apvts_.getParameter(juce::String(lane.paramId)));
}

juce::RangedAudioParameter* KhensuCopilotProcessor::GestureSink::findResolved(const std::string& paramId) const noexcept
{
    for (const auto& entry : resolved_)
        if (entry.first == paramId) return entry.second;
    return nullptr;
}

bool KhensuCopilotProcessor::GestureSink::beginGesture(const std::string& paramId)
{
    const copilot::ParamUndoHistory::ScopedSuppress quiet(owner.undoHistory_);
    if (auto* parameter = findResolved(paramId)) {
        parameter->beginChangeGesture();
        return true;
    }
    return false;
}

void KhensuCopilotProcessor::GestureSink::setValue(const std::string& paramId, float plainValue)
{
    const copilot::ParamUndoHistory::ScopedSuppress quiet(owner.undoHistory_);
    if (auto* parameter = findResolved(paramId)) parameter->setValueNotifyingHost(parameter->convertTo0to1(plainValue));
}

void KhensuCopilotProcessor::GestureSink::endGesture(const std::string& paramId)
{
    const copilot::ParamUndoHistory::ScopedSuppress quiet(owner.undoHistory_);
    if (auto* parameter = findResolved(paramId)) parameter->endChangeGesture();
}

// ---- OVH-8: the live top fix -------------------------------------------------------

float KhensuCopilotProcessor::readPlain(const char* paramId) const noexcept
{
    if (auto* raw = apvts_.getRawParameterValue(paramId)) return raw->load(std::memory_order_relaxed);
    return 0.0f;
}

juce::String KhensuCopilotProcessor::autoApplyBlockReason(const Recommendation& rec)
{
    if (rec.safe_to_auto_apply) return {};
    juce::String why = TRANS("Not applied automatically: this finding needs your judgement");
    if (!rec.auto_apply_rationale.empty())
        why << " (" << juce::String(juce::CharPointer_UTF8(rec.auto_apply_rationale.c_str())) << ")";
    else if (rec.is_taste_decision)
        why << " (" << TRANS("a taste decision") << ")";
    return why + ".";
}

KhensuCopilotProcessor::LiveFixResult KhensuCopilotProcessor::applyLiveFix(const Recommendation& rec, bool requireSafe)
{
    LiveFixResult result;
    // Re-applying the same finding keeps its original base, so pressing
    // Apply twice does not stack the fix on itself.
    const bool sameFix = liveFixActive_.load(std::memory_order_acquire) && liveFixes_.size() == 1 &&
                         liveFixes_.front().id == rec.id && !rec.id.empty();
    std::map<std::string, float> base = sameFix ? liveFixBase_ : std::map<std::string, float>{};
    if (!sameFix)
        for (const char* id : kDspParamIds)
            base[id] = readPlain(id);
    const auto baseOf = [&base](const std::string& id) {
        const auto it = base.find(id);
        return it != base.end() ? it->second : 0.0f;
    };
    result.mapped = mixerchain::mapRecommendationToDsp(rec, getFixAmount(), baseOf, fixTarget());
    if (requireSafe) {
        result.blockedReason = autoApplyBlockReason(rec);
        if (result.blockedReason.isNotEmpty()) return result;
    }
    if (result.mapped.empty()) {
        result.blockedReason = TRANS("Nothing in this fix maps to the built-in chain.");
        return result;
    }
    startLiveFixes({rec}, std::move(base),
                   TRANS("Apply top fix") + " " + juce::String(juce::roundToInt(getFixAmount() * 100.0f)) + " %");
    result.applied = true;
    return result;
}

KhensuCopilotProcessor::ApplyAllResult
KhensuCopilotProcessor::applyAllSafeFixes(const std::vector<Recommendation>& recs)
{
    ApplyAllResult result;
    // The base is the parameters as they are now, without any earlier live
    // fix being re-counted: Apply all replaces the live fix.
    std::map<std::string, float> base;
    for (const char* id : kDspParamIds)
        base[id] = readPlain(id);
    const auto baseOf = [&base](const std::string& id) {
        const auto it = base.find(id);
        return it != base.end() ? it->second : 0.0f;
    };
    result.batch = copilot::combineFixes(recs, getFixAmount(), baseOf, true, fixTarget());
    if (result.batch.empty()) return result;
    std::vector<Recommendation> applied;
    for (const auto& id : result.batch.appliedIds)
        for (const auto& rec : recs)
            if (rec.id == id) {
                applied.push_back(rec);
                break;
            }
    const int count = static_cast<int>(applied.size());
    startLiveFixes(std::move(applied), std::move(base),
                   TRANS("Apply all safe fixes") + " (" + juce::String(count) + ")");
    result.applied = true;
    return result;
}

void KhensuCopilotProcessor::startLiveFixes(std::vector<Recommendation> recs, std::map<std::string, float> base,
                                            const juce::String& stepName)
{
    std::vector<std::string> ids;
    for (const auto& rec : recs)
        ids.push_back(rec.id);
    const copilot::ParamUndoHistory::ScopedTransaction step(undoHistory_, stepName, [this, ids] {
        // Undo forgets the live fix it made (a later one stays).
        if (!liveFixActive_.load(std::memory_order_acquire) || liveFixes_.size() != ids.size()) return;
        for (size_t i = 0; i < ids.size(); ++i)
            if (liveFixes_[i].id != ids[i]) return;
        clearLiveFix();
    });
    liveFixes_ = std::move(recs);
    liveFixBase_ = std::move(base);
    liveFixActive_.store(true, std::memory_order_release);
    reapplyLiveFix();
}

void KhensuCopilotProcessor::reapplyLiveFix()
{
    // Follows fix_amount (a gesture or host automation): not a step itself.
    const copilot::ParamUndoHistory::ScopedSuppress quiet(undoHistory_);
    if (!liveFixActive_.load(std::memory_order_acquire)) return;
    const auto baseOf = [this](const std::string& id) {
        const auto it = liveFixBase_.find(id);
        return it != liveFixBase_.end() ? it->second : 0.0f;
    };
    const float amount = getFixAmount();
    if (amount < 0.005f) {
        // Amount 0: the parameters the fix touches go back to before it.
        for (const auto& [id, value] : copilot::combineFixes(liveFixes_, 1.0f, baseOf, false, fixTarget()).values) {
            juce::ignoreUnused(value);
            setParamFromUi(id.c_str(), baseOf(id));
            clearAiSet(id.c_str());
        }
        return;
    }
    for (const auto& [id, value] : copilot::combineFixes(liveFixes_, amount, baseOf, false, fixTarget()).values)
        if (std::abs(readPlain(id.c_str()) - value) > 1.0e-5f || !isAiSet(id.c_str()))
            setParamFromAI(id.c_str(), value);
}

void KhensuCopilotProcessor::clearLiveFix()
{
    liveFixActive_.store(false, std::memory_order_release);
    pendingFixReapply_.store(false, std::memory_order_release);
}

std::string KhensuCopilotProcessor::getLiveFixId() const
{
    return liveFixActive_.load(std::memory_order_acquire) && !liveFixes_.empty() ? liveFixes_.front().id
                                                                                 : std::string();
}

bool KhensuCopilotProcessor::isLiveFix(const std::string& recId) const
{
    if (!liveFixActive_.load(std::memory_order_acquire) || recId.empty()) return false;
    for (const auto& rec : liveFixes_)
        if (rec.id == recId) return true;
    return false;
}

size_t KhensuCopilotProcessor::getLiveFixCount() const
{
    return liveFixActive_.load(std::memory_order_acquire) ? liveFixes_.size() : 0;
}

// ---- ENH-10 (1): reference track -------------------------------------------------

void KhensuCopilotProcessor::loadReferenceAsync(const juce::File& file, std::function<void(bool, juce::String)> onDone)
{
    const auto path = file.getFullPathName();
    {
        const juce::ScopedLock sl(referenceLock_);
        referencePath_ = path;
        referenceStatus_ = TRANS("Loading...");
    }
    referenceLoading_.store(true, std::memory_order_release);
    markNonParameterStateChanged();
    const auto generation = referenceGeneration_.fetch_add(1) + 1;
    const double curSr = currentSampleRate_.load(std::memory_order_acquire);
    const double rate = curSr > 0.0 ? curSr : 48000.0;
    const auto cancel = referenceCancel_;
    const auto weakProcessor = weakThis_;
    // A worker that lives for the process (PluginWorkerPool): a decode is not
    // interruptible mid-read, so it is never joined on the message thread.
    const bool queued = copilot::PluginWorkerPool::submitShort([file, rate, generation, cancel, weakProcessor, onDone] {
        juce::String error;
        auto data = copilot::reference::loadReference(file, rate, error,
                                                      [cancel] { return cancel->load(std::memory_order_acquire); });
        if (cancel->load(std::memory_order_acquire)) return;
        juce::MessageManager::callAsync([weakProcessor, generation, data, error, rate, onDone] {
            auto* processor = weakProcessor.get();
            if (processor == nullptr || generation != processor->referenceGeneration_.load()) return;
            processor->referenceLoading_.store(false, std::memory_order_release);
            if (data == nullptr) {
                {
                    const juce::ScopedLock sl(processor->referenceLock_);
                    processor->referenceStatus_ = error;
                }
                if (onDone) onDone(false, error);
                return;
            }
            processor->reference_ = data;
            processor->referencePreparedRate_.store(rate, std::memory_order_release);
            processor->referencePlayer_.setReference(data);
            {
                const juce::ScopedLock sl(processor->referenceLock_);
                processor->referenceStatus_.clear();
            }
            if (onDone) onDone(true, {});
        });
    });
    if (!queued) {
        referenceLoading_.store(false, std::memory_order_release);
        const juce::ScopedLock sl(referenceLock_);
        referenceStatus_ = TRANS("Could not start the reference decode.");
    }
}

void KhensuCopilotProcessor::clearReference()
{
    referenceGeneration_.fetch_add(1); // a decode in flight no longer lands
    referenceLoading_.store(false, std::memory_order_release);
    reference_.reset();
    referencePreparedRate_.store(0.0, std::memory_order_release);
    referencePlayer_.setReference(nullptr);
    referencePlayer_.setListening(false);
    {
        const juce::ScopedLock sl(referenceLock_);
        referencePath_.clear();
        referenceStatus_.clear();
    }
    markNonParameterStateChanged();
}

copilot::reference::ReferencePtr KhensuCopilotProcessor::getReference() const { return reference_; }

juce::String KhensuCopilotProcessor::getReferencePath() const
{
    const juce::ScopedLock sl(referenceLock_);
    return referencePath_;
}

juce::String KhensuCopilotProcessor::getReferenceStatus() const
{
    const juce::ScopedLock sl(referenceLock_);
    return referenceStatus_;
}

void KhensuCopilotProcessor::setReferenceMatchMode(copilot::reference::ReferencePlayer::MatchMode mode)
{
    if (mode == referencePlayer_.matchMode()) return;
    referencePlayer_.setMatchMode(mode);
    markNonParameterStateChanged();
}

void KhensuCopilotProcessor::setReferenceForTesting(copilot::reference::ReferencePtr data)
{
    referenceGeneration_.fetch_add(1);
    referenceLoading_.store(false, std::memory_order_release);
    reference_ = data;
    referencePreparedRate_.store(data != nullptr ? data->sampleRate : 0.0, std::memory_order_release);
    referencePlayer_.setReference(data);
    const juce::ScopedLock sl(referenceLock_);
    referencePath_ = data != nullptr ? data->path : juce::String();
    referenceStatus_.clear();
}

// ---- VIS-9: palette --------------------------------------------------------------

void KhensuCopilotProcessor::setUiPalette(int palette)
{
    palette = juce::jlimit(0, 1, palette);
    if (uiPalette_.exchange(palette, std::memory_order_relaxed) != palette) markNonParameterStateChanged();
}

// ---- ENH-10 (4): Mix Hub Unmask --------------------------------------------------

bool KhensuCopilotProcessor::requestUnmask(const mixhub::MaskingConflict& conflict, juce::String& message)
{
    const auto self = getMixHubInstanceId();
    if (!conflict.involves(self)) {
        message = TRANS("Unmask works on a pair that includes this track.");
        return false;
    }
    mixhub::UnmaskRequest request;
    request.source = self;
    request.target = conflict.instanceA == self ? conflict.instanceB : conflict.instanceA;
    request.cut = mixhub::unmaskCutFor(conflict);
    const auto name = getHostTrackName();
    request.sourceName = name.isNotEmpty() ? name : TRANS("another track");
    getMixHub().postUnmask(request);
    const auto other = conflict.instanceA == self ? conflict.nameB : conflict.nameA;
    message = TRANS("Asked") + " " + other + " " + TRANS("to cut") + " " + juce::String(request.cut.gainDb, 1) +
              " dB " + TRANS("at") + " " + mixhub::formatHz(request.cut.freqHz) + ".";
    return true;
}

void KhensuCopilotProcessor::requestRemoveUnmask(juce::uint64 target)
{
    mixhub::UnmaskRequest request;
    request.source = getMixHubInstanceId();
    request.target = target;
    request.remove = true;
    getMixHub().postUnmask(request);
}

int KhensuCopilotProcessor::unmaskBandFor(juce::uint64 source) const
{
    const auto it = unmaskSlots_.find(source);
    return it != unmaskSlots_.end() ? it->second.band : 0;
}

void KhensuCopilotProcessor::processMixHubCommands()
{
    for (const auto& request : getMixHub().takeUnmaskRequests(getMixHubInstanceId()))
        applyUnmaskRequest(request);
}

void KhensuCopilotProcessor::applyUnmaskRequest(const mixhub::UnmaskRequest& request)
{
    auto& hub = getMixHub();
    const auto existing = unmaskSlots_.find(request.source);
    if (request.remove) {
        if (existing != unmaskSlots_.end()) {
            if (const auto* band = unmaskBand(existing->second.band)) {
                const copilot::ParamUndoHistory::ScopedTransaction step(undoHistory_, TRANS("Remove Unmask cut"));
                const auto& before = existing->second.before;
                setParamFromUi(band->freq, before[1]);
                setParamFromUi(band->gain, before[2]);
                setParamFromUi(band->q, before[3]);
                setParamFromUi(band->type, before[4]);
                setParamFromUi(band->kind, before[5]);
                setParamFromUi(band->mode, before[6]);
                setParamFromUi(band->dynOn, before[7]);
                setParamFromUi(band->on, before[0]);
                for (const char* id :
                     {band->on, band->freq, band->gain, band->q, band->type, band->kind, band->mode, band->dynOn})
                    clearAiSet(id);
            }
            unmaskSlots_.erase(existing);
        }
        hub.clearUnmaskStatus(request.source, request.target);
        return;
    }

    // The band this source's cut already holds, else a free one.
    const EqBandIds* band = existing != unmaskSlots_.end() ? unmaskBand(existing->second.band) : nullptr;
    if (band == nullptr)
        for (const auto* candidate : kUnmaskBands)
            if (readPlain(candidate->on) < 0.5f) {
                band = candidate;
                break;
            }
    mixhub::UnmaskStatus status;
    status.cut = request.cut;
    if (band == nullptr) {
        status.applied = false;
        status.note = TRANS("No free EQ band on this track - every built-in band is in use.");
        hub.setUnmaskStatus(request.source, request.target, status);
        return;
    }
    if (existing == unmaskSlots_.end()) {
        UnmaskSlot slot;
        slot.band = band->number;
        slot.before = {readPlain(band->on),   readPlain(band->freq), readPlain(band->gain), readPlain(band->q),
                       readPlain(band->type), readPlain(band->kind), readPlain(band->mode), readPlain(band->dynOn)};
        unmaskSlots_[request.source] = slot;
    }
    {
        const copilot::ParamUndoHistory::ScopedTransaction step(undoHistory_,
                                                                TRANS("Unmask cut for") + " " + request.sourceName);
        float lo = 0.0f, hi = 0.0f;
        const auto clampTo = [&lo, &hi](const char* id, float v) {
            return mixerchain::dspParamRange(id, lo, hi) ? juce::jlimit(lo, hi, v) : v;
        };
        setParamFromAI(band->type, static_cast<float>(static_cast<int>(mixerchain::EqBandShape::Bell)));
        // A plain stereo, static bell, whatever the band was left as.
        setParamFromAI(band->kind, static_cast<float>(static_cast<int>(mixerchain::EqBandKind::Shape)));
        setParamFromAI(band->mode, static_cast<float>(static_cast<int>(mixerchain::EqBandChannels::Stereo)));
        setParamFromAI(band->dynOn, 0.0f);
        setParamFromAI(band->freq, clampTo(band->freq, request.cut.freqHz));
        setParamFromAI(band->gain, clampTo(band->gain, request.cut.gainDb));
        setParamFromAI(band->q, clampTo(band->q, request.cut.q));
        setParamFromAI(band->on, 1.0f);
    }
    status.applied = true;
    status.band = band->number;
    status.note = TRANS("EQ band") + " " + juce::String(band->number) + ": " + juce::String(request.cut.gainDb, 1) +
                  " dB " + TRANS("at") + " " + mixhub::formatHz(request.cut.freqHz);
    hub.setUnmaskStatus(request.source, request.target, status);
}

// ---- UI-9: programs, user presets, A/B snapshots -----------------------------------

void KhensuCopilotProcessor::setCurrentProgram(int index)
{
    if (index < 0 || index >= static_cast<int>(programValues_.size())) return;
    currentProgram_.store(index, std::memory_order_relaxed);
    // LOW-21: ~110 setValueNotifyingHost calls run every parameter listener
    // and the wrapper's host notification - not on a host's audio thread.
    // Off the message thread only the request is recorded (atomics).
    if (!juce::MessageManager::existsAndIsCurrentThread()) {
        pendingProgram_.store(index, std::memory_order_release);
        requestAsyncWork();
        return;
    }
    pendingProgram_.store(-1, std::memory_order_relaxed);
    applyProgramNow(index);
}

void KhensuCopilotProcessor::applyProgramNow(int index)
{
    if (index < 0 || index >= static_cast<int>(programValues_.size())) return;
    for (const auto& [parameter, normalised] : programValues_[static_cast<size_t>(index)])
        if (parameter->getValue() != normalised) parameter->setValueNotifyingHost(normalised);
    const juce::ScopedLock sl(presetLock_);
    presetName_ = getProgramName(index);
}

const juce::String KhensuCopilotProcessor::getProgramName(int index)
{
    const auto& presets = copilot::presets::factoryPresets();
    if (index < 0 || index >= static_cast<int>(presets.size())) return {};
    return presets[static_cast<size_t>(index)].name;
}

juce::String KhensuCopilotProcessor::getCurrentPresetName() const
{
    const juce::ScopedLock sl(presetLock_);
    return presetName_;
}

juce::File KhensuCopilotProcessor::getUserPresetDirectory() const
{
    if (userPresetDirOverride_ != juce::File()) return userPresetDirOverride_;
    return khensu::presets::presetsDirectory();
}

juce::File KhensuCopilotProcessor::getLegacyUserPresetDirectory() const
{
    if (legacyPresetDirOverride_ != juce::File()) return legacyPresetDirOverride_;
    return juce::File(juce::String(juce::CharPointer_UTF8(AppPaths::dataDirectory().c_str())))
        .getChildFile("Copilot Presets");
}

std::vector<khensu::presets::ListedPreset> KhensuCopilotProcessor::listUserPresets() const
{
    const auto dir = getUserPresetDirectory();
    copilot::presets::migrateLegacyUserPresets(getLegacyUserPresetDirectory(), dir);
    return khensu::presets::listPresets(dir);
}

void KhensuCopilotProcessor::loadProgramFromUi(int index)
{
    if (index < 0 || index >= getNumPrograms()) return;
    const copilot::ParamUndoHistory::ScopedTransaction step(undoHistory_,
                                                            TRANS("Preset:") + " " + getProgramName(index));
    setCurrentProgram(index);
}

bool KhensuCopilotProcessor::saveUserPreset(const juce::String& name, juce::String& error)
{
    if (name.trim().isEmpty()) {
        error = TRANS("A preset needs a name.");
        return false;
    }
    const auto dir = getUserPresetDirectory();
    khensu::presets::ChainPreset preset;
    // Saving over a preset of the same name keeps what this plugin does not
    // own: its author, when it was made and the desktop rack's stages.
    if (auto existing = khensu::presets::loadPreset(khensu::presets::fileFor(dir, name))) {
        preset.author = existing->author;
        preset.created = existing->created;
        preset.stages = existing->stages;
    }
    preset.name = name.trim();
    preset.source = "Khensu Copilot";
    for (auto* parameter : snapshotParams_)
        preset.params[parameter->getParameterID()] = parameter->convertFrom0to1(parameter->getValue());
    juce::File written;
    if (!khensu::presets::save(preset, dir, written, error)) return false;
    {
        const juce::ScopedLock sl(presetLock_);
        presetName_ = preset.name;
    }
    markNonParameterStateChanged();
    return true;
}

bool KhensuCopilotProcessor::loadUserPreset(const juce::File& file, juce::String& error)
{
    auto preset = khensu::presets::loadPreset(file, &error);
    if (!preset.has_value()) return false;
    bool namesAny = false;
    for (auto* parameter : snapshotParams_)
        if (preset->params.count(parameter->getParameterID()) != 0) namesAny = true;
    if (!namesAny) {
        // A desktop-only chain: nothing here for the built-in DSP.
        error = TRANS("The preset holds no parameters for the built-in chain.");
        return false;
    }
    const copilot::ParamUndoHistory::ScopedTransaction step(undoHistory_, TRANS("Preset:") + " " + preset->name);
    for (auto* parameter : snapshotParams_) {
        const auto it = preset->params.find(parameter->getParameterID());
        const float normalised =
            it != preset->params.end() ? parameter->convertTo0to1(it->second) : parameter->getDefaultValue();
        if (parameter->getValue() == normalised) continue;
        parameter->beginChangeGesture();
        parameter->setValueNotifyingHost(normalised);
        parameter->endChangeGesture();
    }
    {
        const juce::ScopedLock sl(presetLock_);
        presetName_ = preset->name;
    }
    markNonParameterStateChanged();
    return true;
}

std::vector<float> KhensuCopilotProcessor::captureSnapshot() const
{
    std::vector<float> values;
    values.reserve(snapshotParams_.size());
    for (auto* parameter : snapshotParams_)
        values.push_back(parameter->convertFrom0to1(parameter->getValue()));
    return values;
}

void KhensuCopilotProcessor::loadSnapshot(const std::vector<float>& plainValues)
{
    if (plainValues.size() != snapshotParams_.size()) return;
    for (size_t i = 0; i < snapshotParams_.size(); ++i) {
        auto* parameter = snapshotParams_[i];
        const float normalised = parameter->convertTo0to1(plainValues[i]);
        if (parameter->getValue() == normalised) continue;
        parameter->beginChangeGesture();
        parameter->setValueNotifyingHost(normalised);
        parameter->endChangeGesture();
    }
}

void KhensuCopilotProcessor::switchSnapshot(int slot)
{
    slot = juce::jlimit(0, 1, slot);
    const int from = activeSnapshot_.load(std::memory_order_relaxed);
    if (slot == from) return;
    // UX2-6b: one step; undo switches back, which restores both sides.
    undoHistory_.performCustom(
        TRANS("Snapshot") + " " + (slot == 0 ? "A" : "B"), [this, slot] { switchSnapshotNow(slot); },
        [this, from] { switchSnapshotNow(from); });
}

void KhensuCopilotProcessor::switchSnapshotNow(int slot)
{
    slot = juce::jlimit(0, 1, slot);
    if (slot == activeSnapshot_.load(std::memory_order_relaxed)) return;
    auto live = captureSnapshot();
    std::vector<float> other;
    {
        const juce::ScopedLock sl(presetLock_);
        // The other side starts as a copy of this one the first time.
        other = otherSnapshot_.size() == live.size() ? otherSnapshot_ : live;
        otherSnapshot_ = live;
    }
    activeSnapshot_.store(slot, std::memory_order_relaxed);
    clearLiveFix(); // the live fix's base belongs to the side it was applied on
    loadSnapshot(other);
    markNonParameterStateChanged();
}

void KhensuCopilotProcessor::copyActiveSnapshotToOther()
{
    auto live = captureSnapshot();
    {
        const juce::ScopedLock sl(presetLock_);
        otherSnapshot_ = std::move(live);
    }
    markNonParameterStateChanged();
}

juce::String KhensuCopilotProcessor::snapshotToString(const std::vector<float>& plainValues) const
{
    // id=value pairs in parameter order; 9 decimals round-trip a float
    // exactly, so a save -> load -> save is byte-stable.
    if (plainValues.size() != snapshotParams_.size()) return {};
    juce::StringArray parts;
    for (size_t i = 0; i < plainValues.size(); ++i)
        parts.add(snapshotParams_[i]->getParameterID() + "=" + juce::String(static_cast<double>(plainValues[i]), 9));
    return parts.joinIntoString(",");
}

std::vector<float> KhensuCopilotProcessor::snapshotFromString(const juce::String& text) const
{
    if (text.isEmpty()) return {};
    std::vector<float> values;
    values.reserve(snapshotParams_.size());
    // An id the text does not name takes its default - except the late
    // controls (MED-06): a snapshot saved before they were in it never
    // switched them, so they keep the live value instead of jumping (the EQ
    // design of a migrated v5 project, the limiter link, the oversampling).
    for (size_t i = 0; i < snapshotParams_.size(); ++i) {
        auto* parameter = snapshotParams_[i];
        values.push_back(parameter->convertFrom0to1(i >= firstLateSnapshotParam_ ? parameter->getValue()
                                                                                 : parameter->getDefaultValue()));
    }
    for (const auto& entry : juce::StringArray::fromTokens(text, ",", "")) {
        const auto id = entry.upToFirstOccurrenceOf("=", false, false);
        const auto valueText = entry.fromFirstOccurrenceOf("=", false, false);
        const float value = valueText.getFloatValue();
        if (!std::isfinite(value)) continue;
        for (size_t i = 0; i < snapshotParams_.size(); ++i)
            if (snapshotParams_[i]->getParameterID() == id) {
                const auto range = snapshotParams_[i]->getNormalisableRange();
                values[i] = juce::jlimit(range.start, range.end, value);
            }
    }
    return values;
}

// ---- UI-8: editor view --------------------------------------------------------------

KhensuCopilotProcessor::EditorViewState KhensuCopilotProcessor::getEditorViewState() const noexcept
{
    EditorViewState state;
    state.compact = viewCompact_.load(std::memory_order_relaxed);
    state.size = static_cast<ViewSize>(juce::jlimit(0, 2, viewSize_.load(std::memory_order_relaxed)));
    state.tab = viewTab_.load(std::memory_order_relaxed);
    state.width = viewWidth_.load(std::memory_order_relaxed);
    state.height = viewHeight_.load(std::memory_order_relaxed);
    return state;
}

void KhensuCopilotProcessor::setEditorViewState(const EditorViewState& state)
{
    if (state == getEditorViewState()) return;
    viewCompact_.store(state.compact, std::memory_order_relaxed);
    viewSize_.store(static_cast<int>(state.size), std::memory_order_relaxed);
    viewTab_.store(juce::jmax(0, state.tab), std::memory_order_relaxed);
    const bool sized = state.width > 0 && state.height > 0;
    viewWidth_.store(sized ? state.width : 0, std::memory_order_relaxed);
    viewHeight_.store(sized ? state.height : 0, std::memory_order_relaxed);
    // Not marked as a project edit: switching a tab must not make the host
    // ask to save. The view is saved with the next save.
}

} // namespace khensu

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new khensu::KhensuCopilotProcessor(); }
