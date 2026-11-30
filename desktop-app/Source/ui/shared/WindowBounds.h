// desktop-app/Source/ui/shared/WindowBounds.h
// The main window's saved size and place (it always opened at 1440x900 in
// the middle of the primary display). JUCE's window-state string - "x y w h",
// "fs x y w h" when maximised - is kept in the data directory, and on the
// next launch the rectangle is clamped onto a display that still exists, so
// a window saved on an unplugged monitor, or larger than this screen, comes
// back whole and with its title bar reachable.
// THREAD_CONTEXT(any) - pure functions.
#pragma once
#include <JuceHeader.h>
#include <optional>
#include <vector>

namespace khensu::window_bounds {

struct Saved {
    juce::Rectangle<int> bounds;
    bool fullScreen = false; ///< maximised (bounds are the restored size)
};

/// Reads "x y w h" or "fs x y w h"; nullopt for anything else or an empty rectangle.
inline std::optional<Saved> parse(const juce::String& text)
{
    juce::StringArray tokens;
    tokens.addTokens(text.trim(), " ", {});
    tokens.removeEmptyStrings();
    Saved s;
    int first = 0;
    if (!tokens.isEmpty() && tokens[0].equalsIgnoreCase("fs")) {
        s.fullScreen = true;
        first = 1;
    }
    if (tokens.size() != first + 4) return std::nullopt;
    for (int i = first; i < first + 4; ++i) {
        const auto digits = tokens[i].trimCharactersAtStart("-");
        if (digits.isEmpty() || !digits.containsOnly("0123456789")) return std::nullopt;
    }
    s.bounds = {tokens[first].getIntValue(), tokens[first + 1].getIntValue(), tokens[first + 2].getIntValue(),
                tokens[first + 3].getIntValue()};
    if (s.bounds.getWidth() <= 0 || s.bounds.getHeight() <= 0) return std::nullopt;
    return s;
}

/// The string parse() reads back.
inline juce::String format(const Saved& s)
{
    return (s.fullScreen ? juce::String("fs ") : juce::String()) + juce::String(s.bounds.getX()) + " " +
           juce::String(s.bounds.getY()) + " " + juce::String(s.bounds.getWidth()) + " " +
           juce::String(s.bounds.getHeight());
}

/// `saved` moved onto the display it overlaps most (the first one, the
/// primary, when it overlaps none), no larger than that display's usable
/// area and at least min(minW, minH) where the display allows. The top
/// `titleAllowance` pixels of the display are kept free so the window's
/// frame, added outside these bounds, stays on screen. nullopt without a
/// display or with an empty rectangle.
inline std::optional<juce::Rectangle<int>> clampToDisplays(juce::Rectangle<int> saved,
                                                           const std::vector<juce::Rectangle<int>>& userAreas, int minW,
                                                           int minH, int titleAllowance = 32)
{
    if (saved.isEmpty() || userAreas.empty()) return std::nullopt;
    const juce::Rectangle<int>* best = &userAreas.front();
    juce::int64 bestOverlap = 0;
    for (const auto& area : userAreas) {
        const auto overlap = area.getIntersection(saved);
        const juce::int64 size = static_cast<juce::int64>(overlap.getWidth()) * overlap.getHeight();
        if (size > bestOverlap) {
            bestOverlap = size;
            best = &area;
        }
    }
    const auto display = *best;
    if (display.isEmpty()) return std::nullopt;
    const auto usable = display.withTrimmedTop(juce::jmin(juce::jmax(0, titleAllowance), display.getHeight() / 4));
    const int w = juce::jlimit(juce::jmin(minW, usable.getWidth()), usable.getWidth(), saved.getWidth());
    const int h = juce::jlimit(juce::jmin(minH, usable.getHeight()), usable.getHeight(), saved.getHeight());
    const int x = juce::jlimit(usable.getX(), usable.getRight() - w, saved.getX());
    const int y = juce::jlimit(usable.getY(), usable.getBottom() - h, saved.getY());
    return juce::Rectangle<int>(x, y, w, h);
}

} // namespace khensu::window_bounds
