#pragma once
// T3-A: the upward expander's per-sample law, shared by the offline chain
// stage (ExtendedChainStages.cpp, UpwardExpander) and its live stand-in
// (RealtimeChain.cpp). The service's copy is
// copilot/dsp_dynamics._apply_upward_expander - change the two together
// (tests/shared-core/test_restoration_stages.cpp pins them):
//
//   detector  max over channels of |HP(x_c)| (HP: an optional 2nd-order
//             causal Butterworth on the detector only, 0 Hz = off)
//   envelope  _ar_follower: e = c e + (1 - c) d, c = attack while d > e
//   gain dB   over = 20 log10(max(e, 1e-10)) - T, knee W, ratio R > 1:
//               0                          over <= -W/2
//               (R-1)(over + W/2)^2 / (2W) inside the knee
//               (R-1) over                 over >= W/2
//             capped at max_gain_db.
//
// The whole-signal level match (auto_gain) is not here: it needs the whole
// signal, so the offline stage does it with a profile pass and the live
// preview leaves it to RealtimeChain's loudness match.
// THREAD_CONTEXT(Any) - one instance per stream; process() allocates nothing.
#include <khensu/dsp/IirDesign.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace khensu::dsp {

class UpwardExpanderCore {
  public:
    /// `p` as resolveChainStageParams returns it for "UpwardExpander".
    /// Allocates (filter state); call off the audio thread.
    void prepare(const std::map<std::string, double>& p, double sampleRate, int numChannels)
    {
        const auto get = [&p](const char* k, double fallback) {
            const auto it = p.find(k);
            return it != p.end() ? it->second : fallback;
        };
        threshold_ = get("threshold_db", -24.0);
        slope_ = get("ratio", 1.3) - 1.0;
        knee_ = std::max(0.0, get("knee_db", 6.0));
        maxGain_ = get("max_gain_db", 6.0);
        attack_ = std::exp(-1.0 / (std::max(0.01, get("attack_ms", 1.0)) * 0.001 * sampleRate));
        release_ = std::exp(-1.0 / (std::max(0.01, get("release_ms", 100.0)) * 0.001 * sampleRate));
        bypass_ = slope_ <= 0.0 || maxGain_ <= 0.0;
        const double hp = get("detector_highpass_frequency_hz", 0.0);
        highpass_ = hp > 20.0;
        numChannels_ = std::max(1, numChannels);
        if (highpass_)
            hp_.setSections(butterworth(ButterworthType::Highpass, 2, sampleRate, std::min(hp, sampleRate * 0.45)),
                            numChannels_);
        reset();
    }

    void reset() noexcept
    {
        env_ = 0.0;
        if (highpass_) hp_.reset();
    }

    /// Ratio 1 or no gain range: the stage passes the signal unchanged.
    bool bypassed() const noexcept { return bypass_; }

    /// The static curve (dB of gain) for `overDb` = level - threshold.
    double curveDb(double overDb) const noexcept
    {
        const double half = knee_ * 0.5;
        if (overDb >= half) return slope_ * overDb;
        if (half > 0.0 && overDb > -half) return slope_ * (overDb + half) * (overDb + half) / (2.0 * knee_);
        return 0.0;
    }

    /// The linear gain for one frame: `frame[c]` for c < numChannels (the
    /// samples are read, not changed). No allocation.
    double gainFor(const double* frame, int numChannels) noexcept
    {
        double det = 0.0;
        const int n = std::min(numChannels, numChannels_);
        for (int c = 0; c < n; ++c) {
            double s = frame[c];
            if (highpass_) hp_.process(c, &s, 1);
            det = std::max(det, std::abs(s));
        }
        const double coeff = det > env_ ? attack_ : release_;
        env_ = coeff * env_ + (1.0 - coeff) * det;
        const double levelDb = 20.0 * std::log10(std::max(env_, 1e-10));
        const double gainDb = std::min(curveDb(levelDb - threshold_), maxGain_);
        return std::pow(10.0, gainDb / 20.0);
    }

  private:
    double threshold_ = -24.0, slope_ = 0.3, knee_ = 6.0, maxGain_ = 6.0;
    double attack_ = 0.0, release_ = 0.0, env_ = 0.0;
    bool bypass_ = false, highpass_ = false;
    int numChannels_ = 1;
    BiquadCascade hp_;
};

} // namespace khensu::dsp
