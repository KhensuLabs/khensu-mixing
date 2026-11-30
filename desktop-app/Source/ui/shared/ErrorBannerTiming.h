// desktop-app/Source/ui/shared/ErrorBannerTiming.h
// How long the shell's error banner stays up. It used to vanish after a
// fixed 6 s whatever its length, also while being read; now a longer message
// stays longer, the pointer resting on it holds it, and Close ends it early.
// THREAD_CONTEXT(any) - pure functions.
#pragma once
#include <JuceHeader.h>

namespace khensu::error_banner {

inline constexpr juce::int64 kBaseHoldMs = 6000; ///< a short message
inline constexpr juce::int64 kPerCharMs = 60;    ///< ~16 characters a second of reading
inline constexpr juce::int64 kMaxHoldMs = 20000; ///< the longest it waits unattended

/// How long a message of `textLength` characters stays up.
inline juce::int64 holdMs(int textLength) noexcept
{
    const juce::int64 chars = textLength > 0 ? static_cast<juce::int64>(textLength) : 0;
    return juce::jlimit(kBaseHoldMs, kMaxHoldMs, kBaseHoldMs + chars * kPerCharMs);
}

/// Whether the banner goes now: never while hovered, else once its hold ran out.
inline bool shouldHide(juce::int64 shownForMs, int textLength, bool hovered) noexcept
{
    return !hovered && shownForMs > holdMs(textLength);
}

} // namespace khensu::error_banner
