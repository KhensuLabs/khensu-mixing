// desktop-app/Source/ui/shared/LoudnessCorridor.h
// The loudness corridor a time line shades: the genre the findings were
// judged against (genre_in_use::entry - the stated genre, else the detected
// blend), else the generic streaming window. The time line hard-coded
// -16 .. -11 LUFS with a -14 reference for every genre.
// THREAD_CONTEXT(any) - pure functions.
#pragma once
#include <JuceHeader.h>
#include <khensu/targets/GenreEntry.h>
#include <algorithm>
#include <cmath>
#include <optional>

namespace khensu::loudness_corridor {

/// Defaults are GenreEntry's generic window (-16 .. -11, target -14).
struct Corridor {
    float low = -16.0f;       ///< quiet edge, LUFS
    float high = -11.0f;      ///< loud edge, LUFS
    float reference = -14.0f; ///< the target the readout compares with
    bool fromGenre = false;   ///< false: the generic window
};

/// The corridor for a genre entry (nullopt: the generic window). A swapped
/// or empty range falls back to the generic one, and the reference is kept
/// inside the range.
inline Corridor forGenre(const std::optional<GenreEntry>& genre)
{
    Corridor c;
    if (!genre.has_value()) return c;
    const float lo = std::min(genre->lufs_range_min, genre->lufs_range_max);
    const float hi = std::max(genre->lufs_range_min, genre->lufs_range_max);
    if (!(hi > lo)) return c; // NaN or empty: keep the generic window
    c.low = lo;
    c.high = hi;
    c.reference = juce::jlimit(lo, hi, genre->lufs_target);
    c.fromGenre = true;
    return c;
}

/// A LUFS figure as the label writes it: whole numbers without a decimal.
inline juce::String figure(float lufs)
{
    const int whole = juce::roundToInt(lufs);
    return std::abs(lufs - static_cast<float>(whole)) < 0.05f ? juce::String(whole) : juce::String(lufs, 1);
}

/// "-16 .. -11 LUFS" - the corridor's label.
inline juce::String label(const Corridor& c) { return figure(c.low) + " .. " + figure(c.high) + " LUFS"; }

} // namespace khensu::loudness_corridor
