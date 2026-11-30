// tests/plugin/HostedPlaceholderSlotTest.cpp
// Placeholder slots with a reason (MED-08 crash quarantine, the restore path
// policy): addPlaceholderSlot keeps the saved slot's position, controls and
// state; confirmPlaceholder hands it out once for a load; replacePlaceholder
// swaps the loaded instance in at the same position with the saved state.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/HostedPluginChainManager.h"
#include "FakeHostedInstances.h"

#include <atomic>
#include <cstring>

using khensu::HostedPluginChainManager;
using Reason = HostedPluginChainManager::PlaceholderReason;

namespace {

HostedPluginChainManager::PersistedSlot savedSlot(const char* name, const char* path, const char* state)
{
    HostedPluginChainManager::PersistedSlot saved;
    saved.name = name;
    saved.filePath = path;
    saved.bypassed = true;
    saved.wetMix = 0.4f;
    saved.pluginState = juce::MemoryBlock(state, std::strlen(state));
    return saved;
}

} // namespace

TEST_CASE("A placeholder slot carries its reason and round-trips its saved state", "[plugin][hosted][placeholder]")
{
    HostedPluginChainManager manager;
    manager.prepareToPlay(48000.0, 128, 2);
    manager.addPluginInstance(std::make_unique<khensu::test::RecordingInstance>(), "Live", "C:/plugins/live.vst3");
    const auto saved = savedSlot("Remote", "//server/share/remote.vst3", "remote-state");
    const auto id = manager.addPlaceholderSlot(saved, Reason::NeedsConfirmation, "Network path");
    const auto crashedId =
        manager.addPlaceholderSlot(savedSlot("Crashy", "C:/plugins/crashy.vst3", "c"), Reason::Quarantined);

    const auto infos = manager.getSlotInfo();
    REQUIRE(infos.size() == 3);
    CHECK(infos[1].id == id);
    CHECK(infos[1].missing);
    CHECK(infos[1].needsConfirmation);
    CHECK_FALSE(infos[1].quarantined);
    CHECK(infos[1].placeholderDetail == "Network path");
    CHECK(infos[2].id == crashedId);
    CHECK(infos[2].quarantined);
    CHECK_FALSE(infos[2].needsConfirmation);
    CHECK(manager.getActiveLatency() == 0);

    juce::AudioBuffer<float> buffer(2, 128);
    buffer.clear();
    manager.processBlock(buffer, false); // placeholders are skipped

    const auto state = manager.captureState();
    REQUIRE(state.size() == 3);
    CHECK(state[1].filePath == saved.filePath);
    CHECK(state[1].bypassed);
    CHECK(state[1].wetMix == Catch::Approx(0.4f));
    CHECK(state[1].pluginState == saved.pluginState);
}

TEST_CASE("confirmPlaceholder hands a placeholder out once, and never a live slot", "[plugin][hosted][placeholder]")
{
    HostedPluginChainManager manager;
    manager.prepareToPlay(48000.0, 128, 2);
    manager.addPluginInstance(std::make_unique<khensu::test::RecordingInstance>(), "Live");
    const auto saved = savedSlot("Remote", "//server/share/remote.vst3", "remote-state");
    const auto id = manager.addPlaceholderSlot(saved, Reason::NeedsConfirmation);

    CHECK_FALSE(manager.confirmPlaceholder(0).has_value()); // live
    CHECK_FALSE(manager.confirmPlaceholder(2).has_value()); // out of range
    CHECK_FALSE(manager.confirmPlaceholder(-1).has_value());

    const auto request = manager.confirmPlaceholder(1);
    REQUIRE(request.has_value());
    CHECK(request->slotId == id);
    CHECK(request->reason == Reason::NeedsConfirmation);
    CHECK(request->saved.filePath == saved.filePath);
    CHECK(request->saved.name == "Remote");
    CHECK(request->saved.bypassed);
    CHECK(request->saved.pluginState == saved.pluginState);
    CHECK(manager.getSlotInfo()[1].loadRequested);
    CHECK_FALSE(manager.confirmPlaceholder(1).has_value()); // already handed out

    // The load failed: re-worded, and it can be confirmed again.
    CHECK(manager.setPlaceholderReason(id, Reason::Missing, "Could not load"));
    const auto info = manager.getSlotInfo()[1];
    CHECK_FALSE(info.loadRequested);
    CHECK_FALSE(info.needsConfirmation);
    CHECK(info.placeholderDetail == "Could not load");
    CHECK(manager.confirmPlaceholder(1).has_value());
    CHECK_FALSE(manager.setPlaceholderReason(manager.getSlotInfo()[0].id, Reason::Missing)); // live slot
}

TEST_CASE("replacePlaceholder loads the instance in place with the saved state", "[plugin][hosted][placeholder]")
{
    HostedPluginChainManager manager;
    manager.prepareToPlay(96000.0, 64, 2);
    manager.addPluginInstance(std::make_unique<khensu::test::RecordingInstance>(), "First");
    const auto saved = savedSlot("Remote", "//server/share/remote.vst3", "remote-state");
    const auto id = manager.addPlaceholderSlot(saved, Reason::NeedsConfirmation);
    manager.addPluginInstance(std::make_unique<khensu::test::RecordingInstance>(), "Last");

    const auto request = manager.confirmPlaceholder(1);
    REQUIRE(request.has_value());
    auto instance = std::make_unique<khensu::test::StatefulInstance>(juce::MemoryBlock());
    auto* raw = instance.get();
    REQUIRE(manager.replacePlaceholder(request->slotId, std::move(instance)));

    const auto infos = manager.getSlotInfo();
    REQUIRE(infos.size() == 3);
    CHECK(infos[1].id == id); // same slot, same position
    CHECK_FALSE(infos[1].missing);
    CHECK(infos[1].name == "Remote");
    CHECK(infos[1].bypassed);
    CHECK(infos[1].wetMix == Catch::Approx(0.4f));
    CHECK(infos[2].name == "Last");
    CHECK(manager.getInstanceForSlotId(id).get() == raw);
    CHECK(raw->getSampleRate() == Catch::Approx(96000.0));
    CHECK(raw->getBlockSize() == 64);

    // The saved state went into the plugin, and is saved from it from now on.
    const auto state = manager.captureState();
    REQUIRE(state.size() == 3);
    CHECK(state[1].pluginState == saved.pluginState);

    // A second fill, or an unknown slot, is refused.
    CHECK_FALSE(manager.replacePlaceholder(id, std::make_unique<khensu::test::StatefulInstance>(juce::MemoryBlock())));
    CHECK_FALSE(
        manager.replacePlaceholder(id + 1000, std::make_unique<khensu::test::StatefulInstance>(juce::MemoryBlock())));
}

TEST_CASE("A placeholder removed before its load lands is not resurrected", "[plugin][hosted][placeholder]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    std::atomic<int> destroyed{0};
    HostedPluginChainManager manager;
    manager.prepareToPlay(48000.0, 128, 2);
    const auto id = manager.addPlaceholderSlot(savedSlot("Gone", "C:/plugins/gone.vst3", "s"), Reason::Quarantined);
    REQUIRE(manager.confirmPlaceholder(0).has_value());
    manager.removePlugin(0);

    CHECK_FALSE(manager.replacePlaceholder(id, std::make_unique<khensu::test::DtorCountingInstance>(destroyed)));
    CHECK(destroyed.load() == 1); // released, on the message thread
    CHECK(manager.getNumPlugins() == 0);
}
