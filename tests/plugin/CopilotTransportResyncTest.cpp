// tests/plugin/CopilotTransportResyncTest.cpp
// MED-07: desktop parameter pushes and seeks still land after the service
// restarts (its generation counters begin again at 0).
// MED-10: transport polling backs off while the host is idle or the service
// does not answer, and the seek poll is shared by every instance.
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/CopilotTransportController.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <thread>
#include <vector>

namespace {

using khensu::CopilotTransportController;
using khensu::ITransportBridge;
using khensu::SharedSeekPoll;

class ScriptedBridge final : public ITransportBridge {
  public:
    bool postResult = true;
    SeekState seek;
    PluginParams params;
    int postCalls = 0, seekCalls = 0, paramsCalls = 0;

    bool postPlayhead(const PlayheadState&) override
    {
        ++postCalls;
        return postResult;
    }
    SeekResult pollSeek(int) override
    {
        ++seekCalls;
        return SeekResult::ok(seek);
    }
    PluginParamsResult pollPluginParams(const juce::String&) override
    {
        ++paramsCalls;
        return PluginParamsResult::ok(params);
    }
};

struct Recorder {
    int pushes = 0;
    std::map<juce::String, float> applied;
    int seeks = 0;
    float lastSeek = 0.0f;
};

CopilotTransportController makeController(Recorder& r, std::function<ITransportBridge::PlayheadState()> playhead = {})
{
    if (!playhead) playhead = [] { return ITransportBridge::PlayheadState{}; };
    return CopilotTransportController(
        [] { return true; }, std::move(playhead),
        [&r](float pos) {
            ++r.seeks;
            r.lastSeek = pos;
        },
        [&r](const juce::String& name, float value) {
            ++r.pushes;
            r.applied[name] = value;
        });
}

void setParams(ScriptedBridge& bridge, int generation, std::map<juce::String, float> params)
{
    bridge.params.generation = generation;
    bridge.params.params = std::move(params);
}

} // namespace

TEST_CASE("a parameter push after a service restart is applied (MED-07)", "[plugin][transport][med07]")
{
    Recorder r;
    auto controller = makeController(r);
    ScriptedBridge bridge;

    // 1. Baseline: the push the service held before this instance existed.
    setParams(bridge, 1, {{"eq_gain_db", -1.0f}});
    controller.pollOnce(bridge);
    CHECK(r.pushes == 0);
    // 2. A new push applies.
    setParams(bridge, 2, {{"eq_gain_db", -2.0f}});
    controller.pollOnce(bridge);
    CHECK(r.pushes == 1);
    // 3. The service restarted: generation 0, nothing pushed yet.
    setParams(bridge, 0, {});
    controller.pollOnce(bridge);
    CHECK(r.pushes == 1);
    // 4. Its first push is generation 1 - applied (it used to be dropped).
    setParams(bridge, 1, {{"comp_ratio", 3.0f}});
    controller.pollOnce(bridge);
    CHECK(r.pushes == 2);
    CHECK(r.applied["comp_ratio"] == 3.0f);
    // 5. Generation 2 equals the stale one from before the restart - applied.
    setParams(bridge, 2, {{"comp_ratio", 4.0f}});
    controller.pollOnce(bridge);
    CHECK(r.pushes == 3);
    CHECK(r.applied["comp_ratio"] == 4.0f);
    // And re-polling it stays idempotent.
    controller.pollOnce(bridge);
    CHECK(r.pushes == 3);
}

TEST_CASE("a restarted service's push at the stale generation is applied after an outage (MED-07)",
          "[plugin][transport][med07]")
{
    Recorder r;
    auto controller = makeController(r);
    ScriptedBridge bridge;
    setParams(bridge, 1, {{"eq_gain_db", -1.0f}});
    controller.pollOnce(bridge); // baseline at generation 1

    // The service goes away (the desktop restarts it)...
    bridge.postResult = false;
    controller.pollOnce(bridge);
    controller.pollOnce(bridge);
    // ...and comes back with a new push that is again generation 1.
    bridge.postResult = true;
    setParams(bridge, 1, {{"eq_gain_db", -6.0f}});
    controller.pollOnce(bridge);
    CHECK(r.pushes == 1);
    CHECK(r.applied["eq_gain_db"] == -6.0f);
    controller.pollOnce(bridge);
    CHECK(r.pushes == 1);

    // An outage that ends with the very same push is not re-applied (a busy
    // service, not a restart): it would overwrite the user's edits since.
    bridge.postResult = false;
    controller.pollOnce(bridge);
    bridge.postResult = true;
    controller.pollOnce(bridge);
    CHECK(r.pushes == 1);
}

TEST_CASE("seeks resume after a service restart (MED-07)", "[plugin][transport][med07]")
{
    Recorder r;
    auto controller = makeController(r);
    ScriptedBridge bridge;
    setParams(bridge, 0, {});
    bridge.seek.generation = 5; // baseline
    bridge.seek.position_sec = 10.0f;
    controller.pollOnce(bridge);
    CHECK(r.seeks == 0);
    bridge.seek.generation = 6;
    bridge.seek.position_sec = 20.0f;
    controller.pollOnce(bridge);
    CHECK(r.seeks == 1);

    // Restart: the counter is 0 again - nothing to apply, but re-baselined.
    bridge.seek.generation = 0;
    controller.pollOnce(bridge);
    CHECK(r.seeks == 1);
    bridge.seek.generation = 1;
    bridge.seek.position_sec = 3.5f;
    controller.pollOnce(bridge);
    CHECK(r.seeks == 2);
    CHECK(r.lastSeek == 3.5f);

    // A restarted service that already holds a seek when first seen.
    bridge.seek.generation = 4;
    controller.pollOnce(bridge);
    CHECK(r.seeks == 3);
    bridge.seek.generation = 2;
    bridge.seek.position_sec = 7.0f;
    controller.pollOnce(bridge);
    CHECK(r.seeks == 4);
    CHECK(r.lastSeek == 7.0f);
}

TEST_CASE("transport polling backs off when idle or unanswered (MED-10)", "[plugin][transport][med10]")
{
    using C = CopilotTransportController;
    CHECK(C::pollIntervalMs(true, 0) == C::kActiveIntervalMs);
    CHECK(C::pollIntervalMs(false, 0) == C::kIdleIntervalMs);
    CHECK(C::pollIntervalMs(true, 1) == 2 * C::kActiveIntervalMs);
    CHECK(C::pollIntervalMs(true, 2) == 4 * C::kActiveIntervalMs);
    CHECK(C::pollIntervalMs(true, 50) == C::kMaxBackoffMs);
    CHECK(C::pollIntervalMs(false, 50) == C::kMaxBackoffMs);

    Recorder r;
    ITransportBridge::PlayheadState state;
    auto controller = makeController(r, [&state] { return state; });
    ScriptedBridge bridge;

    controller.pollOnce(bridge); // first post: active
    CHECK(controller.nextPollIntervalMs() == C::kActiveIntervalMs);
    controller.pollOnce(bridge); // stopped, same place: idle
    CHECK(controller.nextPollIntervalMs() == C::kIdleIntervalMs);
    state.position_sec = 4.0f; // the user moved the playhead
    controller.pollOnce(bridge);
    CHECK(controller.nextPollIntervalMs() == C::kActiveIntervalMs);
    state.is_playing = true;
    controller.pollOnce(bridge);
    controller.pollOnce(bridge); // playing in place (a looped bar) is still active
    CHECK(controller.nextPollIntervalMs() == C::kActiveIntervalMs);

    // A service that does not take the playhead is not asked for seeks and
    // params in the same tick, and the next tick waits longer.
    const int seeks = bridge.seekCalls, params = bridge.paramsCalls;
    bridge.postResult = false;
    controller.pollOnce(bridge);
    CHECK(bridge.seekCalls == seeks);
    CHECK(bridge.paramsCalls == params);
    CHECK(controller.nextPollIntervalMs() == 2 * C::kActiveIntervalMs);
    controller.pollOnce(bridge);
    CHECK(controller.nextPollIntervalMs() == 4 * C::kActiveIntervalMs);
    bridge.postResult = true;
    controller.pollOnce(bridge);
    CHECK(controller.nextPollIntervalMs() == C::kActiveIntervalMs);
}

TEST_CASE("instances share one seek poll per window (MED-10)", "[plugin][transport][med10]")
{
    SharedSeekPoll shared;
    ScriptedBridge bridge;
    bridge.seek.generation = 3;
    bridge.seek.position_sec = 12.0f;

    // Sixteen instances asking at once cost one request.
    std::vector<std::thread> threads;
    std::atomic<int> ok{0};
    for (int i = 0; i < 16; ++i) {
        threads.emplace_back([&] {
            if (shared.poll(bridge, 0).is_ok()) ++ok;
        });
    }
    for (auto& t : threads) t.join();
    CHECK(ok.load() == 16);
    CHECK(shared.fetchCount() == 1);
    CHECK(bridge.seekCalls == 1);

    // `pending` is answered for each caller's own last generation.
    auto behind = shared.poll(bridge, 1);
    auto current = shared.poll(bridge, 3);
    REQUIRE(behind.is_ok());
    REQUIRE(current.is_ok());
    CHECK(behind.value().pending);
    CHECK_FALSE(current.value().pending);
    CHECK(current.value().generation == 3);
    CHECK(shared.fetchCount() == 1);

    // After the window the next caller fetches again.
    std::this_thread::sleep_for(std::chrono::milliseconds(SharedSeekPoll::kMaxAgeMs + 60));
    bridge.seek.generation = 4;
    auto fresh = shared.poll(bridge, 3);
    REQUIRE(fresh.is_ok());
    CHECK(fresh.value().pending);
    CHECK(shared.fetchCount() == 2);

    // Two controllers polling through the shared seek see the seek once each.
    Recorder a, b;
    auto first = makeController(a);
    auto second = makeController(b);
    struct Shared final : ITransportBridge {
        Shared(ITransportBridge& inner, SharedSeekPoll& seeks) : inner_(inner), seeks_(seeks) {}
        bool postPlayhead(const PlayheadState& s) override { return inner_.postPlayhead(s); }
        SeekResult pollSeek(int since) override { return seeks_.poll(inner_, since); }
        PluginParamsResult pollPluginParams(const juce::String& id) override { return inner_.pollPluginParams(id); }
        ITransportBridge& inner_;
        SharedSeekPoll& seeks_;
    };
    SharedSeekPoll group;
    Shared viaGroup(bridge, group);
    first.pollOnce(viaGroup);  // baselines at 4
    second.pollOnce(viaGroup);
    std::this_thread::sleep_for(std::chrono::milliseconds(SharedSeekPoll::kMaxAgeMs + 60));
    bridge.seek.generation = 5;
    bridge.seek.position_sec = 30.0f;
    first.pollOnce(viaGroup);
    second.pollOnce(viaGroup);
    first.pollOnce(viaGroup);
    second.pollOnce(viaGroup);
    CHECK(a.seeks == 1);
    CHECK(b.seeks == 1);
    CHECK(group.fetchCount() == 2);
}

TEST_CASE("Audit M-3: SharedSeekPoll does not block other callers while an HTTP poll is in flight",
          "[plugin][transport][audit]")
{
    struct SlowBridge final : ITransportBridge {
        std::atomic<bool> entered{false};
        std::atomic<bool> release{false};
        bool postPlayhead(const PlayheadState&) override { return true; }
        SeekResult pollSeek(int) override
        {
            entered.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            SeekState s;
            s.generation = 7;
            s.position_sec = 42.0f;
            return SeekResult::ok(s);
        }
        PluginParamsResult pollPluginParams(const juce::String&) override
        {
            return PluginParamsResult::ok(PluginParams{});
        }
    } slowBridge;

    SharedSeekPoll shared;
    std::thread first([&] { (void) shared.poll(slowBridge, 0); });
    while (!slowBridge.entered.load(std::memory_order_acquire))
        std::this_thread::sleep_for(std::chrono::milliseconds(2));

    // A second caller must return immediately without waiting for `first`.
    const auto t0 = std::chrono::steady_clock::now();
    const auto secondRes = shared.poll(slowBridge, 0);
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(secondRes.is_ok());
    CHECK(elapsedMs < 100);

    slowBridge.release.store(true, std::memory_order_release);
    first.join();
    CHECK(shared.fetchCount() == 1);
    const auto after = shared.poll(slowBridge, 0);
    REQUIRE(after.is_ok());
    CHECK(after.value().generation == 7);
}
