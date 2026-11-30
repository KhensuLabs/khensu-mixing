// plugin-copilot/Source/ui/PluginKnob.h
// The plugin's knob: the shared ui::KhensuKnob with two host-friendly changes.
//
// LOW-15: a scroll-wheel burst is ONE host gesture. KhensuKnob opens and
// closes a gesture per wheel notch, so a two-second scroll left dozens of host
// undo entries (Cubase, Reaper) and automation-write boundaries. Here the
// first notch begins the gesture and it ends kWheelIdleMs after the last one
// (or at once when a click, the knob going away, or endWheelGesture() comes
// first).
//
// LOW-14: a mouse click does not take keyboard focus, so arrow keys pressed
// after touching a knob still reach the DAW (nudge, selection). Keyboard
// users still reach every knob with Tab, and Enter / double-click still open
// the typed-value editor.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include <khensu/ui/KhensuKnob.h>
#include <cmath>
#include <memory>

namespace khensu {

class PluginKnob final : public ui::KhensuKnob, private juce::Timer {
  public:
    /// How long after the last wheel notch the gesture ends.
    static constexpr int kWheelIdleMs = 300;

    explicit PluginKnob(const juce::String& label = {}, Style style = Style::Rotary) : ui::KhensuKnob(label, style)
    {
        setMouseClickGrabsKeyboardFocus(false);
    }

    ~PluginKnob() override
    {
        stopTimer();
        wheelGesture_.reset();
    }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        if (!isEnabled() || !isScrollWheelEnabled()) {
            ui::KhensuKnob::mouseWheelMove(e, wheel);
            return;
        }
        // The same step as KhensuKnob (UX2-6a): 4 % a notch, Shift 0.5 %.
        const float delta = std::abs(wheel.deltaX) > std::abs(wheel.deltaY) ? -wheel.deltaX : wheel.deltaY;
        if (std::abs(delta) < 1.0e-4f) return;
        const double step =
            (wheel.isReversed ? -1.0 : 1.0) * (delta > 0.0f ? 1.0 : -1.0) * (e.mods.isShiftDown() ? 0.005 : 0.04);
        applyWheelStep(step);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        endWheelGesture(); // a drag is a gesture of its own
        ui::KhensuKnob::mouseDown(e);
    }

    /// One wheel notch of `proportionStep` (of the range), inside the burst's
    /// gesture. Public for tests.
    void applyWheelStep(double proportionStep)
    {
        if (wheelGesture_ == nullptr) wheelGesture_ = std::make_unique<juce::Slider::ScopedDragNotification>(*this);
        const double proportion = juce::jlimit(0.0, 1.0, valueToProportionOfLength(getValue()) + proportionStep);
        setValue(proportionOfLengthToValue(proportion), juce::sendNotificationSync);
        startTimer(kWheelIdleMs); // restarts the idle countdown
    }

    /// Ends a wheel burst's gesture now (no-op when none is open).
    void endWheelGesture()
    {
        stopTimer();
        wheelGesture_.reset();
    }

    bool isWheelGestureOpen() const noexcept { return wheelGesture_ != nullptr; }

  private:
    void timerCallback() override { endWheelGesture(); }

    std::unique_ptr<juce::Slider::ScopedDragNotification> wheelGesture_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginKnob)
};

} // namespace khensu
