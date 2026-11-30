// desktop-app/Source/ui/shared/TransportKeys.h
// The transport's bare keys (UX-11): Left / Right seek 5 s, Home goes to the
// start (the loop's start while looping), L turns the loop on and off. They
// reach the shell only when no focused control used the key (a slider or a
// list takes its arrows first) and never while text is being typed; each
// maps to a core verb, so the keys, the palette and F1's list share one path.
// THREAD_CONTEXT(any) - pure functions.
#pragma once
#include "CommandPaletteController.h"
#include <algorithm>
#include <optional>

namespace khensu::transport_keys {

using Verb = ICommandPaletteHost::CoreVerb;

/// The transport verb for a bare key, or nullopt (a modifier is held, text
/// has focus, or the key isn't one of them).
inline std::optional<Verb> verbFor(const juce::KeyPress& key, bool textInputFocused)
{
    if (textInputFocused || key.getModifiers().isAnyModifierKeyDown()) return std::nullopt;
    const int code = key.getKeyCode();
    if (code == juce::KeyPress::leftKey) return Verb::SeekBack;
    if (code == juce::KeyPress::rightKey) return Verb::SeekForward;
    if (code == juce::KeyPress::homeKey) return Verb::GoToStart;
    if (code == 'L' || code == 'l') return Verb::ToggleLoop;
    return std::nullopt;
}

/// Where a seek by `delta` seconds lands: inside [0, duration] (duration
/// <= 0: unknown, only the lower bound applies).
inline double seekTarget(double position, double delta, double duration) noexcept
{
    const double t = std::max(0.0, position + delta);
    return duration > 0.0 ? std::min(t, duration) : t;
}

/// Where Home goes: the loop's start while a loop is on, else the top.
inline double startTarget(bool looping, double loopStart) noexcept { return looping ? std::max(0.0, loopStart) : 0.0; }

/// A remembered loop range L can turn back on (end <= start = none).
struct LoopMemory {
    double start = 0.0;
    double end = 0.0;
    bool valid() const noexcept { return end > start; }
};

} // namespace khensu::transport_keys
