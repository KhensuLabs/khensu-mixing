// tests/plugin/LiveAnalysisFifoPackingTest.cpp
// MED-03: the live-analysis FIFO is sized in samples, so tiny host blocks at
// high rates no longer overflow it and the live windows complete.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/live/CopilotLiveAnalyzer.h"
#include "../../plugin-copilot/Source/live/LiveAnalysisFifo.h"
#include "AllocationGuard.h"

#include <cmath>

using Catch::Approx;
using khensu::live::CopilotLiveAnalyzer;
using khensu::live::LiveAnalysisFifo;
using khensu::timeline::IssueTimeline;

namespace {
void fillRamp(juce::AudioBuffer<float>& buf, int& counter)
{
    for (int i = 0; i < buf.getNumSamples(); ++i, ++counter)
        for (int c = 0; c < buf.getNumChannels(); ++c)
            buf.setSample(c, i, static_cast<float>(counter) * (c == 0 ? 1.0f : -1.0f));
}
} // namespace

TEST_CASE("small contiguous blocks are joined into full slots (MED-03)", "[plugin][cedaw3][med03]")
{
    constexpr double sr = 48000.0;
    LiveAnalysisFifo fifo(8);
    juce::AudioBuffer<float> buf(2, 32);
    int counter = 0;
    double t = 5.0;
    for (int b = 0; b < 16; ++b) {
        fillRamp(buf, counter);
        REQUIRE(fifo.push(buf.getArrayOfReadPointers(), 2, 32, t, sr));
        t += 32.0 / sr;
    }
    // A jump on the timeline (a loop back) is never joined to what came before.
    fillRamp(buf, counter);
    REQUIRE(fifo.push(buf.getArrayOfReadPointers(), 2, 32, 1.0, sr));

    LiveAnalysisFifo::Slot slot;
    REQUIRE(fifo.pop(slot));
    CHECK(slot.timeSec == Approx(5.0));
    CHECK(slot.numSamples == LiveAnalysisFifo::kSlotSamples);
    CHECK(slot.numChannels == 2);
    for (int i = 0; i < slot.numSamples; ++i) {
        REQUIRE(slot.data[0][static_cast<size_t>(i)] == static_cast<float>(i));
        REQUIRE(slot.data[1][static_cast<size_t>(i)] == -static_cast<float>(i));
    }
    REQUIRE(fifo.pop(slot));
    CHECK(slot.timeSec == Approx(1.0));
    CHECK(slot.numSamples == 32);
    CHECK(slot.data[0][0] == 512.0f);
    CHECK_FALSE(fifo.pop(slot));
}

TEST_CASE("a rate change is never joined into one slot (MED-03)", "[plugin][cedaw3][med03]")
{
    LiveAnalysisFifo fifo(8);
    juce::AudioBuffer<float> buf(1, 64);
    buf.clear();
    REQUIRE(fifo.push(buf.getArrayOfReadPointers(), 1, 64, 0.0, 48000.0));
    REQUIRE(fifo.push(buf.getArrayOfReadPointers(), 1, 64, 64.0 / 48000.0, 44100.0));
    LiveAnalysisFifo::Slot slot;
    REQUIRE(fifo.pop(slot));
    CHECK(slot.numSamples == 64);
    CHECK(slot.sampleRate == 48000.0);
    REQUIRE(fifo.pop(slot));
    CHECK(slot.sampleRate == 44100.0);
}

TEST_CASE("the FIFO wraps around its sample ring without losing audio (MED-03)", "[plugin][cedaw3][med03]")
{
    constexpr double sr = 48000.0;
    LiveAnalysisFifo fifo(3); // 1536 frames, so 100-frame blocks wrap often
    juce::AudioBuffer<float> buf(2, 100);
    int counter = 0;
    int expected = 0;
    double t = 0.0;
    LiveAnalysisFifo::Slot slot;
    for (int round = 0; round < 200; ++round) {
        for (int b = 0; b < 7; ++b) {
            fillRamp(buf, counter);
            REQUIRE(fifo.push(buf.getArrayOfReadPointers(), 2, 100, t, sr));
            t += 100.0 / sr;
        }
        while (fifo.pop(slot)) {
            for (int i = 0; i < slot.numSamples; ++i, ++expected)
                REQUIRE(slot.data[0][static_cast<size_t>(i)] == static_cast<float>(expected));
        }
    }
    CHECK(expected == counter);
    CHECK(fifo.droppedSlots() == 0);
}

TEST_CASE("32-sample blocks at 192 kHz complete a live window without drops (MED-03)", "[plugin][cedaw3][med03]")
{
    constexpr double sr = 192000.0;
    constexpr int kBlock = 32;
    IssueTimeline timeline;
    CopilotLiveAnalyzer analyzer(timeline);
    juce::AudioBuffer<float> buf(2, kBlock);
    double phase = 0.0;
    int clipCounter = 0;

    // 6 s of audio; the worker drains every 50 ms of simulated time.
    const int blocksPerDrain = static_cast<int>(0.05 * sr / kBlock); // 300
    const int totalBlocks = static_cast<int>(6.0 * sr / kBlock);
    bool allAccepted = true;
    for (int b = 0; b < totalBlocks; ++b) {
        const double t = b * static_cast<double>(kBlock) / sr;
        const bool clipped = t > 2.0 && t < 3.0;
        for (int i = 0; i < kBlock; ++i) {
            float v = 0.0f;
            if (clipped) {
                v = ((clipCounter++ / 160) % 2 == 0) ? 1.0f : -1.0f;
            } else {
                v = 0.3f * static_cast<float>(std::sin(phase));
                phase += 2.0 * juce::MathConstants<double>::pi * 220.0 / sr;
            }
            buf.setSample(0, i, v);
            buf.setSample(1, i, v);
        }
        if (!analyzer.pushBlock(buf.getArrayOfReadPointers(), 2, kBlock, t, true, true, sr)) allAccepted = false;
        if ((b + 1) % blocksPerDrain == 0) analyzer.drainOnce();
    }
    analyzer.drainOnce();

    CHECK(allAccepted);
    CHECK(analyzer.droppedSlots() == 0);
    CHECK(analyzer.windowsMeasured() >= 1);
}

TEST_CASE("pushing tiny blocks never allocates (MED-03)", "[plugin][cedaw3][med03][cq03]")
{
    LiveAnalysisFifo fifo;
    juce::AudioBuffer<float> buf(2, 16);
    buf.clear();
    LiveAnalysisFifo::Slot slot;
    khensu::test::resetViolations();
    {
        khensu::test::ScopedAllocationGuard guard;
        for (int b = 0; b < 2048; ++b)
            fifo.push(buf.getArrayOfReadPointers(), 2, 16, b * 16.0 / 48000.0, 48000.0);
    }
    CHECK(khensu::test::violationCount() == 0);
    CHECK(fifo.droppedSlots() == 0);
    int popped = 0;
    while (fifo.pop(slot)) popped += slot.numSamples;
    CHECK(popped == 2048 * 16);
}
