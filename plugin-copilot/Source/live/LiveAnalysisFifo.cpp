#include "LiveAnalysisFifo.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace khensu::live {

LiveAnalysisFifo::LiveAnalysisFifo(int numSlots)
    : numSlots_(juce::jmax(2, numSlots)), ring_(kMaxChannels, numSlots_ * kSlotSamples),
      samples_(numSlots_ * kSlotSamples), headerData_(static_cast<size_t>(numSlots_ * kHeadersPerSlot)),
      headers_(numSlots_ * kHeadersPerSlot)
{
    ring_.clear();
}

void LiveAnalysisFifo::writeFrames(const float* const* channels, int numChannels, int offset, int count) noexcept
{
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    samples_.prepareToWrite(count, start1, size1, start2, size2);
    for (int c = 0; c < numChannels; ++c) {
        float* dest = ring_.getWritePointer(c);
        const float* src = channels[c] + offset;
        if (size1 > 0) std::memcpy(dest + start1, src, sizeof(float) * static_cast<size_t>(size1));
        if (size2 > 0) std::memcpy(dest + start2, src + size1, sizeof(float) * static_cast<size_t>(size2));
    }
    samples_.finishedWrite(size1 + size2);
}

void LiveAnalysisFifo::readFrames(Slot& out, int destOffset, int count) noexcept
{
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    samples_.prepareToRead(count, start1, size1, start2, size2);
    for (int c = 0; c < out.numChannels; ++c) {
        float* dest = out.data[static_cast<size_t>(c)].data() + destOffset;
        const float* src = ring_.getReadPointer(c);
        if (size1 > 0) std::memcpy(dest, src + start1, sizeof(float) * static_cast<size_t>(size1));
        if (size2 > 0) std::memcpy(dest + size1, src + start2, sizeof(float) * static_cast<size_t>(size2));
    }
    samples_.finishedRead(size1 + size2);
}

bool LiveAnalysisFifo::push(const float* const* channels, int numChannels, int numSamples, double timeSec,
                            double sampleRate) noexcept
{
    if (channels == nullptr || numChannels <= 0 || numSamples <= 0 || sampleRate <= 0.0) return true;
    const int chans = std::min(numChannels, kMaxChannels);
    bool complete = true;
    for (int offset = 0; offset < numSamples; offset += kSlotSamples) {
        const int count = std::min(kSlotSamples, numSamples - offset);
        // Both rings must have room, or nothing of this piece is written.
        if (samples_.getFreeSpace() < count || headers_.getFreeSpace() < 1) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            complete = false;
            continue;
        }
        // Frames first, then the header: once the worker sees the header,
        // its frames are already published.
        writeFrames(channels, chans, offset, count);
        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        headers_.prepareToWrite(1, start1, size1, start2, size2);
        auto& header = headerData_[static_cast<size_t>(size1 > 0 ? start1 : start2)];
        header.timeSec = timeSec + static_cast<double>(offset) / sampleRate;
        header.sampleRate = sampleRate;
        header.numSamples = count;
        header.numChannels = chans;
        headers_.finishedWrite(1);
    }
    return complete;
}

bool LiveAnalysisFifo::pop(Slot& out) noexcept
{
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    headers_.prepareToRead(1, start1, size1, start2, size2);
    if (size1 + size2 < 1) return false;
    const Header first = headerData_[static_cast<size_t>(size1 > 0 ? start1 : start2)];
    headers_.finishedRead(1);
    out.timeSec = first.timeSec;
    out.sampleRate = first.sampleRate;
    out.numChannels = first.numChannels;
    out.numSamples = 0;
    readFrames(out, 0, first.numSamples);
    out.numSamples = first.numSamples;

    // MED-03: join the pieces that continue this one, up to a full slot.
    for (;;) {
        headers_.prepareToRead(1, start1, size1, start2, size2);
        if (size1 + size2 < 1) break;
        const Header next = headerData_[static_cast<size_t>(size1 > 0 ? start1 : start2)];
        const double expected = out.timeSec + static_cast<double>(out.numSamples) / out.sampleRate;
        if (next.sampleRate != out.sampleRate || next.numChannels != out.numChannels
            || out.numSamples + next.numSamples > kSlotSamples
            || std::abs(next.timeSec - expected) > kContiguityToleranceSec)
            break; // left for the next pop
        headers_.finishedRead(1);
        readFrames(out, out.numSamples, next.numSamples);
        out.numSamples += next.numSamples;
    }
    return true;
}

} // namespace khensu::live
