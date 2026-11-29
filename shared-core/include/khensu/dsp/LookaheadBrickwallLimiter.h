#pragma once
#include <vector>

namespace khensu::dsp {

/// Provably ceiling-safe lookahead brickwall limiter (audit CQ-03, AUDIT-030).
///
/// Gain computer, per input sample n with detector peak p[n] and lookahead L:
///  1. required gain  r[n] = min(1, ceiling / p[n]);
///  2. hold           h[n] = min(r[n-L .. n])   (sliding min over L+1 samples,
///                    an O(1)-amortized monotonic ring deque);
///  3. release        q[n] = h[n] when it drops, else a one-pole rise toward
///                    h[n] (so q[n] <= h[n]); 50 ms, or program dependent
///                    with the auto release below;
///  4. attack ramp    s[n] = mean(q[n-L .. n])  (length-(L+1) box filter).
/// The output is the input delayed by L samples times s[n].
///
/// Why this holds the ceiling: every q[k] in the box window k in [n-L, n] is
/// <= h[k], and each such hold window [k-L, k] contains n-L, so
/// q[k] <= r[n-L]. Their mean is therefore <= r[n-L], the gain the delayed
/// sample x[n-L] needs. (The applied gain is additionally clamped to r[n-L] so
/// float rounding in the running sum can never push it over.)
///
/// Why it doesn't click: the previous version snapped the gain down in one
/// sample when an over entered the window (lookahead bought latency but no
/// ramp). Here the box filter spreads every reduction across the whole
/// lookahead: the gain falls by at most (1 - r)/(L+1) per sample.
///
/// Auto release (setAutoRelease, default off). Under sustained limiting a
/// 50 ms release lets the gain recover between the peaks of every bass
/// cycle, which modulates the bass and is heard as low-frequency distortion.
/// With auto release on, the release time constant blends from a fast stage
/// toward a slow one as reduction persists:
///     tau = tauFast + (tauSlow - tauFast) * (1 - exp(-tGR / T))
/// with tauFast = 50 ms (the fixed release), tauSlow = 400 ms and T = 0.3 s.
/// tGR is how long reduction has been continuous: it grows while the hold
/// reports reduction (h < 1), stands still through gaps of up to 25 ms - half
/// a period of 20 Hz, so the gaps between the peaks of a bass note do not
/// break the run - and falls back at the same rate after longer gaps (capped
/// at 5T). An isolated transient therefore keeps the fast release (its ~L
/// samples of tGR move tau by about 2 ms), while held bass limiting settles on ~0.4 s: on a 55 Hz sine 6 dB
/// over the ceiling the gain ripple and the harmonic distortion both drop
/// about 7x (test_lookahead_limiter.cpp). The auto release only changes how
/// fast q rises toward h - q still never exceeds h - so the ceiling proof
/// above is untouched.
///
/// Stereo link (setStereoLink / processPerChannel, default 1 = fully linked).
/// Each channel c has its own gain computer fed from its own detector peak,
/// with the required gain linked before the hold:
///     r'_c[n] = (1 - l) * r_c[n] + l * min_k r_k[n]
/// and steps 2-4 run per channel on r'_c. Since min_k r_k <= r_c, r'_c <=
/// r_c, so the proof above holds per channel with r'_c in place of r: each
/// channel's gain stays <= the gain its own delayed sample needs, and the
/// ceiling holds on every channel for every link amount. Linking the
/// required gain (rather than the final gains) makes l = 1 bit-identical to
/// a single computer keyed on the across-channel peak - the behaviour before
/// the link existed - and keeps l < 1 as smooth as l = 1. The single-array
/// process() overload has one detector for all channels and is always fully
/// linked.
///
/// All storage is allocated in prepare(); process() does no allocation, so it
/// is safe on the audio thread. Reports `latencySamples()` == L.
///
/// THREAD_CONTEXT(AudioThread) for process()/processPerChannel()/reset() and
/// the setters; prepare() is message/prep-thread only.
class LookaheadBrickwallLimiter {
  public:
    /// Fast-stage release (the fixed release when auto release is off).
    static constexpr double kReleaseFastSeconds = 0.050;
    /// Slow-stage release that sustained limiting settles on (auto release).
    static constexpr double kReleaseSlowSeconds = 0.400;
    /// How quickly sustained reduction moves the release to the slow stage.
    static constexpr double kAutoReleaseBuildSeconds = 0.300;
    /// Gap between overs that still counts as continuous reduction (half a
    /// period of 20 Hz).
    static constexpr double kAutoReleaseGapSeconds = 0.025;

    /// `lookaheadSamples` is the delay/lookahead length L (>= 1). `maxChannels`
    /// bounds the per-channel delay and gain-computer storage.
    void prepare(double sampleRate, int maxChannels, int lookaheadSamples);
    void reset();

    int latencySamples() const noexcept { return lookahead_; }

    /// Program-dependent two-stage release (see the class comment). Off by
    /// default: the fixed 50 ms release.
    void setAutoRelease(bool on) noexcept { autoRelease_ = on; }
    bool autoRelease() const noexcept { return autoRelease_; }

    /// Stereo link amount, clamped to 0..1 (1 = fully linked, the default).
    /// Only processPerChannel() can act on values below 1.
    void setStereoLink(float amount) noexcept;
    float stereoLink() const noexcept { return link_; }

    /// Processes `channels[0..numChannels)` of `numSamples` in place. When
    /// `enabled` is false, output is the delayed input at unity gain (constant
    /// latency regardless of enable state); the gain computer keeps tracking
    /// so re-enabling mid-signal is still ceiling-safe. `detectorPeakPerSample`,
    /// if non-null, supplies a precomputed per-sample max-abs peak (e.g. from an
    /// oversampled copy, for inter-sample/true-peak detection); when null the
    /// per-sample peak is taken from the raw block. Always fully linked.
    ///
    /// ALIGNMENT CONTRACT (CORE-02 / PLG-02): detectorPeakPerSample[i] must
    /// describe channels[*][i] - the same instant, not a later one. The ceiling
    /// proof above only holds for an aligned detector: a detector that reports
    /// each peak D samples late leaves the first D samples of every over at
    /// unity gain (a +6 dBFS step overshot a -1 dBFS ceiling by ~4 dB with a
    /// 4x FIR oversampler, D ~ 36). An oversampled detector therefore needs the
    /// audio delayed by ceil(D) before it reaches this limiter (see
    /// CopilotOutputStage), and the extra delay reported as latency. Channels beyond the
    /// prepared `maxChannels` have no delay storage and are silenced rather
    /// than passed through misaligned.
    void process(float* const* channels, int numChannels, int numSamples, float ceilingLinear, bool enabled,
                 const float* detectorPeakPerSample = nullptr);

    /// As process(), with one detector per channel: `detectorPeakPerChannel[c]`
    /// (same alignment contract) keys channel c's gain computer, linked by
    /// stereoLink(). Null takes each channel's peak from its raw samples.
    void processPerChannel(float* const* channels, int numChannels, int numSamples, float ceilingLinear,
                           bool enabled, const float* const* detectorPeakPerChannel);

    /// Gain applied to the most recent output sample (1 when disabled): the
    /// lowest across channels.
    float currentGain() const noexcept { return gain_; }
    /// Gain applied to channel `channel`'s most recent output sample.
    float currentGain(int channel) const noexcept;
    /// Release time constant channel `channel` is using now, in seconds
    /// (kReleaseFastSeconds unless auto release has moved it; tests).
    double currentReleaseSeconds(int channel = 0) const noexcept;

  private:
    /// One channel's gain computer (steps 1-4). With the link at 1 every
    /// computer receives the same required gain, so all run in lock-step.
    struct Node {
        long long idx = 0;
        float val = 0.0f;
    };
    struct Computer {
        // Rings of length L+1 holding r'[n-L..n] and q[n-L..n]; `boxSum` is
        // the running sum of `released` (re-summed on each wrap to bound drift).
        std::vector<float> required;
        std::vector<float> releasedRing;
        double boxSum = 0.0;
        float released = 1.0f; // q[n]: hold followed by smoothed release
        float gain = 1.0f;     // last applied gain
        // Monotonic (ascending) deque of (index, value) as a preallocated
        // ring, giving O(1)-amortized min over the trailing [i-L, i] window
        // with no per-sample allocation.
        std::vector<Node> mono;
        int monoHead = 0;
        int monoTail = 0; // one past the last element
        int monoCount = 0;
        // Auto release: continuous-reduction time (s) and samples since the
        // hold last reported reduction.
        double reductionSeconds = 0.0;
        int samplesSinceOver = 0x3fffffff;
        double releaseSeconds = kReleaseFastSeconds;

        void reset(int ringLen);
        float windowedMinPush(long long sampleIndex, float value, int lookahead);
    };

    void processImpl(float* const* channels, int numChannels, int numSamples, float ceilingLinear, bool enabled,
                     const float* sharedDetector, const float* const* perChannelDetector, bool perChannel);
    float releaseCoeffFor(Computer& comp, float held) noexcept;

    int lookahead_ = 1;
    int maxChannels_ = 2;
    double sampleRate_ = 44100.0;
    float releaseCoeff_ = 0.0f; // fixed fast-stage coefficient
    float gain_ = 1.0f;         // lowest last applied gain across channels
    bool autoRelease_ = false;
    float link_ = 1.0f;
    int gapSamples_ = 1;
    double dt_ = 1.0 / 44100.0;

    // Per-channel delay ring (length = lookahead_).
    std::vector<std::vector<float>> delay_;
    int delayPos_ = 0;
    long long sampleCounter_ = 0;
    int ringPos_ = 0;

    std::vector<Computer> computers_; // one per prepared channel
    std::vector<float> scratchRequired_; // per-channel r[n] for the current sample
};

/// Suggested stereo link from a track's average L/R correlation `rho`:
/// clamp((rho - 0.4) / (1 - 0.4), 0, 1). Fully linked at 1.0 (a near-mono
/// track: unlinked gains would shift its image), unlinked at 0.4 and below
/// (wide, independent channels: one loud side should not duck the other).
/// A non-finite rho suggests 1 (the safe default).
float suggestedStereoLink(float correlation) noexcept;

} // namespace khensu::dsp
