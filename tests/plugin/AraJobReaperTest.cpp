// tests/plugin/AraJobReaperTest.cpp
// CRIT-03 / MED-19: the ARA document controller hands cancelled analysis
// jobs to a JobReaper instead of waiting for them on the host's message
// thread, and on teardown leaks (never frees) a job that is still running.
// The ARA controller itself is only compiled into KhensuCopilotARA, so this
// tests the reaper it uses, with a job that ignores cancellation the way the
// shared-core analyzer stage does.
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/ara/AraJobReaper.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>

namespace {

/// Like AudioAnalyzer::analyze: does not poll shouldExit(), so only
/// `release` ends it. Records that the pool asked it to exit.
class StubbornJob final : public juce::ThreadPoolJob {
  public:
    StubbornJob() : juce::ThreadPoolJob("ara-reaper-test") {}

    JobStatus runJob() override
    {
        started.store(true);
        while (!release.load()) {
            if (shouldExit()) sawExitRequest.store(true);
            juce::Thread::sleep(1);
        }
        return jobHasFinished;
    }

    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    std::atomic<bool> sawExitRequest{false};
};

/// Stands in for RetiredAnalysis (job + the reader/result it borrows).
struct Payload {
    explicit Payload(std::atomic<int>& counter) : destroyed(&counter) {}
    ~Payload() { destroyed->fetch_add(1); }
    std::unique_ptr<StubbornJob> job = std::make_unique<StubbornJob>();
    std::atomic<int>* destroyed;
};

bool waitUntil(const std::function<bool()>& condition, int timeoutMs = 5000)
{
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
    while (!condition()) {
        if (juce::Time::getMillisecondCounter() > deadline) return false;
        juce::Thread::sleep(2);
    }
    return true;
}

using Reaper = khensu::ara::JobReaper<Payload>;

} // namespace

TEST_CASE("a cancelled job that has not started is dropped and freed at once (MED-19)", "[plugin][ara]")
{
    juce::ThreadPool pool(1);
    StubbornJob blocker; // keeps the only worker busy so the next job stays queued
    pool.addJob(&blocker, false);
    REQUIRE(waitUntil([&] { return blocker.started.load(); }));

    std::atomic<int> destroyed{0};
    {
        Reaper reaper(pool);
        auto payload = std::make_unique<Payload>(destroyed);
        auto* job = payload->job.get();
        pool.addJob(job, false);
        CHECK(reaper.retire(job, std::move(payload)));
        CHECK(destroyed.load() == 1);
        CHECK_FALSE(pool.contains(job));
        CHECK(reaper.pending() == 0);
    }

    blocker.release.store(true);
    CHECK(pool.removeAllJobs(true, 5000));
}

TEST_CASE("a finished job is freed when it is retired", "[plugin][ara]")
{
    juce::ThreadPool pool(1);
    std::atomic<int> destroyed{0};
    Reaper reaper(pool);
    auto payload = std::make_unique<Payload>(destroyed);
    auto* job = payload->job.get();
    job->release.store(true);
    pool.addJob(job, false);
    REQUIRE(waitUntil([&] { return !pool.contains(job); }));

    CHECK(reaper.retire(job, std::move(payload)));
    CHECK(destroyed.load() == 1);
}

TEST_CASE("retiring a running job never blocks and frees it only once it stops (CRIT-03 / MED-19)",
          "[plugin][ara]")
{
    juce::ThreadPool pool(1);
    std::atomic<int> destroyed{0};
    Reaper reaper(pool);

    auto payload = std::make_unique<Payload>(destroyed);
    auto* job = payload->job.get();
    pool.addJob(job, false);
    REQUIRE(waitUntil([&] { return job->started.load(); }));

    // The old code waited up to 5 s here, on the host's message thread.
    const auto before = std::chrono::steady_clock::now();
    const bool freedNow = reaper.retire(job, std::move(payload));
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before).count();
    CHECK_FALSE(freedNow);
    CHECK(elapsedMs < 250);
    CHECK(reaper.pending() == 1);
    CHECK(waitUntil([&] { return job->sawExitRequest.load(); })); // the pool signalled it

    // Still running: the timer's reap must not free what the job uses.
    juce::Thread::sleep(20);
    CHECK(reaper.reap() == 1);
    CHECK(destroyed.load() == 0);

    job->release.store(true);
    CHECK(waitUntil([&] { return reaper.reap() == 0; }));
    CHECK(destroyed.load() == 1);
}

TEST_CASE("teardown overrun leaks a running job instead of freeing it under the thread (CRIT-03)",
          "[plugin][ara]")
{
    juce::ThreadPool pool(1);
    std::atomic<int> destroyed{0};
    Reaper reaper(pool);

    auto payload = std::make_unique<Payload>(destroyed);
    auto* raw = payload.get();
    auto* job = payload->job.get();
    pool.addJob(job, false);
    REQUIRE(waitUntil([&] { return job->started.load(); }));

    CHECK_FALSE(reaper.retire(job, std::move(payload)));
    // The controller's one bounded teardown wait times out...
    CHECK_FALSE(pool.removeAllJobs(true, 50));
    // ...so what the job still uses is leaked, not freed.
    const auto leaked = reaper.abandon();
    REQUIRE(leaked.size() == 1);
    CHECK(leaked.front() == raw);
    CHECK(reaper.pending() == 0);
    CHECK(destroyed.load() == 0);
    CHECK(job->started.load()); // the job's memory is still valid to touch

    // Test cleanup only: once the job has really left the pool, free it.
    job->release.store(true);
    REQUIRE(waitUntil([&] { return !pool.contains(job); }));
    delete leaked.front();
    CHECK(destroyed.load() == 1);
}

TEST_CASE("a reaper destroyed with a running job leaks it rather than freeing it", "[plugin][ara]")
{
    juce::ThreadPool pool(1);
    std::atomic<int> destroyed{0};
    auto payload = std::make_unique<Payload>(destroyed);
    auto* raw = payload.get();
    auto* job = payload->job.get();
    pool.addJob(job, false);
    REQUIRE(waitUntil([&] { return job->started.load(); }));

    {
        Reaper reaper(pool);
        CHECK_FALSE(reaper.retire(job, std::move(payload)));
    } // ~JobReaper: abandon, never free
    CHECK(destroyed.load() == 0);

    job->release.store(true);
    REQUIRE(waitUntil([&] { return !pool.contains(job); }));
    delete raw; // test cleanup
    CHECK(destroyed.load() == 1);
}
