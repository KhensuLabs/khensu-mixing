// desktop-app/Source/ui/shared/OnboardingWizard.cpp
#include "OnboardingWizard.h"
#include "ButtonRole.h"
#include "KhensuTheme.h"

namespace khensu {

namespace {
constexpr int kGoalRadioGroup = 4401;
const OnboardingPlan::Goal kGoals[] = {OnboardingPlan::Goal::MixCheck, OnboardingPlan::Goal::MasterForRelease,
                                       OnboardingPlan::Goal::VocalPolish, OnboardingPlan::Goal::MatchReference};
const char* kGoalBlurbs[] = {"Find what is holding the mix back before you master.",
                             "Hit streaming/club loudness with clean peaks.", "Level, de-harsh and seat the vocal.",
                             "Get the tone and loudness of a reference track."};
const OnboardingPlan::Platform kPlatforms[] = {OnboardingPlan::Platform::Streaming,
                                               OnboardingPlan::Platform::AppleMusic, OnboardingPlan::Platform::YouTube,
                                               OnboardingPlan::Platform::Club, OnboardingPlan::Platform::Broadcast};
} // namespace

void OnboardingWizard::Card::paint(juce::Graphics& g)
{
    g.setColour(KhensuTheme::bgSurface);
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 10.0f);
    g.setColour(KhensuTheme::borderSubtle);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 10.0f, 1.0f);
}

OnboardingWizard::OnboardingWizard(const GenreDatabase& genres, const OnlineSettings& online) : genres_(genres)
{
    drawCardBackground_ = false; // Card paints itself
    setTitle(TRANS("Welcome to Khensu - setup"));
    addAndMakeVisible(card_);
    card_.setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);

    stepLabel_.setFont(KhensuTheme::labelFont(type::caption));
    headingLabel_.setFont(KhensuTheme::uiFont(KhensuTheme::kFontH1, juce::Font::bold));
    bodyLabel_.setFont(KhensuTheme::bodyFont());
    for (auto* l : {&stepLabel_, &headingLabel_, &bodyLabel_})
        card_.addAndMakeVisible(l);

    int order = 1;
    for (size_t i = 0; i < std::size(kGoals); ++i) {
        auto* b =
            goalButtons_.add(new juce::ToggleButton(OnboardingPlan::goalName(kGoals[i]) + " - " + kGoalBlurbs[i]));
        b->setRadioGroupId(kGoalRadioGroup);
        b->setTitle(OnboardingPlan::goalName(kGoals[i]));
        b->setDescription(kGoalBlurbs[i]);
        b->setExplicitFocusOrder(order++);
        const auto goal = kGoals[i];
        b->onClick = [this, goal] { goal_ = goal; };
        card_.addChildComponent(b);
    }
    goalButtons_[0]->setToggleState(true, juce::dontSendNotification);

    const struct {
        juce::String text;
        bool on;
    } onlineRows[] = {
        {TRANS("Use online features"), online.enabled},
        {TRANS("Check GitHub for a new version when Khensu opens (sends nothing about you)"), online.updateCheck},
        {TRANS("Download analysis models when a feature first needs them"), online.modelDownloads},
        {TRANS("Look up songs by audio fingerprint (AcoustID, needs your own key)"), online.acoustidLookup},
        {TRANS("Cloud chat with a provider you set up (needs your own key)"), online.llmCopilot},
    };
    for (const auto& row : onlineRows) {
        auto* t = onlineToggles_.add(new juce::ToggleButton(row.text));
        t->setToggleState(row.on, juce::dontSendNotification);
        t->setTitle(row.text);
        t->onClick = [this] { syncOnlineToggles(); };
        card_.addChildComponent(t);
    }
    onlineNote_.setText(TRANS("Updates are never installed on their own. Change any of this later in Settings > "
                              "Privacy & online."),
                        juce::dontSendNotification);
    onlineNote_.setFont(KhensuTheme::labelFont(type::caption));
    onlineNote_.setMinimumHorizontalScale(0.9f);
    card_.addChildComponent(onlineNote_);
    syncOnlineToggles();

    int id = 1;
    for (const auto& g : genres_.listAll())
        genreBox_.addItem(juce::String(g.name), id++);
    if (genreBox_.getNumItems() == 0) genreBox_.addItem(TRANS("Pop"), 1);
    genreBox_.setSelectedItemIndex(0, juce::dontSendNotification);
    for (const auto& g : genres_.listAll())
        if (juce::String(g.id).equalsIgnoreCase("pop"))
            genreBox_.setText(juce::String(g.name), juce::dontSendNotification);
    genreBox_.setTitle(TRANS("Genre"));
    genreBox_.setTooltip(TRANS("Sets loudness, tonal-balance and dynamics targets."));
    genreBox_.onChange = [this] { refreshPlanText(); };
    platformBox_.setTitle(TRANS("Delivery platform"));
    platformBox_.setTooltip(TRANS("Each platform normalizes to a different loudness."));
    for (size_t i = 0; i < std::size(kPlatforms); ++i)
        platformBox_.addItem(OnboardingPlan::platformName(kPlatforms[i]), static_cast<int>(i) + 1);
    platformBox_.setSelectedId(1, juce::dontSendNotification);
    platformBox_.onChange = [this] { refreshPlanText(); };
    targetLabel_.setFont(KhensuTheme::bodyFont());
    for (juce::Component* c : std::initializer_list<juce::Component*>{&genreLabel_, &genreBox_, &platformLabel_,
                                                                      &platformBox_, &targetLabel_})
        card_.addChildComponent(c);

    chainText_.setMultiLine(true);
    chainText_.setReadOnly(true);
    chainText_.setTitle(TRANS("Suggested starting chain"));
    chainText_.setFont(KhensuTheme::bodyFont());
    card_.addChildComponent(chainText_);
    pushToggle_.setToggleState(true, juce::dontSendNotification);
    pushToggle_.setTooltip(TRANS("Pre-loads these values into the Khensu Copilot plugin's built-in DSP chain."));
    card_.addChildComponent(pushToggle_);

    skipButton_.setTooltip(TRANS("Close setup (Escape). You can reopen it from the command palette (Ctrl+K)."));
    skipButton_.onClick = [this] { dismiss(); };
    backButton_.onClick = [this] { back(); };
    nextButton_.onClick = [this] { next(); };
    for (auto* b : {&skipButton_, &backButton_, &nextButton_})
        card_.addAndMakeVisible(b);
    button_role::markPrimary(nextButton_); // the one filled button
    nextButton_.addShortcut(juce::KeyPress(juce::KeyPress::returnKey));

    card_.addKeyListener(&goalKeys_);
    applyThemeColours();
    showStep(0);
    grabModalFocus();
}

bool OnboardingWizard::GoalKeys::keyPressed(const juce::KeyPress& key, juce::Component*)
{
    if (wizard.step_ != kGoalStep) return false;
    const int dir = key == juce::KeyPress::downKey ? 1 : key == juce::KeyPress::upKey ? -1 : 0;
    if (dir == 0) return false;
    int current = 0;
    for (int i = 0; i < wizard.goalButtons_.size(); ++i)
        if (wizard.goalButtons_[i]->getToggleState()) current = i;
    const int nextIndex = juce::jlimit(0, wizard.goalButtons_.size() - 1, current + dir);
    wizard.chooseGoal(kGoals[nextIndex]);
    if (wizard.goalButtons_[nextIndex]->isShowing()) wizard.goalButtons_[nextIndex]->grabKeyboardFocus();
    return true;
}

OnboardingWizard::~OnboardingWizard() { card_.removeKeyListener(&goalKeys_); }

void OnboardingWizard::applyThemeColours()
{
    stepLabel_.setColour(juce::Label::textColourId, KhensuTheme::accentTeal);
    headingLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    bodyLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    genreLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    platformLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    targetLabel_.setColour(juce::Label::textColourId, KhensuTheme::accentTeal);
    for (auto* b : goalButtons_) {
        b->setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);
        b->setColour(juce::ToggleButton::tickColourId, KhensuTheme::accentTeal);
    }
    for (auto* t : onlineToggles_)
        t->setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);
    onlineNote_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    pushToggle_.setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);
    chainText_.setColour(juce::TextEditor::backgroundColourId, KhensuTheme::bgRaised);
    chainText_.setColour(juce::TextEditor::textColourId, KhensuTheme::textPrimary);
    chainText_.setColour(juce::TextEditor::outlineColourId, KhensuTheme::borderSubtle);
    // Skip is a way out, not an action of the step: text only.
    skipButton_.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    skipButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::textSecondary);
}

OnboardingPlan OnboardingWizard::currentPlan() const
{
    GenreEntry genre;
    const auto& all = genres_.listAll();
    const int gi = genreBox_.getSelectedItemIndex();
    if (gi >= 0 && gi < static_cast<int>(all.size())) genre = all[static_cast<size_t>(gi)];
    if (genre.id.empty()) {
        genre.id = "pop";
        genre.name = "Pop";
    }
    const int pi = juce::jlimit(0, static_cast<int>(std::size(kPlatforms)) - 1, platformBox_.getSelectedItemIndex());
    return OnboardingPlan::build(goal_, genre, kPlatforms[pi]);
}

void OnboardingWizard::chooseGoal(OnboardingPlan::Goal g)
{
    goal_ = g;
    for (size_t i = 0; i < std::size(kGoals); ++i)
        goalButtons_[static_cast<int>(i)]->setToggleState(kGoals[i] == g, juce::dontSendNotification);
}

void OnboardingWizard::chooseGenreIndex(int index)
{
    genreBox_.setSelectedItemIndex(index, juce::sendNotificationSync);
}

void OnboardingWizard::choosePlatform(OnboardingPlan::Platform p)
{
    for (size_t i = 0; i < std::size(kPlatforms); ++i)
        if (kPlatforms[i] == p) platformBox_.setSelectedItemIndex(static_cast<int>(i), juce::sendNotificationSync);
}

void OnboardingWizard::next()
{
    if (step_ == kOnlineStep && onOnlineChoices) onOnlineChoices(onlineChoices());
    if (step_ < kNumSteps - 1) {
        showStep(step_ + 1);
        return;
    }
    if (onFinish) onFinish(currentPlan(), pushToggle_.getToggleState());
}

void OnboardingWizard::back()
{
    if (step_ > 0) showStep(step_ - 1);
}

OnboardingWizard::OnlineChoices OnboardingWizard::onlineChoices() const
{
    const auto on = [this](int i) { return onlineToggles_[i]->getToggleState(); };
    return {on(0), on(1), on(2), on(3), on(4)};
}

void OnboardingWizard::syncOnlineToggles()
{
    for (int i = 1; i < onlineToggles_.size(); ++i)
        onlineToggles_[i]->setEnabled(onlineToggles_[0]->getToggleState());
}

void OnboardingWizard::refreshPlanText()
{
    const auto plan = currentPlan();
    targetLabel_.setText(TRANS("Target: ") + juce::String(plan.targetLufs, 1) +
                             " LUFS integrated, peaks <= " + juce::String(plan.truePeakCeiling, 1) + " dBTP",
                         juce::dontSendNotification);
    juce::String text;
    int n = 1;
    for (const auto& s : plan.chain)
        text << n++ << ". " << s.name << "\n    " << s.why << "\n\n";
    chainText_.setText(text.trimEnd(), juce::dontSendNotification);
    bool anyParams = false;
    for (const auto& s : plan.chain)
        anyParams = anyParams || !s.params.empty();
    pushToggle_.setEnabled(anyParams);
}

void OnboardingWizard::showStep(int step)
{
    step_ = juce::jlimit(0, kNumSteps - 1, step);
    stepLabel_.setText(TRANS("STEP ") + juce::String(step_ + 1) + " OF " + juce::String(static_cast<int>(kNumSteps)), juce::dontSendNotification);
    static const char* headings[] = {"What do you want to do?", "What may leave this computer?",
                                     "What are you aiming for?",
                                     "Your suggested starting chain"};
    static const char* bodies[] = {"Pick a goal - the rest of setup adapts to it.",
                                   "Your audio is analyzed here and is never uploaded by these.",
                                   "Your genre and platform set loudness, tone and dynamics targets.",
                                   "A starting point, not a preset to keep - every stage explains why."};
    headingLabel_.setText(headings[step_], juce::dontSendNotification);
    bodyLabel_.setText(bodies[step_], juce::dontSendNotification);

    for (auto* b : goalButtons_)
        b->setVisible(step_ == kGoalStep);
    for (auto* t : onlineToggles_)
        t->setVisible(step_ == kOnlineStep);
    onlineNote_.setVisible(step_ == kOnlineStep);
    for (juce::Component* c : std::initializer_list<juce::Component*>{&genreLabel_, &genreBox_, &platformLabel_,
                                                                      &platformBox_, &targetLabel_})
        c->setVisible(step_ == kTargetStep);
    chainText_.setVisible(step_ == kChainStep);
    pushToggle_.setVisible(step_ == kChainStep);
    backButton_.setVisible(step_ > 0);
    nextButton_.setButtonText(step_ == kNumSteps - 1 ? TRANS("Finish") : TRANS("Next"));
    refreshPlanText();
    resized();

    // Move keyboard focus to the step's first control.
    juce::Component* first = &nextButton_;
    if (step_ == kGoalStep)
        for (auto* b : goalButtons_)
            if (b->getToggleState()) first = b;
    if (step_ == kOnlineStep) first = onlineToggles_[0];
    if (step_ == kTargetStep) first = &genreBox_;
    if (first != nullptr && first->isShowing()) first->grabKeyboardFocus();
}

void OnboardingWizard::resized()
{
    auto bounds = getLocalBounds();
    card_.setBounds(bounds.withSizeKeepingCentre(juce::jmin(620, bounds.getWidth() - 40),
                                                 juce::jmin(440, bounds.getHeight() - 40)));
    auto b = card_.getLocalBounds().reduced(24);
    stepLabel_.setBounds(b.removeFromTop(16));
    headingLabel_.setBounds(b.removeFromTop(30));
    bodyLabel_.setBounds(b.removeFromTop(22));
    b.removeFromTop(10);
    auto buttons = b.removeFromBottom(30);
    skipButton_.setBounds(buttons.removeFromLeft(80));
    nextButton_.setBounds(buttons.removeFromRight(100));
    buttons.removeFromRight(8);
    backButton_.setBounds(buttons.removeFromRight(80));
    b.removeFromBottom(10);

    if (step_ == kGoalStep) {
        for (auto* g : goalButtons_)
            g->setBounds(b.removeFromTop(36));
    } else if (step_ == kOnlineStep) {
        for (int i = 0; i < onlineToggles_.size(); ++i) {
            onlineToggles_[i]->setBounds(b.removeFromTop(36).withTrimmedLeft(i == 0 ? 0 : 24));
        }
        b.removeFromTop(8);
        onlineNote_.setBounds(b.removeFromTop(20));
    } else if (step_ == kTargetStep) {
        genreLabel_.setBounds(b.removeFromTop(18));
        genreBox_.setBounds(b.removeFromTop(28).removeFromLeft(320));
        b.removeFromTop(12);
        platformLabel_.setBounds(b.removeFromTop(18));
        platformBox_.setBounds(b.removeFromTop(28).removeFromLeft(320));
        b.removeFromTop(16);
        targetLabel_.setBounds(b.removeFromTop(24));
    } else {
        pushToggle_.setBounds(b.removeFromBottom(26));
        b.removeFromBottom(6);
        chainText_.setBounds(b);
    }
}

} // namespace khensu
