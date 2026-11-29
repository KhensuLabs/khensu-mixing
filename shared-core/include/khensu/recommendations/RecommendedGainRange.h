#pragma once
// T3-C: a recommended range on a control instead of an automatic setting -
// the output gain that would land the session's loudness target, drawn on
// the plugin's Out Gain knob (KhensuKnob::setRecommendedRange) and never
// applied. The loudness meter reads AFTER the gain, so the gain that lands
// the target is currentGain + (target - measured); the band is that +/- the
// target's tolerance, clipped to the control's range. A limiter after the
// gain makes the real response flatter than 1 dB per dB near its ceiling,
// which is why this is a hint, not a move.
#include <algorithm>
#include <cmath>
#include <optional>

namespace khensu {

struct GainRange {
    double lo = 0.0, hi = 0.0; ///< dB, lo <= hi
};

/// nullopt when the measurement is unusable (non-finite, or at or below
/// `silenceFloorLufs`: nothing is playing) or the band lies wholly outside
/// [minGainDb, maxGainDb].
inline std::optional<GainRange> outputGainRangeForTarget(double measuredLufs, double currentGainDb, double targetLufs,
                                                         double toleranceLu, double minGainDb, double maxGainDb,
                                                         double silenceFloorLufs = -60.0)
{
    if (!std::isfinite(measuredLufs) || !std::isfinite(currentGainDb) || !std::isfinite(targetLufs) ||
        !std::isfinite(toleranceLu) || measuredLufs <= silenceFloorLufs || !(maxGainDb > minGainDb))
        return std::nullopt;
    const double landing = currentGainDb + (targetLufs - measuredLufs);
    const double tol = std::abs(toleranceLu);
    const double lo = landing - tol, hi = landing + tol;
    if (hi < minGainDb || lo > maxGainDb) return std::nullopt;
    return GainRange{std::max(lo, minGainDb), std::min(hi, maxGainDb)};
}

} // namespace khensu
