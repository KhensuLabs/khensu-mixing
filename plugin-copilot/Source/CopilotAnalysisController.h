#pragma once

#include <JuceHeader.h>
#include <khensu/analysis/AnalysisResult.h>
#include <khensu/feedback/IssueState.h>
#include <khensu/ipc/DeepAnalysisResponse.h>
#include <khensu/recommendations/Recommendation.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace khensu {

/// MED-09: one deep service analysis per file per process. Every instance's
/// load (and the ARA source analysis) used to start its own Advanced job for
/// the same file, so reopening a 16-instance project queued 16 jobs behind
/// the plugin's two workers. Now the first caller for a file fetches; callers
/// that arrive while it runs wait for its result (cancellably); later callers
/// reuse it. The key carries the file's size and modification time, so an
/// edited file is analysed again. A failed fetch is remembered for
/// kFailureHoldMs so a down or wedged service is not asked once per instance;
/// a cancelled one is forgotten at once and the next waiter fetches instead.
/// No thread, plain data: the process-wide copy is safe at module unload.
class SharedServiceEnrichment {
  public:
    using Payload = ipc::DeepAnalysisResponse;
    using CancelCheck = std::function<bool()>;
    /// Returns the payload, or std::nullopt when it failed or was cancelled.
    using Fetch = std::function<std::optional<Payload>(const CancelCheck& cancelled)>;

    static constexpr std::size_t kMaxEntries = 8;
    static constexpr juce::uint32 kFailureHoldMs = 10000;
    static constexpr int kWaitSliceMs = 100; ///< how often a waiter checks its cancel

    /// The cached payload for `key`, the one another caller is fetching, or
    /// `fetch`'s result. std::nullopt when cancelled or the fetch failed.
    std::optional<Payload> getOrFetch(const std::string& key, const CancelCheck& cancelled, const Fetch& fetch);

    /// path|size|mtime - a different key when the file changes on disk.
    static std::string keyFor(const std::string& path);

    /// The instance the plugin's loads share.
    static SharedServiceEnrichment& processWide();

    /// Times a fetch actually ran (tests).
    int fetchCount() const noexcept { return fetches_.load(std::memory_order_relaxed); }

  private:
    struct Entry {
        bool inFlight = false;
        bool failed = false;
        juce::uint32 failedAtMs = 0;
        std::optional<Payload> payload;
        std::uint64_t lastUse = 0;
    };
    void evictLocked();

    std::mutex mutex_;
    std::condition_variable cv_;
    std::map<std::string, Entry> entries_;
    std::uint64_t useCounter_ = 0;
    std::atomic<int> fetches_{0};
};

/// Owns the plugin's non-real-time session refresh and its shared snapshot.
///
/// The worker never dereferences the processor or this controller: it holds
/// a shared_ptr to the State block, which outlives the controller. Nothing on
/// the message thread ever joins it (audit H3 - a join froze the DAW for a
/// whole 15-60 s analysis):
///   * loadLastSessionAsync() bumps a generation counter. ONE worker per
///     controller (PLG-11): when a load is already running the request is
///     queued, the running load sees its generation change at the next stage
///     boundary, stops without publishing, and the same worker then runs the
///     newest request. Superseded requests in between are dropped, so an
///     uncancellable stage (the native decode) never runs more than once at a
///     time however often the user clicks.
///   * the destructor raises a shutdown flag and only waits a short, bounded
///     time for the (cancelled) worker to leave plugin code. Every stage is
///     cancellable, including the deep-analysis HTTP wait (job + 100 ms polls
///     instead of one blocking request). If a worker still overruns the
///     budget, the plugin module is pinned so its code is never unmapped
///     under the running thread.
class CopilotAnalysisController final {
  public:
    /// T3-C: the session's integrated-loudness window (LUFS) - its playback
    /// intent's target when one overrides the genre (PlaybackIntentTargets.h),
    /// else the genre's window - as centre +/- tolerance.
    struct LoudnessTarget {
        float lufs = -14.0f;      ///< the streaming default until a session loads
        float toleranceLu = 1.0f;
    };

    /// Everything one load publishes, swapped in atomically under the lock.
    struct LoadedSnapshot {
        AnalysisResult analysis;
        std::vector<Recommendation> recs;
        /// Stored issue-queue state per finding (absent = open), read the
        /// way the desktop's queue reads it (issue_state, CON-1).
        std::map<std::string, issue_state::State> states;
        std::string sessionId;
        /// WF-8: graded from the desktop's stored measurements, not a
        /// fresh analysis of the file.
        bool fromStoredResult = false;
        LoudnessTarget loudnessTarget; ///< T3-C
    };

    /// Returns true once the load should stop (superseded or shutting down).
    using CancelCheck = std::function<bool()>;
    /// The background pipeline. Must poll `cancelled` between stages and
    /// return std::nullopt when there is nothing to publish.
    using Loader = std::function<std::optional<LoadedSnapshot>(const CancelCheck& cancelled)>;

    /// `loader` is a test seam; empty uses loadLatestSession().
    explicit CopilotAnalysisController(Loader loader = {});
    ~CopilotAnalysisController();

    bool hasAnalysis() const noexcept;
    void getSnapshot(AnalysisResult& outAnalysis, std::vector<Recommendation>& outRecs) const;

    /// THREAD_CONTEXT(UIThread). Never blocks. onLoaded is posted to the
    /// message thread when this (latest) load finishes; a load superseded by
    /// a later call, or cut short by destruction, does not call back.
    void loadLastSessionAsync(std::function<void()> onLoaded);

    void setIssueState(const std::string& recId, issue_state::State state);
    /// Open when the store has no row for it.
    issue_state::State issueState(const std::string& recId) const;
    std::string getSessionId() const;
    /// T3-C: the loaded session's loudness window. THREAD_CONTEXT(AnyThread)
    LoudnessTarget loudnessTarget() const;

    /// Number of workers that have not yet left plugin code (tests).
    int getNumRunningWorkers() const;

    /// The production pipeline: the bound session (or the latest) -> native
    /// analysis -> optional cancellable deep analysis from the desktop-owned
    /// service -> recs against the session's genre (WF-8).
    static std::optional<LoadedSnapshot> loadLatestSession(const CancelCheck& cancelled);
    static std::optional<LoadedSnapshot> loadSession(const std::string& sessionId, const CancelCheck& cancelled);

    /// WF-8: the desktop session this instance follows ("" = the newest).
    /// The next load uses it. THREAD_CONTEXT(AnyThread)
    void setBoundSessionId(const std::string& sessionId);
    std::string boundSessionId() const;

    /// (id, name) of the desktop's recent sessions, newest first, for the
    /// session picker. Reads khensu.db read-only. THREAD_CONTEXT(UIThread)
    static std::vector<std::pair<std::string, std::string>> recentSessions(int limit = 12);

    /// Deep analysis of `path` through the desktop-owned service as a job
    /// polled every 100 ms (cancellable; the server job is cancelled too).
    /// True when the service result was merged into `analysis`. Also used by
    /// the ARA audio-source analysis (CE-DAW-1). MED-09: shared through
    /// SharedServiceEnrichment::processWide(), so instances loading the same
    /// file start one job between them, and a reload reuses its result.
    static bool enrichFromService(AnalysisResult& analysis, const std::string& path, const CancelCheck& cancelled);

    /// Merges a deep-analysis payload into `analysis` (what enrichFromService
    /// does with the service's answer).
    static void applyServiceResult(const ipc::DeepAnalysisResponse& deep, AnalysisResult& analysis);

    /// Bounded wait the destructor allows a cancelled worker to finish.
    static constexpr int kShutdownWaitMs = 2500;

    /// HIGH-03: cancels every load (no wait). An owner tearing several
    /// workers down signals them all first, then waits against one deadline.
    void beginShutdown() noexcept;
    /// HIGH-03: cancels (if not yet), then waits at most `waitMs` for the
    /// worker to leave plugin code; the destructor then waits no more. The
    /// worker runs on PluginWorkerPool (the module is pinned and the State
    /// block it uses is shared), so returning early is safe. True when no
    /// worker was still running.
    bool finishShutdown(int waitMs);

  private:
    struct State {
        juce::SpinLock mutex;
        std::optional<AnalysisResult> analysis;
        std::vector<Recommendation> recs;
        std::map<std::string, issue_state::State> states;
        std::string sessionId;
        LoudnessTarget loudnessTarget; ///< T3-C

        std::atomic<uint64_t> generation{0};
        std::atomic<bool> shutdown{false};

        std::mutex runMutex;
        std::condition_variable runCv;
        int running = 0;
        /// Newest request queued behind the running worker (runMutex).
        bool pending = false;
        /// WF-8: the bound desktop session (mutex), "" = newest.
        std::string boundSessionId;
        std::function<void()> pendingOnLoaded;
    };

    static void runWorker(std::shared_ptr<State> state, uint64_t generation, Loader loader,
                          std::function<void()> onLoaded);

    std::shared_ptr<State> state_{std::make_shared<State>()};
    Loader loader_;
    bool shutdownWaited_ = false; ///< finishShutdown() already ran (owner thread)

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CopilotAnalysisController)
};

} // namespace khensu
