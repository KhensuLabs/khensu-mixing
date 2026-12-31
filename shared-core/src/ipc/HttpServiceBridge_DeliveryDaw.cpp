// shared-core/src/ipc/HttpServiceBridge_DeliveryDaw.cpp
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/ipc/generated/ApiJobStatus.h>
#include "HttpServiceBridgeInternal.h"
#include <khensu/ipc/generated/ApiSchema.h>

namespace apif = khensu::api::fields;

namespace khensu::ipc {

khensu::Result<juce::String, BridgeError> CopilotApi::startPlatformMastersJob(const juce::String& filePath,
                                                                              const juce::String& outputDir,
                                                                              const juce::StringArray& platforms,
                                                                              bool matchLoudness)
{
    juce::DynamicObject::Ptr reqObj = new juce::DynamicObject();
    reqObj->setProperty(apif::PlatformMastersRequest::file_path, filePath);
    reqObj->setProperty(apif::PlatformMastersRequest::match_loudness, matchLoudness);
    if (outputDir.isNotEmpty()) reqObj->setProperty(apif::PlatformMastersRequest::output_dir, outputDir);
    juce::Array<juce::var> plats;
    for (const auto& p : platforms)
        plats.add(p);
    reqObj->setProperty(apif::PlatformMastersRequest::platforms, plats);

    return extractJobId(postJson("/copilot/platform_masters/start", juce::var(reqObj.get())));
}

khensu::Result<HttpServiceBridge::PlatformMastersJobStatus, BridgeError>
CopilotApi::getPlatformMastersJobStatus(const juce::String& job_id)
{
    const auto resp = getJson("/copilot/platform_masters/status/" + job_id, pollOptions());
    if (resp.is_err()) return forwardError<PlatformMastersJobStatus>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj) return shapeError<PlatformMastersJobStatus>("Status response is not valid JSON");

    PlatformMastersJobStatus s;
    s.status = obj->getProperty(apif::PlatformMastersStatusResponse::status).toString();
    if (auto* prog = obj->getProperty(apif::PlatformMastersStatusResponse::progress).getDynamicObject()) {
        s.total = (int)prog->getProperty(apif::PlatformMastersProgress::total);
        s.done = (int)prog->getProperty(apif::PlatformMastersProgress::done);
        s.current = prog->getProperty(apif::PlatformMastersProgress::current).toString();
    }
    s.results = obj->getProperty(apif::PlatformMastersStatusResponse::results);
    return khensu::Result<PlatformMastersJobStatus, BridgeError>::ok(std::move(s));
}

void CopilotApi::cancelPlatformMastersJob(const juce::String& job_id)
{
    postIgnoringResult("/copilot/platform_masters/" + job_id + "/cancel");
}

khensu::Result<juce::var, BridgeError> CopilotApi::auditCodecs(const juce::String& filePath,
                                                               const juce::StringArray& codecs)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty(apif::CodecAuditRequest::file_path, filePath);
    juce::Array<juce::var> arr;
    for (const auto& c : codecs)
        arr.add(c);
    o->setProperty(apif::CodecAuditRequest::codecs, arr);
    // Three ffmpeg encode/decode round trips (CORE-03 / WIRE-03).
    BridgeRequestOptions options;
    options.timeoutMs = heavyTimeoutMs(heavy_timeout::kCodecAuditMs, timeout_ms_);
    options.readDeadlineMs = options.timeoutMs;
    return postJson("/analyze/codec/audit", juce::var(o.get()), options);
}

khensu::Result<juce::var, BridgeError> CopilotApi::ditherPreview(const juce::String& filePath, int targetBits)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty(apif::DitherRequest::file_path, filePath);
    o->setProperty(apif::DitherRequest::target_bits, targetBits);
    return postJsonExpectJson("/analyze/dither/preview", juce::var(o.get()));
}

khensu::Result<juce::var, BridgeError> CopilotApi::referenceChain(const juce::String& filePath,
                                                                  const juce::String& referencePath, double amount)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty(apif::ReferenceChainRequest::file_path, filePath);
    o->setProperty(apif::ReferenceChainRequest::reference_path, referencePath);
    o->setProperty(apif::ReferenceChainRequest::amount, juce::jlimit(0.0, 1.0, amount));
    BridgeRequestOptions opts;
    opts.timeoutMs = heavyTimeoutMs(heavy_timeout::kMainPipelineScanMs, timeout_ms_);
    opts.readDeadlineMs = opts.timeoutMs;
    return postJson("/copilot/reference_chain", juce::var(o.get()), opts);
}

khensu::Result<juce::var, BridgeError> CopilotApi::complianceSheet(const juce::String& filePath,
                                                                   const juce::String& pdfPath)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty(apif::ComplianceRequest::file_path, filePath);
    if (pdfPath.isNotEmpty()) o->setProperty(apif::ComplianceRequest::pdf_path, pdfPath);
    return postJsonExpectJson("/report/compliance", juce::var(o.get()));
}

khensu::Result<juce::var, BridgeError> CopilotApi::crossfeedAb(const juce::String& filePath)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty(apif::CrossfeedRequest::file_path, filePath);
    BridgeRequestOptions opts;
    opts.timeoutMs = heavyTimeoutMs(heavy_timeout::kRenderMs, timeout_ms_);
    opts.readDeadlineMs = opts.timeoutMs;
    return postJson("/copilot/crossfeed_ab", juce::var(o.get()), opts);
}

khensu::Result<juce::var, BridgeError> CopilotApi::abCritique(const juce::String& pathA, const juce::String& pathB)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty(apif::AbCritiqueRequest::path_a, pathA);
    o->setProperty(apif::AbCritiqueRequest::path_b, pathB);
    BridgeRequestOptions opts;
    opts.timeoutMs = heavyTimeoutMs(heavy_timeout::kMainPipelineScanMs, timeout_ms_);
    opts.readDeadlineMs = opts.timeoutMs;
    return postJson("/copilot/ab_critique", juce::var(o.get()), opts);
}

khensu::Result<juce::var, BridgeError> CopilotApi::albumNormalization(const juce::StringArray& trackPaths,
                                                                      const juce::String& platform)
{
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    juce::Array<juce::var> arr;
    for (const auto& p : trackPaths)
        arr.add(p);
    o->setProperty(apif::AlbumNormalizationRequest::track_paths, arr);
    o->setProperty(apif::AlbumNormalizationRequest::platform, platform);
    // Decodes every track, like /analyze/album (CORE-03 / WIRE-03).
    BridgeRequestOptions options;
    options.timeoutMs = heavyTimeoutMs(heavy_timeout::kAlbumMs, timeout_ms_);
    options.readDeadlineMs = options.timeoutMs;
    return postJson("/analyze/album/normalization", juce::var(o.get()), options);
}

khensu::Result<juce::String, BridgeError> CopilotApi::startMasteringAgentJob(
    const juce::String& filePath, const juce::String& genreId, const std::vector<EffectSpec>& initialChain,
    int maxIterations, bool genreActionAllowed, const juce::String& abstainedReason,
    const std::map<juce::String, juce::String>& stemPaths, const juce::String& style, double strength)
{
    juce::DynamicObject::Ptr reqObj = new juce::DynamicObject();
    reqObj->setProperty(apif::MasteringAgentRequest::file_path, filePath);
    reqObj->setProperty(apif::MasteringAgentRequest::genre_id, genreId);
    reqObj->setProperty(apif::MasteringAgentRequest::max_iterations, maxIterations);
    reqObj->setProperty(apif::MasteringAgentRequest::genre_action_allowed, genreActionAllowed);
    reqObj->setProperty(apif::MasteringAgentRequest::style, style.isNotEmpty() ? style : juce::String("balanced"));
    reqObj->setProperty(apif::MasteringAgentRequest::strength, juce::jlimit(0.0, 1.0, strength));
    if (abstainedReason.isNotEmpty())
        reqObj->setProperty(apif::MasteringAgentRequest::abstained_reason, abstainedReason);
    if (!stemPaths.empty()) {
        juce::DynamicObject::Ptr stemsObj = new juce::DynamicObject();
        for (const auto& [name, path] : stemPaths)
            stemsObj->setProperty(name, path);
        reqObj->setProperty(apif::MasteringAgentRequest::stem_paths, juce::var(stemsObj.get()));
    }

    juce::Array<juce::var> chainArr;
    for (const auto& eff : initialChain) {
        juce::DynamicObject::Ptr effObj = new juce::DynamicObject();
        effObj->setProperty(apif::EffectSpec::effect, eff.effect);
        juce::DynamicObject::Ptr paramsObj = new juce::DynamicObject();
        for (const auto& [name, val] : eff.parameters)
            paramsObj->setProperty(name, val);
        effObj->setProperty(apif::EffectSpec::parameters, juce::var(paramsObj.get()));
        chainArr.add(juce::var(effObj.get()));
    }
    reqObj->setProperty(apif::MasteringAgentRequest::initial_chain, juce::var(chainArr));

    return extractJobId(postJson("/copilot/mastering_agent/start", juce::var(reqObj.get())));
}

khensu::Result<HttpServiceBridge::MasteringJobStatus, BridgeError>
CopilotApi::getMasteringAgentJobStatus(const juce::String& job_id)
{
    const auto resp = getJson("/copilot/mastering_agent/status/" + job_id, pollOptions());
    if (resp.is_err()) return forwardError<MasteringJobStatus>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj) return shapeError<MasteringJobStatus>("Status response is not valid JSON");

    MasteringJobStatus s;
    s.status = obj->getProperty(apif::MasteringAgentStatusResponse::status).toString();
    auto errVar = obj->getProperty(apif::MasteringAgentStatusResponse::error);
    if (!errVar.isVoid() && !errVar.isUndefined()) s.error = errVar.toString();

    if (s.status == khensu::api::job_status::completed) {
        if (auto* resultObj = obj->getProperty(apif::MasteringAgentStatusResponse::result).getDynamicObject()) {
            MasteringAgentResult res;
            res.converged = static_cast<bool>(resultObj->getProperty(apif::MasteringAgentResult::converged));
            res.requiresUserChoice =
                static_cast<bool>(resultObj->getProperty(apif::MasteringAgentResult::requires_user_choice));
            res.finalOutputPath = resultObj->getProperty(apif::MasteringAgentResult::final_output_path).toString();
            res.decisionHash = resultObj->getProperty(apif::MasteringAgentResult::decision_hash).toString();
            res.guardrail = resultObj->getProperty(apif::MasteringAgentResult::guardrail);
            res.style = resultObj->getProperty(apif::MasteringAgentResult::style).toString();
            if (const auto st = resultObj->getProperty(apif::MasteringAgentResult::strength);
                st.isDouble() || st.isInt())
                res.strength = static_cast<double>(st);
            res.styleSummary = resultObj->getProperty(apif::MasteringAgentResult::style_summary).toString();
            res.targets = resultObj->getProperty(apif::MasteringAgentResult::targets);
            if (auto* itersArr = resultObj->getProperty(apif::MasteringAgentResult::iterations).getArray()) {
                for (const auto& it : *itersArr) {
                    auto* itObj = it.getDynamicObject();
                    if (!itObj) continue;
                    MasteringIteration mi;
                    mi.iteration = static_cast<int>(itObj->getProperty(apif::MasteringIteration::iteration));
                    mi.critique = itObj->getProperty(apif::MasteringIteration::critique).toString();
                    mi.outputPath = itObj->getProperty(apif::MasteringIteration::output_path).toString();
                    mi.converged = static_cast<bool>(itObj->getProperty(apif::MasteringIteration::converged));
                    mi.metrics = itObj->getProperty(apif::MasteringIteration::metrics);
                    if (auto* stages = itObj->getProperty(apif::MasteringIteration::chain).getArray())
                        for (const auto& st : *stages) {
                            EffectSpec spec;
                            spec.effect = st[apif::MasteringChainStage::effect].toString();
                            if (auto* params = st[apif::MasteringChainStage::parameters].getDynamicObject())
                                for (const auto& p : params->getProperties())
                                    if (p.value.isDouble() || p.value.isInt() || p.value.isInt64() || p.value.isBool())
                                        spec.parameters[p.name.toString()] =
                                            static_cast<float>(static_cast<double>(p.value));
                            if (spec.effect.isNotEmpty()) mi.chain.push_back(std::move(spec));
                        }
                    mi.deltas = itObj->getProperty(apif::MasteringIteration::deltas);
                    const auto vocalDelta = itObj->getProperty(apif::MasteringIteration::vocal_presence_delta);
                    if (!vocalDelta.isVoid() && !vocalDelta.isUndefined())
                        mi.vocalPresenceDelta = static_cast<double>(vocalDelta);
                    const auto artifactDelta = itObj->getProperty(apif::MasteringIteration::artifact_score_delta);
                    if (!artifactDelta.isVoid() && !artifactDelta.isUndefined())
                        mi.artifactScoreDelta = static_cast<double>(artifactDelta);
                    res.iterations.push_back(std::move(mi));
                }
            }
            s.result = std::move(res);
        }
    }
    return khensu::Result<MasteringJobStatus, BridgeError>::ok(std::move(s));
}

void CopilotApi::cancelMasteringAgentJob(const juce::String& job_id)
{
    postIgnoringResult("/copilot/mastering_agent/" + job_id + "/cancel");
}

// ---- ENH-4: per-file smart batch ----
khensu::Result<CopilotApi::SmartBatchStart, BridgeError> CopilotApi::startSmartBatch(const SmartBatchRequest& r)
{
    namespace R = apif::SmartBatchRequest;
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    juce::Array<juce::var> files;
    for (const auto& f : r.filePaths)
        files.add(f);
    o->setProperty(R::file_paths, juce::var(files));
    if (r.outputDir.isNotEmpty()) o->setProperty(R::output_dir, r.outputDir);
    o->setProperty(R::suffix, r.suffix);
    o->setProperty(R::fix, r.fix);
    o->setProperty(R::master, r.master);
    if (r.genreId.isNotEmpty()) o->setProperty(R::genre_id, r.genreId);
    o->setProperty(R::genre_action_allowed, r.genreActionAllowed);
    if (r.abstainedReason.isNotEmpty()) o->setProperty(R::abstained_reason, r.abstainedReason);
    o->setProperty(R::style, r.style.isNotEmpty() ? r.style : juce::String("balanced"));
    o->setProperty(R::strength, juce::jlimit(0.0, 1.0, r.strength));
    o->setProperty(R::target_lufs, juce::jlimit(-40.0, -3.0, r.targetLufs));
    if (r.loudnessOffsetDb != 0.0) o->setProperty(R::loudness_offset_db, juce::jlimit(-6.0, 6.0, r.loudnessOffsetDb));
    if (r.ceilingDbtp.has_value()) o->setProperty(R::ceiling_dbtp, juce::jlimit(-3.0, -0.1, *r.ceilingDbtp));

    const auto resp = postJson("/copilot/batch/smart/start", juce::var(o.get()));
    if (resp.is_err()) return forwardError<SmartBatchStart>(resp);
    const auto& v = resp.value();
    SmartBatchStart out;
    out.jobId = v[apif::SmartBatchStartResponse::job_id].toString();
    out.outputDir = v[apif::SmartBatchStartResponse::output_dir].toString();
    out.totalFiles = static_cast<int>(v[apif::SmartBatchStartResponse::total_files]);
    if (out.jobId.isEmpty()) return shapeError<SmartBatchStart>("No job id in the smart batch reply");
    return khensu::Result<SmartBatchStart, BridgeError>::ok(std::move(out));
}

khensu::Result<CopilotApi::SmartBatchStatus, BridgeError> CopilotApi::getSmartBatchStatus(const juce::String& jobId)
{
    const auto resp = getJson("/copilot/batch/smart/status/" + jobId, pollOptions());
    if (resp.is_err()) return forwardError<SmartBatchStatus>(resp);
    const auto& v = resp.value();
    if (!v.isObject()) return shapeError<SmartBatchStatus>("Status response is not valid JSON");
    namespace S = apif::SmartBatchStatusResponse;
    namespace P = apif::SmartBatchProgress;
    namespace F = apif::SmartBatchFileResult;
    auto optNum = [](const juce::var& x) -> std::optional<double> {
        if (x.isDouble() || x.isInt() || x.isInt64()) return static_cast<double>(x);
        return std::nullopt;
    };
    auto strings = [](const juce::var& x) {
        juce::StringArray a;
        if (auto* arr = x.getArray())
            for (const auto& e : *arr)
                a.add(e.toString());
        return a;
    };
    SmartBatchStatus st;
    st.status = v[S::status].toString();
    if (v[S::error].isString()) st.error = v[S::error].toString();
    st.outputDir = v[S::output_dir].toString();
    const auto prog = v[S::progress];
    st.total = static_cast<int>(prog[P::total]);
    st.done = static_cast<int>(prog[P::done]);
    st.failed = static_cast<int>(prog[P::failed]);
    if (prog[P::current].isString()) st.current = prog[P::current].toString();
    if (prog[P::stage].isString()) st.stage = prog[P::stage].toString();
    if (auto* arr = v[S::results].getArray())
        for (const auto& e : *arr) {
            SmartBatchFileResult r;
            r.filePath = e[F::file_path].toString();
            r.outputPath = e[F::output_path].toString();
            r.status = e[F::status].toString();
            if (e[F::error].isString()) r.error = e[F::error].toString();
            if (e[F::fix_summary].isString()) r.fixSummary = e[F::fix_summary].toString();
            if (e[F::master_summary].isString()) r.masterSummary = e[F::master_summary].toString();
            r.beforeLufs = optNum(e[F::before_lufs]);
            r.beforeTruePeak = optNum(e[F::before_true_peak_dbtp]);
            r.afterLufs = optNum(e[F::after_lufs]);
            r.afterTruePeak = optNum(e[F::after_true_peak_dbtp]);
            r.findingsBefore = static_cast<int>(e[F::findings_before]);
            r.findingsAfter = static_cast<int>(e[F::findings_after]);
            r.findingsCleared = static_cast<int>(e[F::findings_cleared]);
            r.keptSteps = static_cast<int>(e[F::kept_steps]);
            r.mastered = static_cast<bool>(e[F::mastered]);
            r.cleared = strings(e[F::cleared]);
            r.remaining = strings(e[F::remaining]);
            st.results.push_back(std::move(r));
        }
    return khensu::Result<SmartBatchStatus, BridgeError>::ok(std::move(st));
}

void CopilotApi::cancelSmartBatch(const juce::String& jobId)
{
    postIgnoringResult("/copilot/batch/smart/" + jobId + "/cancel");
}

khensu::Result<juce::String, BridgeError> CopilotApi::renderDeltaSolo(const juce::String& dryPath,
                                                                      const juce::String& wetPath,
                                                                      const juce::String& outputPath,
                                                                      float normalizeGainDb)
{
    juce::DynamicObject::Ptr reqObj = new juce::DynamicObject();
    reqObj->setProperty(apif::RenderDeltaRequest::dry_path, dryPath);
    reqObj->setProperty(apif::RenderDeltaRequest::wet_path, wetPath);
    reqObj->setProperty(apif::RenderDeltaRequest::output_path, outputPath);
    if (normalizeGainDb != 0.0f) reqObj->setProperty(apif::RenderDeltaRequest::normalize_gain_db, normalizeGainDb);

    // An offline render of the dry/wet difference (CORE-03 / WIRE-03).
    const auto resp = postJson("/copilot/render_delta", juce::var(reqObj.get()),
                               withTimeout(heavyTimeoutMs(heavy_timeout::kRenderMs, timeout_ms_)));
    if (resp.is_err()) return forwardError<juce::String>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj || !obj->hasProperty(apif::RenderDeltaResponse::output_path))
        return shapeError<juce::String>("Response missing output_path");
    return khensu::Result<juce::String, BridgeError>::ok(
        obj->getProperty(apif::RenderDeltaResponse::output_path).toString());
}

khensu::Result<juce::String, BridgeError> CopilotApi::startSectionChainJob(
    const juce::String& filePath, const juce::String& outputPath, const std::vector<SectionChainSpec>& sections,
    double crossfadeMs, const juce::String& sessionId, const juce::String& sourceRecommendationId, bool genreRelative,
    bool genreActionAllowed, const juce::String& abstainedReason, const std::map<juce::String, juce::String>& stemPaths,
    const juce::String& decisionHash)
{
    juce::DynamicObject::Ptr reqObj = new juce::DynamicObject();
    reqObj->setProperty(apif::SectionAwareChainRequest::file_path, filePath);
    reqObj->setProperty(apif::SectionAwareChainRequest::output_path, outputPath);
    reqObj->setProperty(apif::SectionAwareChainRequest::crossfade_ms, crossfadeMs);
    if (sessionId.isNotEmpty()) reqObj->setProperty(apif::SectionAwareChainRequest::session_id, sessionId);
    if (sourceRecommendationId.isNotEmpty())
        reqObj->setProperty(apif::SectionAwareChainRequest::source_recommendation_id, sourceRecommendationId);
    if (decisionHash.isNotEmpty()) reqObj->setProperty(apif::SectionAwareChainRequest::decision_hash, decisionHash);
    reqObj->setProperty(apif::SectionAwareChainRequest::genre_relative, genreRelative);
    reqObj->setProperty(apif::SectionAwareChainRequest::genre_action_allowed, genreActionAllowed);
    if (abstainedReason.isNotEmpty())
        reqObj->setProperty(apif::SectionAwareChainRequest::abstained_reason, abstainedReason);
    if (!stemPaths.empty()) {
        juce::DynamicObject::Ptr stemsObj = new juce::DynamicObject();
        for (const auto& [name, path] : stemPaths)
            stemsObj->setProperty(name, path);
        reqObj->setProperty(apif::SectionAwareChainRequest::stem_paths, juce::var(stemsObj.get()));
    }

    juce::Array<juce::var> sectionsArr;
    for (const auto& sec : sections) {
        juce::DynamicObject::Ptr secObj = new juce::DynamicObject();
        secObj->setProperty(apif::SectionChainSpec::label, sec.label);
        secObj->setProperty(apif::SectionChainSpec::start_sec, sec.startSec);
        secObj->setProperty(apif::SectionChainSpec::end_sec, sec.endSec);
        juce::Array<juce::var> effectsArr;
        for (const auto& eff : sec.effects) {
            juce::DynamicObject::Ptr effObj = new juce::DynamicObject();
            effObj->setProperty(apif::EffectSpec::effect, eff.effect);
            juce::DynamicObject::Ptr paramsObj = new juce::DynamicObject();
            for (const auto& [name, val] : eff.parameters)
                paramsObj->setProperty(name, val);
            effObj->setProperty(apif::EffectSpec::parameters, juce::var(paramsObj.get()));
            effectsArr.add(juce::var(effObj.get()));
        }
        secObj->setProperty(apif::SectionChainSpec::effects, juce::var(effectsArr));
        sectionsArr.add(juce::var(secObj.get()));
    }
    reqObj->setProperty(apif::SectionAwareChainRequest::sections, juce::var(sectionsArr));

    return extractJobId(postJson("/copilot/apply_section_chain/start", juce::var(reqObj.get())));
}

khensu::Result<HttpServiceBridge::SectionChainJobStatus, BridgeError>
CopilotApi::getSectionChainJobStatus(const juce::String& job_id)
{
    const auto resp = getJson("/copilot/apply_section_chain/status/" + job_id, pollOptions());
    if (resp.is_err()) return forwardError<SectionChainJobStatus>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj) return shapeError<SectionChainJobStatus>("Status response is not valid JSON");

    SectionChainJobStatus s;
    s.status = obj->getProperty(apif::RenderJobStatusResponse::status).toString();
    auto errVar = obj->getProperty(apif::RenderJobStatusResponse::error);
    if (!errVar.isVoid() && !errVar.isUndefined()) s.error = errVar.toString();

    if (s.status == khensu::api::job_status::completed) {
        if (auto* resultObj = obj->getProperty(apif::RenderJobStatusResponse::result).getDynamicObject()) {
            s.outputPath = resultObj->getProperty(apif::RenderJobResult::output_path).toString();
            s.guardrail = resultObj->getProperty(apif::RenderJobResult::guardrail);
            if (auto* secArr = resultObj->getProperty(apif::RenderJobResult::sections).getArray()) {
                for (const auto& sv : *secArr) {
                    auto* secObj = sv.getDynamicObject();
                    if (!secObj) continue;
                    SectionChainReport rep;
                    rep.label = secObj->getProperty("label").toString();
                    if (auto* appliedArr = secObj->getProperty("applied").getArray())
                        for (const auto& a : *appliedArr)
                            rep.applied.push_back(a.toString());
                    if (auto* skippedArr = secObj->getProperty("skipped").getArray())
                        for (const auto& sk : *skippedArr)
                            rep.skipped.push_back(sk.toString());
                    s.sectionReports.push_back(std::move(rep));
                }
            }
        }
    }
    return khensu::Result<SectionChainJobStatus, BridgeError>::ok(std::move(s));
}

void CopilotApi::cancelSectionChainJob(const juce::String& job_id)
{
    postIgnoringResult("/copilot/apply_section_chain/" + job_id + "/cancel");
}

khensu::Result<HttpServiceBridge::ModelStatus, BridgeError> CopilotApi::getModelStatus()
{
    const auto resp = getJson("/copilot/model_status", objectResponse());
    if (resp.is_err()) return forwardError<ModelStatus>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj) return shapeError<ModelStatus>("Invalid JSON response from /copilot/model_status");

    ModelStatus ms;
    ms.status = obj->getProperty(apif::ModelStatusResponse::status).toString();
    ms.installed = static_cast<bool>(obj->getProperty(apif::ModelStatusResponse::installed));
    ms.downloaded_bytes =
        static_cast<juce::int64>(static_cast<double>(obj->getProperty(apif::ModelStatusResponse::downloaded_bytes)));
    ms.total_bytes =
        static_cast<juce::int64>(static_cast<double>(obj->getProperty(apif::ModelStatusResponse::total_bytes)));
    ms.progress = static_cast<float>(static_cast<double>(obj->getProperty(apif::ModelStatusResponse::progress)));
    ms.speed_kbps = static_cast<float>(static_cast<double>(obj->getProperty(apif::ModelStatusResponse::speed_kbps)));
    ms.eta_seconds = static_cast<float>(static_cast<double>(obj->getProperty(apif::ModelStatusResponse::eta_seconds)));
    ms.error_message = obj->getProperty(apif::ModelStatusResponse::error_message).toString();
    ms.models_dir = obj->getProperty(apif::ModelStatusResponse::models_dir).toString();
    ms.demucs_package_available =
        static_cast<bool>(obj->getProperty(apif::ModelStatusResponse::demucs_package_available));

    return khensu::Result<ModelStatus, BridgeError>::ok(ms);
}

khensu::Result<void, BridgeError> CopilotApi::setModelsDir(const juce::String& path)
{
    juce::DynamicObject::Ptr reqObj = new juce::DynamicObject();
    reqObj->setProperty(apif::SetModelsDirRequest::models_dir, path);

    return statusResult(
        postText("/copilot/set_models_dir", juce::JSON::toString(juce::var(reqObj.get())), statusOnly()));
}

khensu::Result<void, BridgeError> CopilotApi::startModelDownload()
{
    return statusResult(postText("/copilot/start_download", "", statusOnly()));
}

khensu::Result<void, BridgeError> CopilotApi::pauseModelDownload()
{
    return statusResult(postText("/copilot/pause_download", "", statusOnly()));
}

khensu::Result<void, BridgeError> CopilotApi::stopModelDownload()
{
    return statusResult(postText("/copilot/stop_download", "", statusOnly()));
}

khensu::Result<HttpServiceBridge::WatermarkModelStatus, BridgeError> CopilotApi::getWatermarkModelStatus()
{
    const auto resp = getJson("/analyze/models/watermark/status", objectResponse());
    if (resp.is_err()) return forwardError<WatermarkModelStatus>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj) return shapeError<WatermarkModelStatus>("Invalid JSON from /analyze/models/watermark/status");

    WatermarkModelStatus ws;
    ws.status = obj->getProperty(apif::WatermarkStatusResponse::status).toString();
    ws.current_model = obj->getProperty(apif::WatermarkStatusResponse::current_model).toString();
    ws.done = static_cast<int>(obj->getProperty(apif::WatermarkStatusResponse::done));
    ws.total = static_cast<int>(obj->getProperty(apif::WatermarkStatusResponse::total));
    ws.error_message = obj->getProperty(apif::WatermarkStatusResponse::error).toString();

    // packages_available: {audioseal: bool, wavmark: bool}
    if (auto* avail = obj->getProperty(apif::WatermarkStatusResponse::packages_available).getDynamicObject()) {
        ws.audioseal_available = static_cast<bool>(avail->getProperty("audioseal"));
        ws.wavmark_available = static_cast<bool>(avail->getProperty("wavmark"));
    }
    // cached: {audioseal: bool, wavmark: bool}
    if (auto* cached = obj->getProperty(apif::WatermarkStatusResponse::cached).getDynamicObject()) {
        ws.audioseal_cached = static_cast<bool>(cached->getProperty("audioseal"));
        ws.wavmark_cached = static_cast<bool>(cached->getProperty("wavmark"));
    }

    return khensu::Result<WatermarkModelStatus, BridgeError>::ok(ws);
}

khensu::Result<void, BridgeError> CopilotApi::startWatermarkModelPrecache()
{
    return statusResult(postText("/analyze/models/watermark/precache", "", statusOnly()));
}

khensu::Result<int, BridgeError> CopilotApi::clearAnalysisCache()
{
    const auto resp = postJson(khensu::api::routes::post_analysis_cache_clear.path,
                               juce::var(new juce::DynamicObject()), objectResponse(30000));
    if (resp.is_err()) return forwardError<int>(resp);
    return khensu::Result<int, BridgeError>::ok(
        static_cast<int>(resp.value()[khensu::api::fields::AnalysisCacheClearResponse::removed]));
}

khensu::Result<bool, BridgeError> CopilotApi::addGenreExample(const juce::String& filePath, const juce::String& genreId,
                                                              const juce::String& source)
{
    namespace F = khensu::api::fields::GenreExampleRequest;
    auto* body = new juce::DynamicObject();
    body->setProperty(F::file_path, filePath);
    body->setProperty(F::genre, genreId);
    body->setProperty(F::source, source);
    const auto resp = postJson(khensu::api::routes::post_genre_examples.path, juce::var(body), objectResponse(60000));
    if (resp.is_err()) return forwardError<bool>(resp);
    return khensu::Result<bool, BridgeError>::ok(
        static_cast<bool>(resp.value()[khensu::api::fields::GenreExampleResponse::stored]));
}

khensu::Result<int, BridgeError> CopilotApi::clearGenreExamples()
{
    const auto resp = sendRequest("DELETE", khensu::api::routes::delete_genre_examples.path, nullptr, objectResponse());
    if (resp.is_err()) return forwardError<int>(resp);
    return khensu::Result<int, BridgeError>::ok(
        static_cast<int>(resp.value()[khensu::api::fields::GenreExamplesClearResponse::removed]));
}

khensu::Result<juce::var, BridgeError> CopilotApi::genreExamplesSummary()
{
    return getJson(khensu::api::routes::get_genre_examples.path, objectResponse());
}

khensu::Result<HttpServiceBridge::ModelManifest, BridgeError> CopilotApi::getModelManifest()
{
    const auto resp = getJson("/analyze/models/manifest", objectResponse());
    if (resp.is_err()) return forwardError<ModelManifest>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj) return shapeError<ModelManifest>("Invalid JSON from /analyze/models/manifest");

    ModelManifest manifest;
    manifest.models_dir = obj->getProperty(apif::ModelManifestResponse::models_dir).toString();
    manifest.any_unvalidated = static_cast<bool>(obj->getProperty(apif::ModelManifestResponse::any_unvalidated));
    manifest.available_count = static_cast<int>(obj->getProperty(apif::ModelManifestResponse::available_count));
    manifest.unavailable_count = static_cast<int>(obj->getProperty(apif::ModelManifestResponse::unavailable_count));

    if (auto* arr = obj->getProperty(apif::ModelManifestResponse::models).getArray()) {
        for (const auto& item : *arr) {
            auto* m = item.getDynamicObject();
            if (!m) continue;
            ModelManifestEntry e;
            e.name = m->getProperty(apif::ModelManifestEntry::name).toString();
            e.filename = m->getProperty(apif::ModelManifestEntry::filename).toString();
            e.size_bytes =
                static_cast<juce::int64>(static_cast<double>(m->getProperty(apif::ModelManifestEntry::size_bytes)));
            e.sha256 = m->getProperty(apif::ModelManifestEntry::sha256).toString();
            e.downloaded_at = m->getProperty(apif::ModelManifestEntry::downloaded_at).toString();
            e.provenance = m->getProperty(apif::ModelManifestEntry::provenance).toString();
            e.version = m->getProperty(apif::ModelManifestEntry::version).toString();
            e.source_url = m->getProperty(apif::ModelManifestEntry::source_url).toString();
            e.installed = static_cast<bool>(m->getProperty(apif::ModelManifestEntry::installed));
            e.available = static_cast<bool>(m->getProperty(apif::ModelManifestEntry::available));
            e.unavailable_reason = m->getProperty(apif::ModelManifestEntry::unavailable_reason).toString();
            e.remediation_hint = m->getProperty(apif::ModelManifestEntry::remediation_hint).toString();
            e.intervention_validated =
                static_cast<bool>(m->getProperty(apif::ModelManifestEntry::intervention_validated));
            manifest.models.push_back(std::move(e));
        }
    }
    return khensu::Result<ModelManifest, BridgeError>::ok(manifest);
}

khensu::Result<HttpServiceBridge::ModelUpdateReport, BridgeError> CopilotApi::checkModelUpdates()
{
    // Longer timeout: the service may hit the network for each source_url.
    const auto resp = getJson("/analyze/models/check_updates", objectResponse(15000));
    if (resp.is_err()) return forwardError<ModelUpdateReport>(resp);
    auto* obj = resp.value().getDynamicObject();
    if (!obj) return shapeError<ModelUpdateReport>("Invalid JSON from /analyze/models/check_updates");

    // (definitions below reuse this parse path.)
    ModelUpdateReport report;
    report.online = static_cast<bool>(obj->getProperty(apif::ModelUpdatesResponse::online));
    report.any_update_available = static_cast<bool>(obj->getProperty(apif::ModelUpdatesResponse::any_update_available));
    if (auto* arr = obj->getProperty(apif::ModelUpdatesResponse::models).getArray()) {
        for (const auto& item : *arr) {
            auto* m = item.getDynamicObject();
            if (!m) continue;
            ModelUpdateStatus s;
            s.name = m->getProperty(apif::ModelUpdateEntry::name).toString();
            s.status = m->getProperty(apif::ModelUpdateEntry::status).toString();
            s.local_version = m->getProperty(apif::ModelUpdateEntry::local_version).toString();
            s.remote_version = m->getProperty(apif::ModelUpdateEntry::remote_version).toString();
            report.models.push_back(std::move(s));
        }
    }
    return khensu::Result<ModelUpdateReport, BridgeError>::ok(report);
}

} // namespace khensu::ipc
