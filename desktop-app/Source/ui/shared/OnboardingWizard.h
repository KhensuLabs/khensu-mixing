// desktop-app/Source/ui/shared/OnboardingWizard.h
// First-run onboarding wizard: four steps, goal -> what may leave this
// computer -> target -> suggested starting chain (see OnboardingPlan). Fully keyboard-operable: Tab moves
// between controls, arrow keys move within the goal choices, Return
// advances, Escape skips.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include "ModalCardHost.h"
#include "KhensuTheme.h" // ThemeListener
#include "OnboardingPlan.h"
#include "../../settings/OnlineSettings.h"
#include <khensu/targets/GenreDatabase.h>

namespace khensu {

class OnboardingWizard final : public ModalCardHost {
  public:
    /// `online`: what the online step shows as chosen (the saved settings).
    explicit OnboardingWizard(const GenreDatabase& genres, const OnlineSettings& online = {});
    ~OnboardingWizard() override;

    /// Finish: the chosen plan and whether to send its chain to the plugin.
    std::function<void(const OnboardingPlan&, bool pushToPlugin)> onFinish;
    std::function<void()> onSkip;

    /// "What may leave this computer" (AUD-SEC-003).
    struct OnlineChoices {
        bool enabled = true, updateCheck = true, modelDownloads = true, songLookup = true, cloudChat = true;
    };
    /// The user went on from the online step with these choices.
    std::function<void(const OnlineChoices&)> onOnlineChoices;

    void resized() override;
    int currentStep() const noexcept { return step_; }
    OnboardingPlan currentPlan() const;

    /// Test/automation hooks mirroring the UI controls.
    void chooseGoal(OnboardingPlan::Goal g);
    void chooseGenreIndex(int index);
    void choosePlatform(OnboardingPlan::Platform p);
    void next();
    void back();
    OnlineChoices onlineChoices() const;
    void setOnlineEnabled(bool on) { onlineToggles_[0]->setToggleState(on, juce::sendNotificationSync); }
    void setUpdateCheck(bool on) { onlineToggles_[1]->setToggleState(on, juce::sendNotificationSync); }
    const juce::OwnedArray<juce::ToggleButton>& goalButtons() const noexcept { return goalButtons_; }
    std::vector<const juce::TextButton*> footerButtons() const { return {&skipButton_, &backButton_, &nextButton_}; }

  protected:
    juce::Rectangle<int> cardBounds() const override { return card_.getBounds(); }
    void dismiss() override
    {
        if (onSkip) onSkip();
    }

  private:
    struct Card final : public juce::Component {
        void paint(juce::Graphics& g) override;
    };

    /// Up/Down move between the goal choices (radio-group behaviour).
    struct GoalKeys final : public juce::KeyListener {
        explicit GoalKeys(OnboardingWizard& w) : wizard(w) {}
        bool keyPressed(const juce::KeyPress& key, juce::Component*) override;
        OnboardingWizard& wizard;
    };

    void showStep(int step);
    void refreshPlanText();
    void syncOnlineToggles();

    enum Step { kGoalStep, kOnlineStep, kTargetStep, kChainStep, kNumSteps };

    const GenreDatabase& genres_;
    int step_ = 0;
    OnboardingPlan::Goal goal_ = OnboardingPlan::Goal::MixCheck;

    Card card_;
    juce::Label stepLabel_, headingLabel_, bodyLabel_;
    juce::OwnedArray<juce::ToggleButton> goalButtons_;
    juce::OwnedArray<juce::ToggleButton> onlineToggles_; ///< the master switch, then one per feature
    juce::Label onlineNote_;
    juce::Label genreLabel_{{}, TRANS("Genre")};
    juce::ComboBox genreBox_;
    juce::Label platformLabel_{{}, TRANS("Where will it be heard?")};
    juce::ComboBox platformBox_;
    juce::Label targetLabel_;
    juce::TextEditor chainText_;
    juce::ToggleButton pushToggle_{TRANS("Send this starting chain to the Copilot plugin")};
    juce::TextButton skipButton_{TRANS("Skip")};
    juce::TextButton backButton_{TRANS("Back")};
    juce::TextButton nextButton_{TRANS("Next")};
    GoalKeys goalKeys_{*this};

    void applyThemeColours();
    // Declared last - see ThemeListener's note on member ordering.
    ThemeListener themeListener_{[this] {
        applyThemeColours();
        repaint();
    }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OnboardingWizard)
};

} // namespace khensu
