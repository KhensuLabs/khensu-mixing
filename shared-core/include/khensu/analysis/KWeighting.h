#pragma once
#include <array>

namespace khensu::analysis {

/// The two ITU-R BS.1770-4 K-weighting biquads at one sample rate, each as
/// {b0, b1, b2, a1, a2} with a0 normalised to 1.
struct KWeightingCoefficients {
    std::array<double, 5> preFilter; ///< stage 1: high shelf
    std::array<double, 5> rlbFilter; ///< stage 2: RLB high-pass
};

/// The K-weighting used by every C++ loudness meter that links shared-core:
/// the desktop LoudnessAnalyzer, the native meters and the plugin's live
/// telemetry (FIX-11, MEAS-5). At 48 kHz it is the ITU table verbatim, like
/// the Python service's loudness.py.
/// Change the filter here and nowhere else, so the two cannot read the same
/// audio differently.
///
/// Plain arithmetic: no allocation and no locks. Call it when the sample rate
/// is set (reset / prepareToPlay), not per block.
KWeightingCoefficients kWeightingCoefficients(double sampleRate) noexcept;

/// One channel of K-weighting (both stages, transposed direct form II), for
/// running loudness estimates such as the level-matched A/B (the plugin's
/// output stage and the live chain preview). A default-constructed filter
/// passes audio through unchanged until setCoefficients() is called.
///
/// Plain arithmetic, no allocation and no locks: safe on the audio thread.
class KWeightingFilter {
  public:
    void setCoefficients(const KWeightingCoefficients& c) noexcept
    {
        pre_.set(c.preFilter);
        rlb_.set(c.rlbFilter);
        reset();
    }
    void reset() noexcept
    {
        pre_.z1 = pre_.z2 = 0.0;
        rlb_.z1 = rlb_.z2 = 0.0;
    }
    double process(double x) noexcept { return rlb_.run(pre_.run(x)); }

  private:
    struct Stage {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;
        void set(const std::array<double, 5>& k) noexcept
        {
            b0 = k[0];
            b1 = k[1];
            b2 = k[2];
            a1 = k[3];
            a2 = k[4];
        }
        double run(double x) noexcept
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    Stage pre_, rlb_;
};

} // namespace khensu::analysis
