// tests/plugin/CopilotAbBlendTest.cpp
// The continuous A/B blend (ab_blend) at the B position of the output stage:
// blend 0 / 1 reproduce the Original / Processed switch outputs bit for bit,
// 0.5 is the mean of the level-matched A and B, a sweep never clicks, the
// audio thread never allocates for it, and offline renders always hear B.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/CopilotOutputStage.h"
#include "../../plugin-copilot/Source/PluginProcessor.h"
#include "AllocationGuard.h"

#include <cmath>
#include <vector>

using khensu::CopilotOutputStage;
using khensu::KhensuCopilotProcessor;

namespace {
constexpr double kRate = 48000.0;
constexpr int kBlock = 480;

/// A music-like input (two partials) and a non-linear "chain" that is much
/// louder than the input, so the level match is several dB and, with the
/// limiter on at -1 dB, the Original's ceiling cap engages (FIX-12).
struct Driver {
    long long phase = 0;

    void fill(juce::AudioBuffer<float>& b)
    {
        for (int i = 0; i < b.getNumSamples(); ++i, ++phase) {
            const double t = static_cast<double>(phase) / kRate;
            const double v = 0.35 * std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * t)
                             + 0.15 * std::sin(2.0 * juce::MathConstants<double>::pi * 1370.0 * t);
            for (int c = 0; c < b.getNumChannels(); ++c)
                b.setSample(c, i, static_cast<float>(c == 0 ? v : 0.8 * v));
        }
    }

    static void chain(juce::AudioBuffer<float>& b)
    {
        for (int c = 0; c < b.getNumChannels(); ++c) {
            float* d = b.getWritePointer(c);
            for (int i = 0; i < b.getNumSamples(); ++i) d[i] = std::tanh(3.0f * d[i]);
        }
    }
};

/// One block through the stage: capture the dry, run the "chain", process.
void runBlock(CopilotOutputStage& stage, Driver& driver, juce::AudioBuffer<float>& buf, bool limiterOn, int abMode,
              float blend)
{
    driver.fill(buf);
    stage.captureDry(buf, abMode);
    Driver::chain(buf);
    stage.process(buf, false, limiterOn, -1.0f, abMode, 0, 0, blend);
}
} // namespace

TEST_CASE("A/B blend 0 and 1 reproduce the Original and Processed switch outputs exactly", "[plugin][abblend]")
{
    for (const bool limiterOn : {false, true}) {
        INFO("limiter " << (limiterOn ? "on" : "off"));
        CopilotOutputStage blendA, blendB, switchA, switchB;
        for (auto* s : {&blendA, &blendB, &switchA, &switchB}) s->prepareToPlay(kRate, kBlock, 2);
        Driver dBlendA, dBlendB, dSwitchA, dSwitchB;
        juce::AudioBuffer<float> bufBlendA(2, kBlock), bufBlendB(2, kBlock), bufSwitchA(2, kBlock),
            bufSwitchB(2, kBlock);

        long long mismatchesA = 0, mismatchesB = 0;
        float trimSeen = 0.0f;
        for (int block = 0; block < 400; ++block) {
            // blendB visits the whole range first, then must land exactly on B.
            const float sweep = block < 100 ? 0.5f + 0.5f * std::cos(static_cast<float>(block) * 0.2f) : 1.0f;
            runBlock(blendA, dBlendA, bufBlendA, limiterOn, /*Processed*/ 0, 0.0f);
            runBlock(blendB, dBlendB, bufBlendB, limiterOn, 0, sweep);
            runBlock(switchA, dSwitchA, bufSwitchA, limiterOn, /*Original*/ 1, 1.0f);
            runBlock(switchB, dSwitchB, bufSwitchB, limiterOn, 0, 1.0f);
            if (block < 150) continue; // past the switch fade and the blend ramp
            trimSeen = juce::jmin(trimSeen, switchA.monitorTrimDb());
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < kBlock; ++i) {
                    if (bufBlendA.getSample(c, i) != bufSwitchA.getSample(c, i)) ++mismatchesA;
                    if (bufBlendB.getSample(c, i) != bufSwitchB.getSample(c, i)) ++mismatchesB;
                }
        }
        CHECK(mismatchesA == 0);
        CHECK(mismatchesB == 0);
        CHECK(blendB.currentAbBlend() == 1.0f);
        // The match is several dB, and with the limiter on the cap engages,
        // so the exactness above covers the capped Original too.
        CHECK(switchA.matchGainDb() > 3.0f);
        if (limiterOn) CHECK(trimSeen < -0.1f);
        // At blend 0 the heard side is the (trimmed) Original, and says so.
        CHECK(blendA.monitorTrimDb() == Catch::Approx(switchA.monitorTrimDb()));
    }
}

TEST_CASE("A/B blend 0.5 is the sample mean of the level-matched A and B", "[plugin][abblend]")
{
    for (const bool limiterOn : {false, true}) {
        INFO("limiter " << (limiterOn ? "on" : "off"));
        CopilotOutputStage half, original, processed;
        for (auto* s : {&half, &original, &processed}) s->prepareToPlay(kRate, kBlock, 2);
        Driver dHalf, dOriginal, dProcessed;
        juce::AudioBuffer<float> bufHalf(2, kBlock), bufOriginal(2, kBlock), bufProcessed(2, kBlock);
        float worst = 0.0f;
        double heardSq = 0.0, meanSq = 0.0;
        for (int block = 0; block < 300; ++block) {
            runBlock(half, dHalf, bufHalf, limiterOn, 0, 0.5f);
            runBlock(original, dOriginal, bufOriginal, limiterOn, 1, 1.0f);
            runBlock(processed, dProcessed, bufProcessed, limiterOn, 0, 1.0f);
            if (block < 150) continue;
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < kBlock; ++i) {
                    const float mean = 0.5f * (bufOriginal.getSample(c, i) + bufProcessed.getSample(c, i));
                    worst = juce::jmax(worst, std::abs(bufHalf.getSample(c, i) - mean));
                    heardSq += double(bufHalf.getSample(c, i)) * bufHalf.getSample(c, i);
                    meanSq += double(mean) * mean;
                }
        }
        CHECK(worst <= 1.0e-6f);
        CHECK(heardSq > 0.0);
        CHECK(heardSq == Catch::Approx(meanSq).epsilon(1.0e-5));
    }
}

TEST_CASE("Sweeping the A/B blend never clicks", "[plugin][abblend]")
{
    // Constant 0.5 in, polarity-inverted "chain": A (matched, gain 1) is +0.5
    // and B is -0.5, so a hard cut would be a 1.0 step between two samples.
    CopilotOutputStage stage;
    stage.prepareToPlay(kRate, kBlock, 2);
    const int ramp = static_cast<int>(std::round(kRate * CopilotOutputStage::kBlendRampSeconds));
    juce::AudioBuffer<float> buf(2, kBlock);
    float previous = 0.0f, maxStep = 0.0f;
    juce::Random rng(7);
    for (int block = 0; block < 200; ++block) {
        // Settle on B, then a full-scale jump to A, then random automation.
        const float blend = block < 40 ? 1.0f : block < 60 ? 0.0f : rng.nextFloat();
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < kBlock; ++i) buf.setSample(c, i, 0.5f);
        stage.captureDry(buf, 0);
        buf.applyGain(-1.0f);
        stage.process(buf, false, false, 0.0f, 0, 0, 0, blend);
        for (int i = 0; i < kBlock; ++i) {
            if (block >= 20) maxStep = juce::jmax(maxStep, std::abs(buf.getSample(0, i) - previous));
            previous = buf.getSample(0, i);
        }
        if (block == 39) CHECK(buf.getSample(0, kBlock - 1) == Catch::Approx(-0.5f));
        if (block == 59) CHECK(buf.getSample(0, kBlock - 1) == Catch::Approx(0.5f).margin(1.0e-4));
    }
    // The 1.0 swing is spread over the ramp; random targets never step faster.
    CHECK(maxStep <= 1.0f / static_cast<float>(ramp) + 1.0e-4f);
}

namespace {
void fillNoise(juce::AudioBuffer<float>& buf, juce::Random& rng)
{
    for (int c = 0; c < buf.getNumChannels(); ++c) {
        float* d = buf.getWritePointer(c);
        for (int i = 0; i < buf.getNumSamples(); ++i) d[i] = rng.nextFloat() * 0.5f - 0.25f;
    }
}
} // namespace

TEST_CASE("Automating the A/B blend does not allocate in processBlock", "[plugin][abblend][cq03]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    constexpr int kProcBlock = 512;
    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, kRate, kProcBlock);
    proc.prepareToPlay(kRate, kProcBlock);
    auto* blend = proc.getAPVTS().getParameter(KhensuCopilotProcessor::ParamIDs::abBlend);
    REQUIRE(blend != nullptr);
    CHECK(blend->getDefaultValue() == Catch::Approx(1.0f)); // B: the processed output, as before

    juce::AudioBuffer<float> buf(2, kProcBlock);
    juce::MidiBuffer midi;
    juce::Random rng(11);
    for (int b = 0; b < 4; ++b) {
        fillNoise(buf, rng);
        proc.processBlock(buf, midi);
    }
    khensu::test::resetViolations();
    for (int b = 0; b < 48; ++b) {
        blend->setValue(rng.nextFloat()); // the host's automation, off the guard
        fillNoise(buf, rng);
        {
            khensu::test::ScopedAllocationGuard guard;
            proc.processBlock(buf, midi);
        }
    }
    REQUIRE(khensu::test::violationCount() == 0);
}

TEST_CASE("Offline renders ignore the A/B blend and render B", "[plugin][abblend][plg12]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    constexpr int kProcBlock = 512;
    auto render = [](float blendValue) {
        KhensuCopilotProcessor proc;
        proc.setNonRealtime(true);
        proc.setPlayConfigDetails(2, 2, kRate, kProcBlock);
        proc.prepareToPlay(kRate, kProcBlock);
        if (auto* blend = proc.getAPVTS().getParameter(KhensuCopilotProcessor::ParamIDs::abBlend))
            blend->setValue(blendValue);
        juce::AudioBuffer<float> buf(2, kProcBlock);
        juce::MidiBuffer midi;
        juce::Random rng(3);
        std::vector<float> out;
        for (int b = 0; b < 40; ++b) {
            fillNoise(buf, rng);
            proc.processBlock(buf, midi);
            out.insert(out.end(), buf.getReadPointer(0), buf.getReadPointer(0) + kProcBlock);
        }
        return out;
    };
    CHECK(render(0.0f) == render(1.0f));
}
