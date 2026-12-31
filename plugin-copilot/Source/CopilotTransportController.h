#pragma once

#include <JuceHeader.h>
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/ipc/ServiceHealthTracker.h>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace khensu {

class ITransportBridge {
  public:
    using PlayheadState = ipc::HttpServiceBridge::PlayheadState;
    using SeekState = ipc::HttpServiceBridge::SeekState;
    using PluginParams = ipc::HttpServiceBridge::PluginParams;
    using SeekResult = khensu::Result<SeekState, ipc::BridgeError>;
    using PluginParamsResult = khensu::Result<PluginParams, ipc::BridgeError>;

    virtual ~ITransportBridge() = default;
    /// `state.instance_id` names the posting instance (PLG-04).
    virtual bool postPlayhead(const PlayheadState& state) = 0;
    /// `sinceGeneration` is the last seek generation this instance applied
    /// (0 before the first poll); with it the service never consumes a seek.
    virtual SeekResult pollSeek(int sinceGeneration) = 0;
    /// Returns params only when the push was untargeted or targeted here.
    virtual PluginParamsResult pollPluginParams(const juce::String& instanceId) = 0;
};

/// MED-10: one GET /transport/seek per process per window, shared by every
/// instance's transport worker. A seek's answer does not depend on the asking
/// instance (each compares the generation itself), so N instances need one
/// request, not N. The fetch is made with since=0 and `pending` is recomputed
/// for each caller's `since`. The cache holds no thread and only plain data,
/// so the process-wide copy is safe to destroy at module unload.
class SharedSeekPoll {
  public:
    using SeekResult = ITransportBridge::SeekResult;
    static constexpr int kMaxAgeMs = 180; ///< a little under one active tick

    /// Returns a result fetched by `bridge` (or another caller's bridge) no
    /// more than kMaxAgeMs ago. Concurrent callers wait for one fetch.
    SeekResult poll(ITransportBridge& bridge, int sinceGeneration);

    /// The process-wide instance every worker shares.
    static SharedSeekPoll& processWide();

    int fetchCount() const noexcept { return fetches_.load(std::memory_order_relaxed); }

  private:
    std::mutex mutex_;
    bool haveResult_ = false;
    bool inFlight_ = false;
    bool lastOk_ = false;
    ITransportBridge::SeekState last_;
    ipc::BridgeError lastError_{};
    juce::uint32 fetchedAtMs_ = 0;
    std::atomic<int> fetches_{0};
};

/// Owns the desktop/plugin transport polling lifecycle. Processor audio state
/// stays in the processor; this worker receives a snapshot provider and sends
/// updates back through narrow sinks, so the bridge/thread policy is isolated.
class CopilotTransportController final : public juce::Thread {
  public:
    using PlayheadProvider = std::function<ipc::HttpServiceBridge::PlayheadState()>;
    using PreparedProvider = std::function<bool()>;
    using SeekSink = std::function<void(float)>;
    using ParameterSink = std::function<void(const juce::String&, float)>;
    using BridgeFactory = std::function<std::unique_ptr<ITransportBridge>()>;

    CopilotTransportController(PreparedProvider preparedProvider, PlayheadProvider playheadProvider,
                                SeekSink seekSink, ParameterSink parameterSink, BridgeFactory bridgeFactory = {});
    ~CopilotTransportController() override;

    /// Executes one transport poll without waiting or touching the network
    /// itself. The worker calls this with its injected bridge; tests can call it
    /// with a fake bridge to cover health and sink behavior deterministically.
    void pollOnce(ITransportBridge& bridge);

    /// MED-10: how long the worker waits before its next poll, from the last
    /// poll's outcome: kActiveIntervalMs while the host plays or the playhead
    /// moved, kIdleIntervalMs while it sits still, and a failure backoff (up to
    /// kMaxBackoffMs) while the service does not answer. Worker thread (tests
    /// call it after pollOnce).
    int nextPollIntervalMs() const noexcept;
    static int pollIntervalMs(bool active, int consecutiveFailures) noexcept;
    static constexpr int kActiveIntervalMs = 200;
    static constexpr int kIdleIntervalMs = 1000; ///< well inside the service's 10 s live window
    static constexpr int kMaxBackoffMs = 2000;

    ipc::ServiceHealthStatus serviceHealthStatus() const noexcept
    {
        return serviceHealthStatus_.load(std::memory_order_relaxed);
    }
    int serviceHealthConsecutiveFailures() const noexcept
    {
        return serviceHealthFailures_.load(std::memory_order_relaxed);
    }
    float requestedSeekSec() const noexcept { return requestedSeekSec_.load(std::memory_order_relaxed); }

    /// The stable per-instance id every transport route is keyed by (PLG-04).
    /// Any thread; the worker reads it on each tick, so a restored id takes
    /// effect on the next poll.
    void setInstanceId(const juce::String& instanceId);
    juce::String instanceId() const;

    /// HIGH-03: asks the worker to stop and wakes its wait; never joins.
    void requestStop()
    {
        signalThreadShouldExit();
        notify();
    }
    /// HIGH-03: cuts the worker off from its owner's providers and sinks.
    /// After this returns none of them runs again - it waits only for a call
    /// already in flight, and every provider is non-blocking (a telemetry
    /// snapshot, an atomic store plus callAsync). From then on the worker
    /// touches only this object, so an owner that cannot wait for it to
    /// finish an HTTP call may hand the controller off (UnloadReaper) instead
    /// of joining it on the host's message thread.
    void detachProviders();
    bool providersDetached() const;

  private:
    void run() override;
    void observeServiceEpoch(const juce::String& epoch);

    /// Guards the four providers/sinks and providersDetached_: held while one
    /// runs, so detachProviders() cannot return during a call into the owner.
    mutable std::mutex providerMutex_;
    bool providersDetached_ = false;

    PreparedProvider preparedProvider_;
    PlayheadProvider playheadProvider_;
    SeekSink seekSink_;
    ParameterSink parameterSink_;
    BridgeFactory bridgeFactory_;
    ipc::ServiceHealthTracker healthTracker_;
    std::atomic<int> lastParamGeneration_{0};
    bool paramBaselineSet_ = false; ///< worker-only: first param poll is baseline-only
    int lastSeekGeneration_ = -1;   ///< worker-only: last seek generation seen
    bool seekBaselineSet_ = false;  ///< worker-only: first seek poll is baseline-only
    /// MED-07, worker-only: the params the service held at the last param
    /// poll, and whether the service stopped answering since then. Together
    /// they tell a restarted service's first push (its counter starts again
    /// at 1, possibly equal to the stale generation) from a repeat.
    std::map<juce::String, float> lastSeenParams_;
    bool outageSinceParamPoll_ = false;
    juce::String serviceEpoch_; ///< worker-only process epoch shared by seek and parameter routes
    /// MED-10, worker-only: the last posted playhead, for the idle backoff.
    bool lastTickActive_ = true;
    bool havePostedPlayhead_ = false;
    bool lastPostedPlaying_ = false;
    float lastPostedPosition_ = 0.0f;
    mutable juce::CriticalSection instanceIdLock_;
    juce::String instanceId_;
    std::atomic<ipc::ServiceHealthStatus> serviceHealthStatus_{ipc::ServiceHealthStatus::NeverConnected};
    std::atomic<int> serviceHealthFailures_{0};
    std::atomic<float> requestedSeekSec_{0.0f};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CopilotTransportController)
};

} // namespace khensu
