// tests/plugin/CaptureRecorderLimitsTest.cpp
// HIGH-04: a capture is capped (kMaxCaptureSeconds at the session rate) and
// arm() reports why it refused instead of allocating gigabytes or throwing.
// LOW-08: a cancel during recording is never overwritten by the audio thread.
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/CaptureRecorder.h"
#include "AllocationGuard.h"

#include <khensu/session/PluginCapture.h>

#include <atomic>
#include <chrono>
#include <thread>

using khensu::copilot::CaptureRecorder;
using ArmResult = CaptureRecorder::ArmResult;
using State = CaptureRecorder::State;

namespace {
juce::AudioBuffer<float> block(int channels, int n, float value)
{
    juce::AudioBuffer<float> b(channels, n);
    for (int ch = 0; ch < channels; ++ch)
        juce::FloatVectorOperations::fill(b.getWritePointer(ch), value, n);
    return b;
}
} // namespace

TEST_CASE("a capture longer than the cap is refused without allocating (HIGH-04)", "[plugin][capture][high04]")
{
    namespace pc = khensu::plugin_capture;
    CaptureRecorder rec;

    // The audit's case: a 4096-beat loop at 60 BPM and 192 kHz is 68 minutes.
    const auto huge = pc::samplesForBeats(4096.0, 60.0, 192000.0);
    CHECK_FALSE(rec.arm(huge, 2, 192000.0));
    CHECK(rec.lastArmResult() == ArmResult::TooLong);
    CHECK(rec.state() == State::Idle);
    CHECK(rec.buffer().getNumSamples() == 0); // nothing was allocated
    // Without the session rate the 48 kHz cap applies, which refuses it too.
    CHECK_FALSE(rec.arm(huge, 2));
    CHECK(rec.lastArmResult() == ArmResult::TooLong);

    // The cap is kMaxCaptureSeconds at the session rate.
    CHECK(CaptureRecorder::maxCaptureSamples(48000.0) == static_cast<juce::int64>(15 * 60 * 48000));
    CHECK(CaptureRecorder::maxCaptureSamples(0.0) == CaptureRecorder::maxCaptureSamples(48000.0));
    CHECK(CaptureRecorder::maxCaptureSamples(96000.0) == 2 * CaptureRecorder::maxCaptureSamples(48000.0));
    // An absurd rate cannot overflow the buffer's int length.
    CHECK(CaptureRecorder::maxCaptureSamples(1.0e12) <= (static_cast<juce::int64>(1) << 30));
    CHECK_FALSE(rec.arm(CaptureRecorder::maxCaptureSamples(96000.0) + 1, 2, 96000.0));
    CHECK(rec.lastArmResult() == ArmResult::TooLong);

    // 16 bars at 120 BPM is well inside it.
    REQUIRE(rec.arm(pc::samplesForBars(16, 120.0, 48000.0), 2, 48000.0));
    CHECK(rec.lastArmResult() == ArmResult::None);
    CHECK(rec.buffer().getNumSamples() == 32 * 48000);

    // A busy recorder and an empty request say why.
    CHECK_FALSE(rec.arm(1000, 2, 48000.0));
    CHECK(rec.lastArmResult() == ArmResult::Busy);
    rec.cancel();
    CHECK_FALSE(rec.arm(0, 2, 48000.0));
    CHECK(rec.lastArmResult() == ArmResult::Invalid);
}

TEST_CASE("a capture records at most two channels (HIGH-04)", "[plugin][capture][high04]")
{
    CaptureRecorder rec;
    REQUIRE(rec.arm(256, 8, 48000.0));
    CHECK(rec.buffer().getNumChannels() == CaptureRecorder::kMaxCaptureChannels);
}

TEST_CASE("a finished capture is moved out, not copied (HIGH-04)", "[plugin][capture][high04]")
{
    CaptureRecorder rec;
    CHECK(rec.takeRecording().getNumSamples() == 0); // nothing recorded yet
    REQUIRE(rec.arm(300, 2, 48000.0));
    rec.process(block(2, 200, 0.5f), true);
    CHECK(rec.takeRecording().getNumSamples() == 0); // still recording
    rec.process(block(2, 200, 0.5f), true);
    REQUIRE(rec.state() == State::Done);
    REQUIRE(rec.recordedSamples() == 300);

    auto audio = rec.takeRecording();
    CHECK(audio.getNumChannels() == 2);
    CHECK(audio.getNumSamples() == 300);
    CHECK(audio.getSample(1, 299) == 0.5f);
    CHECK(rec.state() == State::Idle);
    CHECK(rec.buffer().getNumSamples() == 0);

    // The recorder arms again after the move.
    REQUIRE(rec.arm(128, 2, 48000.0));
    const auto input = block(2, 64, 0.1f); // built outside the guard: only process() is measured
    khensu::test::resetViolations();
    {
        khensu::test::ScopedAllocationGuard guard;
        rec.process(input, true);
    }
    CHECK(khensu::test::violationCount() == 0);
}

TEST_CASE("a cancel landing while the audio thread records always wins (LOW-08)", "[plugin][capture][low08]")
{
    CaptureRecorder rec;
    std::atomic<bool> stop{false};
    std::atomic<int> violations{0};

    // Audio thread: small blocks, so captures finish (Done) and playback
    // stops (Done / Armed) all the time - the transitions that used to be
    // plain stores.
    std::thread audio([&] {
        const auto b = block(2, 16, 0.25f);
        int n = 0;
        while (!stop.load()) {
            const bool playing = (n++ % 7) != 0;
            rec.process(b, playing);
        }
    });

    int cancels = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline && cancels < 3000) {
        const auto s = rec.state();
        if (s == State::Done) rec.reset();
        if (s == State::Idle || s == State::Done) {
            rec.arm(64, 2, 48000.0);
            continue;
        }
        if (s != State::Recording) {
            std::this_thread::yield();
            continue;
        }
        if (!rec.cancel()) continue; // it finished first: nothing was cancelled
        ++cancels;
        // From here the capture is cancelled: the audio thread may only take
        // it to Idle, never to Done (sent to the desktop) or Armed (re-armed).
        for (int i = 0; i < 50; ++i) {
            const auto after = rec.state();
            if (after == State::Done || after == State::Armed || after == State::Recording) {
                ++violations;
                break;
            }
            if (after == State::Idle) break;
            std::this_thread::yield();
        }
        // Let the audio thread finish the cancel before re-arming.
        for (int i = 0; i < 100000 && rec.state() == State::Cancelling; ++i)
            std::this_thread::yield();
    }
    stop.store(true);
    audio.join();

    CHECK(cancels > 0);
    CHECK(violations.load() == 0);
}
