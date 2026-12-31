// tests/plugin/UnloadAndRestoreTest.cpp
// Opus audit HIGH-03 (the processor's unload never blocks the host's message
// thread for more than one small budget; what is still running is handed to
// the UnloadReaper, never killed) and MED-08 (a hosted-chain restore returns
// at once and loads one slot per message-loop turn, in order, superseded by
// a newer restore and cancelled by destruction).
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/CopilotAnalysisController.h"
#include "../../plugin-copilot/Source/CopilotTransportController.h"
#include "../../plugin-copilot/Source/HostedPluginChainManager.h"
#include "../../plugin-copilot/Source/PluginProcessor.h"
#include "../../plugin-copilot/Source/UnloadReaper.h"
#include "FakeHostedInstances.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

using khensu::CopilotAnalysisController;
using khensu::CopilotTransportController;
using khensu::HostedPluginChainManager;
using khensu::ITransportBridge;
using khensu::KhensuCopilotProcessor;
using khensu::copilot::UnloadReaper;
using khensu::test::StatefulInstance;
using Clock = std::chrono::steady_clock;
using Reason = HostedPluginChainManager::PlaceholderReason;

namespace {

long long msSince(Clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

void pump(int ms = 10) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

template <typename Pred> bool pumpUntil(Pred done, int timeoutMs)
{
    const auto start = Clock::now();
    while (!done()) {
        if (msSince(start) > timeoutMs) return false;
        pump(5);
    }
    return true;
}

/// Plain wait (no message loop) for a condition set by another thread.
template <typename Pred> bool waitFor(Pred done, int timeoutMs)
{
    const auto start = Clock::now();
    while (!done()) {
        if (msSince(start) > timeoutMs) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

juce::MemoryBlock blockOf(const juce::String& text) { return juce::MemoryBlock(text.toRawUTF8(), text.getNumBytesAsUTF8()); }

juce::MemoryBlock save(KhensuCopilotProcessor& proc)
{
    juce::MemoryBlock block;
    proc.getStateInformation(block);
    return block;
}

void load(KhensuCopilotProcessor& proc, const juce::MemoryBlock& block)
{
    proc.setStateInformation(block.getData(), static_cast<int>(block.getSize()));
}

/// The saved hosted chain of `block`: (filePath, pluginState) per slot.
std::vector<std::pair<juce::String, juce::MemoryBlock>> savedChain(const juce::MemoryBlock& block)
{
    std::vector<std::pair<juce::String, juce::MemoryBlock>> out;
    std::unique_ptr<juce::XmlElement> xml(
        juce::AudioProcessor::getXmlFromBinary(block.getData(), static_cast<int>(block.getSize())));
    if (xml == nullptr) return out;
    const auto chain = juce::ValueTree::fromXml(*xml).getChildWithName("KhensuHostedChain");
    for (int i = 0; i < chain.getNumChildren(); ++i) {
        const auto slot = chain.getChild(i);
        juce::MemoryBlock state;
        if (const auto* blob = slot.getProperty("pluginState").getBinaryData()) state = *blob;
        out.emplace_back(slot.getProperty("filePath").toString(), state);
    }
    return out;
}

/// Approved list in a temp file, so restored temp paths load without asking.
struct ApprovedList {
    juce::File file = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getNonexistentChildFile("khensu-approved-restore", ".txt");
    ApprovedList() { KhensuCopilotProcessor::setApprovedPluginListFileForTesting(file); }
    ~ApprovedList()
    {
        file.deleteFile();
        KhensuCopilotProcessor::setApprovedPluginListFileForTesting(juce::File());
    }
};

/// The test loader is process-wide: always put the real one back.
struct LoaderReset {
    ~LoaderReset() { KhensuCopilotProcessor::setHostedRestoreLoaderForTesting({}); }
};

juce::StringArray approvedPaths(int count, const juce::String& tag)
{
    juce::StringArray paths;
    const auto temp = juce::File::getSpecialLocation(juce::File::tempDirectory);
    for (int i = 0; i < count; ++i) {
        const auto path = temp.getChildFile("khensu-" + tag + "-" + juce::Uuid().toString() + "-" + juce::String(i)
                                            + ".vst3")
                              .getFullPathName();
        KhensuCopilotProcessor::approveHostedPluginPath(path);
        paths.add(path);
    }
    return paths;
}

/// A state whose hosted chain is one StatefulInstance per path, state "<tag>-<i>".
juce::MemoryBlock stateWithChain(const juce::StringArray& paths, const juce::String& tag)
{
    KhensuCopilotProcessor source;
    source.setPlayConfigDetails(2, 2, 48000.0, 512);
    source.prepareToPlay(48000.0, 512);
    for (int i = 0; i < paths.size(); ++i)
        source.addPluginInstanceToChain(std::make_unique<StatefulInstance>(blockOf(tag + "-" + juce::String(i))),
                                        tag + juce::String(i), paths[i]);
    if (paths.size() > 1) source.setHostedPluginBypass(1, true);
    if (paths.size() > 2) source.setHostedPluginWetMix(2, 0.3f);
    auto block = save(source);
    source.clearHostedPluginChain();
    pump(20);
    return block;
}

/// A transport bridge whose playhead post ignores the thread's exit request,
/// like a WinINet call that does not honour its read deadline.
class StuckTransportBridge final : public ITransportBridge {
  public:
    StuckTransportBridge(std::shared_ptr<std::atomic<bool>> entered, int stallMs)
        : entered_(std::move(entered)), stallMs_(stallMs)
    {
    }
    bool postPlayhead(const PlayheadState&) override
    {
        entered_->store(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(stallMs_));
        return true;
    }
    SeekResult pollSeek(int) override { return SeekResult::err({khensu::ipc::BridgeError::Kind::ServiceUnavailable, "x"}); }
    PluginParamsResult pollPluginParams(const juce::String&) override
    {
        return PluginParamsResult::err({khensu::ipc::BridgeError::Kind::ServiceUnavailable, "x"});
    }

  private:
    std::shared_ptr<std::atomic<bool>> entered_;
    int stallMs_;
};

} // namespace

// ---- HIGH-03 ------------------------------------------------------------------------

TEST_CASE("The UnloadReaper destroys a handed-over object on its own thread once it has finished (HIGH-03)",
          "[plugin][opus][high03][reaper]")
{
    auto finished = std::make_shared<std::atomic<bool>>(false);
    auto destroyed = std::make_shared<std::atomic<bool>>(false);
    auto destroyedOn = std::make_shared<std::thread::id>();
    REQUIRE(UnloadReaper::adopt([finished] { return finished->load(); },
                                [destroyed, destroyedOn] {
                                    *destroyedOn = std::this_thread::get_id();
                                    destroyed->store(true);
                                }));
    std::this_thread::sleep_for(std::chrono::milliseconds(3 * UnloadReaper::kPollMs));
    CHECK_FALSE(destroyed->load()); // never while it may still run
    finished->store(true);
    REQUIRE(waitFor([&] { return destroyed->load(); }, 3000));
    CHECK(*destroyedOn != std::this_thread::get_id());
}

TEST_CASE("Unload waits at most its one budget with both pools stuck, then the reaper reclaims them (HIGH-03)",
          "[plugin][opus][high03][h3]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    auto started = std::make_shared<std::atomic<int>>(0);
    auto finished = std::make_shared<std::atomic<int>>(0);
    auto proc = std::make_unique<KhensuCopilotProcessor>();
    proc->setPlayConfigDetails(2, 2, 48000.0, 512);
    proc->prepareToPlay(48000.0, 512); // the live-analysis and transport workers run too
    const auto stuckJob = [started, finished] {
        started->fetch_add(1);
        // Ignores shouldExit(): a SQLite write on a locked khensu.db.
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        finished->fetch_add(1);
    };
    proc->runInBackground(stuckJob);
    proc->runShortInBackground(stuckJob);
    REQUIRE(waitFor([&] { return started->load() == 2; }, 3000));

    const auto unload = Clock::now();
    proc.reset();
    const auto ms = msSince(unload);
    // The default budget (kUnloadBudgetMs) covers EVERY wait together; the
    // old one was 8 s of pools plus a 1.5 s transport floor plus 2.5 s of
    // analysis wait.
    CHECK(ms < KhensuCopilotProcessor::kUnloadBudgetMs + 400);
    CHECK(finished->load() == 0); // returned before the jobs ended...

    REQUIRE(waitFor([&] { return finished->load() == 2; }, 6000)); // ...which were left to finish
    // ...and their pools are then destroyed by the reaper, not leaked for good.
    CHECK(waitFor([] { return UnloadReaper::pendingForTesting() == 0; }, 6000));
}

TEST_CASE("A transport worker stuck in an HTTP call is cut off from its owner and can be handed over (HIGH-03)",
          "[plugin][opus][high03][transport]")
{
    auto entered = std::make_shared<std::atomic<bool>>(false);
    auto providerCalls = std::make_shared<std::atomic<int>>(0);
    auto ownerAlive = std::make_shared<int>(1); // stands in for the processor the providers reach
    std::weak_ptr<int> ownerWatch = ownerAlive;

    auto controller = std::make_unique<CopilotTransportController>(
        [providerCalls, ownerAlive] {
            juce::ignoreUnused(ownerAlive);
            providerCalls->fetch_add(1);
            return true;
        },
        [providerCalls, ownerAlive] {
            juce::ignoreUnused(ownerAlive);
            providerCalls->fetch_add(1);
            return ITransportBridge::PlayheadState{};
        },
        CopilotTransportController::SeekSink{}, CopilotTransportController::ParameterSink{},
        [entered]() -> std::unique_ptr<ITransportBridge> {
            return std::make_unique<StuckTransportBridge>(entered, 1500);
        });
    ownerAlive.reset(); // the providers now hold the only references
    controller->startThread();
    REQUIRE(waitFor([&] { return entered->load(); }, 5000));

    const auto t0 = Clock::now();
    controller->requestStop();
    controller->detachProviders();
    CHECK(msSince(t0) < 200);              // no provider was running: nothing to wait for
    CHECK(controller->providersDetached());
    CHECK(ownerWatch.expired());            // the providers (and what they captured) are gone
    const int callsAtDetach = providerCalls->load();
    CHECK_FALSE(controller->waitForThreadToExit(50)); // still inside the stuck call

    auto* raw = controller.release();
    REQUIRE(UnloadReaper::adopt([raw] { return !raw->isThreadRunning(); }, [raw] { delete raw; }));
    CHECK(waitFor([] { return UnloadReaper::pendingForTesting() == 0; }, 6000));
    CHECK(providerCalls->load() == callsAtDetach); // never called back after the detach
}

TEST_CASE("The analysis controller's shutdown can be cut to the owner's remaining budget (HIGH-03)",
          "[plugin][opus][high03][analysis]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    auto running = std::make_shared<std::atomic<bool>>(false);
    auto returned = std::make_shared<std::atomic<bool>>(false);
    auto controller = std::make_unique<CopilotAnalysisController>(
        [running, returned](const CopilotAnalysisController::CancelCheck&)
            -> std::optional<CopilotAnalysisController::LoadedSnapshot> {
            running->store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(800)); // ignores the cancel
            returned->store(true);
            return std::nullopt;
        });
    controller->loadLastSessionAsync({});
    REQUIRE(waitFor([&] { return running->load(); }, 3000));

    const auto t0 = Clock::now();
    controller->beginShutdown();
    CHECK_FALSE(controller->finishShutdown(0));
    controller.reset(); // the destructor does not wait again
    CHECK(msSince(t0) < 300);
    REQUIRE(waitFor([&] { return returned->load(); }, 5000));
    pump(20);
}

// ---- MED-08 -------------------------------------------------------------------------

TEST_CASE("Placeholders reset in one snapshot pass audio through and cannot be confirmed while loading (MED-08)",
          "[plugin][opus][med08][restore]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    HostedPluginChainManager manager;
    manager.prepareToPlay(48000.0, 128, 2);
    manager.addPluginInstance(std::make_unique<StatefulInstance>(blockOf("old")), "Old", "C:/plugins/old.vst3");

    std::vector<HostedPluginChainManager::PersistedSlot> saved(2);
    saved[0].name = "A";
    saved[0].filePath = "C:/plugins/a.vst3";
    saved[0].pluginState = blockOf("state-a");
    saved[1].name = "B";
    saved[1].filePath = "C:/plugins/b.vst3";
    saved[1].bypassed = true;
    saved[1].wetMix = 0.25f;
    saved[1].pluginState = blockOf("state-b");

    const auto retiredBefore = manager.getNumRetiredChains();
    const auto ids = manager.resetToPlaceholders(saved, Reason::Loading, "Loading...");
    REQUIRE(ids.size() == 2);
    CHECK(manager.getNumRetiredChains() <= retiredBefore + 1); // one snapshot, not one per slot

    const auto info = manager.getSlotInfo();
    REQUIRE(info.size() == 2);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(info[i].id == ids[i]);
        CHECK(info[i].missing);
        CHECK(info[i].loading);
        const auto reason = manager.getPlaceholderReason(ids[i]);
        CHECK(reason.has_value());
        CHECK((reason.has_value() && *reason == Reason::Loading));
    }
    CHECK(info[1].bypassed);
    CHECK(info[1].wetMix == Catch::Approx(0.25f));
    CHECK_FALSE(manager.confirmPlaceholder(0).has_value()); // the restore owns it

    // Audio passes through unchanged, with no latency.
    juce::AudioBuffer<float> buffer(2, 128);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 128; ++i)
            buffer.setSample(ch, i, 0.5f * std::sin(0.05f * static_cast<float>(i + ch)));
    juce::AudioBuffer<float> reference(buffer);
    CHECK(manager.processBlock(buffer, false) == 0);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 128; ++i) CHECK(buffer.getSample(ch, i) == reference.getSample(ch, i));

    // Saved unchanged while loading.
    const auto state = manager.captureState();
    REQUIRE(state.size() == 2);
    CHECK(state[0].pluginState == saved[0].pluginState);
    CHECK(state[1].pluginState == saved[1].pluginState);

    // A swapped-in instance keeps the position, id, controls and saved state.
    REQUIRE(manager.replacePlaceholder(ids[1], std::make_unique<StatefulInstance>(juce::MemoryBlock())));
    CHECK_FALSE(manager.getPlaceholderReason(ids[1]).has_value());
    const auto after = manager.getSlotInfo();
    REQUIRE(after.size() == 2);
    CHECK(after[1].id == ids[1]);
    CHECK_FALSE(after[1].missing);
    CHECK(after[1].bypassed);
    CHECK(manager.captureState()[1].pluginState == saved[1].pluginState);
    manager.clear();
    pump(20);
}

TEST_CASE("A hosted-chain restore returns at once and loads one slot per message-loop turn (MED-08)",
          "[plugin][opus][med08][restore]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    ApprovedList approvedList;
    LoaderReset loaderReset;
    const auto paths = approvedPaths(3, "restore");
    const auto saved = stateWithChain(paths, "s");

    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, 48000.0, 512);
    proc.prepareToPlay(48000.0, 512);

    juce::StringArray loadOrder;
    int probesRun = 0;
    bool otherWorkRanBetweenLoads = true;
    bool layoutHeld = true;
    juce::MemoryBlock savedMidRestore;
    KhensuCopilotProcessor::setHostedRestoreLoaderForTesting(
        [&](const HostedPluginChainManager::PersistedSlot& slot, juce::String&)
            -> std::unique_ptr<juce::AudioPluginInstance> {
            const int index = loadOrder.size();
            // The probe posted by the previous load has run: the message
            // thread serviced other work between two module loads.
            if (probesRun != index) otherWorkRanBetweenLoads = false;
            // All three slots are in place from the first turn: the loaded
            // ones live, the rest Loading placeholders.
            const auto slots = proc.getHostedPluginSlots();
            if (slots.size() != 3) {
                layoutHeld = false;
            } else {
                for (int j = 0; j < 3; ++j) {
                    const auto& s = slots[static_cast<size_t>(j)];
                    if (s.missing != (j >= index) || s.loading != (j >= index)) layoutHeld = false;
                }
            }
            if (index == 1) savedMidRestore = save(proc);
            loadOrder.add(slot.filePath);
            juce::MessageManager::callAsync([&probesRun] { ++probesRun; });
            return std::make_unique<StatefulInstance>(juce::MemoryBlock());
        });

    const auto t0 = Clock::now();
    load(proc, saved);
    CHECK(msSince(t0) < 250);
    CHECK(loadOrder.isEmpty()); // nothing loaded inside setStateInformation
    CHECK(proc.isHostedRestorePending());

    // Saved before the first turn: every slot, in order, with its state.
    {
        const auto chain = savedChain(save(proc));
        REQUIRE(chain.size() == 3);
        for (int i = 0; i < 3; ++i) {
            CHECK(chain[static_cast<size_t>(i)].first == paths[i]);
            CHECK(chain[static_cast<size_t>(i)].second == blockOf("s-" + juce::String(i)));
        }
    }

    REQUIRE(pumpUntil([&] { return !proc.isHostedRestorePending(); }, 5000));
    CHECK(loadOrder == paths);
    CHECK(otherWorkRanBetweenLoads);
    CHECK(layoutHeld);

    // Saved mid-restore: the loaded slot's state and the pending ones' saved
    // states, in order - nothing dropped.
    {
        const auto chain = savedChain(savedMidRestore);
        REQUIRE(chain.size() == 3);
        for (int i = 0; i < 3; ++i) {
            CHECK(chain[static_cast<size_t>(i)].first == paths[i]);
            CHECK(chain[static_cast<size_t>(i)].second == blockOf("s-" + juce::String(i)));
        }
    }

    const auto slots = proc.getHostedPluginSlots();
    REQUIRE(slots.size() == 3);
    for (int i = 0; i < 3; ++i) {
        CHECK_FALSE(slots[static_cast<size_t>(i)].missing);
        CHECK(slots[static_cast<size_t>(i)].name == "s" + juce::String(i));
    }
    CHECK(slots[1].bypassed);
    CHECK(slots[2].wetMix == Catch::Approx(0.3f));
    // The saved state went into each new instance.
    const auto chain = savedChain(save(proc));
    REQUIRE(chain.size() == 3);
    for (int i = 0; i < 3; ++i) CHECK(chain[static_cast<size_t>(i)].second == blockOf("s-" + juce::String(i)));
    proc.clearHostedPluginChain();
    pump(20);
}

TEST_CASE("A second restore supersedes one in progress cleanly (MED-08)", "[plugin][opus][med08][restore]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    ApprovedList approvedList;
    LoaderReset loaderReset;
    const auto pathsA = approvedPaths(3, "first");
    const auto pathsB = approvedPaths(2, "second");
    const auto stateA = stateWithChain(pathsA, "a");
    const auto stateB = stateWithChain(pathsB, "b");

    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, 48000.0, 512);
    proc.prepareToPlay(48000.0, 512);

    juce::StringArray loaded;
    KhensuCopilotProcessor::setHostedRestoreLoaderForTesting(
        [&](const HostedPluginChainManager::PersistedSlot& slot, juce::String&)
            -> std::unique_ptr<juce::AudioPluginInstance> {
            loaded.add(slot.filePath);
            // The project is reloaded while A's second slot is loading.
            if (slot.filePath == pathsA[1]) load(proc, stateB);
            return std::make_unique<StatefulInstance>(juce::MemoryBlock());
        });

    // Two restores before the message loop runs: only the newer one loads.
    load(proc, stateB);
    load(proc, stateA);
    REQUIRE(pumpUntil([&] { return !proc.isHostedRestorePending(); }, 5000));

    juce::StringArray expected;
    expected.add(pathsA[0]);
    expected.add(pathsA[1]); // superseded inside this load; its instance is dropped
    expected.addArray(pathsB);
    CHECK(loaded == expected); // A's third slot never loads

    const auto slots = proc.getHostedPluginSlots();
    REQUIRE(slots.size() == 2);
    for (int i = 0; i < 2; ++i) {
        CHECK(slots[static_cast<size_t>(i)].filePath == pathsB[i]);
        CHECK_FALSE(slots[static_cast<size_t>(i)].missing);
    }
    const auto chain = savedChain(save(proc));
    REQUIRE(chain.size() == 2);
    CHECK(chain[0].second == blockOf("b-0"));
    CHECK(chain[1].second == blockOf("b-1"));
    proc.clearHostedPluginChain();
    pump(20);
}

TEST_CASE("Destroying the processor during a pending restore stops it safely (MED-08)",
          "[plugin][opus][med08][restore]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    ApprovedList approvedList;
    LoaderReset loaderReset;
    const auto paths = approvedPaths(3, "unload");
    const auto saved = stateWithChain(paths, "u");

    auto loads = std::make_shared<std::atomic<int>>(0);
    KhensuCopilotProcessor::setHostedRestoreLoaderForTesting(
        [loads](const HostedPluginChainManager::PersistedSlot&, juce::String&)
            -> std::unique_ptr<juce::AudioPluginInstance> {
            loads->fetch_add(1);
            // A slow module: one dispatch slice holds about one load.
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            return std::make_unique<StatefulInstance>(juce::MemoryBlock());
        });

    SECTION("before the first turn")
    {
        auto proc = std::make_unique<KhensuCopilotProcessor>();
        load(*proc, saved);
        proc.reset();
        pump(200);
        CHECK(loads->load() == 0);
    }
    SECTION("between two slots")
    {
        auto proc = std::make_unique<KhensuCopilotProcessor>();
        proc->setPlayConfigDetails(2, 2, 48000.0, 512);
        proc->prepareToPlay(48000.0, 512);
        load(*proc, saved);
        REQUIRE(pumpUntil([&] { return loads->load() >= 1; }, 3000));
        const int atDestroy = loads->load();
        REQUIRE(atDestroy < 3);
        proc.reset();
        pump(300);
        CHECK(loads->load() == atDestroy); // the queued steps found the processor gone
    }
}
