// tests/plugin/PluginNeutralBypassTest.cpp
// Neutral settings leave the audio untouched, bit for bit, through the
// plugin's whole corrective path (CopilotCorrectiveDsp: filters, six EQ
// bands, de-esser, compressor, transient shaper, saturation, bass mono,
// width, output gain and the chain dry/wet). The path declares no latency,
// so output == input sample for sample.
//   exact   every stage off; chain mix 0 or 1; and these stages ON at neutral:
//           compressor ratio 1, de-esser range 0, transient shaper 0 / 0 dB,
//           saturation mix 0, width 1, output gain 0 dB.
//           EQ bands at gain 0 dB (bell / shelves, stereo and M/S; MH-1).
//   exempt  HPF / LPF and band kinds notch / high-pass / low-pass (no
//           neutral setting); bass mono (the side's low band is always
//           dropped); the multiband compressor at ratio 1 (its Linkwitz-
//           Riley split sums to an all-pass, not the input, and a ratio-1
//           short-circuit would jump in phase as the ratio leaves 1).
// The offline / live halves are tests/shared-core/test_chain_neutral_bypass.cpp.
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/CopilotCorrectiveDsp.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

using khensu::CopilotCorrectiveDsp;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
constexpr int kMaxBlock = 512;
constexpr int kSamples = 2 * 48000;

/// Every atomic a CopilotCorrectiveDsp is bound to, at the plugin defaults.
struct Params {
    std::atomic<float> chainMix{1.0f}, hpfOn{0}, hpfFreq{80}, lpfOn{0}, lpfFreq{18000}, compOn{0}, compThreshDb{-18},
        compRatio{4}, compAttackMs{5}, compReleaseMs{100}, compMultiband{0}, compLowThreshDb{-18},
        compMidThreshDb{-18}, compHighThreshDb{-18}, crossoverLowFreq{200}, crossoverHighFreq{2500}, outGainDb{0},
        deessOn{0}, deessFreq{6500}, deessThreshDb{-30}, deessRangeDb{6};
    struct Band {
        std::atomic<float> on{0}, freq{1000}, gainDb{0}, q{1}, type{0}, kind{0}, mode{0}, dynOn{0}, dynThreshDb{-30},
            dynRangeDb{6}, dynAttackMs{5}, dynReleaseMs{120};
    };
    std::array<Band, 6> bands;
    std::atomic<float> tsOn{0}, tsAttackDb{0}, tsSustainDb{0}, tsAttackMs{3}, tsReleaseMs{200}, satOn{0},
        satDriveDb{6}, satWarmth{0.5f}, satMix{1}, satTrimDb{0}, bassMonoOn{0}, bassMonoFreq{120}, widthOn{0},
        widthAmount{1};

    CopilotCorrectiveDsp::Parameters bind()
    {
        CopilotCorrectiveDsp::Parameters p;
        p.chainMix = &chainMix;
        p.hpfOn = &hpfOn;
        p.hpfFreq = &hpfFreq;
        p.lpfOn = &lpfOn;
        p.lpfFreq = &lpfFreq;
        p.eqOn = &bands[0].on;
        p.eqFreq = &bands[0].freq;
        p.eqGainDb = &bands[0].gainDb;
        p.eqQ = &bands[0].q;
        p.eqType = &bands[0].type;
        p.eq2On = &bands[1].on;
        p.eq2Freq = &bands[1].freq;
        p.eq2GainDb = &bands[1].gainDb;
        p.eq2Q = &bands[1].q;
        p.eq2Type = &bands[1].type;
        p.eq3On = &bands[2].on;
        p.eq3Freq = &bands[2].freq;
        p.eq3GainDb = &bands[2].gainDb;
        p.eq3Q = &bands[2].q;
        p.eq3Type = &bands[2].type;
        p.compOn = &compOn;
        p.compThreshDb = &compThreshDb;
        p.compRatio = &compRatio;
        p.compAttackMs = &compAttackMs;
        p.compReleaseMs = &compReleaseMs;
        p.compMultiband = &compMultiband;
        p.compLowThreshDb = &compLowThreshDb;
        p.compMidThreshDb = &compMidThreshDb;
        p.compHighThreshDb = &compHighThreshDb;
        p.crossoverLowFreq = &crossoverLowFreq;
        p.crossoverHighFreq = &crossoverHighFreq;
        p.outGainDb = &outGainDb;
        p.deessOn = &deessOn;
        p.deessFreq = &deessFreq;
        p.deessThreshDb = &deessThreshDb;
        p.deessRangeDb = &deessRangeDb;
        for (size_t i = 0; i < bands.size(); ++i) {
            auto& b = p.bands[i];
            if (i >= 3) {
                b.on = &bands[i].on;
                b.freq = &bands[i].freq;
                b.gainDb = &bands[i].gainDb;
                b.q = &bands[i].q;
                b.type = &bands[i].type;
            }
            b.kind = &bands[i].kind;
            b.mode = &bands[i].mode;
            b.dynOn = &bands[i].dynOn;
            b.dynThreshDb = &bands[i].dynThreshDb;
            b.dynRangeDb = &bands[i].dynRangeDb;
            b.dynAttackMs = &bands[i].dynAttackMs;
            b.dynReleaseMs = &bands[i].dynReleaseMs;
        }
        p.tsOn = &tsOn;
        p.tsAttackDb = &tsAttackDb;
        p.tsSustainDb = &tsSustainDb;
        p.tsAttackMs = &tsAttackMs;
        p.tsReleaseMs = &tsReleaseMs;
        p.satOn = &satOn;
        p.satDriveDb = &satDriveDb;
        p.satWarmth = &satWarmth;
        p.satMix = &satMix;
        p.satTrimDb = &satTrimDb;
        p.bassMonoOn = &bassMonoOn;
        p.bassMonoFreq = &bassMonoFreq;
        p.widthOn = &widthOn;
        p.widthAmount = &widthAmount;
        return p;
    }
};

/// Deterministic stereo programme: sines plus LCG noise, peak < 0.7.
std::array<std::vector<float>, 2> testSignal()
{
    std::array<std::vector<float>, 2> ch;
    for (auto& c : ch) c.resize(static_cast<size_t>(kSamples));
    std::uint32_t seed = 0xC0FFEEu;
    const auto noise = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 16777216.0 * 2.0 - 1.0;
    };
    for (int i = 0; i < kSamples; ++i) {
        const double t = i / kRate;
        ch[0][static_cast<size_t>(i)] = static_cast<float>(0.4 * std::sin(2.0 * kPi * 1000.0 * t) +
                                                           0.1 * std::sin(2.0 * kPi * 7500.0 * t) + 0.05 * noise());
        ch[1][static_cast<size_t>(i)] = static_cast<float>(0.3 * std::sin(2.0 * kPi * 110.0 * t + 0.4) +
                                                           0.1 * std::sin(2.0 * kPi * 5000.0 * t) + 0.05 * noise());
    }
    return ch;
}

/// Runs the signal through `params` in varying block sizes; the number of
/// output samples that differ from the input.
long long differingSamples(Params& params)
{
    CopilotCorrectiveDsp dsp;
    dsp.bindParameters(params.bind());
    dsp.prepareToPlay(kRate, kMaxBlock, 2);
    const auto in = testSignal();
    constexpr int kSizes[] = {kMaxBlock, 1, 37, 256, 500, 32, 31, 129};
    long long differ = 0;
    size_t k = 0;
    for (int pos = 0; pos < kSamples;) {
        const int len = std::min(kSizes[k++ % (sizeof(kSizes) / sizeof(kSizes[0]))], kSamples - pos);
        juce::AudioBuffer<float> buffer(2, len);
        for (int c = 0; c < 2; ++c)
            buffer.copyFrom(c, 0, in[static_cast<size_t>(c)].data() + pos, len);
        dsp.process(buffer, false, len);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < len; ++i)
                if (buffer.getSample(c, i) != in[static_cast<size_t>(c)][static_cast<size_t>(pos + i)]) ++differ;
        pos += len;
    }
    return differ;
}
} // namespace

TEST_CASE("Plugin corrective path with every stage off is bit-exact", "[plugin][neutral]")
{
    Params params;
    SECTION("fully wet") { CHECK(differingSamples(params) == 0); }
    SECTION("fully dry")
    {
        params.chainMix = 0.0f;
        CHECK(differingSamples(params) == 0);
    }
}

TEST_CASE("Plugin stages on at neutral settings are bit-exact", "[plugin][neutral]")
{
    Params params;
    SECTION("compressor at ratio 1")
    {
        params.compOn = 1.0f;
        params.compRatio = 1.0f;
        params.compThreshDb = -60.0f;
        CHECK(differingSamples(params) == 0);
    }
    SECTION("de-esser with no range")
    {
        params.deessOn = 1.0f;
        params.deessThreshDb = -60.0f;
        params.deessRangeDb = 0.0f;
        CHECK(differingSamples(params) == 0);
    }
    SECTION("transient shaper at 0 dB attack and sustain")
    {
        params.tsOn = 1.0f;
        CHECK(differingSamples(params) == 0);
    }
    SECTION("saturation at mix 0")
    {
        params.satOn = 1.0f;
        params.satDriveDb = 12.0f;
        params.satMix = 0.0f;
        CHECK(differingSamples(params) == 0);
    }
    SECTION("width at 1")
    {
        params.widthOn = 1.0f;
        params.widthAmount = 1.0f;
        CHECK(differingSamples(params) == 0);
    }
    SECTION("all of them at once")
    {
        params.compOn = 1.0f;
        params.compRatio = 1.0f;
        params.deessOn = 1.0f;
        params.deessRangeDb = 0.0f;
        params.tsOn = 1.0f;
        params.satOn = 1.0f;
        params.satMix = 0.0f;
        params.widthOn = 1.0f;
        CHECK(differingSamples(params) == 0);
    }
}

// MH-1: RealtimeEqBand bypasses exactly at gain 0 dB.
TEST_CASE("Plugin EQ bands on at gain 0 are bit-exact", "[plugin][neutral]")
{
    for (int type = 0; type <= 2; ++type) {
        for (int mode = 0; mode <= 2; ++mode) {
            INFO("type " << type << " mode " << mode);
            Params params;
            for (auto& b : params.bands) {
                b.on = 1.0f;
                b.gainDb = 0.0f;
                b.type = static_cast<float>(type);
                b.mode = static_cast<float>(mode);
            }
            CHECK(differingSamples(params) == 0);
        }
    }
}
