// plugin-copilot/Source/CaptureRecorder.h
// FEAT-7: records what the host sends the plugin - the next N bars of
// playback, or the loop region - for a capture to the desktop app. The
// buffer is allocated when the capture is armed (message thread); the audio
// thread only copies into it, with no allocation or lock.
//
// HIGH-04: a capture is capped at kMaxCaptureSeconds (15 minutes) at the
// session's rate, and a failed allocation is reported (ArmResult::OutOfMemory)
// instead of throwing std::bad_alloc into the host's popup callback. A
// finished recording can be moved out with takeRecording() rather than copied.
// LOW-08: the audio thread leaves Recording only by compare-exchange, so a
// cancel() that lands while it is copying is never overwritten by Done/Armed.
#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include <new>
#include <utility>

namespace khensu::copilot {

class CaptureRecorder {
  public:
    enum class State : int {
        Idle = 0,
        Armed, ///< waiting for the host to play
        Recording,
        Done,       ///< the buffer holds recordedSamples() samples
        Cancelling, ///< asked to stop; the audio thread sets Idle
    };

    /// Why the last arm() call returned false (None after a successful arm).
    enum class ArmResult : int {
        None = 0,
        Invalid,     ///< 0 samples or 0 channels (tempo or sample rate unknown)
        Busy,        ///< a capture is armed or recording
        TooLong,     ///< longer than kMaxCaptureSeconds at the session rate
        OutOfMemory, ///< the buffer could not be allocated
    };

    /// HIGH-04: the longest capture, in seconds at the session's sample rate.
    /// 15 minutes of stereo float is 0.35 GB at 48 kHz, 1.4 GB at 192 kHz.
    static constexpr double kMaxCaptureSeconds = 15.0 * 60.0;
    /// The rate assumed for the cap when arm() is not told the session rate.
    static constexpr double kFallbackCapRate = 48000.0;
    /// Captures are mono or stereo; more channels are not recorded.
    static constexpr int kMaxCaptureChannels = 2;

    /// The most samples a capture may hold at `sampleRate` (kFallbackCapRate
    /// when 0 or unknown).
    static juce::int64 maxCaptureSamples(double sampleRate) noexcept
    {
        const double rate = sampleRate > 0.0 ? sampleRate : kFallbackCapRate;
        // Also bounded by what an AudioBuffer's int length can hold.
        return juce::jmin(static_cast<juce::int64>(kMaxCaptureSeconds * juce::jmin(rate, 1.0e6)),
                          static_cast<juce::int64>(1) << 30);
    }

    /// THREAD_CONTEXT(UIThread). Allocates `samples` x `channels` and waits for
    /// playback; false while a capture is armed or recording, for 0 samples,
    /// for a capture longer than kMaxCaptureSeconds at `sampleRate` (the
    /// 48 kHz cap when not given), or when the allocation fails -
    /// lastArmResult() says which. Never throws.
    bool arm(juce::int64 samples, int channels, double sampleRate = 0.0) noexcept
    {
        const auto s = state();
        if (samples <= 0 || channels <= 0) return failArm(ArmResult::Invalid);
        if (s != State::Idle && s != State::Done) return failArm(ArmResult::Busy);
        if (samples > maxCaptureSamples(sampleRate)) return failArm(ArmResult::TooLong);
        const int numChannels = juce::jmin(channels, kMaxCaptureChannels);
        try {
            // Release the previous recording first, so the old and the new
            // buffer are never held at once.
            buffer_ = juce::AudioBuffer<float>();
            // Cleared on purpose: touching every page here keeps first-touch
            // page faults off the audio thread.
            buffer_.setSize(numChannels, static_cast<int>(samples), false, true, false);
        } catch (const std::bad_alloc&) {
            buffer_ = juce::AudioBuffer<float>();
            target_ = 0;
            written_.store(0, std::memory_order_relaxed);
            reset(); // a Done capture's buffer is gone
            return failArm(ArmResult::OutOfMemory);
        }
        target_ = buffer_.getNumSamples();
        written_.store(0, std::memory_order_relaxed);
        lastArmResult_ = ArmResult::None;
        state_.store(static_cast<int>(State::Armed), std::memory_order_release);
        return true;
    }

    /// THREAD_CONTEXT(UIThread). Why the last arm() failed.
    ArmResult lastArmResult() const noexcept { return lastArmResult_; }

    /// THREAD_CONTEXT(UIThread). Stops an armed or running capture. True when
    /// it did (Armed -> Idle, or Recording -> Cancelling); false when there
    /// was nothing to stop - for instance the capture had just finished.
    bool cancel() noexcept
    {
        int armed = static_cast<int>(State::Armed);
        if (state_.compare_exchange_strong(armed, static_cast<int>(State::Idle))) return true;
        int recording = static_cast<int>(State::Recording);
        return state_.compare_exchange_strong(recording, static_cast<int>(State::Cancelling));
    }

    /// THREAD_CONTEXT(UIThread). Back to Idle after a finished capture was written.
    void reset() noexcept
    {
        int done = static_cast<int>(State::Done);
        state_.compare_exchange_strong(done, static_cast<int>(State::Idle));
    }

    /// THREAD_CONTEXT(UIThread). In state Done, moves the recording out (its
    /// first recordedSamples() samples are the capture) and returns to Idle,
    /// so the caller can hand it to a writer job without a second copy
    /// (HIGH-04). Read recordedSamples() first. Empty in any other state.
    juce::AudioBuffer<float> takeRecording() noexcept
    {
        if (state() != State::Done) return {};
        juce::AudioBuffer<float> out(std::move(buffer_));
        buffer_ = juce::AudioBuffer<float>();
        reset();
        return out;
    }

    /// THREAD_CONTEXT(AudioThread). Starts on playback; ends when full, or
    /// when playback stops with something recorded.
    void process(const juce::AudioBuffer<float>& block, bool hostPlaying) noexcept
    {
        int s = state_.load(std::memory_order_acquire);
        if (s == static_cast<int>(State::Cancelling)) {
            state_.compare_exchange_strong(s, static_cast<int>(State::Idle), std::memory_order_acq_rel);
            return;
        }
        if (s == static_cast<int>(State::Armed)) {
            if (!hostPlaying) return;
            if (!state_.compare_exchange_strong(s, static_cast<int>(State::Recording))) return;
            s = static_cast<int>(State::Recording);
        }
        if (s != static_cast<int>(State::Recording)) return;
        const auto written = written_.load(std::memory_order_relaxed);
        if (!hostPlaying) {
            leaveRecording(written > 0 ? State::Done : State::Armed);
            return;
        }
        const int n = static_cast<int>(juce::jmin<juce::int64>(block.getNumSamples(), target_ - written));
        const int channels = buffer_.getNumChannels();
        for (int ch = 0; ch < channels && n > 0; ++ch) {
            // A mono input fills every channel of the capture.
            const int src = juce::jmin(ch, block.getNumChannels() - 1);
            if (src >= 0) buffer_.copyFrom(ch, static_cast<int>(written), block, src, 0, n);
        }
        written_.store(written + n, std::memory_order_relaxed);
        if (written + n >= target_) leaveRecording(State::Done);
    }

    State state() const noexcept { return static_cast<State>(state_.load(std::memory_order_acquire)); }
    /// 0..1 of the capture recorded.
    double progress() const noexcept
    {
        return target_ > 0
                   ? static_cast<double>(written_.load(std::memory_order_relaxed)) / static_cast<double>(target_)
                   : 0.0;
    }
    juce::int64 recordedSamples() const noexcept { return written_.load(std::memory_order_relaxed); }
    /// THREAD_CONTEXT(UIThread). The recording, valid in state Done.
    const juce::AudioBuffer<float>& buffer() const noexcept { return buffer_; }

  private:
    bool failArm(ArmResult why) noexcept
    {
        lastArmResult_ = why;
        return false;
    }

    /// THREAD_CONTEXT(AudioThread). Recording -> `next`, unless the UI asked
    /// to cancel meanwhile (LOW-08): then the cancel wins and the state is Idle.
    void leaveRecording(State next) noexcept
    {
        int expected = static_cast<int>(State::Recording);
        if (state_.compare_exchange_strong(expected, static_cast<int>(next), std::memory_order_acq_rel)) return;
        if (expected == static_cast<int>(State::Cancelling))
            state_.compare_exchange_strong(expected, static_cast<int>(State::Idle), std::memory_order_acq_rel);
    }

    juce::AudioBuffer<float> buffer_;
    juce::int64 target_ = 0;
    std::atomic<juce::int64> written_{0};
    std::atomic<int> state_{static_cast<int>(State::Idle)};
    ArmResult lastArmResult_ = ArmResult::None; ///< UI thread only
};

} // namespace khensu::copilot
