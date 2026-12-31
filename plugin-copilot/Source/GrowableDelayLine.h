// plugin-copilot/Source/GrowableDelayLine.h
// FIX-14: a dry-compensation delay line whose capacity can grow while audio
// runs. The control thread allocates a bigger line and posts it; the audio
// thread adopts it at a block boundary and hands the old one back; the
// control thread frees it. The audio thread never allocates, frees or locks.
//
// The line is an exact integer ring we own (not juce::dsp::DelayLine) so a
// grown line can take over the old one's history with two bounded copies
// (LOW-06): before, a grown line started silent and the dry side it fed
// played up to its whole delay of silence.
#pragma once

#include <JuceHeader.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace khensu::copilot {

class GrowableDelayLine {
  public:
    GrowableDelayLine() = default;
    ~GrowableDelayLine() { releaseAll(); }
    GrowableDelayLine(const GrowableDelayLine&) = delete;
    GrowableDelayLine& operator=(const GrowableDelayLine&) = delete;

    /// Not concurrent with process(): (re)allocates the active line with room
    /// for `capacitySamples` of delay and drops anything pending.
    void prepare(double sampleRate, int blockSize, int channels, int capacitySamples)
    {
        const juce::SpinLock::ScopedLockType sl(controlLock_);
        sampleRate_ = sampleRate;
        juce::ignoreUnused(blockSize); // the ring needs no block size
        channels_ = juce::jmax(1, channels);
        releaseAll();
        active_ = makeLine(juce::jmax(1, capacitySamples)).release();
        activeCap_.store(active_->capacity, std::memory_order_release);
        reserved_.store(active_->capacity, std::memory_order_release);
    }

    /// Control thread: makes sure a line with room for `samples` of delay
    /// exists or is on its way. Allocates only when growing. Returns the
    /// capacity the line will have once the audio thread adopts it.
    int reserve(int samples)
    {
        const juce::SpinLock::ScopedLockType sl(controlLock_);
        reapRetiredLocked();
        if (active_ == nullptr || samples <= reserved_.load(std::memory_order_acquire))
            return reserved_.load(std::memory_order_acquire);
        // Headroom so a plugin creeping up by a few samples doesn't realloc.
        const int capacity = samples + static_cast<int>(std::ceil(sampleRate_ * 0.25));
        auto line = makeLine(capacity);
        delete pending_.exchange(line.release(), std::memory_order_acq_rel);
        reserved_.store(capacity, std::memory_order_release);
        return capacity;
    }

    /// Control thread: frees a line the audio thread has handed back.
    void reapRetired()
    {
        const juce::SpinLock::ScopedLockType sl(controlLock_);
        reapRetiredLocked();
    }

    /// Capacity reserved so far: what latency reporting may rely on.
    int reservedCapacity() const noexcept { return reserved_.load(std::memory_order_acquire); }

    // ---- audio thread ------------------------------------------------------

    /// Adopts a pending bigger line, if any. Call once at the start of a
    /// block. The new line carries the old one's history (LOW-06): its newest
    /// min(old, new capacity) samples per channel, copied with at most two
    /// memcpys per channel (bounded, allocation-free, once per growth), so a
    /// delay the old line could serve plays on without a gap.
    void adoptPending() noexcept
    {
        if (retired_.load(std::memory_order_acquire) != nullptr) return; // previous swap not reaped yet
        if (auto* next = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
            if (active_ != nullptr) carryHistory(*active_, *next);
            retired_.store(active_, std::memory_order_release);
            active_ = next;
            activeCap_.store(active_->capacity, std::memory_order_release);
        }
    }

    /// Capacity of the line the audio thread is using now (atomic, Audit L-10).
    int activeCapacity() const noexcept { return activeCap_.load(std::memory_order_acquire); }

    /// Delays `samples` in place on `channel` by `delay` samples (clamped to
    /// the active capacity).
    void process(int channel, float* samples, int numSamples, int delay) noexcept
    {
        if (active_ == nullptr || channel < 0 || channel >= channels_) return;
        auto& box = *active_;
        const int size = box.size;
        float* ring = box.data.data() + static_cast<size_t>(channel) * static_cast<size_t>(size);
        int w = box.writePos[static_cast<size_t>(channel)];
        const int d = juce::jlimit(0, box.capacity, delay);
        for (int i = 0; i < numSamples; ++i) {
            ring[w] = samples[i];
            int r = w - d;
            if (r < 0) r += size;
            samples[i] = ring[r];
            if (++w >= size) w = 0;
        }
        box.writePos[static_cast<size_t>(channel)] = w;
    }

    /// LOW-04: like process(), but crossfades linearly from a read `fromDelay`
    /// samples back to one `toDelay` samples back, `fadePos` samples into a
    /// fade `fadeLength` samples long (all `toDelay` once past its end).
    /// Moving the delay this way never steps the waveform the way a jump of
    /// the read position does.
    void processCrossfade(int channel, float* samples, int numSamples, int fromDelay, int toDelay, int fadePos,
                          int fadeLength) noexcept
    {
        if (active_ == nullptr || channel < 0 || channel >= channels_) return;
        auto& box = *active_;
        const int size = box.size;
        float* ring = box.data.data() + static_cast<size_t>(channel) * static_cast<size_t>(size);
        int w = box.writePos[static_cast<size_t>(channel)];
        const int a = juce::jlimit(0, box.capacity, fromDelay);
        const int b = juce::jlimit(0, box.capacity, toDelay);
        const int len = juce::jmax(1, fadeLength);
        const float step = 1.0f / static_cast<float>(len);
        for (int i = 0; i < numSamples; ++i) {
            ring[w] = samples[i];
            int ra = w - a;
            int rb = w - b;
            if (ra < 0) ra += size;
            if (rb < 0) rb += size;
            const int p = fadePos + i;
            const float t = p >= len ? 1.0f : static_cast<float>(p + 1) * step;
            const float x0 = ring[ra];
            samples[i] = x0 + t * (ring[rb] - x0);
            if (++w >= size) w = 0;
        }
        box.writePos[static_cast<size_t>(channel)] = w;
    }

    void reset() noexcept
    {
        if (active_ == nullptr) return;
        std::fill(active_->data.begin(), active_->data.end(), 0.0f);
        std::fill(active_->writePos.begin(), active_->writePos.end(), 0);
    }

  private:
    /// One ring of `size` = capacity + 1 samples per channel (a delay of
    /// `capacity` reads the oldest slot), channel-major in `data`.
    struct Box {
        std::vector<float> data;
        std::vector<int> writePos;
        int size = 1;
        int capacity = 0;
    };

    std::unique_ptr<Box> makeLine(int capacity) const
    {
        auto box = std::make_unique<Box>();
        box->capacity = juce::jmax(0, capacity);
        box->size = box->capacity + 1;
        box->data.assign(static_cast<size_t>(channels_) * static_cast<size_t>(box->size), 0.0f);
        box->writePos.assign(static_cast<size_t>(channels_), 0);
        return box;
    }

    /// Audio thread: copies the newest min(old, new capacity) samples of each
    /// channel of `from` into the (silent, freshly made) `to`, oldest first,
    /// and leaves `to`'s write position just after them.
    void carryHistory(const Box& from, Box& to) const noexcept
    {
        const int count = juce::jmin(from.capacity, to.capacity);
        if (count <= 0) return;
        const int fromSize = from.size;
        for (int c = 0; c < channels_; ++c) {
            const float* src = from.data.data() + static_cast<size_t>(c) * static_cast<size_t>(fromSize);
            float* dst = to.data.data() + static_cast<size_t>(c) * static_cast<size_t>(to.size);
            int start = from.writePos[static_cast<size_t>(c)] - count;
            if (start < 0) start += fromSize;
            const int first = juce::jmin(count, fromSize - start);
            std::memcpy(dst, src + start, static_cast<size_t>(first) * sizeof(float));
            if (count > first) std::memcpy(dst + first, src, static_cast<size_t>(count - first) * sizeof(float));
            to.writePos[static_cast<size_t>(c)] = count % to.size;
        }
    }

    void reapRetiredLocked() { delete retired_.exchange(nullptr, std::memory_order_acq_rel); }

    void releaseAll()
    {
        delete pending_.exchange(nullptr, std::memory_order_acq_rel);
        delete retired_.exchange(nullptr, std::memory_order_acq_rel);
        delete active_;
        active_ = nullptr;
        activeCap_.store(0, std::memory_order_release);
        reserved_.store(0, std::memory_order_release);
    }

    juce::SpinLock controlLock_; // control threads only
    double sampleRate_ = 44100.0;
    int channels_ = 2;
    Box* active_ = nullptr; // audio thread (and prepare)
    std::atomic<Box*> pending_{nullptr};
    std::atomic<Box*> retired_{nullptr};
    std::atomic<int> activeCap_{0};
    std::atomic<int> reserved_{0};
};

} // namespace khensu::copilot
