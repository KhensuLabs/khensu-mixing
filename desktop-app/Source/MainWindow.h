#pragma once
#include <JuceHeader.h>
#include <khensu/common/ThreadContext.h>

namespace khensu {

// THREAD_CONTEXT(khensu::ThreadContext::UIThread)
class MainWindow final : public juce::DocumentWindow {
  public:
    explicit MainWindow(const juce::String& name);
    ~MainWindow() override;
    void closeButtonPressed() override;

  private:
    /// The saved size and place, clamped onto a display that exists; false
    /// when there is none (first launch) or it is unusable.
    bool restoreWindowState();
    void saveWindowState();
    /// A diagnostic launch (--screenshot, --ui-bench, --a11y-audit, --soak...)
    /// keeps the fixed 1440x900 window and never saves its bounds.
    static bool isDiagnosticLaunch();
    static juce::File windowStateFile();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
};

} // namespace khensu
