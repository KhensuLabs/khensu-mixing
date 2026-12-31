// tests/ui/RunProfileTest.cpp
// AUD-CODE-001: an ordinary run keeps a log on disk (it used to keep none
// outside the screenshot harness), and AUD-CI-002's --window-size parsing.
#include <JuceHeader.h>
#include <catch2/catch_test_macros.hpp>
#include "diagnostics/RunProfile.h"
#include <khensu/common/AppPaths.h>

using namespace khensu;

TEST_CASE("A run keeps an app log with a header, the lines written to it and a copy on request (AUD-CODE-001)",
          "[runprofile][code001]")
{
    const auto logs = juce::File(juce::String(AppPaths::dataDirectory())).getChildFile("logs");
    // Eleven older logs: starting a run keeps the newest ten, this run's included.
    logs.createDirectory();
    for (int i = 0; i < 11; ++i) {
        const auto old = logs.getChildFile("app-2020-01-01_00-00-" + juce::String(i).paddedLeft('0', 2) + ".log");
        old.replaceWithText("old");
        old.setLastModificationTime(juce::Time(2020, 0, 1, 0, 0, i));
    }

    run_profile::startAppLog("9.9.9", "0.0.1");
    const auto file = run_profile::appLogFile();
    REQUIRE(file != juce::File());
    CHECK(file.getParentDirectory() == logs);
    CHECK(logs.findChildFiles(juce::File::findFiles, false, "app-*.log").size() == 10);

    const auto copy = logs.getSiblingFile("copy-of-app-log.txt");
    copy.deleteFile();
    run_profile::addLogCopy(copy, "copy header");
    juce::Logger::writeToLog("Analysis: started - 1 file(s)");
    run_profile::removeLogCopy();
    juce::Logger::writeToLog("after the copy was removed");
    run_profile::shutDown(); // closes the file

    const auto text = file.loadFileAsString();
    CHECK(text.contains("Khensu Mixing 9.9.9 (engine 0.0.1)"));
    CHECK(text.contains("Data folder: "));
    CHECK(text.contains("(redirected)")); // the suites never run in the real profile
    CHECK(text.contains("Analysis: started - 1 file(s)"));
    CHECK(text.contains("after the copy was removed"));
    CHECK(text.contains("App closing"));
    const auto copied = copy.loadFileAsString();
    CHECK(copied.contains("Analysis: started - 1 file(s)"));
    CHECK_FALSE(copied.contains("after the copy was removed"));
    CHECK(juce::Logger::getCurrentLogger() == nullptr);
    copy.deleteFile();
}

TEST_CASE("--window-size is WIDTHxHEIGHT within sane limits (AUD-CI-002)", "[runprofile][ci002]")
{
    run_profile::apply({"--window-size=1024x640"});
    CHECK(run_profile::requestedWindowSize() == juce::Rectangle<int>(0, 0, 1024, 640));
    run_profile::apply({"--window-size=2560X1440"});
    CHECK(run_profile::requestedWindowSize() == juce::Rectangle<int>(0, 0, 2560, 1440));
    // Refused values leave nothing requested, so the harness can say so and exit 2.
    for (const char* bad : {"--window-size=10x10", "--window-size=banana", "--window-size=99999x900", "--window-size="}) {
        run_profile::apply({bad});
        CHECK(run_profile::requestedWindowSize().isEmpty());
    }
    CHECK_FALSE(run_profile::isDiagnosticsRun()); // a size alone is not a harness run
}
