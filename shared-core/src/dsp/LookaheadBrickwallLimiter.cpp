#include <khensu/dsp/LookaheadBrickwallLimiter.h>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace khensu::dsp {

namespace {
/// tGR stops growing at 5 build constants (tau is within 1% of the slow
/// stage there), so a long limited passage is forgotten in bounded time.
constexpr double kReductionCapSeconds = 5.0 * LookaheadBrickwallLimiter::kAutoReleaseBuildSeconds;
} // namespace

void LookaheadBrickwallLimiter::Computer::reset(int ringLen)
{
    required.assign(static_cast<size_t>(ringLen), 1.0f);
    releasedRing.assign(static_cast<size_t>(ringLen), 1.0f);
    // The min deque holds at most L+1 entries (the window span). +1 slack so
    // the ring's "full" state (count == capacity) is never ambiguous with head.
    mono.assign(static_cast<size_t>(ringLen + 1), Node{});
    boxSum = static_cast<double>(ringLen);
    released = 1.0f;
    gain = 1.0f;
    monoHead = 0;
    monoTail = 0;
    monoCount = 0;
    reductionSeconds = 0.0;
    samplesSinceOver = 0x3fffffff;
    releaseSeconds = kReleaseFastSeconds;
}

void LookaheadBrickwallLimiter::prepare(double sampleRate, int maxChannels, int lookaheadSamples)
{
    lookahead_ = std::max(1, lookaheadSamples);
    maxChannels_ = std::max(1, maxChannels);
    sampleRate_ = std::max(1.0, sampleRate);
    dt_ = 1.0 / sampleRate_;
    gapSamples_ = std::max(1, static_cast<int>(std::lround(kAutoReleaseGapSeconds * sampleRate_)));

    releaseCoeff_ = 1.0f - static_cast<float>(std::exp(-1.0 / (kReleaseFastSeconds * sampleRate_)));

    delay_.assign(static_cast<size_t>(maxChannels_), std::vector<float>(static_cast<size_t>(lookahead_), 0.0f));
    computers_.assign(static_cast<size_t>(maxChannels_), Computer{});
    scratchRequired_.assign(static_cast<size_t>(maxChannels_), 1.0f);
    reset();
}

void LookaheadBrickwallLimiter::reset()
{
    for (auto& ch : delay_)
        std::fill(ch.begin(), ch.end(), 0.0f);
    // Computer::reset() re-assigns vectors of the same size, which reuses
    // their storage (no allocation once prepared).
    for (auto& comp : computers_)
        comp.reset(lookahead_ + 1);
    ringPos_ = 0;
    delayPos_ = 0;
    sampleCounter_ = 0;
    gain_ = 1.0f;
}

void LookaheadBrickwallLimiter::setStereoLink(float amount) noexcept
{
    link_ = std::isfinite(amount) ? std::clamp(amount, 0.0f, 1.0f) : 1.0f;
}

float LookaheadBrickwallLimiter::currentGain(int channel) const noexcept
{
    if (channel < 0 || channel >= static_cast<int>(computers_.size())) return gain_;
    return computers_[static_cast<size_t>(channel)].gain;
}

double LookaheadBrickwallLimiter::currentReleaseSeconds(int channel) const noexcept
{
    if (channel < 0 || channel >= static_cast<int>(computers_.size())) return kReleaseFastSeconds;
    return computers_[static_cast<size_t>(channel)].releaseSeconds;
}

// Pushes `value` (the required gain for `sampleIndex`) and returns the minimum
// over the trailing window of indices [sampleIndex - lookahead, sampleIndex].
// Ascending monotonic deque: the front is always the window min.
float LookaheadBrickwallLimiter::Computer::windowedMinPush(long long sampleIndex, float value, int lookahead)
{
    const int cap = static_cast<int>(mono.size());

    // Drop entries larger than the incoming value from the back - they can
    // never again be the min while `value` is in the window.
    while (monoCount > 0) {
        const int backIdx = (monoTail - 1 + cap) % cap;
        if (mono[static_cast<size_t>(backIdx)].val >= value) {
            monoTail = backIdx;
            --monoCount;
        } else {
            break;
        }
    }
    mono[static_cast<size_t>(monoTail)] = Node{sampleIndex, value};
    monoTail = (monoTail + 1) % cap;
    ++monoCount;

    // Evict entries that have fallen out of the window from the front.
    const long long oldest = sampleIndex - static_cast<long long>(lookahead);
    while (monoCount > 0 && mono[static_cast<size_t>(monoHead)].idx < oldest) {
        monoHead = (monoHead + 1) % cap;
        --monoCount;
    }

    return mono[static_cast<size_t>(monoHead)].val;
}

// Tracks how long reduction has been continuous and returns this sample's
// release coefficient. The coefficient is in (0, 1], so the release step
// q += c (h - q) can only move q toward h, never past it (proof unchanged).
float LookaheadBrickwallLimiter::releaseCoeffFor(Computer& comp, float held) noexcept
{
    // Tracked with auto release off too, so switching it on mid-signal
    // starts from the right stage.
    // tGR grows while the hold reports reduction, stands still through the
    // short gaps between the peaks of a bass note, and falls after longer
    // ones - so an isolated transient adds only its own ~L samples.
    if (held < 1.0f) {
        comp.samplesSinceOver = 0;
        comp.reductionSeconds = std::min(kReductionCapSeconds, comp.reductionSeconds + dt_);
    } else {
        if (comp.samplesSinceOver < 0x3fffffff) ++comp.samplesSinceOver;
        if (comp.samplesSinceOver > gapSamples_) comp.reductionSeconds = std::max(0.0, comp.reductionSeconds - dt_);
    }

    if (!autoRelease_) {
        comp.releaseSeconds = kReleaseFastSeconds;
        return releaseCoeff_;
    }
    // Only the release (h >= q) uses the coefficient; skip the exp otherwise.
    if (held < comp.released) return releaseCoeff_;
    const double blend = 1.0 - std::exp(-comp.reductionSeconds / kAutoReleaseBuildSeconds);
    comp.releaseSeconds = kReleaseFastSeconds + (kReleaseSlowSeconds - kReleaseFastSeconds) * blend;
    return 1.0f - static_cast<float>(std::exp(-dt_ / comp.releaseSeconds));
}

void LookaheadBrickwallLimiter::process(float* const* channels, int numChannels, int numSamples, float ceilingLinear,
                                        bool enabled, const float* detectorPeakPerSample)
{
    processImpl(channels, numChannels, numSamples, ceilingLinear, enabled, detectorPeakPerSample, nullptr, false);
}

void LookaheadBrickwallLimiter::processPerChannel(float* const* channels, int numChannels, int numSamples,
                                                  float ceilingLinear, bool enabled,
                                                  const float* const* detectorPeakPerChannel)
{
    processImpl(channels, numChannels, numSamples, ceilingLinear, enabled, nullptr, detectorPeakPerChannel, true);
}

void LookaheadBrickwallLimiter::processImpl(float* const* channels, int numChannels, int numSamples,
                                            float ceilingLinear, bool enabled, const float* sharedDetector,
                                            const float* const* perChannelDetector, bool perChannel)
{
    if (delay_.empty() || numSamples <= 0) return; // not prepared
    const int chs = std::min(numChannels, maxChannels_);
    const int ringLen = lookahead_ + 1;
    const double boxScale = 1.0 / static_cast<double>(ringLen);
    // With one detector (or a full link) every channel gets the same
    // required gain; the per-channel blend below is then skipped.
    const float link = perChannel ? link_ : 1.0f;
    const bool linked = link >= 1.0f;

    const auto requiredFor = [ceilingLinear](float peak) noexcept {
        // A NaN detector value yields no gain information (unity); containing
        // non-finite audio is the caller's job (see CopilotOutputStage).
        if (std::isfinite(peak) && peak > ceilingLinear && peak > 1e-12f) return ceilingLinear / peak;
        return 1.0f;
    };

    for (int i = 0; i < numSamples; ++i) {
        // 1. Required gain per channel for this sample. Tracked even while
        // disabled, so the pipeline is valid the moment the limiter is
        // switched on.
        float minRequired = 1.0f;
        if (!perChannel) {
            float peak = 0.0f;
            if (sharedDetector != nullptr) {
                peak = sharedDetector[i];
            } else {
                for (int c = 0; c < chs; ++c)
                    peak = std::max(peak, std::abs(channels[c][i]));
            }
            minRequired = requiredFor(peak);
            for (int c = 0; c < chs; ++c)
                scratchRequired_[static_cast<size_t>(c)] = minRequired;
        } else {
            for (int c = 0; c < chs; ++c) {
                const float peak = perChannelDetector != nullptr && perChannelDetector[c] != nullptr
                                       ? perChannelDetector[c][i]
                                       : std::abs(channels[c][i]);
                const float r = requiredFor(peak);
                scratchRequired_[static_cast<size_t>(c)] = r;
                minRequired = std::min(minRequired, r);
            }
            // Link: r'_c = (1 - l) r_c + l min_k r_k <= r_c (ceiling holds
            // per channel). l = 1 is exactly the across-channel minimum.
            for (int c = 0; c < chs; ++c) {
                float& r = scratchRequired_[static_cast<size_t>(c)];
                r = linked ? minRequired : std::min(r, (1.0f - link) * r + link * minRequired);
            }
        }

        const auto pos = static_cast<size_t>(ringPos_);
        const int nextPos = (ringPos_ + 1) % ringLen;
        float lowestGain = 1.0f;
        // Every prepared computer advances every sample (a channel missing
        // from this block follows the linked gain), so all of them stay in
        // step with the shared ring position.
        for (int c = 0; c < maxChannels_; ++c) {
            Computer& comp = computers_[static_cast<size_t>(c)];
            const bool audible = c < chs;
            const float required = audible ? scratchRequired_[static_cast<size_t>(c)] : minRequired;

            // 2. Hold: min over the L+1 samples that are still in flight.
            const float held = comp.windowedMinPush(sampleCounter_, required, lookahead_);

            // 3. Instant-down / smoothed-up release, never above the hold.
            const float coeff = releaseCoeffFor(comp, held);
            if (held < comp.released)
                comp.released = held;
            else
                comp.released += coeff * (held - comp.released);

            // 4. Box-average over the lookahead so reductions ramp in smoothly.
            comp.boxSum += static_cast<double>(comp.released) - static_cast<double>(comp.releasedRing[pos]);
            comp.releasedRing[pos] = comp.released;
            comp.required[pos] = required;
            if (nextPos == 0) // re-sum once per wrap: O(1) amortized, bounds drift
                comp.boxSum = std::accumulate(comp.releasedRing.begin(), comp.releasedRing.end(), 0.0);

            // After the write, the oldest entry (at nextPos) is r'[n-L]: the
            // gain the sample leaving the delay line needs. Clamp to it so
            // rounding in the running sum can never exceed the proven bound.
            const float requiredForDelayed = comp.required[static_cast<size_t>(nextPos)];
            const float smoothed = static_cast<float>(comp.boxSum * boxScale);
            comp.gain = enabled ? std::min(smoothed, requiredForDelayed) : 1.0f;
            if (!audible) continue;
            lowestGain = std::min(lowestGain, comp.gain);

            float* ring = delay_[static_cast<size_t>(c)].data();
            const float delayed = ring[static_cast<size_t>(delayPos_)];
            ring[static_cast<size_t>(delayPos_)] = channels[c][i];
            channels[c][i] = delayed * comp.gain;
        }
        gain_ = enabled ? lowestGain : 1.0f;
        ringPos_ = nextPos;
        delayPos_ = (delayPos_ + 1) % lookahead_;
        ++sampleCounter_;
    }

    // Channels without delay storage cannot be kept sample-aligned with the
    // rest; silence them instead of passing them through L samples early.
    for (int c = chs; c < numChannels; ++c)
        std::fill(channels[c], channels[c] + numSamples, 0.0f);
}

float suggestedStereoLink(float correlation) noexcept
{
    if (!std::isfinite(correlation)) return 1.0f;
    constexpr float kUnlinkedAt = 0.4f;
    return std::clamp((correlation - kUnlinkedAt) / (1.0f - kUnlinkedAt), 0.0f, 1.0f);
}

} // namespace khensu::dsp
