#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <vector>

namespace khensu::live {

/// Lock-free, single-producer / single-consumer handoff of audio from the
/// audio thread to the live-analysis worker (CE-DAW-3).
///
/// MED-03: the FIFO is sized in SAMPLES, not in blocks. Audio goes into one
/// sample ring of numSlots x kSlotSamples frames, and each pushed piece (a
/// block, split at kSlotSamples) adds one small header - host time, rate,
/// length, channels - to a separate header ring with kHeadersPerSlot entries
/// per slot. pop() hands the worker up to kSlotSamples frames at a time,
/// joining consecutive pieces that continue each other on the host timeline.
/// It used to hold one 512-frame slot per host block, however small, so
/// 32-sample blocks at 192 kHz overflowed it between two 50 ms drains and
/// the live windows never completed.
///
/// All storage is allocated once in the constructor, so push() never
/// allocates, locks or blocks: when the worker falls behind and the FIFO is
/// full the piece is dropped and counted (the worker then sees a time gap and
/// restarts its window, rather than measuring a spliced signal).
class LiveAnalysisFifo {
  public:
    static constexpr int kSlotSamples = 512;
    static constexpr int kMaxChannels = 2;
    /// Headers per slot of samples: room for blocks down to 32 frames.
    static constexpr int kHeadersPerSlot = 16;
    /// A piece within this of where the previous one ends continues it.
    static constexpr double kContiguityToleranceSec = 0.0005;

    struct Slot {
        double timeSec = 0.0;  ///< host timeline position of frame 0
        double sampleRate = 0.0;
        int numSamples = 0;
        int numChannels = 0;
        std::array<std::array<float, kSlotSamples>, kMaxChannels> data{};
    };

    explicit LiveAnalysisFifo(int numSlots = 192);

    /// THREAD_CONTEXT(AudioThread). Splits the block into pieces of at most
    /// kSlotSamples stamped with timeSec + offset / sampleRate. Returns false
    /// if any part was dropped.
    bool push(const float* const* channels, int numChannels, int numSamples, double timeSec,
              double sampleRate) noexcept;

    /// THREAD_CONTEXT(WorkerThread). Copies up to kSlotSamples of the oldest
    /// audio into `out`: the oldest piece plus the ones that continue it.
    bool pop(Slot& out) noexcept;

    /// Pieces waiting (one per pushed block of up to kSlotSamples).
    int numReady() const noexcept { return headers_.getNumReady(); }
    /// Slots of kSlotSamples frames the sample ring holds.
    int capacity() const noexcept { return numSlots_; }
    /// Pieces (blocks or slot-sized parts of a block) dropped because the
    /// FIFO was full.
    juce::int64 droppedSlots() const noexcept { return dropped_.load(std::memory_order_relaxed); }

  private:
    struct Header {
        double timeSec = 0.0;
        double sampleRate = 0.0;
        int numSamples = 0;
        int numChannels = 0;
    };

    void writeFrames(const float* const* channels, int numChannels, int offset, int count) noexcept;
    void readFrames(Slot& out, int destOffset, int count) noexcept;

    int numSlots_;
    juce::AudioBuffer<float> ring_;    ///< kMaxChannels x (numSlots x kSlotSamples)
    juce::AbstractFifo samples_;       ///< frames in ring_
    std::vector<Header> headerData_;
    juce::AbstractFifo headers_;       ///< entries in headerData_
    std::atomic<juce::int64> dropped_{0};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LiveAnalysisFifo)
};

} // namespace khensu::live
