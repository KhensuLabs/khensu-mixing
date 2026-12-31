// desktop-app/Source/diagnostics/RunProfile.h
// Where this run keeps its data and its log.
//
// AUD-DB-001: `--data-dir=<folder>` (or KHENSU_DATA_DIR) points the app, the
// service it starts and the plugin at one folder instead of the user's
// profile. A diagnostics run (--screenshot, --ui-bench, --a11y-audit,
// --soak-audio) that names no folder gets a throwaway one, so tooling can
// never write the user's khensu.db, train their taste profile or fill their
// caches.
//
// AUD-CODE-001: every GUI run keeps a log, <data>/logs/app-<time>.log, the
// newest ten kept. juce::Logger::writeToLog lines (engine start and stop,
// analysis failures, fix and render results) land there.
#pragma once
#include <JuceHeader.h>

namespace khensu::run_profile {

/// Call first in initialise(), before anything resolves a data path.
void apply(const juce::StringArray& args);

/// A harness flag was on the command line: nothing this run does may be
/// taken as the user's own choice (no taste learning, no first-run dialog).
bool isDiagnosticsRun();

/// The run's data is somewhere other than the user's profile.
bool isRedirected();

/// The window size a diagnostics run asked for with --window-size=WxH, or
/// an empty rectangle.
juce::Rectangle<int> requestedWindowSize();

/// Starts the run's log and writes its header. Safe to call once.
void startAppLog(const juce::String& appVersion, const juce::String& serviceVersion);

/// A second file that receives every log line until removed (the screenshot
/// run's app-log.txt beside its images).
void addLogCopy(const juce::File& file, const juce::String& header);
void removeLogCopy();

/// The current run's log file (may not exist if the folder is read-only).
juce::File appLogFile();

/// Stops logging and removes a throwaway folder apply() made. Call last.
void shutDown();

} // namespace khensu::run_profile
