// desktop-app/Source/ui/Copilot/AutopilotPanel.cpp
#include "AutopilotPanel.h"
#include "../../settings/OnlineSettings.h"
#include <khensu/ipc/generated/ApiSchema.h>
#include <khensu/session/Session.h>
#include <map>

namespace khensu {

namespace apif = api::fields;

namespace {
struct LevelText {
    juce::String name, about, button;
};

LevelText levelText(int level)
{
    switch (level) {
    case 2:
        return {TRANS("Level 2 - Auto-render in Khensu"),
                TRANS("Renders each fix as a new version and keeps it only when it measurably helped."),
                TRANS("Run auto-mix")};
    case 3:
        return {TRANS("Level 3 - Write to the DAW"),
                TRANS("Plans gain staging for the FL Studio mixer. Play the loudest part while it listens; nothing "
                      "is written until you apply the plan."),
                TRANS("Plan changes")};
    case 4:
        return {TRANS("Level 4 - Full DAW clean-up"),
                TRANS("Plans names, colors, group buses and gain staging for the FL Studio mixer. Play the loudest "
                      "part while it listens; nothing is written until you apply the plan."),
                TRANS("Plan clean-up")};
    default:
        return {TRANS("Level 1 - Suggest"),
                TRANS("Measures the current version and lists what it would fix. Nothing is rendered or written."),
                TRANS("Suggest fixes")};
    }
}

juce::String db(const juce::var& v) { return juce::String(static_cast<double>(v), 1) + " dB"; }

/// One planned or applied change. `names` holds the mixer's current names.
juce::String describeWrite(const juce::var& op, const std::map<int, juce::String>& names)
{
    const auto track = [&names](const juce::var& index) {
        const int i = static_cast<int>(index);
        const auto known = names.find(i);
        return TRANS("Track") + " " + juce::String(i) +
               (known != names.end() && known->second.isNotEmpty() ? " (" + known->second + ")" : juce::String());
    };
    const juce::String kind = op[apif::AutopilotWrite::kind].toString();
    if (kind == "mixer_route") {
        const int dst = static_cast<int>(op[apif::AutopilotWrite::dst]);
        const juce::String target = dst == 0 ? TRANS("the Master") : TRANS("track") + " " + juce::String(dst);
        return track(op[apif::AutopilotWrite::src]) + ": " +
               (static_cast<bool>(op[apif::AutopilotWrite::on]) ? TRANS("send to") : TRANS("stop sending to")) + " " +
               target;
    }
    if (kind == "plugin_set") {
        const auto display = op[apif::AutopilotWrite::display];
        return track(op[apif::AutopilotWrite::track]) + ", " + TRANS("slot") + " " +
               juce::String(static_cast<int>(op[apif::AutopilotWrite::slot]) + 1) + ": " +
               op[apif::AutopilotWrite::param].toString() + " " + TRANS("to") + " " +
               (display.isVoid() ? op[apif::AutopilotWrite::value].toString() : display.toString());
    }
    juce::StringArray changes;
    if (const auto v = op[apif::AutopilotWrite::name]; !v.isVoid()) changes.add(TRANS("name") + " " + v.toString());
    if (const auto v = op[apif::AutopilotWrite::colour]; !v.isVoid())
        changes.add(TRANS("color") + " #" +
                    juce::String::toHexString(static_cast<int>(v)).paddedLeft('0', 6).toUpperCase());
    if (const auto v = op[apif::AutopilotWrite::volume_db]; !v.isVoid()) changes.add(TRANS("volume") + " " + db(v));
    if (const auto v = op[apif::AutopilotWrite::pan]; !v.isVoid())
        changes.add(TRANS("pan") + " " + juce::String(static_cast<double>(v), 2));
    if (const auto v = op[apif::AutopilotWrite::mute]; !v.isVoid())
        changes.add(static_cast<bool>(v) ? TRANS("mute") : TRANS("unmute"));
    if (const auto v = op[apif::AutopilotWrite::solo]; !v.isVoid())
        changes.add(static_cast<bool>(v) ? TRANS("solo") : TRANS("unsolo"));
    return track(op[apif::AutopilotWrite::track]) + ": " + changes.joinIntoString(", ");
}

int count(const juce::var& array) { return array.isArray() ? array.size() : 0; }
} // namespace

juce::String AutopilotPanel::formatResult(const juce::var& result)
{
    juce::String out;
    const auto plan = result[apif::AutopilotRunResult::plan];
    std::map<int, juce::String> names;
    if (const auto* updates = plan[apif::AutopilotPlan::track_updates].getArray())
        for (const auto& u : *updates)
            names[static_cast<int>(u[apif::AutopilotTrackUpdate::track])] =
                u[apif::AutopilotTrackUpdate::current_name].toString();

    const auto applied = result[apif::AutopilotRunResult::applied_steps];
    const auto dropped = result[apif::AutopilotRunResult::dropped_steps];
    if (count(applied) + count(dropped) > 0) {
        if (count(applied) > 0) out << TRANS("Applied (one undo step in FL Studio):") << "\n";
        for (int i = 0; i < count(applied); ++i)
            out << "  " << describeWrite(applied[i][apif::AutopilotApplied::op], names) << "\n";
        if (count(dropped) > 0) out << TRANS("Not applied:") << "\n";
        for (int i = 0; i < count(dropped); ++i)
            out << "  " << describeWrite(dropped[i][apif::AutopilotDropped::op], names) << " - "
                << dropped[i][apif::AutopilotDropped::reason].toString() << "\n";
        return out;
    }

    const auto steps = plan[apif::AutopilotPlan::proposed_steps];
    for (int i = 0; i < count(steps); ++i)
        out << juce::String(i + 1) << ". " << steps[i][apif::AgentFinding::title].toString() << "\n   "
            << steps[i][apif::AgentFinding::reason].toString() << "\n";

    const auto writes = plan[apif::AutopilotPlan::writes];
    if (count(writes) > 0) out << TRANS("Plan:") << "\n";
    for (int i = 0; i < count(writes); ++i)
        out << "  " << describeWrite(writes[i], names) << "\n";
    const auto gain = plan[apif::AutopilotPlan::gain_staging];
    if (const int lowered = count(gain[apif::AutopilotGainStaging::tracks]); lowered > 0)
        out << "\n"
            << TRANS("Gain staging:") << " " << db(gain[apif::AutopilotGainStaging::trim_db]) << " "
            << TRANS("on %n track(s)").replace("%n", juce::String(lowered)) << ", " << TRANS("peak") << " "
            << db(gain[apif::AutopilotGainStaging::measured_peak_dbfs]) << " -> "
            << db(gain[apif::AutopilotGainStaging::target_peak_dbfs]) << "FS\n";
    if (const auto* notes = plan[apif::AutopilotPlan::notes].getArray(); notes != nullptr && !notes->isEmpty()) {
        out << "\n" << TRANS("Notes:") << "\n";
        for (const auto& n : *notes)
            out << "  " << n.toString() << "\n";
    }
    return out;
}

AutopilotPanel::AutopilotPanel(IAppController& c, std::function<void()> runAutoMix, std::string baseUrl,
                               juce::File settingsDir)
    : controller_(c), runAutoMix_(std::move(runAutoMix)), baseUrl_(std::move(baseUrl)),
      settingsDir_(std::move(settingsDir))
{
    levelLabel_.setFont(KhensuTheme::uiFont(type::subtitle, juce::Font::bold));
    aboutLabel_.setFont(KhensuTheme::bodyFont(type::secondary));
    aboutLabel_.setJustificationType(juce::Justification::topLeft);
    settingsButton_.setTooltip(TRANS("The autopilot level is a setting"));
    settingsButton_.onClick = [this] { controller_.shell().showScreen(ScreenType::Settings); };
    runButton_.onClick = [this] { run(); };
    applyButton_.setTooltip(TRANS("Write the plan shown below to the open FL Studio project, as one undo step"));
    applyButton_.onClick = [this] { apply(); };
    run_.onRetry([this] { run(); });
    log_.setMultiLine(true);
    log_.setReadOnly(true);
    log_.setScrollbarsShown(true);
    log_.setFont(KhensuTheme::monoFont(type::caption));
    log_.setTitle(TRANS("Autopilot plan and result"));
    applyThemeColours();
    for (juce::Component* comp : std::initializer_list<juce::Component*>{&levelLabel_, &aboutLabel_, &settingsButton_,
                                                                         &runButton_, &applyButton_, &log_})
        addAndMakeVisible(comp);
    refreshLevel();
}

void AutopilotPanel::applyThemeColours()
{
    levelLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    aboutLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    runButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::accentTeal);
    runButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::bgVoid);
    log_.setColour(juce::TextEditor::backgroundColourId, KhensuTheme::bgRaised);
    log_.setColour(juce::TextEditor::textColourId, KhensuTheme::textPrimary);
    log_.setColour(juce::TextEditor::outlineColourId, KhensuTheme::borderSubtle);
    log_.applyColourToAllText(KhensuTheme::textPrimary);
}

void AutopilotPanel::paint(juce::Graphics& g) { g.fillAll(KhensuTheme::bgBase); }

void AutopilotPanel::resized()
{
    auto b = getLocalBounds().reduced(KhensuTheme::panelPadding, KhensuTheme::sp2);
    auto title = b.removeFromTop(KhensuTheme::buttonHLarge);
    settingsButton_.setBounds(title.removeFromRight(130).reduced(0, 2));
    levelLabel_.setBounds(title);
    aboutLabel_.setBounds(b.removeFromTop(40));
    auto buttons = b.removeFromTop(KhensuTheme::buttonHLarge).reduced(0, 2);
    runButton_.setBounds(buttons.removeFromLeft(160));
    buttons.removeFromLeft(KhensuTheme::sp2);
    if (applyButton_.isVisible()) applyButton_.setBounds(buttons.removeFromLeft(170));
    run_.label().setBounds(b.removeFromTop(22));
    b.removeFromTop(KhensuTheme::sp2);
    run_.errorState().setBounds(b);
    log_.setBounds(b);
    log_.setVisible(!run_.hasError());
}

void AutopilotPanel::visibilityChanged()
{
    if (isVisible()) refreshLevel();
}

void AutopilotPanel::refreshLevel()
{
    const int saved = juce::jlimit(1, 4, OnlineSettings::load(settingsDir_).autopilotLevel);
    if (saved == level_) return;
    level_ = saved;
    dropPlan();
    const auto text = levelText(level_);
    levelLabel_.setText(text.name, juce::dontSendNotification);
    aboutLabel_.setText(text.about, juce::dontSendNotification);
    runButton_.setButtonText(text.button);
    applyButton_.setVisible(level_ >= 3);
    log_.clear();
    run_.reset({}); // a run of the old level no longer publishes
    resized();
}

void AutopilotPanel::dropPlan()
{
    planId_ = {};
    applyButton_.setEnabled(false);
}

juce::String AutopilotPanel::publish(const juce::var& response)
{
    const auto result = response[apif::AutopilotRunResponse::result];
    log_.setText(formatResult(result), juce::dontSendNotification);
    planId_ = result[apif::AutopilotRunResult::plan_id].toString();
    applyButton_.setEnabled(planId_.isNotEmpty());
    const int applied = count(result[apif::AutopilotRunResult::applied_steps]);
    const int dropped = count(result[apif::AutopilotRunResult::dropped_steps]);
    if (applied + dropped > 0)
        return TRANS("Applied %a of %n change(s) in FL Studio.")
            .replace("%a", juce::String(applied))
            .replace("%n", juce::String(applied + dropped));
    if (planId_.isNotEmpty()) return TRANS("Nothing is written yet. Review the plan, then apply it.");
    if (level_ == 1 && count(result[apif::AutopilotRunResult::plan][apif::AutopilotPlan::proposed_steps]) > 0)
        return TRANS("Suggestions only. Level 2 renders and checks them.");
    return TRANS("Nothing to change.");
}

void AutopilotPanel::run()
{
    if (run_.isBusy()) return;
    dropPlan();
    if (level_ == 2) {
        if (runAutoMix_) runAutoMix_();
        return;
    }
    ipc::HttpServiceBridge::AutopilotOptions options;
    options.level = level_;
    if (level_ == 1) {
        const auto* session = controller_.getActiveSession();
        if (session == nullptr || session->files.empty()) {
            run_.setIdle(TRANS("No active session audio."));
            return;
        }
        options.filePath = controller_.renders().renderInputPath();
        options.sessionId = juce::String(session->id);
    }
    FetchOptions fetch;
    fetch.longPool = true;
    fetch.failedText = TRANS("Autopilot could not run.");
    fetchThenPublish(
        *this, controller_, run_, level_ == 1 ? TRANS("Measuring...") : TRANS("Reading the FL Studio mixer..."),
        [options, baseUrl = baseUrl_] { return ipc::HttpServiceBridge(baseUrl).runAutopilot(options); },
        [](AutopilotPanel& self, const juce::var& response) { return self.publish(response); }, fetch);
}

void AutopilotPanel::apply()
{
    if (!canApply()) return;
    ipc::HttpServiceBridge::AutopilotOptions options;
    options.level = level_;
    options.planId = planId_;
    options.confirmed = true;
    dropPlan(); // the service applies a plan once
    FetchOptions fetch;
    fetch.longPool = true;
    fetch.failedText = TRANS("The plan was not applied in full. Check the mixer in FL Studio.");
    // The writes happen whether or not this session is still open, so a
    // dropped result must not leave "Applying..." behind.
    fetch.onSettled = [this] {
        run_.label().setText(TRANS("Finished. Check the mixer in FL Studio."), juce::dontSendNotification);
    };
    fetchThenPublish(
        *this, controller_, run_, TRANS("Applying to FL Studio..."),
        [options, baseUrl = baseUrl_] { return ipc::HttpServiceBridge(baseUrl).runAutopilot(options); },
        [](AutopilotPanel& self, const juce::var& response) { return self.publish(response); }, fetch);
}

} // namespace khensu
