// desktop-app/Source/ui/Copilot/AutopilotPanel.h
// The autopilot (/daw/autopilot/run) at the level chosen in Settings:
// 1 lists fixes for the current version, 2 hands over to the verified
// auto-mix, 3 and 4 plan changes to the FL Studio mixer and write them only
// after "Apply to FL Studio" confirms the plan that is shown.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include "../../IAppController.h"
#include "../shared/KhensuTheme.h" // ThemeListener
#include "../shared/PanelRunState.h"
#include <khensu/common/AppPaths.h>
#include <khensu/ipc/HttpServiceBridge.h>
#include <functional>
#include <string>

namespace khensu {

class AutopilotPanel final : public juce::Component {
  public:
    AutopilotPanel(IAppController& c, std::function<void()> runAutoMix,
                   std::string baseUrl = ipc::HttpServiceBridge::kDefaultBaseUrl,
                   juce::File settingsDir = juce::File(juce::String(AppPaths::dataDirectory())));

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override; ///< picks up a level changed in Settings

    // Test entry points (the buttons call these).
    void refreshLevel();
    void run();
    void apply();
    int level() const noexcept { return level_; }
    bool canApply() const noexcept { return planId_.isNotEmpty() && !run_.isBusy(); }
    bool hasError() const noexcept { return run_.hasError(); }
    juce::String statusText() { return run_.label().getText(); }
    juce::String logText() const { return log_.getText(); }

    /// An AutopilotRunResult as text: the steps, the plan or the outcome.
    static juce::String formatResult(const juce::var& result);

  private:
    juce::String publish(const juce::var& response);
    void dropPlan();
    void applyThemeColours();

    IAppController& controller_;
    std::function<void()> runAutoMix_;
    std::string baseUrl_;
    juce::File settingsDir_;
    int level_ = 0;
    juce::String planId_; ///< the plan on screen, until it is applied or replaced

    juce::Label levelLabel_, aboutLabel_;
    juce::TextButton settingsButton_{TRANS("Change level")};
    juce::TextButton runButton_;
    juce::TextButton applyButton_{TRANS("Apply to FL Studio")};
    juce::TextEditor log_;
    PanelRunState run_{this, &runButton_};

    // Declared last - see ThemeListener's note on member ordering.
    ThemeListener themeListener_{[this] {
        applyThemeColours();
        repaint();
    }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AutopilotPanel)
};

} // namespace khensu
