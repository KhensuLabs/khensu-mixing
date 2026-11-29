// tests/plugin/CopilotLimiterLinkTest.cpp
// The output limiter's stereo link (lim_link) and auto release in the
// plugin's output stage: one 4x detector and gain computer per channel,
// linked by the parameter (100 % = the fully linked limiter of earlier
// versions), the ceiling held on every channel at every link, the
// program-dependent release switched on, and no heap use on the audio thread.
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/CopilotOutputStage.h"
#include "../../plugin-copilot/Source/PluginProcessor.h"
#include "AllocationGuard.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

using khensu::CopilotOutputStage;
using khensu::KhensuCopilotProcessor;
using khensu::test::resetViolations;
using khensu::test::ScopedAllocationGuard;
using khensu::test::violationCount;

namespace {
constexpr double kRate = 48000.0;
constexpr int kBlock = 480;
constexpr double kTwoPi = 6.283185307179586476925286766559;

struct Peaks {
    float left = 0.0f, right = 0.0f;
};

/// Runs `blocks` blocks of `gen(channel, n)` through the stage in Processed
/// mode with the limiter on at `ceilingDb`; returns each channel's output
/// sample peak after the first `skipBlocks` blocks.
template <typename Gen>
Peaks runStage(CopilotOutputStage& stage, int blocks, float ceilingDb, float link, Gen gen, int skipBlocks = 2)
{
    juce::AudioBuffer<float> buf(2, kBlock);
    Peaks peaks;
    long long n = 0;
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < kBlock; ++i, ++n)
            for (int c = 0; c < 2; ++c) buf.setSample(c, i, gen(c, n));
        stage.captureDry(buf);
        stage.process(buf, false, true, ceilingDb, 0, 0, 0, 1.0f, link);
        if (b < skipBlocks) continue;
        for (int i = 0; i < kBlock; ++i) {
            peaks.left = std::max(peaks.left, std::abs(buf.getSample(0, i)));
            peaks.right = std::max(peaks.right, std::abs(buf.getSample(1, i)));
        }
    }
    return peaks;
}

/// Left 6 dB over a -6 dBFS ceiling, right 12 dB below the left (under it).
float loudLeftQuietRight(int channel, long long n)
{
    const auto s = static_cast<float>(std::sin(kTwoPi * 200.0 * static_cast<double>(n) / kRate));
    return channel == 0 ? s : std::pow(10.0f, -12.0f / 20.0f) * s;
}
} // namespace

TEST_CASE("lim_link defaults to fully linked so existing sessions are unchanged", "[plugin][limiter][link]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    auto* param = proc.getAPVTS().getParameter(KhensuCopilotProcessor::ParamIDs::limLink);
    REQUIRE(param != nullptr);
    CHECK(param->convertFrom0to1(param->getDefaultValue()) == 1.0f);
    CHECK(param->getNormalisableRange().start == 0.0f);
    CHECK(param->getNormalisableRange().end == 1.0f);
    CHECK(param->getName(64) == "Limiter Stereo Link");
}

TEST_CASE("Output stage: link 0 keeps a channel 12 dB quieter unreduced, link 1 turns it down",
          "[plugin][limiter][link]")
{
    const float ceilingDb = -6.0f;
    const float ceiling = juce::Decibels::decibelsToGain(ceilingDb);
    {
        CopilotOutputStage stage;
        stage.prepareToPlay(kRate, kBlock, 2);
        const auto peaks = runStage(stage, 100, ceilingDb, 0.0f, loudLeftQuietRight);
        CHECK(peaks.left <= ceiling + 1e-4f);
        CHECK(stage.limiterGainForTesting(0) < 0.9f);
        CHECK(stage.limiterGainForTesting(1) == 1.0f);
        // The quiet side keeps its full level (0.25 peak, -12 dBFS).
        CHECK(peaks.right > 0.24f);
    }
    {
        CopilotOutputStage stage;
        stage.prepareToPlay(kRate, kBlock, 2);
        const auto peaks = runStage(stage, 100, ceilingDb, 1.0f, loudLeftQuietRight);
        CHECK(peaks.left <= ceiling + 1e-4f);
        CHECK(stage.limiterGainForTesting(1) == stage.limiterGainForTesting(0));
        CHECK(stage.limiterGainForTesting(1) < 0.9f);
        CHECK(peaks.right < 0.2f);
    }
}

TEST_CASE("Output stage holds the ceiling on every channel for every link amount", "[plugin][limiter][link]")
{
    const float ceilingDb = -1.0f;
    const float ceiling = juce::Decibels::decibelsToGain(ceilingDb);
    for (const float link : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        CopilotOutputStage stage;
        stage.prepareToPlay(kRate, kBlock, 2);
        std::mt19937 rng(4242);
        std::uniform_real_distribution<float> amp(-1.0f, 1.0f);
        // Independent noise bursts at different levels on each side.
        const auto peaks = runStage(stage, 200, ceilingDb, link, [&](int c, long long n) {
            const float env = (n / 2400) % 3 == 0 ? 4.0f : 0.3f;
            return (c == 0 ? env : 0.5f * env) * amp(rng);
        });
        INFO("link=" << link);
        CHECK(peaks.left <= ceiling + 1e-4f);
        CHECK(peaks.right <= ceiling + 1e-4f);
    }
}

TEST_CASE("Output stage runs the limiter's auto release", "[plugin][limiter][autorelease]")
{
    // Sustained low-frequency limiting settles on the slow release stage.
    CopilotOutputStage stage;
    stage.prepareToPlay(kRate, kBlock, 2);
    const float ceilingDb = -6.0f;
    (void)runStage(stage, 300, ceilingDb, 1.0f, [](int, long long n) {
        return static_cast<float>(std::sin(kTwoPi * 55.0 * static_cast<double>(n) / kRate));
    });
    CHECK(stage.limiterReleaseSecondsForTesting(0) > 0.3);
}

TEST_CASE("Output stage limiter with a partial link does not allocate", "[plugin][limiter][link][alloc]")
{
    CopilotOutputStage stage;
    stage.prepareToPlay(kRate, kBlock, 2);
    juce::AudioBuffer<float> buf(2, kBlock);
    juce::Random rng(11);
    resetViolations();
    for (int b = 0; b < 200; ++b) {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < kBlock; ++i) buf.setSample(c, i, (rng.nextFloat() * 2.0f - 1.0f) * (c == 0 ? 3.0f : 0.4f));
        const float link = static_cast<float>(b % 5) * 0.25f; // moves every block
        ScopedAllocationGuard guard;
        stage.captureDry(buf);
        stage.process(buf, false, true, -1.0f, 0, 0, 0, 1.0f, link);
        if (b == 100) stage.resetState();
    }
    CHECK(violationCount() == 0);
}
