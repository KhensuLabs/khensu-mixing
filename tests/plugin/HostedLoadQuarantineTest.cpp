// tests/plugin/HostedLoadQuarantineTest.cpp
// MED-08 crash quarantine (hosting/HostedLoadQuarantine.h): a hosted plugin
// whose load mark is still on disk from a process that is gone crashed or hung
// that process, and is quarantined until the user releases it. Marks from a
// live loader (this process, another Copilot module in it) never are.
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/hosting/HostedLoadQuarantine.h"
#include "../../plugin-copilot/Source/hosting/ProcessAlive.h"

using khensu::hosting::HostedLoadQuarantine;

namespace {

/// A unique marker file in the temp folder, deleted afterwards.
struct TempMarkerFile {
    juce::File file = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("KhensuPluginTests")
                          .getNonexistentChildFile("hosted-load-markers", ".txt");
    ~TempMarkerFile() { file.deleteFile(); }
};

/// Pretends the process that wrote the marks died: its pid becomes 0, which
/// is never a live process.
void markOwnLoadsAsCrashed(const juce::File& file)
{
    const juce::String pid(static_cast<juce::int64>(khensu::hosting::currentProcessId()));
    const auto text = file.loadFileAsString().replace("L\t" + pid + "\t", "L\t0\t");
    REQUIRE(file.replaceWithText(text, false, false, "\n"));
}

constexpr const char* kPlugin = "C:/Program Files/Common Files/VST3/Crashy.vst3";

} // namespace

TEST_CASE("A load that finished leaves nothing behind", "[plugin][hosted][med08]")
{
    TempMarkerFile marker;
    {
        HostedLoadQuarantine quarantine(marker.file);
        quarantine.beginLoad(kPlugin);
        CHECK(marker.file.loadFileAsString().contains("L\t"));
        quarantine.endLoad(kPlugin);
        CHECK_FALSE(marker.file.loadFileAsString().contains("L\t"));
        CHECK_FALSE(quarantine.isQuarantined(kPlugin));
    }
    HostedLoadQuarantine next(marker.file);
    CHECK_FALSE(next.isQuarantined(kPlugin));
    CHECK(next.getQuarantinedPaths().isEmpty());
}

TEST_CASE("A load mark left by a dead process quarantines the plugin", "[plugin][hosted][med08]")
{
    TempMarkerFile marker;
    {
        HostedLoadQuarantine crashed(marker.file);
        crashed.beginLoad(kPlugin); // ... and the host died inside the plugin's factory
    }
    markOwnLoadsAsCrashed(marker.file);

    HostedLoadQuarantine next(marker.file);
    CHECK(next.isQuarantined(kPlugin));
#if JUCE_WINDOWS
    // Spelled differently (separators, case), it is the same plugin.
    CHECK(next.isQuarantined("c:\\program files\\common files\\vst3\\CRASHY.vst3"));
#endif
    CHECK_FALSE(next.isQuarantined("C:/Program Files/Common Files/VST3/Other.vst3"));
    // Recorded as a quarantine, not as a load: it survives another restart.
    CHECK(marker.file.loadFileAsString().contains("Q\t"));
    CHECK(HostedLoadQuarantine(marker.file).isQuarantined(kPlugin));

    // The user confirmed it: released, for this run and the next.
    next.release(kPlugin);
    CHECK_FALSE(next.isQuarantined(kPlugin));
    CHECK_FALSE(HostedLoadQuarantine(marker.file).isQuarantined(kPlugin));
}

TEST_CASE("A load mark from a live loader is not a crash", "[plugin][hosted][med08]")
{
    TempMarkerFile marker;
    HostedLoadQuarantine loading(marker.file); // e.g. the VST3 module, mid-load
    loading.beginLoad(kPlugin);

    // Another Copilot module in this process (the ARA or CLAP binary) starts
    // meanwhile: same process, alive - not quarantined, and its writes keep
    // the first module's mark.
    HostedLoadQuarantine otherModule(marker.file);
    CHECK_FALSE(otherModule.isQuarantined(kPlugin));
    otherModule.beginLoad("C:/plugins/another.vst3");
    otherModule.endLoad("C:/plugins/another.vst3");
    CHECK(marker.file.loadFileAsString().contains(HostedLoadQuarantine::normalise(kPlugin)));

    loading.endLoad(kPlugin);
    CHECK_FALSE(marker.file.loadFileAsString().contains("L\t"));
}

TEST_CASE("Concurrent loads of one plugin keep the mark until the last one ends", "[plugin][hosted][med08]")
{
    TempMarkerFile marker;
    HostedLoadQuarantine quarantine(marker.file);
    {
        HostedLoadQuarantine::ScopedLoad first(quarantine, kPlugin);
        {
            HostedLoadQuarantine::ScopedLoad second(quarantine, kPlugin);
        }
        CHECK(marker.file.loadFileAsString().contains("L\t")); // the first load is still running
        first.done();
        CHECK_FALSE(marker.file.loadFileAsString().contains("L\t"));
    }
    CHECK_FALSE(quarantine.isQuarantined(kPlugin));
}

TEST_CASE("The process probe knows this process and a dead pid", "[plugin][hosted][med08]")
{
    CHECK(khensu::hosting::isProcessAlive(khensu::hosting::currentProcessId()));
    CHECK_FALSE(khensu::hosting::isProcessAlive(0));
}
