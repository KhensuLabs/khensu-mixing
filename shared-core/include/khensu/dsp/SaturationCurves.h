// shared-core/include/khensu/dsp/SaturationCurves.h
#pragma once
// The saturation curve library shared by TapeSaturation (TapeSaturator, the
// live RealtimeSaturation) and the Exciter's shaper. The service's copy is
// copilot/dsp_color.py (saturation_curve / soft_clip); change them together.
//
// Every curve is memoryless, smooth, bounded and low-order at moderate level,
// has a closed-form antiderivative (the live stage's first-order anti-
// aliasing needs one), and slope 1 at 0 - except classic, whose slope is
// 1 - warmth tanh^2(0.25):
//   0 classic        (1 - w) tanh(u) + w (tanh(u + 0.25) - tanh(0.25))
//   1..4             K tanh(u / K) + e C tanh^2(u / C)
//     1 pure 2nd     K = 8, C = 2, e = 0.5  (odd part nearly linear: no H3 to speak of)
//     2 2nd-dominant K = 2, C = 2, e = 0.5  (H2 well above H3, H3 catching up when hot)
//     3 balanced     K = 1, C = 1, e = 0.2  (H2 ~ H3 around u = 1)
//     4 odd only     K = 1, e = 0           (plain tanh: no even harmonics)
// The odd part only makes odd harmonics, the even part e C tanh^2 only even
// ones (H2 grows ~1 dB/dB, H3 ~2 dB/dB at moderate level). `warmth` shapes
// only the classic curve.
// Auto gain divides by drive x slope(0): unity small-signal gain at any drive.
// Soft clip (on top of any curve, after auto gain): identity up to kSoftClipKnee,
// then knee + (1 - knee) tanh((|s| - knee) / (1 - knee)) - never past 1.0.
#include <algorithm>
#include <cmath>

namespace khensu::dsp::saturation {

inline constexpr int kNumCurves = 5;
inline constexpr double kClassicBias = 0.25;
inline constexpr double kSoftClipKnee = 0.8;

struct CurveShape {
    double k, c, e; ///< odd-part limit K, even-part scale C, even amount e
};
inline constexpr CurveShape kShapes[kNumCurves] = {
    {1.0, 1.0, 0.0}, // classic (not used: its own formula)
    {8.0, 2.0, 0.5}, {2.0, 2.0, 0.5}, {1.0, 1.0, 0.2}, {1.0, 1.0, 0.0},
};

/// A chain / parameter value to a curve index (rounded, clamped).
inline int curveIndex(double v) noexcept
{
    if (!std::isfinite(v)) return 0;
    return std::clamp(static_cast<int>(std::lround(v)), 0, kNumCurves - 1);
}

/// log(cosh(u)), stable for large |u|.
inline double logCosh(double u) noexcept
{
    const double a = std::abs(u);
    return a + std::log1p(std::exp(-2.0 * a)) - 0.69314718055994530942;
}

/// The static curve at `u` (already driven).
inline double shape(int curve, double warmth, double u) noexcept
{
    if (curve <= 0)
        return (1.0 - warmth) * std::tanh(u) + warmth * (std::tanh(u + kClassicBias) - std::tanh(kClassicBias));
    const auto& s = kShapes[std::min(curve, kNumCurves - 1)];
    double out = s.k * std::tanh(u / s.k);
    if (s.e > 0.0) {
        const double t = std::tanh(u / s.c);
        out += s.e * s.c * t * t;
    }
    return out;
}

/// An antiderivative of shape() in u.
inline double shapeIntegral(int curve, double warmth, double u) noexcept
{
    if (curve <= 0)
        return (1.0 - warmth) * logCosh(u) + warmth * (logCosh(u + kClassicBias) - std::tanh(kClassicBias) * u);
    const auto& s = kShapes[std::min(curve, kNumCurves - 1)];
    double out = s.k * s.k * logCosh(u / s.k);
    if (s.e > 0.0) out += s.e * s.c * (u - s.c * std::tanh(u / s.c));
    return out;
}

/// shape'(0).
inline double slopeAtZero(int curve, double warmth) noexcept
{
    if (curve <= 0) {
        const double t = std::tanh(kClassicBias);
        return 1.0 - warmth * t * t;
    }
    return 1.0;
}

/// The gain auto gain applies after the curve (1 when off).
inline double makeupGain(int curve, double warmth, double drive, bool autoGain) noexcept
{
    return autoGain ? 1.0 / (drive * slopeAtZero(curve, warmth)) : 1.0;
}

/// softClip(s) - s: zero up to the knee.
inline double softClipExcess(double s) noexcept
{
    const double a = std::abs(s);
    if (a <= kSoftClipKnee) return 0.0;
    const double span = 1.0 - kSoftClipKnee;
    const double over = kSoftClipKnee + span * std::tanh((a - kSoftClipKnee) / span);
    return std::copysign(over, s) - s;
}

inline double softClip(double s) noexcept { return s + softClipExcess(s); }

/// An antiderivative of softClipExcess() (zero up to the knee).
inline double softClipExcessIntegral(double s) noexcept
{
    const double a = std::abs(s);
    if (a <= kSoftClipKnee) return 0.0;
    const double span = 1.0 - kSoftClipKnee;
    // integral of the clipped curve minus a^2 / 2, continuous at the knee
    return kSoftClipKnee * a - 0.5 * kSoftClipKnee * kSoftClipKnee + span * span * logCosh((a - kSoftClipKnee) / span) -
           0.5 * a * a;
}

} // namespace khensu::dsp::saturation
