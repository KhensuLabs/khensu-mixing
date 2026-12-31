// desktop-app/Source/diagnostics/RunProfile.cpp
#include "RunProfile.h"
#include <khensu/common/AppPaths.h>
#include <khensu/common/LogRetention.h>

namespace khensu::run_profile {

namespace {

constexpr int kKeepAppLogs = 10;

bool gDiagnostics = false;
juce::File gThrowaway;
juce::Rectangle<int> gWindowSize;

/// Writes each line to the run's log and to an optional copy.
class TeeLogger final : public juce::Logger {
  public:
    explicit TeeLogger(const juce::File& file, const juce::String& header)
        : main_(std::make_unique<juce::FileLogger>(file, header, 0)), file_(file)
    {}

    void setCopy(std::unique_ptr<juce::FileLogger> copy)
    {
        const juce::ScopedLock lock(lock_);
        copy_ = std::move(copy);
    }

    juce::File file() const { return file_; }

  protected:
    void logMessage(const juce::String& message) override
    {
        const auto line = juce::Time::getCurrentTime().formatted("%H:%M:%S ") + message;
        const juce::ScopedLock lock(lock_);
        main_->logMessage(line);
        if (copy_ != nullptr) copy_->logMessage(message);
    }

  private:
    juce::CriticalSection lock_;
    std::unique_ptr<juce::FileLogger> main_;
    std::unique_ptr<juce::FileLogger> copy_;
    juce::File file_;
};

std::unique_ptr<TeeLogger> gLog;

juce::String valueOf(const juce::String& arg) { return arg.fromFirstOccurrenceOf("=", false, false).unquoted(); }

} // namespace

void apply(const juce::StringArray& args)
{
    juce::String dataDir;
    for (const auto& arg : args) {
        if (arg.startsWith("--data-dir=")) dataDir = valueOf(arg);
        if (arg.startsWith("--screenshot=") || arg.startsWith("--ui-bench=") || arg.startsWith("--a11y-audit=") ||
            arg.startsWith("--soak-audio="))
            gDiagnostics = true;
        if (arg.startsWith("--window-size=")) {
            gWindowSize = {};
            const auto size = valueOf(arg).toLowerCase();
            const int w = size.upToFirstOccurrenceOf("x", false, false).getIntValue();
            const int h = size.fromFirstOccurrenceOf("x", false, false).getIntValue();
            if (w >= 640 && h >= 480 && w <= 7680 && h <= 4320) gWindowSize = {0, 0, w, h};
        }
    }
    if (dataDir.isNotEmpty() && juce::File::isAbsolutePath(dataDir)) {
        juce::File(dataDir).createDirectory();
        AppPaths::setOverrideDirectory(juce::File(dataDir).getFullPathName().toStdString());
    } else if (gDiagnostics && AppPaths::overrideDirectory().empty()) {
        gThrowaway = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("khensu-diagnostics-" +
                                       juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()));
        gThrowaway.createDirectory();
        AppPaths::setOverrideDirectory(gThrowaway.getFullPathName().toStdString());
    }
}

bool isDiagnosticsRun() { return gDiagnostics; }

bool isRedirected() { return !AppPaths::overrideDirectory().empty(); }

juce::Rectangle<int> requestedWindowSize() { return gWindowSize; }

void startAppLog(const juce::String& appVersion, const juce::String& serviceVersion)
{
    if (gLog != nullptr) return;
    const auto dir = juce::File(juce::String(AppPaths::dataDirectory())).getChildFile("logs");
    if (!dir.createDirectory()) return;
    logs::pruneOldLogs(dir, "app-*.log", kKeepAppLogs - 1);
    const auto file = dir.getChildFile("app-" + juce::Time::getCurrentTime().formatted("%Y-%m-%d_%H-%M-%S") + ".log");
    juce::String header;
    header << "Khensu Mixing " << appVersion << " (engine " << serviceVersion << ") - "
           << juce::SystemStats::getOperatingSystemName() << ", " << juce::SystemStats::getNumCpus() << " cores, "
           << juce::SystemStats::getMemorySizeInMegabytes() << " MB";
    header << juce::newLine << "Data folder: " << juce::String(AppPaths::dataDirectory())
           << (isRedirected() ? " (redirected)" : "") << (gDiagnostics ? " - diagnostics run" : "");
    gLog = std::make_unique<TeeLogger>(file, header);
    juce::Logger::setCurrentLogger(gLog.get());
}

void addLogCopy(const juce::File& file, const juce::String& header)
{
    if (gLog == nullptr) return;
    gLog->setCopy(std::make_unique<juce::FileLogger>(file, header, 0));
}

void removeLogCopy()
{
    if (gLog != nullptr) gLog->setCopy(nullptr);
}

juce::File appLogFile() { return gLog != nullptr ? gLog->file() : juce::File(); }

void shutDown()
{
    if (gLog != nullptr) {
        juce::Logger::writeToLog("App closing");
        juce::Logger::setCurrentLogger(nullptr);
        gLog.reset();
    }
    if (gThrowaway != juce::File()) {
        // The engine may hold khensu.db for a moment after the app's window
        // has gone; a few tries, then leave it to the temp folder's cleanup.
        for (int attempt = 0; attempt < 10 && gThrowaway.exists(); ++attempt) {
            if (gThrowaway.deleteRecursively()) break;
            juce::Thread::sleep(300);
        }
        // Its generated audio (generated_files::defaultRoot, AUD-UI-001).
        gThrowaway.getSiblingFile(gThrowaway.getFileName() + "-files").deleteRecursively();
        gThrowaway = juce::File();
    }
}

} // namespace khensu::run_profile
