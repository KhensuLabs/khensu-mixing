#include "SuggestionFeedPanel.h"
#include <khensu/ui/KhensuPalette.h>
#include "PluginLookAndFeel.h"
#include <khensu/recommendations/RecommendationType.h>
#include "SuggestionFeedLogic.h"

namespace khensu {

namespace {
constexpr int kCheckW = 28;  // the issue-state marker on the far right
constexpr int kButtonW = 84; // Auto-Apply / Copy Envelope
constexpr int kButtonGap = 4;

juce::Colour severityColour(plugin_ui::SeverityBand band)
{
    switch (band) {
    case plugin_ui::SeverityBand::Severe:
        return PluginLookAndFeel::statusBad;
    case plugin_ui::SeverityBand::Moderate:
        return PluginLookAndFeel::statusWarn;
    case plugin_ui::SeverityBand::Minor:
        return PluginLookAndFeel::accentBlue;
    case plugin_ui::SeverityBand::Strength:
    default:
        return PluginLookAndFeel::statusGood;
    }
}
} // namespace

// ---- IssueStateMarker ----

IssueStateMarker::IssueStateMarker() : juce::Button("issueState")
{
    setWantsKeyboardFocus(true);
    setMouseClickGrabsKeyboardFocus(false); // LOW-14: arrows stay with the host
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    setIssueState(issue_state::State::Open);
}

juce::String IssueStateMarker::titleFor(issue_state::State state)
{
    switch (state) {
    case issue_state::State::Done:
        return TRANS("Done - press to reopen this finding");
    case issue_state::State::Dismissed:
        return TRANS("Dismissed on the desktop - press to reopen this finding");
    case issue_state::State::Open:
    default:
        return TRANS("Open - press to mark this finding done");
    }
}

void IssueStateMarker::setIssueState(issue_state::State state)
{
    state_ = state;
    setTitle(titleFor(state));
    setTooltip(titleFor(state));
    repaint();
}

void IssueStateMarker::paintButton(juce::Graphics& g, bool isMouseOver, bool)
{
    // Done (check), dismissed on the desktop (cross), open.
    const auto dot = getLocalBounds().withSizeKeepingCentre(16, 16).toFloat();
    const bool done = state_ == issue_state::State::Done;
    const bool dismissed = state_ == issue_state::State::Dismissed;
    auto fill = done        ? PluginLookAndFeel::statusGood
                : dismissed ? PluginLookAndFeel::textMuted
                            : PluginLookAndFeel::controlOutline;
    if (isMouseOver) fill = fill.brighter(0.15f);
    g.setColour(fill);
    g.fillEllipse(dot);
    if (done || dismissed) {
        g.setColour(PluginLookAndFeel::textPrimary);
        g.setFont(khensu::ui::Palette::uiFont(khensu::type::caption, juce::Font::bold));
        g.drawText(done ? juce::String(juce::CharPointer_UTF8("\xe2\x9c\x93"))
                        : juce::String(juce::CharPointer_UTF8("\xe2\x9c\x95")),
                   dot, juce::Justification::centred);
    }
    if (hasKeyboardFocus(false)) {
        g.setColour(PluginLookAndFeel::accentTeal);
        g.drawEllipse(dot.expanded(2.5f), 1.4f);
    }
}

// ---- SuggestionRow ----

SuggestionRow::SuggestionRow()
{
    // LOW-17: the marker toggles the state (a dismissed finding reopens).
    stateMarker_.onClick = [this] { changeState(issue_state::toggled(state_)); };
    addAndMakeVisible(stateMarker_);
    automateButton.setButtonText("Auto-Apply");
    automateButton.onClick = [this]() {
        // OVH-8: a fix the plugin did not apply (not safe to auto-apply,
        // nothing it can map) leaves the finding open.
        const bool applied = on_automate_clicked_ ? on_automate_clicked_(rec_) : false;
        if (applied && state_ != issue_state::State::Done) changeState(issue_state::State::Done);
    };
    addAndMakeVisible(automateButton);

    copyEnvelopeButton.setButtonText("Copy Envelope");
    copyEnvelopeButton.setTooltip("Copy a time/value automation envelope for this suggestion to the clipboard.");
    copyEnvelopeButton.onClick = [this]() {
        const auto env = plugin_ui::buildEnvelope(rec_);
        juce::SystemClipboard::copyTextToClipboard(env.text);
        // Say what landed on the clipboard - the copy used to be silent.
        copyEnvelopeButton.setButtonText("Copied!");
        copyEnvelopeButton.setTooltip("Copied an envelope for " +
                                      (env.parameterName.isNotEmpty() ? env.parameterName : juce::String("gain")) +
                                      " (" + env.unit +
                                      ") - paste it into a text file or your DAW's automation import.");
        juce::Component::SafePointer<SuggestionRow> self(this);
        juce::Timer::callAfterDelay(1500, [self] {
            if (self == nullptr) return;
            self->copyEnvelopeButton.setButtonText("Copy Envelope");
            self->copyEnvelopeButton.setTooltip(
                "Copy a time/value automation envelope for this suggestion to the clipboard.");
        });
    };
    addAndMakeVisible(copyEnvelopeButton);
}

void SuggestionRow::setRecommendation(const Recommendation& rec)
{
    rec_ = rec;
    severity_ = rec.severity;
    isStrength_ = rec.type == RecommendationType::Strength;
    typeLabel_ = juce::String(to_string(rec.type)).toUpperCase();
    whatText_ = juce::String(rec.what);
    actionText_ = juce::String(rec.suggested_action);

    automateButton.setVisible(!rec.suggested_parameters.empty());
    copyEnvelopeButton.setVisible(!rec.suggested_parameters.empty());
    setDescription(juce::String(plugin_ui::severityName(plugin_ui::severityBand(severity_, isStrength_))) + ". " +
                   actionText_);
    resized();
    repaint();
}

void SuggestionRow::paint(juce::Graphics& g)
{
    auto b = getLocalBounds().reduced(6, 3);

    // Severity bar on left - the shared red / amber / blue / green system.
    auto sev = b.removeFromLeft(4);
    g.setColour(severityColour(plugin_ui::severityBand(severity_, isStrength_)));
    g.fillRoundedRectangle(sev.toFloat(), 2.0f);

    // Text stays clear of Auto-Apply / Copy Envelope and the state marker
    // (it used to be drawn underneath the buttons).
    b = textArea();

    // Type chip
    auto chipBounds = b.removeFromTop(14);
    auto chip = chipBounds.removeFromLeft(juce::jmin(80, chipBounds.getWidth()));
    g.setColour(PluginLookAndFeel::accentBlue.withAlpha(0.16f));
    g.fillRoundedRectangle(chip.toFloat(), 3.0f);
    g.setColour(PluginLookAndFeel::accentBlue);
    g.setFont(khensu::ui::Palette::uiFont(khensu::type::caption, juce::Font::plain));
    g.drawText(typeLabel_, chip, juce::Justification::centred);
    b.removeFromTop(2);

    // What
    g.setColour(PluginLookAndFeel::textPrimary);
    g.setFont(khensu::ui::Palette::uiFont(khensu::type::caption, juce::Font::plain));
    g.drawText(whatText_, b.removeFromTop(16), juce::Justification::centredLeft, true);
    b.removeFromTop(2);

    // Action
    g.setColour(PluginLookAndFeel::accentTeal);
    g.setFont(khensu::ui::Palette::uiFont(khensu::type::caption, juce::Font::plain));
    g.drawText(actionText_, b.removeFromTop(14), juce::Justification::centredLeft, true);

    // Row separator
    g.setColour(PluginLookAndFeel::controlOutline);
    g.drawHorizontalLine(getHeight() - 1, 0.0f, (float)getWidth());

    // The issue-state marker is its own button (stateMarker_, LOW-17).
}

juce::Rectangle<int> SuggestionRow::textArea() const
{
    auto b = getLocalBounds().reduced(6, 3);
    b.removeFromLeft(12); // severity bar + gap
    int reserve = kCheckW;
    if (automateButton.isVisible()) reserve += kButtonW + kButtonGap;
    if (copyEnvelopeButton.isVisible()) reserve += kButtonW + kButtonGap;
    b.removeFromRight(juce::jmin(reserve, b.getWidth()));
    return b;
}

void SuggestionRow::resized()
{
    stateMarker_.setBounds(getLocalBounds().removeFromRight(kCheckW));
    auto b = getLocalBounds().reduced(6, 3);
    b.removeFromRight(kCheckW); // the state marker
    if (copyEnvelopeButton.isVisible()) {
        copyEnvelopeButton.setBounds(b.removeFromRight(kButtonW).withSizeKeepingCentre(kButtonW, 20));
        b.removeFromRight(kButtonGap);
    }
    if (automateButton.isVisible())
        automateButton.setBounds(b.removeFromRight(kButtonW).withSizeKeepingCentre(kButtonW, 20));
}

void SuggestionRow::mouseUp(const juce::MouseEvent& e)
{
    // The marker and the buttons are children and take their own clicks.
    if (stateMarker_.getBounds().contains(e.getPosition()) || automateButton.getBounds().contains(e.getPosition())
        || copyEnvelopeButton.getBounds().contains(e.getPosition()))
        return;
    if (on_row_clicked_) on_row_clicked_();
}

void SuggestionRow::changeState(issue_state::State next)
{
    state_ = next;
    stateMarker_.setIssueState(next);
    repaint();
    if (on_state_changed_) on_state_changed_(next);
}

// ---- SuggestionFeedPanel ----

SuggestionFeedPanel::SuggestionFeedPanel()
{
    viewport_.setScrollBarsShown(true, false);
    viewport_.setViewedComponent(&listContent_, false);
    viewport_.setTitle("Suggestions list"); // UX-18: reachable by Tab now
    addAndMakeVisible(viewport_);
}

void SuggestionFeedPanel::rebuildRows(const std::vector<Recommendation>& recs, StateLookup stateOf)
{
    rows_.clear();
    listContent_.removeAllChildren();

    const int contentH = static_cast<int>(recs.size()) * SuggestionRow::kRowHeight;
    listContent_.setSize(viewport_.getWidth() > 0 ? viewport_.getWidth() : 400, contentH);

    int y = 0;
    for (const auto& rec : recs) {
        auto row = std::make_unique<SuggestionRow>();
        row->setRecommendation(rec);
        if (stateOf) row->setIssueState(stateOf(rec.id));
        row->setOnIssueStateChanged([this, rec_id = rec.id](issue_state::State state) {
            if (on_state_changed_) on_state_changed_(rec_id, state);
        });
        row->setOnAutomateClicked([this](const Recommendation& r) {
            return on_automate_suggestion_ ? on_automate_suggestion_(r) : false;
        });
        row->setOnRowClicked([this, rec]() {
            if (on_row_clicked_) on_row_clicked_(rec);
        });
        row->setBounds(0, y, listContent_.getWidth(), SuggestionRow::kRowHeight);
        listContent_.addAndMakeVisible(row.get());
        rows_.push_back(std::move(row));
        y += SuggestionRow::kRowHeight;
    }
}

void SuggestionFeedPanel::setData(const std::vector<Recommendation>& recs, StateLookup stateOf)
{
    loading_ = false;
    emptyText_ = "No recommendations";
    rebuildRows(recs, std::move(stateOf));
    repaint();
}

void SuggestionFeedPanel::clearData()
{
    loading_ = false;
    emptyText_ = "No analysis loaded";
    rebuildRows({});
    repaint();
}

void SuggestionFeedPanel::setLoading(bool loading)
{
    loading_ = loading;
    if (loading) rebuildRows({});
    repaint();
}

void SuggestionFeedPanel::resized()
{
    auto b = getLocalBounds();

    // Header strip
    const int headerH = 22;
    b.removeFromTop(headerH);

    viewport_.setBounds(b);
    if (!rows_.empty()) {
        const int w = viewport_.getWidth();
        listContent_.setSize(w, static_cast<int>(rows_.size()) * SuggestionRow::kRowHeight);
        for (int i = 0; i < (int)rows_.size(); ++i)
            rows_[i]->setBounds(0, i * SuggestionRow::kRowHeight, w, SuggestionRow::kRowHeight);
    }
}

void SuggestionFeedPanel::paint(juce::Graphics& g) // Note: paint not resized calls this
{
    // Header
    auto header = getLocalBounds().removeFromTop(22);
    g.setColour(PluginLookAndFeel::bgPanel);
    g.fillRect(header);
    g.setColour(PluginLookAndFeel::accentTeal);
    g.setFont(khensu::ui::Palette::uiFont(khensu::type::caption, juce::Font::bold));
    g.drawText("SUGGESTIONS  (" + juce::String(rows_.size()) + ")", header.reduced(8, 0),
               juce::Justification::centredLeft);

    if (loading_) {
        g.setColour(PluginLookAndFeel::bgDark);
        g.fillRect(getLocalBounds().withTrimmedTop(22));
        g.setColour(PluginLookAndFeel::textMuted);
        g.setFont(khensu::ui::Palette::uiFont(khensu::type::secondary, juce::Font::plain));
        g.drawText("Analyzing...", getLocalBounds().withTrimmedTop(22), juce::Justification::centred);
        return;
    }

    if (rows_.empty()) {
        g.setColour(PluginLookAndFeel::bgDark);
        g.fillRect(getLocalBounds().withTrimmedTop(22));
        g.setColour(PluginLookAndFeel::textMuted);
        g.setFont(khensu::ui::Palette::uiFont(khensu::type::secondary, juce::Font::plain));
        g.drawText(emptyText_, getLocalBounds().withTrimmedTop(22), juce::Justification::centred);
    }
}

} // namespace khensu
