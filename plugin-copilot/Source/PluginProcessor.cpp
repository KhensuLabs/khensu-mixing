// plugin-copilot/Source/PluginProcessor.cpp
#include "PluginProcessorInternal.h"

namespace khensu {
using namespace processor_detail;


KhensuCopilotProcessor::KhensuCopilotProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts_(*this, nullptr, "KhensuCopilotState", createParameterLayout())
{
    liveProcessorInstances.fetch_add(1);
    // FIX-7: the plugin's bridges prove who answers on the service port
    // themselves; armed here too so a host-side probe made before any
    // ServiceClient::bridge() call is already gated.
    copilot::ServiceClient::armIdentityGate();
    // CE-ENG-4: local crash records for faults inside this module (chained
    // in front of the host's handler, never replacing it; nothing uploaded).
    plugincrash::acquire(KHENSU_VERSION_STRING);

    // Create the weak-reference master here, on the message thread (audit
    // L12): JUCE initialises it lazily and unsynchronised, so the first
    // WeakReference must not be made on the transport thread. Every async
    // path copies this one.
    weakThis_ = this;

    for (auto& flag : aiSetFlags_) flag.store(false, std::memory_order_relaxed);

    {
        const std::lock_guard<std::mutex> lock(instanceIdRegistryMutex());
        do {
            instanceId_ = juce::Uuid().toDashedString();
        } while (!instanceIdRegistry().insert(instanceId_).second);
    }
    transportController_->setInstanceId(instanceId_);

    // A hosted plugin re-reporting its latency (possibly from its own audio
    // callback) re-reports ours from the message thread (AUDIT-026). Off the
    // message thread only a flag is set (MED-01): no message is posted from
    // an audio callback.
    hostedPlugins_.setLatencyChangedCallback([this] { requestAsyncWork(); });

    pHpfOn_ = apvts_.getRawParameterValue(ParamIDs::hpfOn);
    pHpfFreq_ = apvts_.getRawParameterValue(ParamIDs::hpfFreq);
    pLpfOn_ = apvts_.getRawParameterValue(ParamIDs::lpfOn);
    pLpfFreq_ = apvts_.getRawParameterValue(ParamIDs::lpfFreq);
    pEqOn_ = apvts_.getRawParameterValue(ParamIDs::eqOn);
    pEqFreq_ = apvts_.getRawParameterValue(ParamIDs::eqFreq);
    pEqGainDb_ = apvts_.getRawParameterValue(ParamIDs::eqGainDb);
    pEqQ_ = apvts_.getRawParameterValue(ParamIDs::eqQ);
    pEq2On_ = apvts_.getRawParameterValue(ParamIDs::eq2On);
    pEq2Freq_ = apvts_.getRawParameterValue(ParamIDs::eq2Freq);
    pEq2GainDb_ = apvts_.getRawParameterValue(ParamIDs::eq2GainDb);
    pEq2Q_ = apvts_.getRawParameterValue(ParamIDs::eq2Q);
    pEq3On_ = apvts_.getRawParameterValue(ParamIDs::eq3On);
    pEq3Freq_ = apvts_.getRawParameterValue(ParamIDs::eq3Freq);
    pEq3GainDb_ = apvts_.getRawParameterValue(ParamIDs::eq3GainDb);
    pEq3Q_ = apvts_.getRawParameterValue(ParamIDs::eq3Q);
    pCompOn_ = apvts_.getRawParameterValue(ParamIDs::compOn);
    pCompThreshDb_ = apvts_.getRawParameterValue(ParamIDs::compThreshDb);
    pCompRatio_ = apvts_.getRawParameterValue(ParamIDs::compRatio);
    pCompAttackMs_ = apvts_.getRawParameterValue(ParamIDs::compAttackMs);
    pCompReleaseMs_ = apvts_.getRawParameterValue(ParamIDs::compReleaseMs);
    pCompMultiband_ = apvts_.getRawParameterValue(ParamIDs::compMultiband);
    pCompLowThreshDb_ = apvts_.getRawParameterValue(ParamIDs::compLowThreshDb);
    pCompMidThreshDb_ = apvts_.getRawParameterValue(ParamIDs::compMidThreshDb);
    pCompHighThreshDb_ = apvts_.getRawParameterValue(ParamIDs::compHighThreshDb);
    pCrossoverLowFreq_ = apvts_.getRawParameterValue(ParamIDs::crossoverLowFreq);
    pCrossoverHighFreq_ = apvts_.getRawParameterValue(ParamIDs::crossoverHighFreq);
    pOutGainDb_ = apvts_.getRawParameterValue(ParamIDs::outGainDb);
    pLimOn_ = apvts_.getRawParameterValue(ParamIDs::limOn);
    pLimThreshDb_ = apvts_.getRawParameterValue(ParamIDs::limThreshDb);
    pChainMix_ = apvts_.getRawParameterValue(ParamIDs::chainMix);
    pBypass_ = apvts_.getRawParameterValue(ParamIDs::bypass);
    pEqType_ = apvts_.getRawParameterValue(ParamIDs::eqType);
    pEq2Type_ = apvts_.getRawParameterValue(ParamIDs::eq2Type);
    pEq3Type_ = apvts_.getRawParameterValue(ParamIDs::eq3Type);
    pDeessOn_ = apvts_.getRawParameterValue(ParamIDs::deessOn);
    pDeessFreq_ = apvts_.getRawParameterValue(ParamIDs::deessFreq);
    pDeessThreshDb_ = apvts_.getRawParameterValue(ParamIDs::deessThreshDb);
    pDeessRangeDb_ = apvts_.getRawParameterValue(ParamIDs::deessRangeDb);
    pFixAmount_ = apvts_.getRawParameterValue(ParamIDs::fixAmount);
    pAbBlend_ = apvts_.getRawParameterValue(ParamIDs::abBlend);
    pLimLink_ = apvts_.getRawParameterValue(ParamIDs::limLink);
    pSatOversampling_ = apvts_.getRawParameterValue(ParamIDs::satOversampling);
    if (pSatOversampling_ != nullptr)
        satOversamplingForDsp_.store(pSatOversampling_->load(std::memory_order_relaxed), std::memory_order_relaxed);

    // Any change to an AI-set parameter that did not come from setParamFromAI
    // clears its AI dot (PLG-20): typed values, arrow keys, host automation
    // and desktop pushes, not only a mouse drag on the knob.
    const auto& allParameters = getParameters();
    parameterToDspIndex_.assign(static_cast<size_t>(allParameters.size()), -1);
    for (int i = 0; i < kNumDspParams; ++i)
        if (auto* parameter = apvts_.getParameter(kDspParamIds[static_cast<size_t>(i)])) {
            const int index = parameter->getParameterIndex();
            if (index >= 0 && index < static_cast<int>(parameterToDspIndex_.size()))
                parameterToDspIndex_[static_cast<size_t>(index)] = i;
            parameter->addListener(this);
        }
    // OVH-8: moving the Amount re-applies the live fix (on the message thread).
    if (auto* amount = apvts_.getParameter(ParamIDs::fixAmount)) {
        fixAmountParamIndex_ = amount->getParameterIndex();
        amount->addListener(this);
    }

    // UI-9: what a preset / snapshot covers, and every factory preset as
    // normalised values resolved now - setCurrentProgram never allocates.
    for (const char* id : kDspParamIds)
        if (auto* parameter = apvts_.getParameter(id)) snapshotParams_.push_back(parameter);
    if (auto* mix = apvts_.getParameter(ParamIDs::chainMix)) snapshotParams_.push_back(mix);
    // MED-06: user-facing controls outside kDspParamIds (which also drives
    // the AI dots and Apply all), so a snapshot, a preset and a factory
    // program carry them too. Appended last: a saved snapshot string or
    // preset without them still parses.
    firstLateSnapshotParam_ = snapshotParams_.size();
    for (const char* id : {ParamIDs::eqVintage, ParamIDs::satOversampling, ParamIDs::limLink})
        if (auto* parameter = apvts_.getParameter(id)) snapshotParams_.push_back(parameter);
    for (const auto& preset : copilot::presets::factoryPresets()) {
        std::vector<std::pair<juce::RangedAudioParameter*, float>> values;
        for (auto* parameter : snapshotParams_) {
            float normalised = parameter->getDefaultValue();
            for (const auto& [id, plain] : preset.values)
                if (parameter->getParameterID() == id) normalised = parameter->convertTo0to1(plain);
            values.emplace_back(parameter, normalised);
        }
        programValues_.push_back(std::move(values));
    }

    CopilotCorrectiveDsp::Parameters dspParams;
    dspParams.chainMix = pChainMix_;
    dspParams.hpfOn = pHpfOn_;
    dspParams.hpfFreq = pHpfFreq_;
    dspParams.lpfOn = pLpfOn_;
    dspParams.lpfFreq = pLpfFreq_;
    dspParams.eqOn = pEqOn_;
    dspParams.eqFreq = pEqFreq_;
    dspParams.eqGainDb = pEqGainDb_;
    dspParams.eqQ = pEqQ_;
    dspParams.eq2On = pEq2On_;
    dspParams.eq2Freq = pEq2Freq_;
    dspParams.eq2GainDb = pEq2GainDb_;
    dspParams.eq2Q = pEq2Q_;
    dspParams.eq3On = pEq3On_;
    dspParams.eq3Freq = pEq3Freq_;
    dspParams.eq3GainDb = pEq3GainDb_;
    dspParams.eq3Q = pEq3Q_;
    dspParams.compOn = pCompOn_;
    dspParams.compThreshDb = pCompThreshDb_;
    dspParams.compRatio = pCompRatio_;
    dspParams.compAttackMs = pCompAttackMs_;
    dspParams.compReleaseMs = pCompReleaseMs_;
    dspParams.compMultiband = pCompMultiband_;
    dspParams.compLowThreshDb = pCompLowThreshDb_;
    dspParams.compMidThreshDb = pCompMidThreshDb_;
    dspParams.compHighThreshDb = pCompHighThreshDb_;
    dspParams.crossoverLowFreq = pCrossoverLowFreq_;
    dspParams.crossoverHighFreq = pCrossoverHighFreq_;
    dspParams.outGainDb = pOutGainDb_;
    dspParams.eqType = pEqType_;
    dspParams.eq2Type = pEq2Type_;
    dspParams.eq3Type = pEq3Type_;
    dspParams.deessOn = pDeessOn_;
    dspParams.deessFreq = pDeessFreq_;
    dspParams.deessThreshDb = pDeessThreshDb_;
    dspParams.deessRangeDb = pDeessRangeDb_;
    // STU-10 (state v5).
    for (size_t b = 0; b < dspParams.bands.size(); ++b) {
        const auto& ids = mixerchain::kEqBandParamIds[b];
        auto& band = dspParams.bands[b];
        if (b >= 3) {
            band.on = apvts_.getRawParameterValue(ids.on);
            band.freq = apvts_.getRawParameterValue(ids.freq);
            band.gainDb = apvts_.getRawParameterValue(ids.gain);
            band.q = apvts_.getRawParameterValue(ids.q);
            band.type = apvts_.getRawParameterValue(ids.type);
        }
        band.kind = apvts_.getRawParameterValue(ids.kind);
        band.mode = apvts_.getRawParameterValue(ids.mode);
        band.dynOn = apvts_.getRawParameterValue(ids.dynOn);
        band.dynThreshDb = apvts_.getRawParameterValue(ids.dynThreshDb);
        band.dynRangeDb = apvts_.getRawParameterValue(ids.dynRangeDb);
        band.dynAttackMs = apvts_.getRawParameterValue(ids.dynAttackMs);
        band.dynReleaseMs = apvts_.getRawParameterValue(ids.dynReleaseMs);
    }
    dspParams.tsOn = apvts_.getRawParameterValue(ParamIDs::tsOn);
    dspParams.tsAttackDb = apvts_.getRawParameterValue(ParamIDs::tsAttackDb);
    dspParams.tsSustainDb = apvts_.getRawParameterValue(ParamIDs::tsSustainDb);
    dspParams.tsAttackMs = apvts_.getRawParameterValue(ParamIDs::tsAttackMs);
    dspParams.tsReleaseMs = apvts_.getRawParameterValue(ParamIDs::tsReleaseMs);
    dspParams.satOn = apvts_.getRawParameterValue(ParamIDs::satOn);
    dspParams.satDriveDb = apvts_.getRawParameterValue(ParamIDs::satDriveDb);
    dspParams.satWarmth = apvts_.getRawParameterValue(ParamIDs::satWarmth);
    dspParams.satMix = apvts_.getRawParameterValue(ParamIDs::satMix);
    dspParams.satTrimDb = apvts_.getRawParameterValue(ParamIDs::satTrimDb);
    dspParams.bassMonoOn = apvts_.getRawParameterValue(ParamIDs::bassMonoOn);
    dspParams.bassMonoFreq = apvts_.getRawParameterValue(ParamIDs::bassMonoFreq);
    dspParams.widthOn = apvts_.getRawParameterValue(ParamIDs::widthOn);
    dspParams.widthAmount = apvts_.getRawParameterValue(ParamIDs::widthAmount);
    dspParams.eqVintage = apvts_.getRawParameterValue(ParamIDs::eqVintage);
    dspParams.satCurve = apvts_.getRawParameterValue(ParamIDs::satCurve);
    dspParams.satSoftClip = apvts_.getRawParameterValue(ParamIDs::satSoftClip);
    dspParams.satAutoGain = apvts_.getRawParameterValue(ParamIDs::satAutoGain);
    // LOW-04: the DSP reads the processor's copy, which holds still during an
    // offline render (see satOversamplingForDsp_).
    dspParams.satOversampling = &satOversamplingForDsp_;
    correctiveDsp_.bindParameters(dspParams);

    // Transport sync: owned worker POSTs playhead + meter state at ~5 Hz so the
    // desktop app can follow the DAW. Joined in the destructor - no detached
    // threads, no use-after-free window. It stays idle until prepareToPlay has
    // run once, so DAW plugin scans don't generate HTTP traffic.
    transportController_->startThread();

    // Retirement reaper (audit ARCH-04): frees retired chain snapshots from
    // the message thread instead of waiting for the next chain mutation.
    startTimer(kReaperPeriodMs);
    // MED-01: work requested off the message thread, polled here.
    asyncPollTimer_.startTimerHz(kAsyncPollHz);
}

KhensuCopilotProcessor::~KhensuCopilotProcessor()
{
    asyncPollTimer_.stopTimer();
    stopTimer();
    referenceCancel_->store(true, std::memory_order_release); // ENH-10: a decode in flight is dropped
    {
        const juce::ScopedLock lock(fixWriterLock_);
        fixWriter_.cancel(gestureMailbox_);
    }
    gestureTimer_.stopTimer();
    gestureMailbox_.deliver(gestureSink_); // close any open host gesture
    cancelPendingUpdate();
    // MED-08: a hosted-chain restore still stepping through its slots stops;
    // its queued steps and create callbacks find the generation moved on (and
    // the processor gone - they hold a weak reference).
    hostedRestoreGeneration_.fetch_add(1, std::memory_order_acq_rel);
    closeAllHostedEditors();
    for (int i = 0; i < kNumDspParams; ++i)
        if (auto* parameter = apvts_.getParameter(kDspParamIds[static_cast<size_t>(i)])) parameter->removeListener(this);
    if (auto* amount = apvts_.getParameter(ParamIDs::fixAmount)) amount->removeListener(this);
    {
        const std::lock_guard<std::mutex> lock(instanceIdRegistryMutex());
        const juce::ScopedLock sl(instanceIdLock_);
        instanceIdRegistry().erase(instanceId_);
    }

    // HIGH-03: the host's message thread waits at most kUnloadBudgetMs in
    // total. 1) Signal every worker first, so they all wind down in parallel:
    // the live analysis thread, both editor pools (each long job polls
    // ThreadPoolJob::shouldExit() between <= 3 s requests, short jobs use
    // <= 2.5 s requests), the transport worker (cut off from this processor
    // first, so it can no longer reach it) and the analysis refresh.
    liveAnalyzer_->requestStop();
    backgroundPool_->removeAllJobs(true, 0);
    shortJobPool_->removeAllJobs(true, 0);
    transportController_->requestStop();
    transportController_->detachProviders();
    analysisController_.beginShutdown();

    // 2) Wait for them against ONE deadline.
    const int budgetMs = unloadBudgetOverrideMs.load(std::memory_order_relaxed) > 0
                             ? unloadBudgetOverrideMs.load(std::memory_order_relaxed)
                             : kUnloadBudgetMs;
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(budgetMs);
    const auto remainingMs = [deadline] {
        const auto now = juce::Time::getMillisecondCounter();
        return now >= deadline ? 0 : static_cast<int>(deadline - now);
    };

    // 3) Whatever is still running at the deadline is handed to the
    // UnloadReaper with the module pinned: it finishes on its own thread and
    // is destroyed there - never force-killed inside the host (a thread that
    // may hold a heap, WinINet or SQLite lock), never joined here.
    if (!liveAnalyzer_->waitForStop(remainingMs())) {
        // CPU-only, but a low-priority thread can be starved for seconds. It
        // writes the issue timeline, which goes with it.
        handOffUnfinished(std::move(liveAnalyzer_),
                          [](live::CopilotLiveAnalyzer& analyzer) { return !analyzer.isWorkerRunning(); },
                          issueTimeline_);
    }
    for (auto* pool : {&backgroundPool_, &shortJobPool_}) {
        if ((*pool)->removeAllJobs(true, remainingMs())) {
            pool->reset(); // idle threads stop at once
            continue;
        }
        juce::Logger::writeToLog("Khensu Copilot: a background job did not stop within the unload budget; "
                                 "leaving its thread to finish instead of killing it");
        handOffUnfinished(std::move(*pool), [](juce::ThreadPool& p) { return p.getNumJobs() == 0; });
    }
    // The transport worker's wait() was interrupted above; only an HTTP call
    // in flight keeps it, and it no longer touches this processor.
    if (!transportController_->waitForThreadToExit(remainingMs()))
        handOffUnfinished(std::move(transportController_),
                          [](CopilotTransportController& t) { return !t.isThreadRunning(); });
    // The refresh worker runs on PluginWorkerPool (module pinned) and holds
    // its own shared State, so it may outlive the controller.
    juce::ignoreUnused(analysisController_.finishShutdown(remainingMs()));

    if (liveProcessorInstances.fetch_sub(1) == 1) {
        // The shared-core seek dispatcher and read-deadline thread join an
        // in-flight request (up to 1.5 s). They are process-lifetime objects
        // designed to be left running: once the module is pinned (the editor
        // ran, or something above was handed off) nothing has to stop them
        // before it unloads, so skip the join. Otherwise every worker that
        // used them has stopped above and they stop at once (audit L1); only
        // a seek request still in flight could hold this.
        if (!isPluginModulePinned()) ipc::HttpServiceBridge::shutdownBackgroundWorkers();
    }

    // LAST: the crash handler stays installed until every pool and thread
    // above has stopped (or been leaked), so a crash during the teardown is
    // still reported.
    plugincrash::release();
}

juce::AudioProcessorValueTreeState::ParameterLayout KhensuCopilotProcessor::createParameterLayout()
{
    using FloatParam = juce::AudioParameterFloat;
    using BoolParam = juce::AudioParameterBool;
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    auto logRange = [](float lo, float hi) { return juce::NormalisableRange<float>(lo, hi, 0.0f, 0.35f); };
    // Continuous (log) ranges print 2 decimals so value -> text -> value ->
    // text round-trips exactly (clap-validator param-conversions, CE-DAW-2);
    // the default 7-decimal text drifted in the last digit.
    const auto logAttributes = juce::AudioParameterFloatAttributes()
                                   .withStringFromValueFunction([](float v, int) { return juce::String(v, 2); })
                                   .withValueFromStringFunction([](const juce::String& t) { return t.getFloatValue(); });
    // LOW-22: units for host automation lanes and generic editors. A label
    // is shown beside the value text; it changes no id, range or state.
    // (Percent parameters already print "%" in their text.)
    const auto hzAttributes = logAttributes.withLabel("Hz");
    const auto msAttributes = logAttributes.withLabel("ms");
    const auto dbAttributes = juce::AudioParameterFloatAttributes().withLabel("dB");

    // MED-18 / Audit L-11: every parameter carries a version hint (AU requires
    // one; JUCE asserts without it). The hint never enters a parameter's id:
    // VST3 and CLAP hash the string id, and saved state keys PARAM nodes by it.
    // Parameters are tagged with the state version that introduced them (1, 3,
    // 5, 6) so AU automation stays monotonic across releases.
    const auto pid = [](const char* id, int versionHint = kParameterVersionHint) {
        return juce::ParameterID{id, versionHint};
    };

    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::hpfOn), "HPF On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::hpfFreq), "HPF Freq", logRange(20.0f, 1000.0f), 80.0f, hzAttributes));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::lpfOn), "LPF On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::lpfFreq), "LPF Freq", logRange(1000.0f, 20000.0f), 18000.0f, hzAttributes));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::eqOn), "EQ On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::eqFreq), "EQ Freq", logRange(60.0f, 16000.0f), 1000.0f, hzAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::eqGainDb), "EQ Gain",
                                            juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f, dbAttributes));
    layout.add(
        std::make_unique<FloatParam>(pid(ParamIDs::eqQ), "EQ Q", juce::NormalisableRange<float>(0.3f, 8.0f, 0.01f), 1.0f));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::eq2On), "EQ2 On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::eq2Freq), "EQ2 Freq", logRange(60.0f, 16000.0f), 1000.0f, hzAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::eq2GainDb), "EQ2 Gain",
                                            juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f, dbAttributes));
    layout.add(
        std::make_unique<FloatParam>(pid(ParamIDs::eq2Q), "EQ2 Q", juce::NormalisableRange<float>(0.3f, 8.0f, 0.01f), 1.0f));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::eq3On), "EQ3 On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::eq3Freq), "EQ3 Freq", logRange(60.0f, 16000.0f), 1000.0f, hzAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::eq3GainDb), "EQ3 Gain",
                                            juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f, dbAttributes));
    layout.add(
        std::make_unique<FloatParam>(pid(ParamIDs::eq3Q), "EQ3 Q", juce::NormalisableRange<float>(0.3f, 8.0f, 0.01f), 1.0f));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::compOn), "Comp On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::compThreshDb), "Comp Threshold",
                                            juce::NormalisableRange<float>(-48.0f, 0.0f, 0.1f), -18.0f, dbAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::compRatio), "Comp Ratio",
                                            juce::NormalisableRange<float>(1.0f, 20.0f, 0.1f), 4.0f));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::compAttackMs), "Comp Attack", logRange(0.1f, 200.0f), 5.0f, msAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::compReleaseMs), "Comp Release", logRange(5.0f, 1000.0f), 100.0f, msAttributes));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::compMultiband), "Comp Multiband", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::compLowThreshDb), "Comp Low Threshold",
                                            juce::NormalisableRange<float>(-48.0f, 0.0f, 0.1f), -18.0f, dbAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::compMidThreshDb), "Comp Mid Threshold",
                                            juce::NormalisableRange<float>(-48.0f, 0.0f, 0.1f), -18.0f, dbAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::compHighThreshDb), "Comp High Threshold",
                                            juce::NormalisableRange<float>(-48.0f, 0.0f, 0.1f), -18.0f, dbAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::crossoverLowFreq), "Crossover Low Freq", logRange(20.0f, 1000.0f),
                                            200.0f, hzAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::crossoverHighFreq), "Crossover High Freq",
                                            logRange(1000.0f, 20000.0f), 2500.0f, hzAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::outGainDb), "Output Gain",
                                            juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f, dbAttributes));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::limOn), "Limiter On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::limThreshDb), "Limiter Threshold",
                                            juce::NormalisableRange<float>(-12.0f, 0.0f, 0.1f), -1.0f, dbAttributes));
    // Chain-level dry/wet - 1.0 = fully processed. Lower values blend the
    // untouched input back in (true parallel processing: the chain is
    // zero-latency, so dry and wet stay sample-aligned).
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::chainMix), "Chain Mix",
                                            juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::bypass), "Global Bypass", false));

    // ---- State v3 (OVH-8): appended, so a v2 project loads them at defaults.
    const juce::StringArray shapes{"Bell", "Low shelf", "High shelf"};
    layout.add(std::make_unique<juce::AudioParameterChoice>(pid(ParamIDs::eqType, 3), "EQ Shape", shapes, 0));
    layout.add(std::make_unique<juce::AudioParameterChoice>(pid(ParamIDs::eq2Type, 3), "EQ2 Shape", shapes, 0));
    layout.add(std::make_unique<juce::AudioParameterChoice>(pid(ParamIDs::eq3Type, 3), "EQ3 Shape", shapes, 0));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::deessOn, 3), "De-esser On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::deessFreq, 3), "De-esser Freq", logRange(2000.0f, 12000.0f), 6500.0f,
                                            hzAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::deessThreshDb, 3), "De-esser Threshold",
                                            juce::NormalisableRange<float>(-60.0f, 0.0f, 0.1f), -30.0f, dbAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::deessRangeDb, 3), "De-esser Range",
                                            juce::NormalisableRange<float>(0.0f, 24.0f, 0.1f), 6.0f, dbAttributes));
    // Percent text that round-trips exactly (clap-validator param-conversions).
    const auto percentAttributes =
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction([](float v, int) { return juce::String(juce::roundToInt(v * 100.0f)) + " %"; })
            .withValueFromStringFunction([](const juce::String& t) { return t.getFloatValue() / 100.0f; });
    // Audit M-4: fixAmount rewrites other parameters asynchronously (meta-parameter),
    // so host automation would create feedback loops with the host's own lanes.
    const auto fixAmountAttributes =
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction([](float v, int) { return juce::String(juce::roundToInt(v * 100.0f)) + " %"; })
            .withValueFromStringFunction([](const juce::String& t) { return t.getFloatValue() / 100.0f; })
            .withAutomatable(false)
            .withMeta(true);
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::fixAmount, 3), "Fix Amount",
                                            juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f, fixAmountAttributes));

    // ---- State v5 (STU-10): appended after fix_amount - no earlier id,
    // range or choice list changed, so a host's automation still lands - and
    // a v4 project loads every one of them at its default (off / plain).
    // Order = copilot_params::makeV5DspParamIds().
    const auto bandName = [](int number, const char* what) {
        return (number == 1 ? juce::String("EQ") : "EQ" + juce::String(number)) + " " + what;
    };
    for (int b = 3; b < mixerchain::kNumEqBands; ++b) {
        const auto& ids = mixerchain::kEqBandParamIds[b];
        layout.add(std::make_unique<BoolParam>(pid(ids.on, 5), bandName(ids.number, "On"), false));
        layout.add(std::make_unique<FloatParam>(pid(ids.freq, 5), bandName(ids.number, "Freq"), logRange(60.0f, 16000.0f), 1000.0f,
                                                hzAttributes));
        layout.add(std::make_unique<FloatParam>(pid(ids.gain, 5), bandName(ids.number, "Gain"),
                                                juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f, dbAttributes));
        layout.add(std::make_unique<FloatParam>(pid(ids.q, 5), bandName(ids.number, "Q"),
                                                juce::NormalisableRange<float>(0.3f, 8.0f, 0.01f), 1.0f));
        layout.add(std::make_unique<juce::AudioParameterChoice>(pid(ids.type, 5), bandName(ids.number, "Shape"), shapes, 0));
    }
    const juce::StringArray kinds{"Shape", "Notch", "High-pass", "Low-pass"};
    const juce::StringArray channelModes{"Stereo", "Mid", "Side"};
    for (const auto& ids : mixerchain::kEqBandParamIds) {
        layout.add(std::make_unique<juce::AudioParameterChoice>(pid(ids.kind, 5), bandName(ids.number, "Filter"), kinds, 0));
        layout.add(std::make_unique<juce::AudioParameterChoice>(pid(ids.mode, 5), bandName(ids.number, "Channels"), channelModes, 0));
        layout.add(std::make_unique<BoolParam>(pid(ids.dynOn, 5), bandName(ids.number, "Dynamic"), false));
        layout.add(std::make_unique<FloatParam>(pid(ids.dynThreshDb, 5), bandName(ids.number, "Dyn Threshold"),
                                                juce::NormalisableRange<float>(-60.0f, 0.0f, 0.1f), -30.0f, dbAttributes));
        layout.add(std::make_unique<FloatParam>(pid(ids.dynRangeDb, 5), bandName(ids.number, "Dyn Range"),
                                                juce::NormalisableRange<float>(0.0f, 24.0f, 0.1f), 6.0f, dbAttributes));
        layout.add(std::make_unique<FloatParam>(pid(ids.dynAttackMs, 5), bandName(ids.number, "Dyn Attack"), logRange(0.1f, 200.0f),
                                                5.0f, msAttributes));
        layout.add(std::make_unique<FloatParam>(pid(ids.dynReleaseMs, 5), bandName(ids.number, "Dyn Release"),
                                                logRange(5.0f, 2000.0f), 120.0f, msAttributes));
    }
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::tsOn, 5), "Transient On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::tsAttackDb, 5), "Transient Attack Gain",
                                            juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f, dbAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::tsSustainDb, 5), "Transient Sustain Gain",
                                            juce::NormalisableRange<float>(-24.0f, 24.0f, 0.1f), 0.0f, dbAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::tsAttackMs, 5), "Transient Attack", logRange(1.0f, 50.0f), 3.0f,
                                            msAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::tsReleaseMs, 5), "Transient Release", logRange(20.0f, 1000.0f), 200.0f,
                                            msAttributes));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::satOn, 5), "Saturation On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::satDriveDb, 5), "Saturation Drive",
                                            juce::NormalisableRange<float>(0.0f, 24.0f, 0.1f), 6.0f, dbAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::satWarmth, 5), "Saturation Warmth",
                                            juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.5f, percentAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::satMix, 5), "Saturation Mix",
                                            juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f, percentAttributes));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::satTrimDb, 5), "Saturation Trim",
                                            juce::NormalisableRange<float>(-24.0f, 6.0f, 0.1f), 0.0f, dbAttributes));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::bassMonoOn, 5), "Bass Mono On", false));
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::bassMonoFreq, 5), "Bass Mono Freq", logRange(40.0f, 300.0f), 120.0f,
                                            hzAttributes));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::widthOn, 5), "Width On", false));
    // STU-16: x0-5 (was x0-2): undoing a side cut to a fifth needs up to x5.
    // Skewed so unity stays at the centre of the knob and of a host's
    // automation lane; the state stores real values, so no migration.
    auto widthRange = juce::NormalisableRange<float>(0.0f, mixerchain::kMaxStereoWidth, 0.01f);
    widthRange.setSkewForCentre(1.0f);
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::widthAmount, 5), "Width", widthRange, 1.0f));
    // ---- State v6: the A/B blend (monitoring), appended so no earlier
    // parameter moves. A v5 state loads it at its default 1 (= B, the
    // processed output), which is how v5 sounded - no migration needed.
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::abBlend, 6), "A/B Blend",
                                            juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f, percentAttributes));
    // ---- State v6 (MH-1): the EQ bands' design - off = the matched design
    // (keeps a bell's shape up to Nyquist), on = the RBJ cookbook biquad every
    // band ran up to v5. migrateState turns it on for a v5 state.
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::eqVintage, 6), "EQ Vintage Curve", false));
    // ---- State v6: the saturation character (khensu/dsp/SaturationCurves.h)
    // and the live stage's oversampling. Auto gain is on for a new instance;
    // migrateState turns it off for a v5 state, which sounds as it did.
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        pid(ParamIDs::satCurve, 6), "Saturation Curve",
        juce::StringArray{"Classic", "Pure 2nd", "2nd-dominant", "Balanced 2nd+3rd", "Odd only"}, 0));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::satSoftClip, 6), "Saturation Soft Clip", false));
    layout.add(std::make_unique<BoolParam>(pid(ParamIDs::satAutoGain, 6), "Saturation Auto Gain", true));
    // Audit M-4: changing oversampling alters reported latency and crossfades
    // the output, so it must not be automated mid-playback by the host.
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        pid(ParamIDs::satOversampling, 6), "Saturation Oversampling", juce::StringArray{"Off", "2x", "4x"}, 0,
        juce::AudioParameterChoiceAttributes().withAutomatable(false)));
    // The output limiter's stereo link, appended last so no parameter moves.
    // 100 % (the default) is the fully linked limiter every earlier state
    // ran, so an old project sounds as it did.
    layout.add(std::make_unique<FloatParam>(pid(ParamIDs::limLink, 6), "Limiter Stereo Link",
                                            juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f, percentAttributes));
    return layout;
}

bool KhensuCopilotProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    // The DSP chain is prepared for 1 or 2 channels with matched in/out -
    // anything else (5.1, quad) would index past the prepared filter states.
    const auto in = layouts.getMainInputChannelSet();
    const auto out = layouts.getMainOutputChannelSet();
    if (in != out) return false;
    return in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
}

void KhensuCopilotProcessor::setParamFromUi(const char* paramId, float plainValue)
{
    // UX2-6b: a programmatic write is never an undo step of its own; the
    // caller's transaction (or the user's gesture around it) records it.
    const copilot::ParamUndoHistory::ScopedSuppress quiet(undoHistory_);
    if (auto* p = apvts_.getParameter(paramId)) {
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(plainValue));
        p->endChangeGesture();
    }
}

int KhensuCopilotProcessor::dspParamIndex(const char* paramId) noexcept
{
    for (int i = 0; i < kNumDspParams; ++i)
        if (std::strcmp(kDspParamIds[static_cast<size_t>(i)], paramId) == 0) return i;
    return -1;
}

bool KhensuCopilotProcessor::setAiFlag(int index, bool value) noexcept
{
    if (index < 0 || index >= kNumDspParams) return false;
    return aiSetFlags_[static_cast<size_t>(index)].exchange(value, std::memory_order_relaxed) != value;
}

void KhensuCopilotProcessor::setParamFromAI(const char* paramId, float plainValue)
{
    // The value change clears the flag through parameterValueChanged; set it
    // again afterwards so it ends up AI-set.
    setParamFromUi(paramId, plainValue);
    const int idx = dspParamIndex(paramId);
    if (idx >= 0) {
        setAiFlag(idx, true);
        markNonParameterStateChanged();
    }
}

void KhensuCopilotProcessor::applyAiParameterSet(const std::map<std::string, float>& params)
{
    const copilot::ParamUndoHistory::ScopedTransaction step(undoHistory_, TRANS("Apply chain"));
    // Stage switches the new set does not mention are turned off, so an
    // earlier Apply's stages do not stay on underneath this one (PLG-19).
    static constexpr const char* kStageSwitches[] = {ParamIDs::hpfOn,         ParamIDs::lpfOn,  ParamIDs::eqOn,
                                                     ParamIDs::eq2On,         ParamIDs::eq3On,  ParamIDs::compOn,
                                                     ParamIDs::compMultiband, ParamIDs::limOn,  ParamIDs::deessOn,
                                                     ParamIDs::eqType,        ParamIDs::eq2Type, ParamIDs::eq3Type};
    // STU-10: bands 4-6, every band's kind / channels / dynamic switch, and
    // the v5 stages go back to off / plain the same way.
    std::vector<const char*> switches(std::begin(kStageSwitches), std::end(kStageSwitches));
    for (int b = 0; b < mixerchain::kNumEqBands; ++b) {
        const auto& ids = mixerchain::kEqBandParamIds[b];
        if (b >= 3) switches.insert(switches.end(), {ids.on, ids.type});
        switches.insert(switches.end(), {ids.kind, ids.mode, ids.dynOn});
    }
    switches.insert(switches.end(), {ParamIDs::tsOn, ParamIDs::satOn, ParamIDs::bassMonoOn, ParamIDs::widthOn});
    for (const char* id : switches)
        if (params.count(id) == 0) {
            setParamFromUi(id, 0.0f);
            clearAiSet(id);
        }
    if (params.count(ParamIDs::outGainDb) == 0) {
        setParamFromUi(ParamIDs::outGainDb, 0.0f);
        clearAiSet(ParamIDs::outGainDb);
    }
    for (const auto& [id, value] : params) setParamFromAI(id.c_str(), value);
}

void KhensuCopilotProcessor::adjustOutGainFromAi(float deltaDb)
{
    if (!std::isfinite(deltaDb) || pOutGainDb_ == nullptr) return;
    const copilot::ParamUndoHistory::ScopedTransaction step(undoHistory_, TRANS("Suggestion: output gain"));
    setParamFromAI(ParamIDs::outGainDb, pOutGainDb_->load(std::memory_order_relaxed) + deltaDb);
}

void KhensuCopilotProcessor::parameterValueChanged(int parameterIndex, float)
{
    // Any thread (host automation arrives on the audio thread): atomics
    // only - off the message thread no message is posted (MED-01).
    if (parameterIndex == fixAmountParamIndex_ && fixAmountParamIndex_ >= 0) {
        if (liveFixActive_.load(std::memory_order_acquire) && !restoringState_.load(std::memory_order_acquire)) {
            pendingFixReapply_.store(true, std::memory_order_release);
            requestAsyncWork();
        }
        return;
    }
    if (parameterIndex < 0 || parameterIndex >= static_cast<int>(parameterToDspIndex_.size())) return;
    const int idx = parameterToDspIndex_[static_cast<size_t>(parameterIndex)];
    if (idx >= 0 && setAiFlag(idx, false)) markNonParameterStateChanged();
}

void KhensuCopilotProcessor::markNonParameterStateChanged() noexcept
{
    // Loading a state is not an edit: the host must not see the project as
    // modified by the load itself.
    if (restoringState_.load(std::memory_order_acquire)) return;
    if (juce::MessageManager::existsAndIsCurrentThread()) {
        updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
        return;
    }
    pendingNonParameterChange_.store(true, std::memory_order_release);
    requestAsyncWork();
}

void KhensuCopilotProcessor::requestAsyncWork() noexcept
{
    // MED-01: triggerAsyncUpdate() posts to the OS message queue under JUCE's
    // queue lock (and may grow it), so it is only used on the message thread.
    // Anywhere else - the audio thread above all - a flag is set, and
    // asyncPollTimer_ picks it up within one poll period.
    if (juce::MessageManager::existsAndIsCurrentThread())
        triggerAsyncUpdate();
    else
        asyncWorkPending_.store(true, std::memory_order_release);
}

void KhensuCopilotProcessor::pollAsyncWork()
{
    if (asyncWorkPending_.exchange(false, std::memory_order_acq_rel)) {
        handleAsyncUpdate();
        return;
    }
    // MED-17: a live-fix re-apply held back during an offline render runs
    // once the render is over.
    if (pendingFixReapply_.load(std::memory_order_acquire) && !isNonRealtime()) handleAsyncUpdate();
}

void KhensuCopilotProcessor::setUnloadBudgetMsForTesting(int ms) noexcept
{
    unloadBudgetOverrideMs.store(juce::jmax(0, ms), std::memory_order_relaxed);
}

void KhensuCopilotProcessor::setMixHubRoleOverride(const juce::String& role)
{
    if (mixHubTap_.getRoleOverride() == role) return;
    mixHubTap_.setRoleOverride(role);
    markNonParameterStateChanged();
}

mixerchain::FixTarget KhensuCopilotProcessor::fixTarget() const
{
    const auto chosen = mixHubTap_.getRoleOverride();
    const auto role = chosen.isNotEmpty() ? chosen : mixhub::guessRole(mixHubTap_.getTrackName(), mixhub::silentBands());
    return role == mixhub::kMixBusRole ? mixerchain::FixTarget::Master : mixerchain::FixTarget::Mix;
}

juce::String KhensuCopilotProcessor::getInstanceId() const
{
    const juce::ScopedLock sl(instanceIdLock_);
    return instanceId_;
}

void KhensuCopilotProcessor::adoptInstanceId(const juce::String& restoredId)
{
    if (restoredId.trim().isEmpty()) return;
    {
        const std::lock_guard<std::mutex> lock(instanceIdRegistryMutex());
        const juce::ScopedLock sl(instanceIdLock_);
        // Saved verbatim even when not adopted, so a state round-trip is
        // byte-stable (pluginval / host duplicate checks); uniqueness is a
        // runtime property re-decided at every load.
        persistedInstanceId_ = restoredId;
        if (restoredId == instanceId_) return;
        if (!instanceIdRegistry().insert(restoredId).second) return; // a duplicated track: keep our own id
        instanceIdRegistry().erase(instanceId_);
        instanceId_ = restoredId;
    }
    transportController_->setInstanceId(restoredId);
}

void KhensuCopilotProcessor::migrateState(juce::ValueTree& state, int fromVersion)
{
    // v1 -> v2: the instance id and Mix role are new optional properties;
    // nothing existing changed shape. Future migrations go here, in order.
    if (fromVersion < 2) {
        // (no-op: v1 states simply lack the new properties)
    }
    // v2 -> v3: new parameters (EQ shapes, de-esser, fix amount) were
    // APPENDED to the layout; a v2 state has no PARAM node for them, and
    // replaceState gives each its default - bell bands and the de-esser off,
    // which is exactly how v2 sounded. The editor view, program, preset name
    // and snapshot properties are optional and default when absent.
    if (fromVersion < 3) {
        // (no-op)
    }
    // v3 -> v4: the reference path / match mode and the editor palette are
    // optional properties; a v3 state has none, so no reference and Dark.
    if (fromVersion < 4) {
        // (no-op)
    }
    // v4 -> v5 (STU-10): bands 4-6, every band's kind / channels / dynamics
    // and the transient, saturation, bass mono and width stages were
    // APPENDED; a v4 state has no PARAM node for them, so replaceState gives
    // each its default: bands 4-6 and the stages off, bands 1-3 of kind
    // "Shape" (their v3 eqN_type), stereo and static - the v4 chain, which
    // runs the same filters as before. No existing id, range or choice list
    // changed, so the saved values (and a host's automation) still land.
    if (fromVersion < 5) {
        // (no-op)
    }
    // v5 -> v6 (MH-1): the EQ bands moved to the matched design; a project
    // saved before keeps the cookbook curve it was mixed with.
    // MED-05: a value is only written when its PARAM node is ABSENT - a
    // genuine v5 build never wrote these nodes. A node that is there came
    // from a v6+ build and holds the user's choice; it is there when a v6
    // project was re-saved by an older build (which keeps unknown PARAM
    // nodes but stamps its own, lower, version), and must not be reset.
    if (fromVersion < 6) {
        const auto addIfAbsent = [&state](const char* id, float value) {
            if (state.getChildWithProperty("id", juce::String(id)).isValid()) return;
            juce::ValueTree node("PARAM");
            node.setProperty("id", juce::String(id), nullptr);
            node.setProperty("value", value, nullptr);
            state.appendChild(node, nullptr);
        };
        addIfAbsent(ParamIDs::eqVintage, 1.0f);
        // v5 -> v6: the saturation's drive raised its level; keep it doing so
        // (auto gain off) for a project saved before.
        addIfAbsent(ParamIDs::satAutoGain, 0.0f);
    }
    state.setProperty(kStateVersionId, kStateVersion, nullptr);
}

bool KhensuCopilotProcessor::isAiSet(const char* paramId) const noexcept
{
    const int idx = dspParamIndex(paramId);
    return idx >= 0 && aiSetFlags_[static_cast<size_t>(idx)].load(std::memory_order_relaxed);
}

void KhensuCopilotProcessor::clearAiSet(const char* paramId) noexcept
{
    if (setAiFlag(dspParamIndex(paramId), false)) markNonParameterStateChanged();
}


} // namespace khensu
