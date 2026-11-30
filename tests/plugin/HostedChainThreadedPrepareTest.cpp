// tests/plugin/HostedChainThreadedPrepareTest.cpp
// CRIT-01: a host that calls prepareToPlay on an engine thread while a hosted
// VST3 is loaded. JUCE's VST3PluginInstance::prepareToPlay takes the
// MessageManagerLock; the chain manager used to call it while holding its
// control lock, and the message thread's reaper / editor polls wait on that
// lock - both threads stopped for good. Hosted instances are now prepared on
// the message thread only, outside the lock, and skipped (dry, latency not
// counted) until then.
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/HostedPluginChainManager.h"
#include "FakeHostedInstances.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>

using khensu::HostedPluginChainManager;

namespace {

/// Stands in for JUCE's VST3PluginInstance: prepareToPlay off the message
/// thread waits for the MessageManager lock, as `MessageManagerLock lock;`
/// does. The wait can be aborted, so a regression fails the test instead of
/// hanging the run.
class MessageLockingInstance final : public juce::AudioPluginInstance {
  public:
    MessageLockingInstance()
        : juce::AudioPluginInstance(BusesProperties()
                                        .withInput("In", juce::AudioChannelSet::stereo(), true)
                                        .withOutput("Out", juce::AudioChannelSet::stereo(), true))
    {}

    void fillInPluginDescription(juce::PluginDescription& d) const override
    {
        d.name = "MessageLocking";
        d.pluginFormatName = "Internal";
        d.uniqueId = 0x4d4c;
    }
    const juce::String getName() const override { return "MessageLocking"; }

    void prepareToPlay(double sampleRate, int blockSize) override
    {
        auto* mm = juce::MessageManager::getInstanceWithoutCreating();
        if (mm != nullptr && !mm->isThisTheMessageThread()) {
            preparedOffMessageThread.fetch_add(1);
            // Hold whatever the caller holds long enough for the polling
            // timer to queue up behind it, then ask for the message thread.
            juce::Thread::sleep(100);
            if (!mmLock_.tryEnter()) {
                lockWaitAborted.store(true);
                return;
            }
            mmLock_.exit();
        }
        lastRate.store(sampleRate);
        lastBlock.store(blockSize);
        prepares.fetch_add(1);
    }
    void abortLockWait() const noexcept { mmLock_.abort(); }

    void releaseResources() override { releases.fetch_add(1); }
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override { processed.fetch_add(1); }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    std::atomic<int> preparedOffMessageThread{0};
    std::atomic<bool> lockWaitAborted{false};
    std::atomic<int> prepares{0};
    std::atomic<int> releases{0};
    std::atomic<int> processed{0};
    std::atomic<double> lastRate{0.0};
    std::atomic<int> lastBlock{0};

  private:
    juce::MessageManager::Lock mmLock_;
};

/// The processor's 500 ms reaper timer, sped up, plus an editor-style poll.
class PollingTimer final : public juce::Timer {
  public:
    explicit PollingTimer(HostedPluginChainManager& manager) : manager_(manager) {}
    void timerCallback() override
    {
        juce::ignoreUnused(manager_.getNumPlugins(), manager_.getSlotInfo());
        manager_.reap();
        ticks.fetch_add(1);
    }
    std::atomic<int> ticks{0};

  private:
    HostedPluginChainManager& manager_;
};

void pumpUntil(const std::function<bool()>& done, int timeoutMs)
{
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
    while (!done() && juce::Time::getMillisecondCounter() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
}

void prepareOnEngineThread(HostedPluginChainManager& manager, double rate, int block)
{
    std::thread engine([&manager, rate, block] { manager.prepareToPlay(rate, block, 2); });
    engine.join();
}

} // namespace

TEST_CASE("A host prepare on an engine thread does not deadlock with the message thread (CRIT-01)",
          "[plugin][hosted][crit01]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    HostedPluginChainManager manager;
    manager.prepareToPlay(48000.0, 512, 2); // message thread: prepared synchronously, as before

    auto instance = std::make_unique<MessageLockingInstance>();
    auto* raw = instance.get();
    manager.addPluginInstance(std::move(instance), "Locking");
    REQUIRE(raw->prepares.load() == 1);
    CHECK_FALSE(manager.hasPendingPrepare());

    PollingTimer timer(manager);
    timer.startTimer(5);

    std::atomic<bool> finished{false};
    std::atomic<long long> engineMs{-1};
    std::thread engine([&] {
        const auto start = std::chrono::steady_clock::now();
        manager.prepareToPlay(96000.0, 256, 2);
        engineMs.store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
                           .count());
        finished.store(true);
    });
    // Safety net: on a regression the engine thread holds the chain lock
    // waiting for the message thread, which sits in the timer waiting for the
    // chain lock. Abort the lock wait after 3 s so the case fails, not hangs.
    std::thread watchdog([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!finished.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!finished.load()) raw->abortLockWait();
    });

    pumpUntil([&] { return finished.load(); }, 2000);
    const bool finishedInTime = finished.load();
    pumpUntil([&] { return finished.load(); }, 5000); // the regression path, after the abort
    engine.join();
    watchdog.join();

    INFO("engine-thread prepareToPlay took " << engineMs.load() << " ms");
    CHECK(finishedInTime);
    CHECK(engineMs.load() < 1000);
    CHECK_FALSE(raw->lockWaitAborted.load());
    CHECK(raw->preparedOffMessageThread.load() == 0); // never called into from the engine thread

    // The re-prepare lands on the message thread, at the new settings.
    pumpUntil([&] { return !manager.hasPendingPrepare(); }, 2000);
    CHECK_FALSE(manager.hasPendingPrepare());
    CHECK(raw->lastRate.load() == 96000.0);
    CHECK(raw->lastBlock.load() == 256);
    CHECK(timer.ticks.load() > 0); // the message thread kept polling throughout
    timer.stopTimer();
}

TEST_CASE("A slot waiting for its message-thread prepare runs dry and is not counted as latency (CRIT-01)",
          "[plugin][hosted][crit01]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    HostedPluginChainManager manager;
    std::atomic<int> notified{0};
    manager.setLatencyChangedCallback([&notified] { notified.fetch_add(1); });
    manager.prepareToPlay(48000.0, 256, 2);
    manager.addPluginInstance(std::make_unique<khensu::test::FakeLatencyInstance>(64), "Lat");
    REQUIRE(manager.getActiveLatency() == 64);

    prepareOnEngineThread(manager, 96000.0, 256);
    CHECK(manager.hasPendingPrepare());
    CHECK(manager.getActiveLatency() == 0);
    const auto infos = manager.getSlotInfo();
    REQUIRE(infos.size() == 1);
    CHECK(infos[0].preparing);
    CHECK_FALSE(infos[0].missing);

    // Skipped: an impulse passes through undelayed, and no latency ran.
    juce::AudioBuffer<float> buffer(2, 256);
    buffer.clear();
    buffer.setSample(0, 0, 1.0f);
    buffer.setSample(1, 0, 1.0f);
    CHECK(manager.processBlock(buffer, false) == 0);
    CHECK(buffer.getSample(0, 0) == 1.0f);

    const int notifiedBefore = notified.load();
    pumpUntil([&] { return !manager.hasPendingPrepare(); }, 2000);
    REQUIRE_FALSE(manager.hasPendingPrepare());
    CHECK(notified.load() > notifiedBefore); // the processor re-reports latency
    CHECK(manager.getActiveLatency() == 64);
    CHECK_FALSE(manager.getSlotInfo()[0].preparing);

    // Running again: the impulse comes out 64 samples later.
    buffer.clear();
    buffer.setSample(0, 0, 1.0f);
    buffer.setSample(1, 0, 1.0f);
    CHECK(manager.processBlock(buffer, false) == 64);
    CHECK(buffer.getSample(0, 0) == 0.0f);
    CHECK(buffer.getSample(0, 64) == 1.0f);
}

TEST_CASE("releaseResources drops a queued engine-thread prepare (CRIT-01)", "[plugin][hosted][crit01]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    HostedPluginChainManager manager;
    manager.prepareToPlay(48000.0, 256, 2);
    auto instance = std::make_unique<khensu::test::RecordingInstance>();
    auto* raw = instance.get();
    manager.addPluginInstance(std::move(instance), "Rec");
    const int preparedOnce = raw->prepareCount;

    prepareOnEngineThread(manager, 44100.0, 128);
    std::thread releaser([&manager] { manager.releaseResources(); });
    releaser.join();
    pumpUntil([] { return false; }, 100);
    CHECK(raw->prepareCount == preparedOnce); // the host stopped: not re-activated

    // The next prepare, on the message thread, prepares it synchronously.
    manager.prepareToPlay(44100.0, 128, 2);
    CHECK_FALSE(manager.hasPendingPrepare());
    CHECK(raw->prepareCount == preparedOnce + 1);
    CHECK(raw->lastPrepareRate == 44100.0);
    CHECK(raw->lastPrepareBlock == 128);
}

TEST_CASE("A manager destroyed with an engine-thread prepare queued is never called back (CRIT-01)",
          "[plugin][hosted][crit01]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    std::atomic<int> destroyed{0};
    {
        HostedPluginChainManager manager;
        manager.prepareToPlay(48000.0, 256, 2);
        manager.addPluginInstance(std::make_unique<khensu::test::DtorCountingInstance>(destroyed), "D");
        prepareOnEngineThread(manager, 96000.0, 256);
        CHECK(manager.hasPendingPrepare());
    }
    CHECK(destroyed.load() == 1);
    pumpUntil([] { return false; }, 100); // the queued prepare runs against a dead token: no crash
    CHECK(destroyed.load() == 1);
}

TEST_CASE("Hosted state is captured from a host worker thread without holding the chain lock (CRIT-01)",
          "[plugin][hosted][crit01]")
{
    // getStateInformation of a VST3 instance takes the MessageManagerLock too;
    // a host saving from a worker thread must not hold the control lock there.
    juce::ScopedJuceInitialiser_GUI juceInit;
    HostedPluginChainManager manager;
    manager.prepareToPlay(48000.0, 256, 2);
    auto slow = std::make_unique<khensu::test::SlowStateInstance>(300);
    auto* raw = slow.get();
    manager.addPluginInstance(std::move(slow), "Slow");

    std::atomic<bool> saved{false};
    std::thread saver([&] {
        juce::ignoreUnused(manager.captureState());
        saved.store(true);
    });
    while (!raw->insideState.load() && !saved.load()) std::this_thread::yield();

    // While the hosted plugin serialises, message-thread calls that take the
    // control lock return at once.
    const auto start = std::chrono::steady_clock::now();
    juce::ignoreUnused(manager.getNumPlugins(), manager.getSlotInfo());
    manager.reap();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    const bool stillSaving = raw->insideState.load();
    saver.join();

    INFO("message-thread calls took " << elapsedMs << " ms");
    CHECK(stillSaving);
    CHECK(elapsedMs < 150);
}
