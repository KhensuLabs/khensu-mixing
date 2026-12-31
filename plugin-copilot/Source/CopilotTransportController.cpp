#include "CopilotTransportController.h"
#include "CopilotServiceClient.h"

#include <utility>

namespace khensu {

namespace {

class HttpTransportBridgeAdapter final : public ITransportBridge {
  public:
    HttpTransportBridgeAdapter() : bridge_(copilot::ServiceClient::bridge(copilot::ServiceClient::kTransportRequestMs)) {}

    bool postPlayhead(const PlayheadState& state) override { return bridge_.postPlayhead(state); }
    SeekResult pollSeek(int sinceGeneration) override { return bridge_.pollSeek(sinceGeneration); }
    PluginParamsResult pollPluginParams(const juce::String& instanceId) override
    {
        return bridge_.pollPluginParams(instanceId);
    }

  private:
    ipc::HttpServiceBridge bridge_;
};

/// MED-10: the worker's bridge, with the seek poll shared process-wide.
class CoalescingTransportBridge final : public ITransportBridge {
  public:
    CoalescingTransportBridge(ITransportBridge& inner, SharedSeekPoll& seeks) : inner_(inner), seeks_(seeks) {}
    bool postPlayhead(const PlayheadState& state) override { return inner_.postPlayhead(state); }
    SeekResult pollSeek(int sinceGeneration) override { return seeks_.poll(inner_, sinceGeneration); }
    PluginParamsResult pollPluginParams(const juce::String& instanceId) override
    {
        return inner_.pollPluginParams(instanceId);
    }

  private:
    ITransportBridge& inner_;
    SharedSeekPoll& seeks_;
};

} // namespace

SharedSeekPoll::SeekResult SharedSeekPoll::poll(ITransportBridge& bridge, int sinceGeneration)
{
    auto formatResult = [&](bool ok, const ITransportBridge::SeekState& cached,
                            const ipc::BridgeError& err) -> SeekResult {
        if (!ok) return SeekResult::err(err);
        auto value = cached;
        // A generation-aware service: pending is relative to this caller. A legacy
        // service (generation < 0) keeps its consume-on-read flag, which every
        // instance in the window now sees.
        if (value.generation >= 0) value.pending = value.generation > juce::jmax(0, sinceGeneration);
        return SeekResult::ok(value);
    };

    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto now = juce::Time::getMillisecondCounter();
        const bool stale = !haveResult_ || now - fetchedAtMs_ > static_cast<juce::uint32>(kMaxAgeMs);
        if (!stale) return formatResult(lastOk_, last_, lastError_);
        if (inFlight_) {
            // Audit M-3: another worker is already waiting on HTTP; return the
            // last cached state (or an empty non-pending state on first boot)
            // instead of queueing on the mutex during a 1 s timeout.
            if (haveResult_) return formatResult(lastOk_, last_, lastError_);
            return SeekResult::ok(ITransportBridge::SeekState{});
        }
        inFlight_ = true;
    }

    // Perform network I/O outside mutex_ so other instances never block on
    // a slow or unreachable service (Audit M-3).
    struct FlightGuard {
        SharedSeekPoll& self;
        bool active = true;
        ~FlightGuard()
        {
            if (active) {
                const std::lock_guard<std::mutex> lock(self.mutex_);
                self.inFlight_ = false;
            }
        }
    } guard{*this};

    // since=0: a non-consuming read whose answer suits every caller.
    auto fresh = bridge.pollSeek(0);
    fetches_.fetch_add(1, std::memory_order_relaxed);

    const std::lock_guard<std::mutex> lock(mutex_);
    haveResult_ = true;
    lastOk_ = fresh.is_ok();
    if (lastOk_)
        last_ = fresh.value();
    else
        lastError_ = fresh.error();
    fetchedAtMs_ = juce::Time::getMillisecondCounter();
    inFlight_ = false;
    guard.active = false;
    return formatResult(lastOk_, last_, lastError_);
}

SharedSeekPoll& SharedSeekPoll::processWide()
{
    static SharedSeekPoll instance;
    return instance;
}

int CopilotTransportController::pollIntervalMs(bool active, int consecutiveFailures) noexcept
{
    int interval = active ? kActiveIntervalMs : kIdleIntervalMs;
    if (consecutiveFailures > 0) {
        // 400, 800, 1600, 2000 ms: a busy or absent service is not asked
        // five times a second by every instance.
        const int backoff = juce::jmin(kMaxBackoffMs, kActiveIntervalMs << juce::jmin(consecutiveFailures, 4));
        interval = juce::jmax(interval, backoff);
    }
    return interval;
}

int CopilotTransportController::nextPollIntervalMs() const noexcept
{
    return pollIntervalMs(lastTickActive_, healthTracker_.consecutiveFailures());
}

CopilotTransportController::CopilotTransportController(PreparedProvider preparedProvider,
                                                         PlayheadProvider playheadProvider, SeekSink seekSink,
                                                         ParameterSink parameterSink, BridgeFactory bridgeFactory)
    : juce::Thread("khensu-transport-sync"), preparedProvider_(std::move(preparedProvider)),
      playheadProvider_(std::move(playheadProvider)), seekSink_(std::move(seekSink)),
      parameterSink_(std::move(parameterSink)), bridgeFactory_(std::move(bridgeFactory))
{
    if (!bridgeFactory_) bridgeFactory_ = [] { return std::make_unique<HttpTransportBridgeAdapter>(); };
}

CopilotTransportController::~CopilotTransportController()
{
    stopThread(4000);
}

void CopilotTransportController::setInstanceId(const juce::String& instanceId)
{
    const juce::ScopedLock sl(instanceIdLock_);
    instanceId_ = instanceId;
}

juce::String CopilotTransportController::instanceId() const
{
    const juce::ScopedLock sl(instanceIdLock_);
    return instanceId_;
}

void CopilotTransportController::detachProviders()
{
    // Moved out under the lock, destroyed after it: the lambdas capture the
    // owner, and nothing of theirs must run once this returns.
    PreparedProvider prepared;
    PlayheadProvider playhead;
    SeekSink seek;
    ParameterSink parameters;
    {
        const std::lock_guard<std::mutex> lock(providerMutex_);
        providersDetached_ = true;
        prepared = std::move(preparedProvider_);
        playhead = std::move(playheadProvider_);
        seek = std::move(seekSink_);
        parameters = std::move(parameterSink_);
        preparedProvider_ = nullptr;
        playheadProvider_ = nullptr;
        seekSink_ = nullptr;
        parameterSink_ = nullptr;
    }
}

bool CopilotTransportController::providersDetached() const
{
    const std::lock_guard<std::mutex> lock(providerMutex_);
    return providersDetached_;
}

void CopilotTransportController::run()
{
    // One bridge instance for the worker lifetime means the auth token is read
    // once, not on every five-Hz tick.
    auto bridge = bridgeFactory_ ? bridgeFactory_() : nullptr;
    if (!bridge) return;
    CoalescingTransportBridge shared(*bridge, SharedSeekPoll::processWide());

    while (!threadShouldExit()) {
        wait(nextPollIntervalMs()); // interrupted immediately by stopThread's notify
        if (threadShouldExit()) return;
        pollOnce(shared);
    }
}

void CopilotTransportController::pollOnce(ITransportBridge& bridge)
{
    // DAW plugin scans instantiate briefly and should not spam the service
    // before the processor has prepared a real audio path.
    ITransportBridge::PlayheadState state{};
    {
        // HIGH-03: the providers read the owner; detachProviders() cuts them.
        const std::lock_guard<std::mutex> lock(providerMutex_);
        if (providersDetached_ || !preparedProvider_ || !preparedProvider_()) return;
        if (playheadProvider_) state = playheadProvider_();
    }

    const auto id = instanceId();
    state.instance_id = id; // keyed per instance: several Copilots no longer share one slot (PLG-04)
    // MED-10: a playing host, or a playhead that moved, polls at the active
    // rate; a stopped, unmoved one at the idle rate.
    lastTickActive_ = state.is_playing || !havePostedPlayhead_ || state.is_playing != lastPostedPlaying_
                      || state.position_sec != lastPostedPosition_;
    havePostedPlayhead_ = true;
    lastPostedPlaying_ = state.is_playing;
    lastPostedPosition_ = state.position_sec;
    const bool ok = bridge.postPlayhead(state);
    serviceHealthStatus_.store(healthTracker_.recordTick(ok), std::memory_order_relaxed);
    serviceHealthFailures_.store(healthTracker_.consecutiveFailures(), std::memory_order_relaxed);

    if (threadShouldExit()) return;
    // MED-10: a service that did not take the playhead will not answer the
    // seek and params polls either; don't queue two more timeouts behind it.
    if (!ok) {
        outageSinceParamPoll_ = true;
        return;
    }

    // VST3 offers no API to move the host transport, so the requested
    // position is surfaced to the editor through the sink. Seeks are no longer
    // consumed by the first poller (PLG-04): each instance remembers the last
    // generation it applied, so every instance sees every seek once.
    // since=0 on the first poll: a non-consuming read even then (omitting
    // "since" selects the legacy consume-on-read path).
    if (auto seek = bridge.pollSeek(seekBaselineSet_ ? juce::jmax(0, lastSeekGeneration_) : 0); seek.is_ok()) {
        const auto& value = seek.value();
        observeServiceEpoch(value.serviceEpoch);
        bool apply = false;
        if (value.generation < 0) {
            apply = value.pending; // legacy service: consume-on-read
        } else if (!seekBaselineSet_) {
            // A seek requested before this instance existed is history, not
            // a request to this instance (same baseline rule as AUDIT-003).
            seekBaselineSet_ = true;
            lastSeekGeneration_ = value.generation;
        } else if (value.generation > lastSeekGeneration_) {
            lastSeekGeneration_ = value.generation;
            apply = true;
        } else if (value.generation < lastSeekGeneration_) {
            // MED-07: the service restarted - its counter began again at 0.
            // Re-baseline, or every seek up to the old generation would be
            // ignored. A non-zero generation is a seek made to the new
            // service while this instance was alive.
            lastSeekGeneration_ = value.generation;
            apply = value.generation > 0;
        }
        if (apply) {
            requestedSeekSec_.store(value.position_sec, std::memory_order_relaxed);
            const std::lock_guard<std::mutex> lock(providerMutex_);
            if (!providersDetached_ && seekSink_) seekSink_(value.position_sec);
        }
    }

    if (threadShouldExit()) return;

    // Apply desktop-pushed DSP targets on this owned worker. This avoids a
    // queued callback outliving the processor and does not use gestures,
    // which are message-thread-only.
    if (auto params = bridge.pollPluginParams(id); params.is_ok()) {
        observeServiceEpoch(params.value().serviceEpoch);
        const int generation = params.value().generation;
        // AUDIT-003: the service keeps returning the last push for its whole
        // lifetime. The first successful poll only records that generation as
        // a baseline - applying it would overwrite the DAW-restored state of
        // every instance in a freshly opened project with one stale push.
        const auto& pushed = params.value().params;
        const bool afterOutage = std::exchange(outageSinceParamPoll_, false);
        if (!paramBaselineSet_) {
            paramBaselineSet_ = true;
            lastParamGeneration_.store(generation, std::memory_order_relaxed);
            lastSeenParams_ = pushed;
            return;
        }
        const int last = lastParamGeneration_.load(std::memory_order_relaxed);
        bool apply = false;
        if (generation != last) {
            // A new push - or, when the generation went backwards, a service
            // that restarted (MED-07). Either way it is the new baseline: an
            // empty generation-0 reply re-baselines, so the restarted
            // service's first push (generation 1) is no longer mistaken for
            // the stale generation 1.
            lastParamGeneration_.store(generation, std::memory_order_relaxed);
            apply = !pushed.empty();
        } else if (afterOutage && !pushed.empty() && pushed != lastSeenParams_) {
            // MED-07: the same generation with different params after the
            // service was unreachable can only be a restarted service whose
            // counter caught up with the stale one before this instance
            // polled it.
            apply = true;
        }
        lastSeenParams_ = pushed;
        if (apply) {
            const std::lock_guard<std::mutex> lock(providerMutex_);
            if (!providersDetached_ && parameterSink_)
                for (const auto& [name, value] : pushed) parameterSink_(name, value);
        }
    } else {
        outageSinceParamPoll_ = true;
    }
}

void CopilotTransportController::observeServiceEpoch(const juce::String& epoch)
{
    if (epoch.isEmpty()) return; // older service; keep the generation fallback
    if (serviceEpoch_.isEmpty()) {
        serviceEpoch_ = epoch;
        return;
    }
    if (serviceEpoch_ == epoch) return;

    // A new service process starts both counters from zero. Re-baseline both
    // routes together so the first post-restart seek or parameter push is
    // applied even when its generation equals the old process's last value.
    serviceEpoch_ = epoch;
    lastSeekGeneration_ = 0;
    seekBaselineSet_ = true;
    lastParamGeneration_.store(0, std::memory_order_relaxed);
    paramBaselineSet_ = true;
    lastSeenParams_.clear();
}

} // namespace khensu
