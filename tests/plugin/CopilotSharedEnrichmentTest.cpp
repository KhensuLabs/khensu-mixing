// tests/plugin/CopilotSharedEnrichmentTest.cpp
// MED-09: instances loading the same file share one deep service analysis
// instead of each starting its own job; a cancelled fetch hands over to a
// waiting instance, a failed one is not retried by every instance at once.
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/CopilotAnalysisController.h"

#include <atomic>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <vector>

using khensu::CopilotAnalysisController;
using khensu::SharedServiceEnrichment;

namespace {
SharedServiceEnrichment::Payload payload(float bpm)
{
    SharedServiceEnrichment::Payload p;
    p.bpm = bpm;
    p.key = "A minor";
    return p;
}
const SharedServiceEnrichment::CancelCheck never = [] { return false; };
} // namespace

TEST_CASE("sixteen instances on one file start one service analysis (MED-09)", "[plugin][analysis][med09]")
{
    SharedServiceEnrichment shared;
    std::atomic<int> jobs{0};
    const auto slowJob = [&jobs](const SharedServiceEnrichment::CancelCheck&) {
        ++jobs;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return std::optional<SharedServiceEnrichment::Payload>(payload(128.0f));
    };

    std::atomic<int> received{0};
    std::vector<std::thread> instances;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 16; ++i) {
        instances.emplace_back([&] {
            const auto result = shared.getOrFetch("C:/mix.wav|100|1", never, slowJob);
            if (result && result->bpm == 128.0f) ++received;
        });
    }
    for (auto& t : instances) t.join();
    const auto elapsed = std::chrono::steady_clock::now() - start;

    CHECK(jobs.load() == 1);
    CHECK(shared.fetchCount() == 1);
    CHECK(received.load() == 16);
    // Everyone waited for the one job, not for sixteen of them in turn.
    CHECK(elapsed < std::chrono::seconds(3));

    // A reload reuses it; another file gets its own.
    CHECK(shared.getOrFetch("C:/mix.wav|100|1", never, slowJob).has_value());
    CHECK(jobs.load() == 1);
    CHECK(shared.getOrFetch("C:/other.wav|5|1", never, slowJob).has_value());
    CHECK(jobs.load() == 2);
}

TEST_CASE("a cancelled fetch hands over to a waiting instance (MED-09)", "[plugin][analysis][med09]")
{
    SharedServiceEnrichment shared;
    std::atomic<bool> leaderCancelled{false};
    std::atomic<int> jobs{0};
    std::atomic<bool> leaderStarted{false};
    std::atomic<bool> leaderGotResult{true};

    std::thread leader([&] {
        const SharedServiceEnrichment::CancelCheck cancelled = [&] { return leaderCancelled.load(); };
        const auto result = shared.getOrFetch("k", cancelled, [&](const SharedServiceEnrichment::CancelCheck& c) {
            ++jobs;
            leaderStarted = true;
            while (!c()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return std::optional<SharedServiceEnrichment::Payload>{}; // the job was cancelled
        });
        leaderGotResult = result.has_value(); // Catch2 assertions stay on the main thread
    });
    while (!leaderStarted.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));

    std::optional<SharedServiceEnrichment::Payload> followerResult;
    std::thread follower([&] {
        followerResult = shared.getOrFetch("k", never, [&](const SharedServiceEnrichment::CancelCheck&) {
            ++jobs;
            return std::optional<SharedServiceEnrichment::Payload>(payload(90.0f));
        });
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the follower is waiting now
    leaderCancelled = true; // the leader's load is superseded
    leader.join();
    follower.join();

    CHECK_FALSE(leaderGotResult.load());
    REQUIRE(followerResult.has_value());
    CHECK(followerResult->bpm == 90.0f);
    CHECK(jobs.load() == 2);
}

TEST_CASE("a waiting instance can still be cancelled (MED-09)", "[plugin][analysis][med09]")
{
    SharedServiceEnrichment shared;
    std::atomic<bool> release{false};
    std::atomic<bool> started{false};
    std::thread leader([&] {
        shared.getOrFetch("k", never, [&](const SharedServiceEnrichment::CancelCheck&) {
            started = true;
            while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return std::optional<SharedServiceEnrichment::Payload>(payload(100.0f));
        });
    });
    while (!started.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));

    std::atomic<bool> waiterCancelled{false};
    std::atomic<bool> waiterDone{false};
    std::atomic<bool> waiterGotResult{true};
    std::thread waiter([&] {
        const auto result = shared.getOrFetch("k", [&] { return waiterCancelled.load(); },
                                              [](const SharedServiceEnrichment::CancelCheck&) {
                                                  return std::optional<SharedServiceEnrichment::Payload>{};
                                              });
        waiterGotResult = result.has_value();
        waiterDone = true;
    });
    waiterCancelled = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!waiterDone.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(waiterDone.load()); // left within a wait slice, while the job still runs
    release = true;
    leader.join();
    waiter.join();
    CHECK_FALSE(waiterGotResult.load());
    CHECK(shared.fetchCount() == 1);
}

TEST_CASE("a failed service analysis is not retried by every instance (MED-09)", "[plugin][analysis][med09]")
{
    SharedServiceEnrichment shared;
    int jobs = 0;
    const auto failing = [&jobs](const SharedServiceEnrichment::CancelCheck&) {
        ++jobs;
        return std::optional<SharedServiceEnrichment::Payload>{};
    };
    CHECK_FALSE(shared.getOrFetch("k", never, failing).has_value());
    CHECK_FALSE(shared.getOrFetch("k", never, failing).has_value());
    CHECK(jobs == 1); // held for kFailureHoldMs

    // A fetch that throws never leaves waiters stuck.
    CHECK_THROWS(shared.getOrFetch("t", never, [](const SharedServiceEnrichment::CancelCheck&)
                                       -> std::optional<SharedServiceEnrichment::Payload> {
        throw std::runtime_error("boom");
    }));
    CHECK(shared.getOrFetch("t", never, [](const SharedServiceEnrichment::CancelCheck&) {
                     return std::optional<SharedServiceEnrichment::Payload>(payload(70.0f));
                 }).has_value());
}

TEST_CASE("the shared cache stays bounded (MED-09)", "[plugin][analysis][med09]")
{
    SharedServiceEnrichment shared;
    int jobs = 0;
    const auto ok = [&jobs](const SharedServiceEnrichment::CancelCheck&) {
        ++jobs;
        return std::optional<SharedServiceEnrichment::Payload>(payload(1.0f));
    };
    for (std::size_t i = 0; i < SharedServiceEnrichment::kMaxEntries + 4; ++i)
        CHECK(shared.getOrFetch("file" + std::to_string(i), never, ok).has_value());
    CHECK(jobs == static_cast<int>(SharedServiceEnrichment::kMaxEntries + 4));
    // The newest are still cached, the oldest were evicted.
    const int before = jobs;
    shared.getOrFetch("file" + std::to_string(SharedServiceEnrichment::kMaxEntries + 3), never, ok);
    CHECK(jobs == before);
    shared.getOrFetch("file0", never, ok);
    CHECK(jobs == before + 1);
}

TEST_CASE("the key changes when the file changes on disk (MED-09)", "[plugin][analysis][med09]")
{
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getNonexistentChildFile("khensu_med09_", ".wav");
    REQUIRE(file.replaceWithText("abc"));
    const auto path = file.getFullPathName().toStdString();
    const auto before = SharedServiceEnrichment::keyFor(path);
    REQUIRE(file.appendText("more"));
    (void) file.setLastModificationTime(file.getLastModificationTime() + juce::RelativeTime::seconds(5.0));
    CHECK(SharedServiceEnrichment::keyFor(path) != before);
    (void) file.deleteFile();
    CHECK(SharedServiceEnrichment::keyFor(path) == path); // gone: the path alone
}

TEST_CASE("a service payload merges into the analysis (MED-09)", "[plugin][analysis][med09]")
{
    khensu::AnalysisResult analysis;
    CopilotAnalysisController::applyServiceResult(payload(124.0f), analysis);
    CHECK(analysis.python_analysis_ran);
}
