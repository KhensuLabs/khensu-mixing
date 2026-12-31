// plugin-copilot/Source/ui/PluginKnob.h
// The plugin's knob: the shared ui::KhensuKnob with two host-friendly changes.
//
// LOW-15: shared KhensuKnob groups a scroll-wheel burst into one host gesture.
//
// LOW-14: a mouse click does not take keyboard focus, so arrow keys pressed
// after touching a knob still reach the DAW (nudge, selection). Keyboard
// users still reach every knob with Tab, and Enter / double-click still open
// the typed-value editor.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include <khensu/ui/KhensuKnob.h>

namespace khensu {

class PluginKnob final : public ui::KhensuKnob {
  public:
    explicit PluginKnob(const juce::String& label = {}, Style style = Style::Rotary) : ui::KhensuKnob(label, style)
    {
        setMouseClickGrabsKeyboardFocus(false);
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginKnob)
};

} // namespace khensu
