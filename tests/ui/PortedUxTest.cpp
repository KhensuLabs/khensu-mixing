// tests/ui/PortedUxTest.cpp
// The pure logic behind the ported UX fixes: modal key isolation, the typed
// delete-everything confirmation, the transport keys, the timeline's genre
// corridor, the error banner's hold, the readable guardrail measurements,
// the Delta button's words, Cancel stems on the intake HUD and the saved
// window bounds.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "ui/shared/AbControlStrip.h"
#include "ui/shared/ChainReasoningView.h"
#include "ui/shared/ErrorBannerTiming.h"
#include "ui/shared/GuardrailText.h"
#include "ui/shared/IntakeProgressHud.h"
#include "ui/shared/LoudnessCorridor.h"
#include "ui/shared/ModalCardHost.h"
#include "ui/shared/TransportKeys.h"
#include "ui/shared/WindowBounds.h"

using namespace khensu;
using Catch::Matchers::WithinAbs;

namespace {
class TestDialog final : public ModalCardHost {
  public:
    TestDialog() { grabModalFocus(); }
    int dismissed = 0;

  protected:
    juce::Rectangle<int> cardBounds() const override { return getLocalBounds().reduced(40); }
    void dismiss() override { ++dismissed; }
};
} // namespace

TEST_CASE("A dialog keeps unhandled keys from the app shortcuts, but not Tab", "[ui][modal][keys]")
{
    CHECK(ModalCardHost::swallowsUnhandledKey(juce::KeyPress('b')));
    CHECK(ModalCardHost::swallowsUnhandledKey(juce::KeyPress(juce::KeyPress::spaceKey)));
    CHECK(ModalCardHost::swallowsUnhandledKey(juce::KeyPress('k', juce::ModifierKeys::commandModifier, 0)));
    CHECK_FALSE(ModalCardHost::swallowsUnhandledKey(juce::KeyPress(juce::KeyPress::tabKey)));
    CHECK_FALSE(
        ModalCardHost::swallowsUnhandledKey(juce::KeyPress(juce::KeyPress::tabKey, juce::ModifierKeys::shiftModifier, 0)));
}

TEST_CASE("anyModalShowing follows a dialog on screen", "[ui][modal][keys]")
{
    juce::Component window;
    window.setBounds(0, 0, 800, 600);
    window.addToDesktop(0);
    window.setVisible(true);
    CHECK_FALSE(ModalCardHost::anyModalShowing());
    {
        TestDialog dialog;
        CHECK_FALSE(ModalCardHost::anyModalShowing()); // not on screen yet
        window.addAndMakeVisible(dialog);
        dialog.setBounds(window.getLocalBounds());
        CHECK(ModalCardHost::anyModalShowing());
        CHECK(dialog.keyPressed(juce::KeyPress('n'))); // stops at the dialog
        CHECK(dialog.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
        CHECK(dialog.dismissed == 1);
        dialog.setVisible(false);
        CHECK_FALSE(ModalCardHost::anyModalShowing());
        window.removeChildComponent(&dialog);
    }
    CHECK_FALSE(ModalCardHost::anyModalShowing()); // destroyed dialogs leave the registry
    window.removeFromDesktop();
}

TEST_CASE("Delete everything runs only on the exact typed word", "[ui][palette][erase]")
{
    CHECK(CommandPaletteController::deleteAllConfirmed("DELETE"));
    CHECK(CommandPaletteController::deleteAllConfirmed("  DELETE "));
    CHECK_FALSE(CommandPaletteController::deleteAllConfirmed("delete"));
    CHECK_FALSE(CommandPaletteController::deleteAllConfirmed(""));
    CHECK_FALSE(CommandPaletteController::deleteAllConfirmed("DELETE ALL"));
}

TEST_CASE("Transport keys map to core verbs outside text entry", "[ui][transport][keys]")
{
    using V = transport_keys::Verb;
    CHECK(transport_keys::verbFor(juce::KeyPress(juce::KeyPress::leftKey), false) == V::SeekBack);
    CHECK(transport_keys::verbFor(juce::KeyPress(juce::KeyPress::rightKey), false) == V::SeekForward);
    CHECK(transport_keys::verbFor(juce::KeyPress(juce::KeyPress::homeKey), false) == V::GoToStart);
    CHECK(transport_keys::verbFor(juce::KeyPress('L'), false) == V::ToggleLoop);
    CHECK_FALSE(transport_keys::verbFor(juce::KeyPress('L'), true).has_value()); // typing
    CHECK_FALSE(
        transport_keys::verbFor(juce::KeyPress(juce::KeyPress::leftKey, juce::ModifierKeys::shiftModifier, 0), false)
            .has_value());
    CHECK_FALSE(transport_keys::verbFor(juce::KeyPress('X'), false).has_value());

    CHECK_THAT(transport_keys::seekTarget(3.0, -5.0, 200.0), WithinAbs(0.0, 1e-9));
    CHECK_THAT(transport_keys::seekTarget(198.0, 5.0, 200.0), WithinAbs(200.0, 1e-9));
    CHECK_THAT(transport_keys::seekTarget(10.0, 5.0, 0.0), WithinAbs(15.0, 1e-9)); // unknown length
    CHECK_THAT(transport_keys::startTarget(true, 42.5), WithinAbs(42.5, 1e-9));
    CHECK_THAT(transport_keys::startTarget(false, 42.5), WithinAbs(0.0, 1e-9));
}

TEST_CASE("The timeline corridor follows the genre's loudness window", "[ui][timeline][genre]")
{
    const auto generic = loudness_corridor::forGenre(std::nullopt);
    CHECK_FALSE(generic.fromGenre);
    CHECK_THAT(generic.low, WithinAbs(-16.0, 1e-6));
    CHECK_THAT(generic.high, WithinAbs(-11.0, 1e-6));
    CHECK(loudness_corridor::label(generic) == "-16 .. -11 LUFS");

    GenreEntry trap;
    trap.lufs_range_min = -10.0f;
    trap.lufs_range_max = -6.5f;
    trap.lufs_target = -8.0f;
    const auto c = loudness_corridor::forGenre(trap);
    CHECK(c.fromGenre);
    CHECK_THAT(c.low, WithinAbs(-10.0, 1e-6));
    CHECK_THAT(c.high, WithinAbs(-6.5, 1e-6));
    CHECK_THAT(c.reference, WithinAbs(-8.0, 1e-6));
    CHECK(loudness_corridor::label(c) == "-10 .. -6.5 LUFS");

    GenreEntry swapped;
    swapped.lufs_range_min = -9.0f;
    swapped.lufs_range_max = -14.0f;
    swapped.lufs_target = -20.0f; // outside: kept inside the window
    const auto s = loudness_corridor::forGenre(swapped);
    CHECK_THAT(s.low, WithinAbs(-14.0, 1e-6));
    CHECK_THAT(s.high, WithinAbs(-9.0, 1e-6));
    CHECK_THAT(s.reference, WithinAbs(-14.0, 1e-6));

    GenreEntry empty;
    empty.lufs_range_min = empty.lufs_range_max = -12.0f;
    CHECK_FALSE(loudness_corridor::forGenre(empty).fromGenre);
}

TEST_CASE("The error banner holds longer for longer text and never while hovered", "[ui][banner]")
{
    CHECK(error_banner::holdMs(0) == error_banner::kBaseHoldMs);
    CHECK(error_banner::holdMs(-5) == error_banner::kBaseHoldMs);
    CHECK(error_banner::holdMs(100) > error_banner::holdMs(10));
    CHECK(error_banner::holdMs(100000) == error_banner::kMaxHoldMs);
    CHECK_FALSE(error_banner::shouldHide(5000, 10, false));
    CHECK(error_banner::shouldHide(error_banner::holdMs(10) + 1, 10, false));
    CHECK_FALSE(error_banner::shouldHide(60000, 10, true)); // being read
}

TEST_CASE("Guardrail measurements read as lines, not JSON", "[ui][guardrail]")
{
    auto* before = new juce::DynamicObject();
    before->setProperty("true_peak_dbtp", -0.25);
    auto* root = new juce::DynamicObject();
    root->setProperty("clip_samples", 12.0);
    root->setProperty("blocks", juce::Array<juce::var>{juce::var("true peak over ceiling"), juce::var("clipping")});
    root->setProperty("before", juce::var(before));
    root->setProperty("ok", false);
    const auto text = guardrail_text::readableMeasurements(juce::var(root));
    CHECK(text.contains("clip samples: 12"));
    CHECK(text.contains("blocks: true peak over ceiling, clipping"));
    CHECK(text.contains("before:"));
    CHECK(text.contains("true peak dbtp: -0.25"));
    CHECK(text.contains("ok: no"));
    CHECK_FALSE(text.contains("{"));
    CHECK(guardrail_text::readableMeasurements(juce::var()).isEmpty());
}

TEST_CASE("The service's alternatives become bullets", "[ui][reasoning]")
{
    CHECK(ChainReasoningView::alternativesText({}).isEmpty());
    const auto text = ChainReasoningView::alternativesText(juce::StringArray{"Use a clipper", " ", "Lower the bus"});
    CHECK(text.contains("Use a clipper"));
    CHECK(text.contains("Lower the bus"));
    CHECK(juce::StringArray::fromLines(text).size() == 3); // two bullets, one blank line between
}

TEST_CASE("The Delta button says what it is doing", "[ui][ab][delta]")
{
    using S = ab_text::DeltaState;
    CHECK(ab_text::deltaLine(S::Idle).isEmpty());
    CHECK(ab_text::deltaLine(S::Rendering).isNotEmpty());
    CHECK(ab_text::deltaTooltip(S::Playing).contains("click to stop"));
    CHECK(ab_text::deltaTooltip(S::Idle) != ab_text::deltaTooltip(S::Rendering));
}

TEST_CASE("The intake HUD offers Cancel stems only while stems separate", "[ui][hud][stems]")
{
    IntakeProgressHud hud;
    hud.setSize(900, IntakeProgressHud::kHeight);
    int cancelled = 0;
    hud.onCancelStems = [&cancelled] { ++cancelled; };
    hud.updateStage("fast", 1, 6);
    CHECK_FALSE(hud.offersCancelStems());
    hud.updateStage("stems:running:0.2", 6, 6);
    CHECK(hud.offersCancelStems());
    hud.updateStage("stems:cancelled:0", 6, 6);
    CHECK_FALSE(hud.offersCancelStems());
    hud.updateStage("stems:running:0.1", 6, 6);
    CHECK(hud.offersCancelStems());
    hud.reset();
    CHECK_FALSE(hud.offersCancelStems());
}

TEST_CASE("Saved window bounds parse and land on a display", "[ui][window]")
{
    const auto plain = window_bounds::parse("100 80 1440 900");
    REQUIRE(plain.has_value());
    CHECK_FALSE(plain->fullScreen);
    CHECK(plain->bounds == juce::Rectangle<int>(100, 80, 1440, 900));
    const auto maxed = window_bounds::parse("fs -1800 40 1600 1000");
    REQUIRE(maxed.has_value());
    CHECK(maxed->fullScreen);
    CHECK(window_bounds::format(*maxed) == "fs -1800 40 1600 1000");
    CHECK_FALSE(window_bounds::parse("").has_value());
    CHECK_FALSE(window_bounds::parse("1 2 3").has_value());
    CHECK_FALSE(window_bounds::parse("1 2 x 4").has_value());
    CHECK_FALSE(window_bounds::parse("1 2 - 4").has_value());
    CHECK_FALSE(window_bounds::parse("0 0 0 900").has_value());

    const std::vector<juce::Rectangle<int>> one{{0, 0, 1920, 1040}};
    // Inside: kept.
    CHECK(window_bounds::clampToDisplays({100, 80, 1440, 900}, one, 1024, 640) ==
          juce::Rectangle<int>(100, 80, 1440, 900));
    // Saved on a monitor that is gone: moved onto the primary.
    const auto moved = window_bounds::clampToDisplays({-1800, 40, 1600, 1000}, one, 1024, 640);
    REQUIRE(moved.has_value());
    CHECK(one.front().contains(*moved));
    CHECK(moved->getWidth() == 1600);
    // Larger than the screen: shrunk to it, below the title allowance.
    const auto shrunk = window_bounds::clampToDisplays({0, 0, 3000, 2000}, one, 1024, 640, 32);
    REQUIRE(shrunk.has_value());
    CHECK(shrunk->getWidth() == 1920);
    CHECK(shrunk->getY() >= 32);
    CHECK(shrunk->getBottom() <= 1040);
    // Two displays: the one it overlaps most.
    const std::vector<juce::Rectangle<int>> two{{0, 0, 1920, 1040}, {1920, 0, 2560, 1400}};
    const auto second = window_bounds::clampToDisplays({2200, 100, 1440, 900}, two, 1024, 640);
    REQUIRE(second.has_value());
    CHECK(two[1].contains(*second));
    CHECK_FALSE(window_bounds::clampToDisplays({0, 0, 100, 100}, {}, 1024, 640).has_value());
}
