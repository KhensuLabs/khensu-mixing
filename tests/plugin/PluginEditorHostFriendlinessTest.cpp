// tests/plugin/PluginEditorHostFriendlinessTest.cpp
// Opus release-readiness audit, the Copilot editor's host-facing fixes:
//   MED-12  the palette is one process-wide choice every open instance saves
//   MED-13  Ctrl+Z / Ctrl+Y reach the host when the plugin has nothing to undo
//   MED-14  panel polls idle while hidden behind another section or sub-tab
//   LOW-07  an editor closed mid-drag ends the host gesture it opened
//   LOW-12  full-bleed panels are opaque; the meter strip's glass is cached
//   LOW-14  clicking a control does not take the host's arrow keys
//   LOW-15  a scroll-wheel burst is one host gesture
//   LOW-16  the Compact view has no resizer
//   LOW-17  the issue-state marker works from the keyboard; zero-length envelope
//   LOW-23  "View full reasoning on Desktop" says when the desktop is not running
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/PluginEditor.h"
#include "../../plugin-copilot/Source/PluginProcessor.h"
#include "../../plugin-copilot/Source/ui/ClickFocusPolicy.h"
#include "../../plugin-copilot/Source/ui/DspControlGridPanel.h"
#include "../../plugin-copilot/Source/ui/GestureGuard.h"
#include "../../plugin-copilot/Source/ui/PluginKnob.h"
#include "../../plugin-copilot/Source/ui/PluginLookAndFeel.h"
#include "../../plugin-copilot/Source/ui/SuggestionFeedLogic.h"
#include "../../plugin-copilot/Source/ui/SuggestionFeedPanel.h"
#include "../../plugin-copilot/Source/ui/TimerGate.h"

#include <khensu/mixerchain/RecommendationDspMapper.h>

#include <functional>
#include <memory>

using khensu::KhensuCopilotEditor;
using khensu::KhensuCopilotProcessor;
using khensu::PluginLookAndFeel;
using P = khensu::KhensuCopilotProcessor::ParamIDs;

namespace {
struct Fixture {
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    juce::File presetDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getNonexistentChildFile("khensu-host-friendly-presets", "");
    Fixture()
    {
        proc.setPlayConfigDetails(2, 2, 48000.0, 512);
        proc.setUserPresetDirectoryForTesting(presetDir);
        proc.setLegacyUserPresetDirectoryForTesting(presetDir.getChildFile("legacy"));
    }
    ~Fixture()
    {
        // The palette is process-wide: leave Dark for the next test.
        PluginLookAndFeel::setPalette(PluginLookAndFeel::Palette::Dark);
        presetDir.deleteRecursively();
    }
};

/// Counts the host gestures one parameter sees.
struct GestureCounter final : juce::AudioProcessorParameter::Listener {
    explicit GestureCounter(juce::AudioProcessorParameter& p) : param(p) { param.addListener(this); }
    ~GestureCounter() override { param.removeListener(this); }
    void parameterValueChanged(int, float) override {}
    void parameterGestureChanged(int, bool starting) override { ++(starting ? begins : ends); }
    juce::AudioProcessorParameter& param;
    int begins = 0, ends = 0;
};

juce::AudioProcessorParameter& param(KhensuCopilotProcessor& proc, const char* id)
{
    auto* p = proc.getAPVTS().getParameter(id);
    REQUIRE(p != nullptr);
    return *p;
}

void gesture(KhensuCopilotProcessor& proc, const char* id, float plainValue)
{
    auto* p = proc.getAPVTS().getParameter(id);
    p->beginChangeGesture();
    p->setValueNotifyingHost(p->convertTo0to1(plainValue));
    p->endChangeGesture();
}

juce::MouseEvent mouseAt(juce::Component& c, juce::ModifierKeys mods, int clicks)
{
    const auto pos = c.getLocalBounds().getCentre().toFloat();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), pos, mods, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                            &c, &c, juce::Time::getCurrentTime(), pos, juce::Time::getCurrentTime(), clicks, false);
}

void pump(int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }
} // namespace

// ---- MED-12 ------------------------------------------------------------------

TEST_CASE("The palette is one process-wide choice that every open instance saves (MED-12)", "[plugin][med12]")
{
    using Pal = PluginLookAndFeel::Palette;
    Fixture f;
    KhensuCopilotProcessor other;
    other.setPlayConfigDetails(2, 2, 48000.0, 512);
    other.setUiPalette(0); // saved Dark

    {
        auto a = std::make_unique<KhensuCopilotEditor>(f.proc);
        a->setHighContrast(true);
        REQUIRE(PluginLookAndFeel::currentPalette() == Pal::HighContrast);

        // B (saved Dark) opens beside A: it joins High contrast instead of
        // flipping A's window to Dark, and B's instance now saves it.
        auto b = std::make_unique<KhensuCopilotEditor>(other);
        CHECK(PluginLookAndFeel::currentPalette() == Pal::HighContrast);
        CHECK(a->isHighContrast());
        CHECK(f.proc.getUiPalette() == 1);
        CHECK(other.getUiPalette() == 1);
        CHECK(PluginLookAndFeel::textPrimary == PluginLookAndFeel::tokensFor(Pal::HighContrast)[3]);

        // Switching from B reaches A's window AND A's saved state.
        b->setHighContrast(false);
        CHECK(PluginLookAndFeel::currentPalette() == Pal::Dark);
        CHECK_FALSE(a->isHighContrast());
        CHECK(f.proc.getUiPalette() == 0);
        CHECK(other.getUiPalette() == 0);
    }

    // With no editor open, the first one restores its own saved choice.
    other.setUiPalette(1);
    {
        KhensuCopilotEditor first(other);
        CHECK(PluginLookAndFeel::currentPalette() == Pal::HighContrast);
    }
    CHECK(PluginLookAndFeel::paletteForNewEditor(Pal::Dark, false) == Pal::Dark);
    CHECK(PluginLookAndFeel::paletteForNewEditor(Pal::Dark, true) == PluginLookAndFeel::currentPalette());
}

// ---- MED-13 ------------------------------------------------------------------

TEST_CASE("Ctrl+Z / Ctrl+Y go to the host when the plugin has nothing to undo (MED-13)", "[plugin][med13]")
{
    Fixture f;
    KhensuCopilotEditor ed(f.proc);
    f.proc.undoHistory().clear();
    const auto cmd = juce::ModifierKeys::commandModifier;
    const auto shift = juce::ModifierKeys::shiftModifier;

    CHECK_FALSE(ed.keyPressed(juce::KeyPress('Z', cmd, 0)));
    CHECK_FALSE(ed.keyPressed(juce::KeyPress('Z', cmd | shift, 0)));
    CHECK_FALSE(ed.keyPressed(juce::KeyPress('Y', cmd, 0)));

    gesture(f.proc, P::compThreshDb, -24.0f);
    REQUIRE(f.proc.undoHistory().canUndo());
    CHECK(ed.keyPressed(juce::KeyPress('Z', cmd, 0)));       // the plugin's step
    CHECK_FALSE(ed.keyPressed(juce::KeyPress('Z', cmd, 0))); // nothing left: the host's
    CHECK(ed.keyPressed(juce::KeyPress('Y', cmd, 0)));
    CHECK_FALSE(ed.keyPressed(juce::KeyPress('Y', cmd, 0)));
}

// ---- MED-14 ------------------------------------------------------------------

TEST_CASE("Panel polls idle while another section hides them (MED-14)", "[plugin][med14]")
{
    using khensu::timer_gate::intervalForHz;
    using khensu::timer_gate::kHiddenIntervalMs;
    Fixture f;
    KhensuCopilotEditor ed(f.proc);
    auto& grid = ed.dspGridPanelForTesting();
    auto& eq = ed.eqCurvePanelForTesting();

    // The Chain view's own flag stays set while the Issues section hides its
    // page - its old visibilityChanged() gate kept it at 30 Hz.
    REQUIRE(ed.selectTabByShortcut(0));
    REQUIRE(grid.isVisible());
    CHECK(grid.timerIntervalForTest() == intervalForHz(khensu::DspControlGridPanel::kShownHz));
    grid.tickForTest();
    CHECK(grid.timerIntervalForTest() == kHiddenIntervalMs);

    // On screen, the DSP section brings the full rate back on the next tick.
    ed.setVisible(true);
    ed.addToDesktop(0);
    if (ed.isShowing()) {
        REQUIRE(ed.selectTabByShortcut(1));
        grid.tickForTest();
        CHECK(grid.timerIntervalForTest() == intervalForHz(khensu::DspControlGridPanel::kShownHz));
        REQUIRE(ed.selectTabByShortcut(0));
        grid.tickForTest();
        CHECK(grid.timerIntervalForTest() == kHiddenIntervalMs);
    }
    ed.removeFromDesktop();

    // The EQ curve (the DSP section's second view): with its own flag set
    // but the editor off screen, it idles too.
    eq.setVisible(true);
    eq.tickForTest();
    CHECK(eq.timerIntervalForTest() == kHiddenIntervalMs);
}

TEST_CASE("runWhileShowing idles a timer while a parent is hidden (MED-14)", "[plugin][med14]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    struct Poll final : juce::Component, juce::Timer {
        void timerCallback() override {}
    };
    juce::Component parent;
    Poll child;
    parent.addAndMakeVisible(child);
    child.startTimerHz(30);
    CHECK_FALSE(khensu::timer_gate::runWhileShowing(child, child, 30)); // never on a desktop here
    CHECK(child.getTimerInterval() == khensu::timer_gate::kHiddenIntervalMs);
    child.stopTimer();
}

// ---- LOW-07 ------------------------------------------------------------------

TEST_CASE("An editor closed mid-drag ends the host gestures it opened (LOW-07)", "[plugin][low07]")
{
    Fixture f;
    const auto& band = khensu::mixerchain::kEqBandParamIds[0];
    GestureCounter freq(param(f.proc, band.freq)), gain(param(f.proc, band.gain)), q(param(f.proc, band.q));
    GestureCounter blend(param(f.proc, P::abBlend));
    {
        KhensuCopilotEditor ed(f.proc);
        ed.eqCurvePanelForTesting().simulateBandDragStartForTest(0);
        CHECK(ed.eqCurvePanelForTesting().draggingBandForTest() == 0);
        CHECK(freq.begins == 1);
        CHECK(freq.ends == 0);
        // The host closes the window here.
    }
    CHECK(freq.ends == freq.begins);
    CHECK(gain.ends == gain.begins);
    CHECK(q.ends == q.begins);
    CHECK(blend.ends == blend.begins);

    // The undo history is not stuck inside the abandoned gesture: the next
    // knob gesture is a step of its own (with the drag left open, every
    // later gesture nested inside it and none was ever recorded).
    const auto stepsBefore = f.proc.undoHistory().undoNames().size();
    gesture(f.proc, P::compThreshDb, -30.0f);
    CHECK(f.proc.undoHistory().canUndo());
    CHECK(f.proc.undoHistory().undoNames().size() == stepsBefore + 1);
}

TEST_CASE("A knob drag open when the Chain view goes away ends its gesture (LOW-07)", "[plugin][low07]")
{
    Fixture f;
    GestureCounter count(param(f.proc, P::compRatio));
    {
        khensu::DspControlGridPanel grid(f.proc);
        grid.setSize(900, 400);
        auto* knob = grid.knobForTest(P::compRatio);
        REQUIRE(knob != nullptr);
        knob->mouseDown(mouseAt(*knob, juce::ModifierKeys::leftButtonModifier, 1));
        CHECK(count.begins == 1);
        CHECK(grid.anyGestureOpenForTest());
    }
    CHECK(count.ends == 1);
}

// ---- LOW-12 ------------------------------------------------------------------

TEST_CASE("Full-bleed panels are opaque and the meter glass is drawn once (LOW-12)", "[plugin][low12]")
{
    Fixture f;
    KhensuCopilotEditor ed(f.proc);
    CHECK(ed.dspGridPanelForTesting().isOpaque());

    auto& meters = ed.meterSectionForTesting();
    REQUIRE_FALSE(meters.getLocalBounds().isEmpty());
    const int before = meters.backgroundRedrawsForTest();
    (void)meters.createComponentSnapshot(meters.getLocalBounds());
    (void)meters.createComponentSnapshot(meters.getLocalBounds());
    CHECK(meters.backgroundRedrawsForTest() == before + 1); // cached on the second paint
    meters.setSize(meters.getWidth() - 10, meters.getHeight());
    (void)meters.createComponentSnapshot(meters.getLocalBounds());
    CHECK(meters.backgroundRedrawsForTest() == before + 2); // a new size redraws it
}

// ---- LOW-14 / LOW-15 ---------------------------------------------------------

TEST_CASE("Clicking a control leaves the arrow keys with the host (LOW-14)", "[plugin][low14]")
{
    Fixture f;
    KhensuCopilotEditor ed(f.proc);
    int controls = 0, grabbing = 0;
    std::function<void(juce::Component&)> walk = [&](juce::Component& c) {
        if (khensu::click_focus::isArrowKeyControl(c)) {
            ++controls;
            if (c.getMouseClickGrabsKeyboardFocus()) ++grabbing;
        }
        for (auto* child : c.getChildren())
            walk(*child);
    };
    walk(ed);
    CHECK(controls > 20);
    CHECK(grabbing == 0);

    // Keyboard users still Tab to the knobs.
    auto* knob = ed.dspGridPanelForTesting().knobForTest(P::eqFreq);
    REQUIRE(knob != nullptr);
    CHECK(knob->getWantsKeyboardFocus());
}

TEST_CASE("A scroll-wheel burst on a knob is one host gesture (LOW-15)", "[plugin][low15]")
{
    Fixture f;
    khensu::DspControlGridPanel grid(f.proc);
    grid.setSize(900, 400);
    auto* knob = dynamic_cast<khensu::PluginKnob*>(grid.knobForTest(P::compThreshDb));
    REQUIRE(knob != nullptr);
    GestureCounter count(param(f.proc, P::compThreshDb));
    f.proc.undoHistory().clear();
    const float before = f.proc.getParamPlain(P::compThreshDb);

    juce::MouseWheelDetails wheel{};
    wheel.deltaY = 0.1f;
    for (int i = 0; i < 10; ++i)
        knob->mouseWheelMove(mouseAt(*knob, {}, 0), wheel);
    CHECK(count.begins == 1);
    CHECK(count.ends == 0);
    CHECK(knob->isWheelGestureOpen());
    CHECK(f.proc.getParamPlain(P::compThreshDb) > before);

    // The idle timeout closes it.
    for (int i = 0; i < 60 && knob->isWheelGestureOpen(); ++i)
        pump(20);
    CHECK_FALSE(knob->isWheelGestureOpen());
    CHECK(count.ends == 1);
    CHECK(f.proc.undoHistory().undoNames().size() == 1); // one undo step for the burst

    // A click during a burst closes the burst first.
    knob->applyWheelStep(0.04);
    knob->mouseDown(mouseAt(*knob, juce::ModifierKeys::leftButtonModifier, 1));
    CHECK_FALSE(knob->isWheelGestureOpen());
    CHECK(count.begins == 3);
    CHECK(count.ends == 2);
    knob->mouseUp(mouseAt(*knob, {}, 1));
    CHECK(count.ends == 3);
}

// ---- LOW-16 ------------------------------------------------------------------

TEST_CASE("The fixed-size Compact view has no resizer (LOW-16)", "[plugin][low16]")
{
    Fixture f;
    KhensuCopilotEditor ed(f.proc);
    const auto hasCorner = [&ed] {
        for (auto* child : ed.getChildren())
            if (dynamic_cast<juce::ResizableCornerComponent*>(child) != nullptr) return true;
        return false;
    };
    ed.setView(true, KhensuCopilotProcessor::ViewSize::Medium);
    CHECK_FALSE(ed.isResizable());
    CHECK_FALSE(hasCorner());
    ed.setView(false, KhensuCopilotProcessor::ViewSize::Medium);
    CHECK(ed.isResizable());
    CHECK(hasCorner());
}

// ---- LOW-17 ------------------------------------------------------------------

TEST_CASE("The issue-state marker works from the keyboard and is named (LOW-17)", "[plugin][low17]")
{
    using State = khensu::issue_state::State;
    juce::ScopedJuceInitialiser_GUI juceInit;
    khensu::SuggestionRow row;
    khensu::Recommendation rec;
    rec.id = "rec-1";
    rec.what = "Harsh upper mids";
    rec.suggested_action = "Cut 3 kHz";
    row.setRecommendation(rec);
    row.setSize(520, khensu::SuggestionRow::kRowHeight);
    std::vector<State> changes;
    row.setOnIssueStateChanged([&changes](State s) { changes.push_back(s); });

    auto& marker = row.stateMarker();
    CHECK(marker.getWantsKeyboardFocus());
    CHECK_FALSE(marker.getBounds().isEmpty());
    CHECK(marker.getTitle() == khensu::IssueStateMarker::titleFor(State::Open));
    CHECK(marker.getTitle().containsIgnoreCase("mark this finding done"));

    CHECK(static_cast<juce::Component&>(marker).keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    pump(30);
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == State::Done);
    CHECK(row.getIssueState() == State::Done);
    CHECK(marker.getTitle().containsIgnoreCase("reopen"));

    // A finding dismissed on the desktop reopens the same way.
    row.setIssueState(State::Dismissed);
    CHECK(marker.getTitle() == khensu::IssueStateMarker::titleFor(State::Dismissed));
    CHECK(static_cast<juce::Component&>(marker).keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    pump(30);
    REQUIRE(changes.size() == 2);
    CHECK(changes[1] == State::Open);
}

TEST_CASE("A zero-length time range still gives a forward envelope (LOW-17)", "[plugin][low17]")
{
    khensu::Recommendation rec;
    rec.suggested_parameters = {{"eq_gain_db", -3.0f}};
    rec.time_range = khensu::TimeRange{};
    rec.time_range->start_sec = 10.0f;
    rec.time_range->end_sec = 10.0f;
    const auto env = khensu::plugin_ui::buildEnvelope(rec);
    juce::StringArray lines;
    lines.addLines(env.text);
    float last = -1.0f;
    int points = 0;
    for (const auto& line : lines) {
        if (line.startsWith("//") || line.trim().isEmpty()) continue;
        const float t = line.upToFirstOccurrenceOf("\t", false, false).getFloatValue();
        CHECK(t > last);
        last = t;
        ++points;
    }
    CHECK(points == 5);
}

// ---- LOW-23 ------------------------------------------------------------------

TEST_CASE("View full reasoning on Desktop says when the desktop is not running (LOW-23)", "[plugin][low23]")
{
    Fixture f;
    KhensuCopilotEditor ed(f.proc);
    const auto idle = ed.desktopLinkTextForTesting();
    CHECK(idle.startsWith("View full reasoning"));
    ed.showDesktopLinkResultForTesting(false);
    CHECK(ed.desktopLinkTextForTesting().contains("not running"));
    ed.showDesktopLinkResultForTesting(true);
    CHECK(ed.desktopLinkTextForTesting().startsWith("Sent"));
}
