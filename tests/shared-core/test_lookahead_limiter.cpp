// tests/shared-core/test_lookahead_limiter.cpp
// Audit CQ-03: the plugin's brickwall limiter must actually hold its ceiling
// (the previous exponential-attack version overshot) and must not allocate on
// the audio thread. These prove the ceiling invariant across random
// transients / sample rates / block sizes, plus latency and bypass behavior.
#include <catch2/catch_test_macros.hpp>
#include <khensu/dsp/LookaheadBrickwallLimiter.h>
#include <cmath>
#include <random>
#include <vector>

using khensu::dsp::LookaheadBrickwallLimiter;

namespace {

// Runs `total` samples of a signal generator through the limiter in blocks and
// returns the maximum absolute OUTPUT sample seen. `gen(i)` produces input[i].
template <typename Gen>
float peakOutput(LookaheadBrickwallLimiter& lim, int channels, int total, int blockSize, float ceiling, bool enabled,
                 Gen gen)
{
    std::vector<std::vector<float>> data(static_cast<size_t>(channels), std::vector<float>(static_cast<size_t>(total)));
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < total; ++i)
            data[static_cast<size_t>(c)][static_cast<size_t>(i)] = gen(i, c);

    float maxOut = 0.0f;
    for (int start = 0; start < total; start += blockSize) {
        const int n = std::min(blockSize, total - start);
        std::vector<float*> ptrs(static_cast<size_t>(channels));
        for (int c = 0; c < channels; ++c)
            ptrs[static_cast<size_t>(c)] = &data[static_cast<size_t>(c)][static_cast<size_t>(start)];
        lim.process(ptrs.data(), channels, n, ceiling, enabled);
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < n; ++i)
                maxOut = std::max(maxOut, std::abs(ptrs[static_cast<size_t>(c)][i]));
    }
    return maxOut;
}

} // namespace

TEST_CASE("LookaheadBrickwallLimiter never exceeds the ceiling on a hard transient", "[limiter][cq03]")
{
    LookaheadBrickwallLimiter lim;
    lim.prepare(44100.0, 2, 66); // ~1.5 ms lookahead at 44.1k

    const float ceiling = 0.5f;
    // A single huge spike surrounded by silence - the classic overshoot case.
    const float maxOut = peakOutput(lim, 2, 4096, 128, ceiling, /*enabled=*/true,
                                    [](int i, int) { return i == 2000 ? 4.0f : 0.0f; });

    // A tiny epsilon over the ceiling is allowed for float rounding only.
    CHECK(maxOut <= ceiling + 1e-4f);
}

TEST_CASE("LookaheadBrickwallLimiter holds the ceiling across randomized transients, rates, and block sizes",
          "[limiter][cq03]")
{
    std::mt19937 rng(12345);
    std::uniform_real_distribution<float> amp(-6.0f, 6.0f);

    for (double sr : {44100.0, 48000.0, 96000.0}) {
        for (int block : {1, 16, 64, 512}) {
            LookaheadBrickwallLimiter lim;
            const int look = std::max(1, static_cast<int>(std::round(sr * 0.0015)));
            lim.prepare(sr, 2, look);

            const float ceiling = 0.7f;
            const float maxOut = peakOutput(lim, 2, 8000, block, ceiling, /*enabled=*/true,
                                            [&](int, int) { return amp(rng); });
            INFO("sr=" << sr << " block=" << block);
            CHECK(maxOut <= ceiling + 1e-4f);
        }
    }
}

TEST_CASE("LookaheadBrickwallLimiter passes signal already under the ceiling unchanged (after latency)",
          "[limiter][cq03]")
{
    LookaheadBrickwallLimiter lim;
    const int look = 32;
    lim.prepare(44100.0, 1, look);

    // A constant 0.2 well under a 0.9 ceiling: once the delay line has filled,
    // the output must equal the input (unity gain, no reduction).
    std::vector<float> buf(2048, 0.2f);
    float* p = buf.data();
    lim.process(&p, 1, 2048, 0.9f, /*enabled=*/true);

    for (int i = look + 4; i < 2048; ++i)
        CHECK(std::abs(buf[static_cast<size_t>(i)] - 0.2f) < 1e-5f);
}

TEST_CASE("LookaheadBrickwallLimiter is a pure delay when disabled (constant latency, no gain change)",
          "[limiter][cq03][cq02]")
{
    LookaheadBrickwallLimiter lim;
    const int look = 10;
    lim.prepare(44100.0, 1, look);

    std::vector<float> buf(200);
    for (int i = 0; i < 200; ++i)
        buf[static_cast<size_t>(i)] = static_cast<float>(i + 1); // ramp incl. values > any ceiling

    float* p = buf.data();
    lim.process(&p, 1, 200, /*ceiling=*/0.1f, /*enabled=*/false);

    // Disabled -> output is the input delayed by `look`, at unity gain (the
    // 0.1 ceiling is ignored). Bypass must not apply gain reduction (CQ-02).
    for (int i = look; i < 200; ++i)
        CHECK(buf[static_cast<size_t>(i)] == static_cast<float>(i + 1 - look));
}

TEST_CASE("LookaheadBrickwallLimiter reports its lookahead as latency", "[limiter][cq03]")
{
    LookaheadBrickwallLimiter lim;
    lim.prepare(48000.0, 2, 72);
    CHECK(lim.latencySamples() == 72);
}

TEST_CASE("LookaheadBrickwallLimiter releases back toward unity after a transient passes", "[limiter][cq03]")
{
    LookaheadBrickwallLimiter lim;
    lim.prepare(44100.0, 1, 32);

    // Spike early, then a long quiet-but-nonzero tail under the ceiling.
    std::vector<float> buf(20000, 0.1f);
    buf[100] = 5.0f;
    float* p = buf.data();
    lim.process(&p, 1, 20000, 0.5f, true);

    // Long after the spike, gain should have released back to ~unity, so the
    // 0.1 tail passes at full level again.
    CHECK(std::abs(buf[19000] - 0.1f) < 1e-3f);
}

TEST_CASE("LookaheadBrickwallLimiter ramps gain across the lookahead instead of stepping (AUDIT-030)",
          "[limiter][audit030]")
{
    const double sr = 48000.0;
    const int look = 72; // 1.5 ms at 48k
    LookaheadBrickwallLimiter lim;
    lim.prepare(sr, 1, look);

    const float ceiling = std::pow(10.0f, -1.0f / 20.0f); // -1 dBFS
    const float quiet = std::pow(10.0f, -20.0f / 20.0f);  // -20 dBFS
    const int total = 24000;
    const int burstStart = 6000;
    std::vector<float> buf(static_cast<size_t>(total));
    for (int i = 0; i < total; ++i) {
        const float amp = i < burstStart ? quiet : 1.0f; // -20 -> 0 dBFS step
        buf[static_cast<size_t>(i)] = amp * std::sin(2.0f * 3.14159265f * 997.0f * static_cast<float>(i) / 48000.0f);
    }

    float maxOut = 0.0f;
    float maxStep = 0.0f;
    float prevGain = 1.0f;
    for (int start = 0; start < total; start += 64) {
        float* p = buf.data() + start;
        // One sample at a time so every gain value can be inspected.
        for (int i = 0; i < 64; ++i) {
            float* q = p + i;
            lim.process(&q, 1, 1, ceiling, true);
            maxOut = std::max(maxOut, std::abs(*q));
            maxStep = std::max(maxStep, std::abs(lim.currentGain() - prevGain));
            prevGain = lim.currentGain();
        }
    }

    CHECK(maxOut <= ceiling + 1e-5f);
    // The full reduction is (1 - ceiling) ~= 0.109; the old instant attack
    // took most of it in one sample. Spread over L+1 samples it is ~0.0015.
    const float fullReduction = 1.0f - ceiling;
    INFO("maxStep=" << maxStep);
    CHECK(maxStep <= fullReduction / static_cast<float>(look + 1) * 1.05f + 1e-6f);
    // ...and the limiter actually reduced the burst (it is not just passing it).
    CHECK(prevGain < 0.95f);
}

TEST_CASE("LookaheadBrickwallLimiter silences channels it has no delay storage for (AUDIT-088)", "[limiter][audit088]")
{
    LookaheadBrickwallLimiter lim;
    lim.prepare(44100.0, 1, 8);
    std::vector<float> a(64, 0.25f), b(64, 0.25f);
    float* ptrs[2] = {a.data(), b.data()};
    lim.process(ptrs, 2, 64, 0.9f, true);
    for (float v : b)
        CHECK(v == 0.0f);
    CHECK(a[63] == 0.25f); // the prepared channel is delayed, not dropped
}

TEST_CASE("LookaheadBrickwallLimiter holds the ceiling only with a time-aligned external detector (CORE-02)",
          "[limiter][core02]")
{
    // A detector that reports each peak D samples late leaves the start of a
    // step at unity gain; the same detector delivered aligned (audio delayed
    // by D first, as CopilotOutputStage does) holds the ceiling exactly.
    const int look = 66;
    const int lag = 36;
    const float ceiling = 0.5f;
    const int total = 4000;
    const int stepAt = 2000;
    std::vector<float> input(static_cast<size_t>(total));
    for (int i = 0; i < total; ++i)
        input[static_cast<size_t>(i)] = i >= stepAt ? 2.0f : 0.1f;

    auto run = [&](bool aligned) {
        LookaheadBrickwallLimiter lim;
        lim.prepare(44100.0, 1, look);
        std::vector<float> audio(static_cast<size_t>(total)), detector(static_cast<size_t>(total));
        for (int i = 0; i < total; ++i) {
            const int src = i - lag;
            const float lagged = src >= 0 ? std::abs(input[static_cast<size_t>(src)]) : 0.0f;
            detector[static_cast<size_t>(i)] = lagged;
            // Aligned: delay the audio by the detector lag too.
            audio[static_cast<size_t>(i)] = aligned ? (src >= 0 ? input[static_cast<size_t>(src)] : 0.0f)
                                                    : input[static_cast<size_t>(i)];
        }
        float* p = audio.data();
        lim.process(&p, 1, total, ceiling, true, detector.data());
        float peak = 0.0f;
        for (float v : audio)
            peak = std::max(peak, std::abs(v));
        return peak;
    };

    CHECK(run(false) > ceiling * 1.5f); // the defect: a late detector overshoots
    CHECK(run(true) <= ceiling + 1e-4f);
}

// ---------------------------------------------------------------------------
// Auto release and stereo link.

namespace {

constexpr double kTwoPiD = 6.283185307179586476925286766559;

/// Runs `data` (per channel) through `lim` in blocks; returns the output.
/// With `usePerChannel` each channel is keyed on its own sample magnitude
/// (aligned by construction), otherwise the single-detector process() runs.
std::vector<std::vector<float>> runPerChannel(LookaheadBrickwallLimiter& lim, std::vector<std::vector<float>> data,
                                              int blockSize, float ceiling, bool usePerChannel = true)
{
    const int channels = static_cast<int>(data.size());
    const int total = static_cast<int>(data[0].size());
    std::vector<std::vector<float>> detector = data;
    for (auto& ch : detector)
        for (float& v : ch)
            v = std::abs(v);
    for (int start = 0; start < total; start += blockSize) {
        const int n = std::min(blockSize, total - start);
        std::vector<float*> ptrs(static_cast<size_t>(channels));
        std::vector<const float*> det(static_cast<size_t>(channels));
        for (int c = 0; c < channels; ++c) {
            ptrs[static_cast<size_t>(c)] = &data[static_cast<size_t>(c)][static_cast<size_t>(start)];
            det[static_cast<size_t>(c)] = &detector[static_cast<size_t>(c)][static_cast<size_t>(start)];
        }
        if (usePerChannel)
            lim.processPerChannel(ptrs.data(), channels, n, ceiling, true, det.data());
        else
            lim.process(ptrs.data(), channels, n, ceiling, true);
    }
    return data;
}

/// Harmonic distortion of `y` (an integer number of cycles of `f` at `sr`):
/// RMS of harmonics 2..10 over the fundamental, by direct DFT bins.
double harmonicDistortion(const std::vector<float>& y, double f, double sr)
{
    const auto bin = [&](int k) {
        double re = 0.0, im = 0.0;
        for (size_t n = 0; n < y.size(); ++n) {
            const double ph = kTwoPiD * static_cast<double>(k) * f * static_cast<double>(n) / sr;
            re += static_cast<double>(y[n]) * std::cos(ph);
            im -= static_cast<double>(y[n]) * std::sin(ph);
        }
        return std::sqrt(re * re + im * im);
    };
    double harmonics = 0.0;
    for (int k = 2; k <= 10; ++k) {
        const double m = bin(k);
        harmonics += m * m;
    }
    return std::sqrt(harmonics) / bin(1);
}

} // namespace

TEST_CASE("LookaheadBrickwallLimiter auto release cuts low-frequency distortion under sustained limiting",
          "[limiter][autorelease]")
{
    // A 55 Hz sine 6 dB over the ceiling for 3 s: with the fixed 50 ms
    // release the gain recovers between the peaks of every half-cycle and
    // modulates the bass; the auto release settles near 400 ms.
    const double sr = 48000.0;
    const int look = 72;
    const float ceiling = 0.5f;
    const double f = 55.0;
    const int total = static_cast<int>(3 * sr);

    struct Result {
        float ripple = 0.0f;
        double thd = 0.0;
        float peak = 0.0f;
        double release = 0.0;
    };
    const auto run = [&](bool autoRelease) {
        LookaheadBrickwallLimiter lim;
        lim.prepare(sr, 1, look);
        lim.setAutoRelease(autoRelease);
        std::vector<float> buf(static_cast<size_t>(total));
        for (int i = 0; i < total; ++i)
            buf[static_cast<size_t>(i)] =
                2.0f * ceiling * static_cast<float>(std::sin(kTwoPiD * f * static_cast<double>(i) / sr));
        Result r;
        float gMin = 1.0f, gMax = 0.0f;
        const int analyseFrom = total - static_cast<int>(sr); // the last second: 55 whole cycles
        for (int i = 0; i < total; ++i) {
            float* p = buf.data() + i;
            lim.process(&p, 1, 1, ceiling, true);
            r.peak = std::max(r.peak, std::abs(*p));
            if (i >= analyseFrom) {
                gMin = std::min(gMin, lim.currentGain());
                gMax = std::max(gMax, lim.currentGain());
            }
        }
        r.ripple = gMax - gMin;
        r.thd = harmonicDistortion(std::vector<float>(buf.begin() + analyseFrom, buf.end()), f, sr);
        r.release = lim.currentReleaseSeconds();
        return r;
    };

    const Result fixed = run(false);
    const Result autoRel = run(true);
    INFO("fixed ripple=" << fixed.ripple << " thd=" << fixed.thd << "; auto ripple=" << autoRel.ripple
                         << " thd=" << autoRel.thd << " release=" << autoRel.release);
    CHECK(fixed.peak <= ceiling + 1e-4f);
    CHECK(autoRel.peak <= ceiling + 1e-4f);
    CHECK(fixed.release == LookaheadBrickwallLimiter::kReleaseFastSeconds);
    CHECK(autoRel.release > 0.3);
    // A model of the limiter gives ~7x lower on both; require at least 3x.
    CHECK(autoRel.ripple < fixed.ripple / 3.0f);
    CHECK(autoRel.thd < fixed.thd / 3.0);
}

TEST_CASE("LookaheadBrickwallLimiter auto release keeps the fast release after an isolated transient",
          "[limiter][autorelease]")
{
    LookaheadBrickwallLimiter lim;
    lim.prepare(48000.0, 1, 72);
    lim.setAutoRelease(true);
    std::vector<float> buf(48000, 0.1f);
    buf[1000] = 4.0f;
    double maxRelease = 0.0;
    for (size_t i = 0; i < buf.size(); ++i) {
        float* p = buf.data() + i;
        lim.process(&p, 1, 1, 0.5f, true);
        maxRelease = std::max(maxRelease, lim.currentReleaseSeconds());
    }
    // One transient adds only ~L samples of reduction time: tau moves ~2 ms.
    CHECK(maxRelease < 0.06);
    CHECK(std::abs(buf[47000] - 0.1f) < 1e-3f); // released back to unity
}

TEST_CASE("LookaheadBrickwallLimiter holds the ceiling per channel for every link amount, auto release on and off",
          "[limiter][link][autorelease]")
{
    for (const bool autoRelease : {false, true}) {
        for (const float link : {0.0f, 0.3f, 0.7f, 1.0f}) {
            for (double sr : {44100.0, 96000.0}) {
                for (int block : {1, 64, 512}) {
                    std::mt19937 rng(777);
                    std::uniform_real_distribution<float> amp(-6.0f, 6.0f);
                    LookaheadBrickwallLimiter lim;
                    lim.prepare(sr, 2, std::max(1, static_cast<int>(std::round(sr * 0.0015))));
                    lim.setAutoRelease(autoRelease);
                    lim.setStereoLink(link);
                    // The right channel is a quarter of the level, so the
                    // channels' gains differ below link 1.
                    std::vector<std::vector<float>> in(2, std::vector<float>(8000));
                    for (size_t i = 0; i < 8000; ++i) {
                        in[0][i] = amp(rng);
                        in[1][i] = 0.25f * amp(rng);
                    }
                    const float ceiling = 0.7f;
                    const auto out = runPerChannel(lim, in, block, ceiling);
                    float peakL = 0.0f, peakR = 0.0f;
                    for (size_t i = 0; i < 8000; ++i) {
                        peakL = std::max(peakL, std::abs(out[0][i]));
                        peakR = std::max(peakR, std::abs(out[1][i]));
                    }
                    INFO("auto=" << autoRelease << " link=" << link << " sr=" << sr << " block=" << block);
                    CHECK(peakL <= ceiling + 1e-4f);
                    CHECK(peakR <= ceiling + 1e-4f);
                }
            }
        }
    }
}

TEST_CASE("LookaheadBrickwallLimiter link 1 is bit-identical to the single-detector limiter", "[limiter][link]")
{
    std::mt19937 rng(99);
    std::uniform_real_distribution<float> amp(-3.0f, 3.0f);
    std::vector<std::vector<float>> in(2, std::vector<float>(6000));
    for (size_t i = 0; i < 6000; ++i) {
        // Bursts, so both reduction and release are exercised.
        const float env = (i / 700) % 2 == 0 ? 1.0f : 0.1f;
        in[0][i] = env * amp(rng);
        in[1][i] = 0.5f * env * amp(rng);
    }
    for (const bool autoRelease : {false, true}) {
        LookaheadBrickwallLimiter single, perChannel;
        single.prepare(48000.0, 2, 72);
        perChannel.prepare(48000.0, 2, 72);
        single.setAutoRelease(autoRelease);
        perChannel.setAutoRelease(autoRelease);
        perChannel.setStereoLink(1.0f);
        const auto a = runPerChannel(single, in, 128, 0.6f, /*usePerChannel=*/false);
        const auto b = runPerChannel(perChannel, in, 128, 0.6f, /*usePerChannel=*/true);
        INFO("auto=" << autoRelease);
        CHECK(a == b);
    }
    // The single-array overload has one detector, so it ignores the link.
    LookaheadBrickwallLimiter linkedAnyway, reference;
    linkedAnyway.prepare(48000.0, 2, 72);
    reference.prepare(48000.0, 2, 72);
    linkedAnyway.setStereoLink(0.0f);
    const auto c = runPerChannel(linkedAnyway, in, 128, 0.6f, false);
    const auto d = runPerChannel(reference, in, 128, 0.6f, false);
    CHECK(c == d);
}

TEST_CASE("LookaheadBrickwallLimiter link 0 leaves a channel 12 dB quieter unreduced", "[limiter][link]")
{
    const double sr = 48000.0;
    const int look = 72;
    const float ceiling = 0.5f;
    const int total = 24000;
    // Left: 6 dB over the ceiling. Right: 12 dB below the left, so under it.
    const float quiet = std::pow(10.0f, -12.0f / 20.0f);
    std::vector<std::vector<float>> in(2, std::vector<float>(static_cast<size_t>(total)));
    for (int i = 0; i < total; ++i) {
        const auto s = static_cast<float>(std::sin(kTwoPiD * 200.0 * static_cast<double>(i) / sr));
        in[0][static_cast<size_t>(i)] = 2.0f * ceiling * s;
        in[1][static_cast<size_t>(i)] = 2.0f * ceiling * quiet * s;
    }

    LookaheadBrickwallLimiter unlinked;
    unlinked.prepare(sr, 2, look);
    unlinked.setStereoLink(0.0f);
    const auto out = runPerChannel(unlinked, in, 256, ceiling);
    float peakL = 0.0f;
    bool rightUntouched = true;
    for (int i = look; i < total; ++i) {
        peakL = std::max(peakL, std::abs(out[0][static_cast<size_t>(i)]));
        rightUntouched =
            rightUntouched && out[1][static_cast<size_t>(i)] == in[1][static_cast<size_t>(i - look)];
    }
    CHECK(peakL <= ceiling + 1e-4f);
    CHECK(unlinked.currentGain(0) < 0.9f);
    CHECK(unlinked.currentGain(1) == 1.0f);
    CHECK(rightUntouched);

    // Fully linked, the quiet side is turned down with the loud one.
    LookaheadBrickwallLimiter linked;
    linked.prepare(sr, 2, look);
    linked.setStereoLink(1.0f);
    (void)runPerChannel(linked, in, 256, ceiling);
    CHECK(linked.currentGain(1) == linked.currentGain(0));
    CHECK(linked.currentGain(1) < 0.9f);
}

TEST_CASE("suggestedStereoLink maps correlation to a link amount", "[limiter][link]")
{
    using khensu::dsp::suggestedStereoLink;
    CHECK(suggestedStereoLink(1.0f) == 1.0f);
    CHECK(suggestedStereoLink(0.4f) == 0.0f);
    CHECK(suggestedStereoLink(0.0f) == 0.0f);
    CHECK(suggestedStereoLink(-1.0f) == 0.0f);
    CHECK(std::abs(suggestedStereoLink(0.82f) - 0.7f) < 1e-5f);
    CHECK(std::abs(suggestedStereoLink(0.7f) - 0.5f) < 1e-5f);
    CHECK(suggestedStereoLink(1.5f) == 1.0f);
    CHECK(suggestedStereoLink(std::nanf("")) == 1.0f);
}
