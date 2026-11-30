// plugin-copilot/Source/ui/TimerGate.h
// MED-14: a panel's poll runs at its full rate only while the panel is on
// screen. A panel's own visibilityChanged() only fires when ITS visible flag
// changes; the top-level sections and the sub-tabs hide a parent (the page),
// and the Compact view hides the whole section control, so a view whose own
// flag stays true kept polling (the Chain view at 30 Hz) behind another tab.
// Each timer callback asks runWhileShowing() first: while the panel is not
// showing the timer drops to a slow idle tick that does no work, and it goes
// back to the full rate on the first tick after the panel shows again.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>

namespace khensu::timer_gate {

/// The idle tick while hidden, in ms (a cheap isShowing() check, no work).
inline constexpr int kHiddenIntervalMs = 250;

/// The interval juce::Timer::startTimerHz(hz) uses.
constexpr int intervalForHz(int hz) noexcept { return hz > 0 ? 1000 / hz : kHiddenIntervalMs; }

/// Call first in timerCallback(): returns true when `owner` is showing (do
/// the work), false when it is not (return at once). Moves `timer` between
/// the shown rate and the idle tick as needed.
inline bool runWhileShowing(const juce::Component& owner, juce::Timer& timer, int shownHz)
{
    const bool showing = owner.isShowing();
    const int wanted = showing ? intervalForHz(shownHz) : kHiddenIntervalMs;
    if (timer.getTimerInterval() != wanted) timer.startTimer(wanted);
    return showing;
}

} // namespace khensu::timer_gate
