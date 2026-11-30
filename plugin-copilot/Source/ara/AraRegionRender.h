#pragma once

// HIGH-01: the arithmetic of the ARA playback renderer, free of ARA types so
// KhensuPluginTests (built from the non-ARA KhensuCopilot target) can test it.
//
// An ARA2 playback renderer REPLACES the host's audio for the playback
// regions assigned to it (juce::ARARenderer::processBlock: "ARAPlaybackRenderers
// will replace the sample data"); a host that has assigned a region to the
// renderer need not play that region itself. So the renderer reads each
// region's audio source for the block's time range and writes it into the
// output, silence elsewhere - as JUCE's ARAPluginDemo PlaybackRenderer does.
// The Copilot declares kARAPlaybackTransformationNoChanges, so a region maps
// its source 1:1 (no stretch): song sample t plays source sample
// t - playbackStart + modificationStart.
//
// Real-time contract: sliceForBlock and mixRegionSlices never allocate or
// lock. The scratch buffer is sized in prepareToPlay; a block longer than it
// is mixed in scratch-sized pieces, so an oversized host block still renders.

#include <JuceHeader.h>

#include <algorithm>
#include <cstddef>
#include <optional>

namespace khensu::ara::render {

/// One playback region in samples at the playback rate (no time stretch).
struct RegionSpan {
    juce::int64 playbackStart = 0;     ///< song time, inclusive
    juce::int64 playbackEnd = 0;       ///< song time, exclusive
    juce::int64 modificationStart = 0; ///< source samples, inclusive
    juce::int64 modificationEnd = 0;   ///< source samples, exclusive
};

/// What one region contributes to one block.
struct RegionSlice {
    int startInBuffer = 0;
    int numSamples = 0;
    juce::int64 startInSource = 0;
    std::size_t readerIndex = 0; ///< caller's reader for the region's source
};

/// The part of [blockStart, blockStart + numSamples) the region plays, and
/// where in its source that part starts; nullopt when it plays none of it.
inline std::optional<RegionSlice> sliceForBlock(juce::int64 blockStart, int numSamples, const RegionSpan& span) noexcept
{
    if (numSamples <= 0) return std::nullopt;
    using Range = juce::Range<juce::int64>;
    const auto block = Range::withStartAndLength(blockStart, numSamples);
    const Range playback{span.playbackStart, std::max(span.playbackStart, span.playbackEnd)};
    auto renderRange = block.getIntersectionWith(playback);
    if (renderRange.isEmpty()) return std::nullopt;

    // The modification range laid onto the song from the region start clips
    // a region whose playback range is longer than its source slice.
    const Range modification{span.modificationStart, std::max(span.modificationStart, span.modificationEnd)};
    const juce::int64 sourceOffset = modification.getStart() - playback.getStart();
    renderRange = renderRange.getIntersectionWith(modification.movedToStartAt(playback.getStart()));
    if (renderRange.isEmpty()) return std::nullopt;

    RegionSlice slice;
    slice.startInBuffer = static_cast<int>(renderRange.getStart() - blockStart);
    slice.numSamples = static_cast<int>(renderRange.getLength());
    slice.startInSource = renderRange.getStart() + sourceOffset;
    return slice;
}

struct MixOutcome {
    bool renderedAny = false; ///< at least one region was written
    bool allRead = true;      ///< every read succeeded (false: a dropout was silenced)
};

/// Replaces `out` with the sum of the slices' audio; silence where no slice
/// plays. read(slice, dest, destStart, sourceStart, numSamples) -> bool
/// fills dest[destStart, destStart + numSamples) from the slice's source.
/// The first slice is read straight into `out`; the others go through
/// `scratch` (at most scratch.getNumSamples() at a time) and are added. A
/// failed read contributes silence. Never allocates.
template <typename ReadFn>
MixOutcome mixRegionSlices(juce::AudioBuffer<float>& out, juce::AudioBuffer<float>& scratch, const RegionSlice* slices,
                           std::size_t count, ReadFn&& read) noexcept
{
    MixOutcome outcome;
    const int numSamples = out.getNumSamples();
    if (slices == nullptr || count == 0 || numSamples <= 0) {
        out.clear();
        return outcome;
    }

    const auto& first = slices[0];
    if (first.startInBuffer > 0) out.clear(0, std::min(first.startInBuffer, numSamples));
    const int firstEnd = first.startInBuffer + first.numSamples;
    if (firstEnd < numSamples) out.clear(firstEnd, numSamples - firstEnd);
    if (first.numSamples > 0 && !read(first, out, first.startInBuffer, first.startInSource, first.numSamples)) {
        out.clear(first.startInBuffer, first.numSamples);
        outcome.allRead = false;
    }
    outcome.renderedAny = true;

    const int channels = std::min(out.getNumChannels(), scratch.getNumChannels());
    const int chunk = scratch.getNumSamples();
    for (std::size_t i = 1; i < count; ++i) {
        const auto& slice = slices[i];
        if (slice.numSamples <= 0) continue;
        if (chunk <= 0 || channels <= 0) {
            outcome.allRead = false;
            continue;
        }
        for (int done = 0; done < slice.numSamples;) {
            const int n = std::min(chunk, slice.numSamples - done);
            if (read(slice, scratch, 0, slice.startInSource + done, n)) {
                for (int ch = 0; ch < channels; ++ch)
                    out.addFrom(ch, slice.startInBuffer + done, scratch, ch, 0, n);
            } else {
                outcome.allRead = false;
            }
            done += n;
        }
    }
    return outcome;
}

} // namespace khensu::ara::render
