// desktop-app/Source/session/AbAlignment.h
// ALIGN-1: when to line up the A/B pair. After a pair loads, PlaybackService
// asks the service how far B lags A (/analyze/align, GCC-PHAT); the offset is
// applied to the alternate deck only when B is the same material (an earlier
// mix or a render through a plugin with latency) and is off by at least a
// whole sample. Pure; unit-tested (tests/ui/AbAlignmentTest.cpp).
#pragma once
#include <cmath>

namespace khensu::ab_alignment {

/// The search window sent with the request, +/- ms.
inline constexpr double kSearchMs = 2000.0;

/// Seconds the alternate is late (to read ahead by), or 0 when the offset
/// should not be applied: not the same material, under a sample, or a bad
/// answer.
inline double offsetSeconds(bool sameMaterial, double lagSamples, double sampleRate) noexcept
{
    if (!sameMaterial || !(sampleRate > 0.0) || !std::isfinite(lagSamples)) return 0.0;
    if (std::abs(lagSamples) < 1.0) return 0.0;
    const double seconds = lagSamples / sampleRate;
    return std::abs(seconds) * 1000.0 <= kSearchMs ? seconds : 0.0;
}

} // namespace khensu::ab_alignment
