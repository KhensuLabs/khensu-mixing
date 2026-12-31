// desktop-app/Source/analysis/DeepAnalysisJobRunner.cpp
#include "DeepAnalysisJobRunner.h"
#include <khensu/ipc/generated/ApiJobStatus.h>
#include <juce_core/juce_core.h>
#include <algorithm>

namespace khensu {

namespace {
/// Why a deep job was given up, for the app log: the caller only learns that
/// the engine did not answer.
void logGivenUp(const juce::String& why, unsigned int elapsedMs)
{
    juce::Logger::writeToLog("DeepAnalysisJob: given up after " + juce::String(elapsedMs / 1000.0, 1) + " s - " + why);
}
} // namespace

DeepAnalysisJobResult runDeepAnalysisJob(ipc::ILocalServiceBridge& bridge, const std::string& filePath,
                                         const DeepAnalysisJobHooks& hooksIn, const DeepAnalysisPollConfig& cfg)
{
    // Fill in production defaults for any injectable hook the caller left unset.
    DeepAnalysisJobHooks hooks = hooksIn;
    if (!hooks.now) hooks.now = [] { return juce::Time::getMillisecondCounter(); };
    if (!hooks.sleep) hooks.sleep = [](int ms) { juce::Thread::sleep(ms); };

    DeepAnalysisJobResult result;

    const unsigned int askedMs = hooks.now();
    auto jobStart = bridge.startAnalysisJob(filePath, hooks.mode);
    // AUD-FEAT-001: an engine that took the request and has not answered in
    // time is still loading, not failed. Ask again inside the same start-up
    // allowance a queued job gets; the engine returns the same job for the
    // same file, so a start it did receive is joined, not doubled. Before,
    // one 30 s timeout threw the pass away and the whole analysis re-ran.
    // An engine that is down (connection refused) still fails at once: the
    // fast results show, and the pass re-runs when the engine is back.
    int startAttempts = 1;
    while (!jobStart.is_ok() && jobStart.error().kind == ipc::BridgeError::Kind::Timeout && !hooks.shouldCancel() &&
           hooks.now() - askedMs < static_cast<unsigned int>(std::max(cfg.deadlineMs, cfg.startupDeadlineMs))) {
        juce::Logger::writeToLog("DeepAnalysisJob: start not answered after " +
                                 juce::String((hooks.now() - askedMs) / 1000.0, 1) + " s (" +
                                 juce::String(jobStart.error().message) + ") - asking again");
        hooks.sleep(cfg.startRetryDelayMs);
        jobStart = bridge.startAnalysisJob(filePath, hooks.mode);
        ++startAttempts;
    }
    if (!jobStart.is_ok()) {
        if (hooks.shouldCancel()) {
            result.outcome = DeepAnalysisOutcome::Cancelled;
            return result;
        }
        logGivenUp("it did not start (" + juce::String(startAttempts) + " attempts): " +
                       juce::String(jobStart.error().message),
                   hooks.now() - askedMs);
        result.outcome = DeepAnalysisOutcome::JobStartFailed;
        // Down or shedding load is "ask again later"; a 4xx is an answer.
        result.engineDidNotAnswer = ipc::engineDidNotAnswer(jobStart.error());
        return result;
    }
    const std::string jobId = jobStart.value();
    hooks.onJobId(jobId);

    ipc::AnalysisJobStatus jobStatus;
    const unsigned int startMs = hooks.now();
    unsigned int lastProgressMs = startMs;
    std::string lastStatus, lastStage;
    int lastStageIndex = -1;
    int consecutiveErrors = 0;
    unsigned int firstErrorMs = 0;
    bool timedOutOrErrored = false;
    bool cancelledLocally = false;
    bool failedServerSide = false;
    bool interrupted = false; // the service shut down under the job

    while (true) {
        if (hooks.shouldCancel()) {
            cancelledLocally = true;
            break;
        }
        // Wall-clock deadlines, not an iteration count: a stalled HTTP read can
        // burn seconds per poll, so counting iterations alone let a handful of
        // slow polls blow past the intended ceiling (CQ-04). The job is given
        // up when it stops moving, or at the hard ceiling.
        const unsigned int nowMs = hooks.now();
        // Before the first analysis stage the job is queued or loading the
        // analysis libraries, which can take minutes on a cold disk (TD-15):
        // it gets the longer start-up allowance, not the stall deadline.
        const bool started = lastStageIndex >= 1;
        const int stallMs = started ? cfg.deadlineMs : std::max(cfg.deadlineMs, cfg.startupDeadlineMs);
        if (nowMs - lastProgressMs > static_cast<unsigned int>(stallMs) ||
            nowMs - startMs > static_cast<unsigned int>(cfg.maxTotalMs)) {
            logGivenUp("no progress since stage " + juce::String(lastStageIndex) + " (" + juce::String(lastStage) + ")",
                       nowMs - startMs);
            timedOutOrErrored = true;
            break;
        }
        hooks.sleep(cfg.pollIntervalMs);

        auto poll = bridge.getAnalysisProgress(jobId);
        if (!poll.is_ok()) {
            // Consecutive poll failures are budgeted separately from the
            // deadline so a service outage mid-analysis doesn't spin for the
            // full deadline before giving up.
            // Both counts: polls refused while the engine's identity is
            // being re-proved fail at once, so twenty of them used to spend
            // the whole budget in two seconds and cancel a job that was
            // still running (AUD-FEAT-001, "first deep pass lost early").
            if (consecutiveErrors == 0) firstErrorMs = hooks.now();
            if (++consecutiveErrors >= cfg.maxConsecutiveErrors &&
                hooks.now() - firstErrorMs >= static_cast<unsigned int>(std::max(0, cfg.minErrorWindowMs))) {
                logGivenUp("its status could not be read: " + juce::String(poll.error().message), hooks.now() - startMs);
                timedOutOrErrored = true;
                break;
            }
            continue;
        }
        consecutiveErrors = 0;
        jobStatus = poll.value();
        if (jobStatus.status != lastStatus || jobStatus.stage != lastStage ||
            jobStatus.stage_index != lastStageIndex) {
            lastStatus = jobStatus.status;
            lastStage = jobStatus.stage;
            lastStageIndex = jobStatus.stage_index;
            lastProgressMs = hooks.now();
        }
        if (khensu::api::isActiveStatus(jobStatus.status))
            hooks.onProgress(jobStatus.stage_index, jobStatus.total_stages);
        // "interrupted" = the service shut down under the job (common/jobs.py).
        if (jobStatus.status == khensu::api::job_status::failed ||
            jobStatus.status == khensu::api::job_status::interrupted) {
            failedServerSide = true;
            interrupted = jobStatus.status == khensu::api::job_status::interrupted;
            logGivenUp("the service reports it " + juce::String(jobStatus.status) + ": " + juce::String(jobStatus.error),
                       hooks.now() - startMs);
            break;
        }
        if (khensu::api::isTerminalStatus(jobStatus.status)) break; // completed / cancelled
    }

    // An external cancel (shouldCancel) means the canceller already (or will)
    // POST /cancel via onJobId's recorded id. A local timeout/error-budget
    // exhaustion is this runner's own decision, so it must request server-side
    // cancellation itself rather than abandoning a still-running job.
    if (timedOutOrErrored && !cancelledLocally) bridge.cancelAnalysisJob(jobId);

    if (cancelledLocally) {
        result.outcome = DeepAnalysisOutcome::Cancelled;
        return result;
    }
    if (failedServerSide) {
        result.outcome = DeepAnalysisOutcome::FailedServerSide;
        result.engineDidNotAnswer = interrupted; // "failed" is an answer about the file
        result.errorMessage = jobStatus.error;
        return result;
    }
    if (timedOutOrErrored) {
        result.outcome = DeepAnalysisOutcome::TimedOutOrError;
        result.engineDidNotAnswer = true;
        return result;
    }
    if (jobStatus.status == khensu::api::job_status::cancelled) {
        // Cancelled on the service's side: no result is coming.
        result.outcome = DeepAnalysisOutcome::Cancelled;
        return result;
    }

    if (jobStatus.result.has_value()) {
        // The finished job already carries its parsed result: use it rather
        // than re-POSTing /analyze (which could re-run the whole pass on a
        // cache miss).
        result.hasResponse = true;
        result.response = std::move(*jobStatus.result);
    } else if (jobStatus.has_result) {
        // Older service / unparseable inline result: the blocking call parses
        // the identical dict (and is an instant cache hit when it works).
        if (auto deep = bridge.analyze(filePath, ipc::ILocalServiceBridge::AnalysisMode::Advanced); deep.is_ok()) {
            result.hasResponse = true;
            result.response = std::move(deep.value());
        } else {
            result.engineDidNotAnswer = ipc::engineDidNotAnswer(deep.error());
        }
    }
    result.outcome = DeepAnalysisOutcome::Completed;
    return result;
}

} // namespace khensu
