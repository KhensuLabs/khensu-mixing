// tests/plugin/AraRegionRenderTest.cpp
// HIGH-01: the ARA playback renderer renders its playback regions from their
// audio sources instead of passing the host's (possibly silent) input
// through. The renderer is only compiled into KhensuCopilotARA, so this tests
// the region arithmetic and the allocation-free mixer it is built on.
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/ara/AraRegionRender.h"
#include "AllocationGuard.h"

#include <array>

using khensu::ara::render::mixRegionSlices;
using khensu::ara::render::RegionSlice;
using khensu::ara::render::RegionSpan;
using khensu::ara::render::sliceForBlock;

namespace {

RegionSpan span(juce::int64 playStart, juce::int64 playEnd, juce::int64 modStart, juce::int64 modEnd)
{
    RegionSpan s;
    s.playbackStart = playStart;
    s.playbackEnd = playEnd;
    s.modificationStart = modStart;
    s.modificationEnd = modEnd;
    return s;
}

RegionSlice slice(int startInBuffer, int numSamples, juce::int64 startInSource, std::size_t reader)
{
    RegionSlice s;
    s.startInBuffer = startInBuffer;
    s.numSamples = numSamples;
    s.startInSource = startInSource;
    s.readerIndex = reader;
    return s;
}

/// Source `r` holds 1000 * (r + 1) + n at sample n, on every channel, so a
/// rendered sample tells which source and position it came from.
float sourceValue(std::size_t reader, juce::int64 position)
{
    return static_cast<float>(1000 * static_cast<juce::int64>(reader + 1) + position);
}

/// A reader that fails for the readers listed in `failing`.
struct FakeReader {
    std::array<bool, 4> failing{};
    int calls = 0;

    bool operator()(const RegionSlice& s, juce::AudioBuffer<float>& dest, int destStart, juce::int64 sourceStart,
                    int count)
    {
        ++calls;
        if (failing[s.readerIndex]) {
            // A failed host read may leave garbage; the mixer must not use it.
            for (int ch = 0; ch < dest.getNumChannels(); ++ch)
                juce::FloatVectorOperations::fill(dest.getWritePointer(ch, destStart), 777.0f, count);
            return false;
        }
        for (int ch = 0; ch < dest.getNumChannels(); ++ch)
            for (int i = 0; i < count; ++i)
                dest.setSample(ch, destStart + i, sourceValue(s.readerIndex, sourceStart + i));
        return true;
    }
};

juce::AudioBuffer<float> filled(int channels, int samples, float value)
{
    juce::AudioBuffer<float> b(channels, samples);
    for (int ch = 0; ch < channels; ++ch)
        juce::FloatVectorOperations::fill(b.getWritePointer(ch), value, samples);
    return b;
}

} // namespace

TEST_CASE("a region slice maps song time onto source time (HIGH-01)", "[plugin][ara]")
{
    SECTION("region covers the whole block")
    {
        const auto s = sliceForBlock(2000, 512, span(1000, 5000, 200, 4200));
        REQUIRE(s.has_value());
        CHECK(s->startInBuffer == 0);
        CHECK(s->numSamples == 512);
        CHECK(s->startInSource == 1200); // 2000 - 1000 + 200
    }
    SECTION("region starts inside the block")
    {
        const auto s = sliceForBlock(2000, 512, span(2100, 3000, 0, 900));
        REQUIRE(s.has_value());
        CHECK(s->startInBuffer == 100);
        CHECK(s->numSamples == 412);
        CHECK(s->startInSource == 0);
    }
    SECTION("region ends inside the block")
    {
        const auto s = sliceForBlock(2000, 512, span(1000, 2100, 0, 1100));
        REQUIRE(s.has_value());
        CHECK(s->startInBuffer == 0);
        CHECK(s->numSamples == 100);
        CHECK(s->startInSource == 1000);
    }
    SECTION("the modification range clips a longer playback range")
    {
        const auto s = sliceForBlock(1400, 512, span(1000, 3000, 0, 500));
        REQUIRE(s.has_value());
        CHECK(s->startInBuffer == 0);
        CHECK(s->numSamples == 100);
        CHECK(s->startInSource == 400);
        CHECK_FALSE(sliceForBlock(1600, 512, span(1000, 3000, 0, 500)).has_value());
    }
    SECTION("no overlap, empty block or an inverted span render nothing")
    {
        CHECK_FALSE(sliceForBlock(2000, 512, span(0, 1000, 0, 1000)).has_value());
        CHECK_FALSE(sliceForBlock(2512, 512, span(2000, 2512, 0, 512)).has_value()); // end is exclusive
        CHECK_FALSE(sliceForBlock(2000, 0, span(0, 5000, 0, 5000)).has_value());
        CHECK_FALSE(sliceForBlock(2000, 512, span(3000, 1000, 0, 5000)).has_value());
    }
}

TEST_CASE("the renderer replaces the host audio with the regions, silence elsewhere (HIGH-01)", "[plugin][ara]")
{
    auto scratch = filled(2, 512, 0.0f);

    SECTION("no region in the block is silence, whatever the host sent")
    {
        auto out = filled(2, 256, 9.0f);
        FakeReader reader;
        const auto outcome = mixRegionSlices(out, scratch, nullptr, 0, reader);
        CHECK_FALSE(outcome.renderedAny);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 256; ++i)
                REQUIRE(out.getSample(ch, i) == 0.0f);
    }

    SECTION("one region in the middle of the block")
    {
        auto out = filled(2, 256, 9.0f);
        FakeReader reader;
        const std::array<RegionSlice, 1> slices{slice(64, 100, 5000, 0)};
        const auto outcome = mixRegionSlices(out, scratch, slices.data(), slices.size(), reader);
        CHECK(outcome.renderedAny);
        CHECK(outcome.allRead);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 256; ++i) {
                const float expected = (i >= 64 && i < 164) ? sourceValue(0, 5000 + i - 64) : 0.0f;
                REQUIRE(out.getSample(ch, i) == expected);
            }
    }
}

TEST_CASE("overlapping regions are summed, in scratch-sized pieces for a long block (HIGH-01)", "[plugin][ara]")
{
    auto out = filled(2, 256, 9.0f);
    auto scratch = filled(2, 64, 0.0f); // prepared block smaller than the host's block
    FakeReader reader;
    const std::array<RegionSlice, 2> slices{slice(0, 256, 0, 0), slice(32, 200, 500, 1)};
    const auto outcome = mixRegionSlices(out, scratch, slices.data(), slices.size(), reader);
    CHECK(outcome.allRead);
    CHECK(reader.calls == 1 + 4); // 200 samples through a 64-sample scratch
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 256; ++i) {
            float expected = sourceValue(0, i);
            if (i >= 32 && i < 232) expected += sourceValue(1, 500 + i - 32);
            REQUIRE(out.getSample(ch, i) == expected);
        }
}

TEST_CASE("a failed read is a silent dropout, never stale audio (HIGH-01)", "[plugin][ara]")
{
    auto scratch = filled(2, 512, 0.0f);

    SECTION("first region fails, the second still plays")
    {
        auto out = filled(2, 128, 9.0f);
        FakeReader reader;
        reader.failing[0] = true;
        const std::array<RegionSlice, 2> slices{slice(0, 128, 0, 0), slice(64, 64, 0, 1)};
        const auto outcome = mixRegionSlices(out, scratch, slices.data(), slices.size(), reader);
        CHECK_FALSE(outcome.allRead);
        for (int i = 0; i < 128; ++i) {
            const float expected = i < 64 ? 0.0f : sourceValue(1, i - 64);
            REQUIRE(out.getSample(0, i) == expected);
            REQUIRE(out.getSample(1, i) == expected);
        }
    }

    SECTION("a later region fails and adds nothing")
    {
        auto out = filled(2, 128, 9.0f);
        FakeReader reader;
        reader.failing[1] = true;
        const std::array<RegionSlice, 2> slices{slice(0, 128, 0, 0), slice(0, 128, 0, 1)};
        const auto outcome = mixRegionSlices(out, scratch, slices.data(), slices.size(), reader);
        CHECK_FALSE(outcome.allRead);
        for (int i = 0; i < 128; ++i)
            REQUIRE(out.getSample(0, i) == sourceValue(0, i));
    }
}

TEST_CASE("region rendering never allocates on the audio thread (HIGH-01)", "[plugin][ara][realtime]")
{
    auto out = filled(2, 512, 9.0f);
    auto scratch = filled(2, 128, 0.0f);
    FakeReader reader;
    const std::array<RegionSpan, 3> spans{span(0, 100000, 0, 100000), span(4100, 9000, 0, 4900),
                                          span(4000, 4300, 700, 1000)};
    std::array<RegionSlice, 3> slices{};

    khensu::test::resetViolations();
    std::size_t count = 0;
    {
        khensu::test::ScopedAllocationGuard guard;
        for (std::size_t r = 0; r < spans.size(); ++r)
            if (auto s = sliceForBlock(4000, out.getNumSamples(), spans[r])) {
                s->readerIndex = r;
                slices[count++] = *s;
            }
        mixRegionSlices(out, scratch, slices.data(), count, reader);
    }
    CHECK(khensu::test::violationCount() == 0);
    CHECK(count == 3);
}
