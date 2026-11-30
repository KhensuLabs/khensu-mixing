// plugin-copilot/Source/ui/ClickFocusPolicy.h
// LOW-14: inside a DAW, the plugin window keeps keyboard focus after a click,
// and a focused slider, combo box or segment consumes the arrow keys the
// user meant for the host (nudge, track selection). Clicking those controls
// therefore does not take keyboard focus; keys pressed afterwards reach the
// editor, which hands every key it does not use back to the host. Keyboard
// users still reach each control with Tab. Text editors (the chat input, a
// knob's typed-value field) keep taking focus on click: typing is the point.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>

namespace khensu::click_focus {

/// True for the controls that would swallow arrow keys after a click.
inline bool isArrowKeyControl(const juce::Component& c)
{
    return dynamic_cast<const juce::Slider*>(&c) != nullptr || dynamic_cast<const juce::ComboBox*>(&c) != nullptr ||
           dynamic_cast<const juce::Button*>(&c) != nullptr;
}

/// Turns off click-to-focus on every slider, combo box and button under
/// `root` (root included). Call again after building controls at runtime.
inline void release(juce::Component& root)
{
    if (isArrowKeyControl(root)) root.setMouseClickGrabsKeyboardFocus(false);
    for (auto* child : root.getChildren())
        release(*child);
}

} // namespace khensu::click_focus
