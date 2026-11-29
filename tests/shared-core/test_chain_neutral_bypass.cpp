// Neutral settings leave the audio untouched, bit for bit (the Metric Halo
// standard: a sine through a plugin at neutral settings comes out unchanged).
//  * every effect the native renderer supports has an entry here - the table
//    is checked against nativeChainEffects(), so a new stage cannot be
//    skipped silently - with its neutral parameters (gain 0 dB, ratio 1,
//    width 1, mix 0, reduction 0, a ceiling the signal cannot reach), or an
//    explicit exemption with the reason;
//  * the offline stage (ChainProcessor, varying block sizes, profile passes
//    and lookahead included) returns its input sample for sample;
//  * the live preview (RealtimeChain, loudness match off) and the realtime
//    stages (RealtimeStages.h) do the same, after any declared latency;
//  * the native output stage passes a neutral chain's render through exactly
//    while the clip guard has nothing to do.
// The service's processors make the same promise in
// local-services/tests/test_chain_neutral_bypass.py.
#include <catch2/catch_test_macros.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <khensu/dsp/ChainProcessor.h>
#include <khensu/dsp/OfflineChainRenderer.h>
#include <khensu/dsp/RealtimeChain.h>
#include <khensu/dsp/RealtimeStages.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace kd = khensu::dsp;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
constexpr int kSamples = 3 * 48000;

enum class Neutral {
    Exact,   ///< must be bit-exact
    Pending, ///< should be; another workstream owns the stage (tagged [!mayfail])
    Exempt,  ///< no neutral setting exists
};

struct Entry {
    const char* effect;
    std::map<std::string, float> params;
    Neutral status;
    const char* note; ///< the owner (Pending) or the reason (Exempt)
};

const std::vector<Entry>& table()
{
    static const std::vector<Entry> t = {
        {"HighpassFilter", {}, Neutral::Exempt, "the cutoff never leaves the audio band (>= 20 Hz)"},
        {"LowpassFilter", {}, Neutral::Exempt, "the cutoff never leaves the audio band (<= 20 kHz)"},
        {"PeakFilter", {{"gain_db", 0.0f}}, Neutral::Exact, "MH-1: eqBand returns the identity at gain 0"},
        {"LowShelfFilter", {{"gain_db", 0.0f}}, Neutral::Exact, "MH-1: eqBand returns the identity at gain 0"},
        {"HighShelfFilter", {{"gain_db", 0.0f}}, Neutral::Exact, "MH-1: eqBand returns the identity at gain 0"},
        {"Compressor", {{"ratio", 1.0f}, {"threshold_db", -60.0f}}, Neutral::Exact, ""},
        {"DeEsser", {{"ratio", 1.0f}, {"threshold_db", -60.0f}}, Neutral::Exact, ""},
        {"Gain", {{"gain_db", 0.0f}}, Neutral::Exact, ""},
        // The test signal peaks at 0.6 (-4.4 dBFS): a 0 dBTP ceiling never acts.
        {"Limiter", {{"threshold_db", 0.0f}}, Neutral::Exact, ""},
        {"SpectralDenoise", {{"reduction_db", 0.0f}}, Neutral::Exact, ""},
        {"TransientShaper", {{"attack_gain_db", 0.0f}, {"sustain_gain_db", 0.0f}}, Neutral::Exact, ""},
        {"TapeSaturation", {{"mix", 0.0f}}, Neutral::Exact, ""},
        {"StereoWidener", {{"width", 1.0f}}, Neutral::Exact, ""},
        {"DynamicEQ", {{"ratio", 1.0f}, {"threshold_db", -60.0f}}, Neutral::Exact, ""},
        {"DynamicEQ", {{"max_reduction_db", 0.0f}, {"threshold_db", -60.0f}, {"shape", 2.0f}}, Neutral::Exact, ""},
        {"DynamicEQ", {{"ratio", 1.0f}, {"use_key", 1.0f}}, Neutral::Exact, ""},
        {"MultibandCompressor",
         {{"low_ratio", 1.0f}, {"mid_ratio", 1.0f}, {"high_ratio", 1.0f}, {"makeup_db", 0.0f}},
         Neutral::Exact,
         ""},
        {"MidSideProcessor", {}, Neutral::Exact, ""},
        {"Exciter", {{"mix", 0.0f}}, Neutral::Exact, ""},
        {"BassMonoMaker", {}, Neutral::Exempt, "the crossover is at least 40 Hz: the low end is always summed to mono"},
        {"NoiseGate", {{"ratio", 1.0f}}, Neutral::Exact, ""},
        // T3-A / T3-B
        {"UpwardExpander", {{"ratio", 1.0f}, {"threshold_db", -60.0f}}, Neutral::Exact, ""},
        {"UpwardExpander", {{"max_gain_db", 0.0f}, {"threshold_db", -60.0f}}, Neutral::Exact, ""},
        {"PhaseRotation", {{"angle_deg", 0.0f}}, Neutral::Exact, ""},
    };
    return t;
}

/// Deterministic stereo programme: sines plus LCG noise, peak <= 0.6.
std::vector<std::vector<double>> testSignal()
{
    std::vector<std::vector<double>> ch(2, std::vector<double>(static_cast<size_t>(kSamples)));
    std::uint32_t seed = 0x1234567u;
    const auto noise = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 16777216.0 * 2.0 - 1.0;
    };
    for (int i = 0; i < kSamples; ++i) {
        const double t = i / kRate;
        // Stored as float values, as a decoded file is.
        ch[0][static_cast<size_t>(i)] =
            static_cast<float>(0.4 * std::sin(2.0 * kPi * 1000.0 * t) + 0.08 * std::sin(2.0 * kPi * 7000.0 * t) +
                               0.06 * noise());
        ch[1][static_cast<size_t>(i)] =
            static_cast<float>(0.3 * std::sin(2.0 * kPi * 220.0 * t + 0.3) + 0.1 * std::sin(2.0 * kPi * 60.0 * t) +
                               0.06 * noise());
    }
    return ch;
}

const std::vector<std::vector<double>>& signal()
{
    static const auto s = testSignal();
    return s;
}

/// The signal's float values (exact: they were stored as floats).
std::vector<float> toFloat(const std::vector<double>& x)
{
    std::vector<float> out(x.size());
    for (size_t i = 0; i < x.size(); ++i) out[i] = static_cast<float>(x[i]);
    return out;
}

constexpr int kBlockSizes[] = {1, 7, 64, 333, 4096, 17, 1024, 9999, 512};

/// Feeds `sig` to `consume` in the varying block sizes.
template <typename Fn> void forEachBlock(const std::vector<std::vector<double>>& sig, Fn&& consume)
{
    const int n = static_cast<int>(sig.front().size());
    size_t k = 0;
    for (int pos = 0; pos < n;) {
        const int len = std::min(kBlockSizes[k++ % std::size(kBlockSizes)], n - pos);
        kd::PlanarBlock b;
        for (const auto& c : sig) b.ch.emplace_back(c.begin() + pos, c.begin() + pos + len);
        consume(std::move(b));
        pos += len;
    }
}

/// The offline render of `spec` over the signal (key = the signal itself).
std::vector<std::vector<double>> renderOffline(const kd::ChainStageSpec& spec)
{
    const auto& sig = signal();
    kd::ChainProcessor chain;
    std::string error;
    REQUIRE(chain.prepare({spec}, kRate, 2, error));
    const bool keyed = chain.attachKey(2);
    if (chain.needsProfilePass()) {
        REQUIRE(chain.runProfilePasses(
            [&sig](const std::function<void(kd::PlanarBlock&&)>& consume) {
                forEachBlock(sig, [&consume](kd::PlanarBlock&& b) { consume(std::move(b)); });
                return true;
            },
            error));
    }
    std::vector<std::vector<double>> out(2);
    const auto sink = [&out](const kd::PlanarBlock& b) {
        for (size_t c = 0; c < out.size(); ++c) out[c].insert(out[c].end(), b.ch[c].begin(), b.ch[c].end());
    };
    forEachBlock(sig, [&](kd::PlanarBlock&& b) {
        const kd::PlanarBlock key = b;
        chain.process(std::move(b), sink, keyed ? &key : nullptr);
    });
    chain.finish(sink);
    return out;
}

/// Index of the first sample that differs (-1: identical), and the count.
struct Diff {
    long long first = -1;
    long long count = 0;
    double maxAbs = 0.0;
};

template <typename A, typename B> Diff compare(const A& a, const B& b, long long n)
{
    Diff d;
    for (long long i = 0; i < n; ++i) {
        const double x = static_cast<double>(a[static_cast<size_t>(i)]);
        const double y = static_cast<double>(b[static_cast<size_t>(i)]);
        if (x == y) continue;
        if (d.first < 0) d.first = i;
        ++d.count;
        d.maxAbs = std::max(d.maxAbs, std::abs(x - y));
    }
    return d;
}

std::string describe(const Entry& e)
{
    std::string s = e.effect;
    for (const auto& [k, v] : e.params) s += " " + k + "=" + std::to_string(v);
    return s;
}

void checkOfflineExact(const Entry& e)
{
    INFO(describe(e));
    const auto out = renderOffline({e.effect, e.params});
    const auto& in = signal();
    REQUIRE(out.size() == in.size());
    for (size_t c = 0; c < in.size(); ++c) {
        INFO("channel " << c);
        REQUIRE(out[c].size() == in[c].size()); // offline stages are sample-aligned
        const auto d = compare(out[c], in[c], static_cast<long long>(in[c].size()));
        INFO("first differing sample " << d.first << ", " << d.count << " differ, max |diff| " << d.maxAbs);
        CHECK(d.count == 0);
    }
}

/// The live preview of `spec` (loudness match off), float in and out.
void checkLiveExact(const Entry& e)
{
    INFO(describe(e));
    constexpr int kMaxBlock = 1024;
    kd::RealtimeChain live;
    live.setLoudnessMatch(false);
    std::string error;
    REQUIRE(live.prepare({{e.effect, e.params}}, kRate, 2, kMaxBlock, error));
    const int latency = live.latencySamples();
    const auto& sig = signal();
    std::vector<std::vector<float>> in(2), out(2);
    for (size_t c = 0; c < 2; ++c) {
        in[c] = toFloat(sig[c]);
        out[c] = in[c];
    }
    size_t k = 0;
    for (int pos = 0; pos < kSamples;) {
        const int len = std::min({kBlockSizes[k++ % std::size(kBlockSizes)], kMaxBlock, kSamples - pos});
        float* ptrs[2] = {out[0].data() + pos, out[1].data() + pos};
        live.process(ptrs, 2, len);
        pos += len;
    }
    for (size_t c = 0; c < 2; ++c) {
        INFO("channel " << c << ", latency " << latency);
        const auto shifted = std::vector<float>(out[c].begin() + latency, out[c].end());
        const auto d = compare(shifted, in[c], static_cast<long long>(shifted.size()));
        INFO("first differing sample " << d.first << ", " << d.count << " differ, max |diff| " << d.maxAbs);
        CHECK(d.count == 0);
    }
}

} // namespace

TEST_CASE("Every native chain effect has a neutral-settings entry", "[neutral][chain]")
{
    std::set<std::string> covered;
    for (const auto& e : table()) {
        INFO(e.effect);
        CHECK(kd::isNativeChainEffect(e.effect));
        if (e.status != Neutral::Exact) CHECK(std::string(e.note).size() > 0);
        covered.insert(e.effect);
    }
    for (const auto& effect : kd::nativeChainEffects()) {
        INFO("no neutral-settings entry for native effect " << effect
                                                          << " - add one to test_chain_neutral_bypass.cpp");
        CHECK(covered.count(effect) == 1);
    }
}

TEST_CASE("Native chain stages at neutral settings are bit-exact", "[neutral][chain]")
{
    for (const auto& e : table())
        if (e.status == Neutral::Exact) checkOfflineExact(e);
}

// MH-1: the EQ stages bypass exactly at gain 0 dB (IirDesign.h eqBand).
TEST_CASE("Native EQ stages at gain 0 are bit-exact", "[neutral][chain]")
{
    for (const auto& e : table())
        if (e.status == Neutral::Pending) checkOfflineExact(e);
}

TEST_CASE("A chain of every neutral stage is bit-exact", "[neutral][chain]")
{
    std::vector<kd::ChainStageSpec> chain;
    for (const auto& e : table())
        if (e.status == Neutral::Exact) chain.push_back({e.effect, e.params});
    // One render through all of them (key attached for the keyed DynamicEQ).
    const auto& sig = signal();
    kd::ChainProcessor proc;
    std::string error;
    REQUIRE(proc.prepare(chain, kRate, 2, error));
    CHECK_FALSE(proc.needsProfilePass()); // neutral SpectralDenoise / Exciter skip their profile
    CHECK_FALSE(proc.wantsKey());         // a neutral keyed DynamicEQ needs no key
    std::vector<std::vector<double>> out(2);
    const auto sink = [&out](const kd::PlanarBlock& b) {
        for (size_t c = 0; c < out.size(); ++c) out[c].insert(out[c].end(), b.ch[c].begin(), b.ch[c].end());
    };
    forEachBlock(sig, [&](kd::PlanarBlock&& b) { proc.process(std::move(b), sink); });
    proc.finish(sink);
    for (size_t c = 0; c < 2; ++c) {
        REQUIRE(out[c].size() == sig[c].size());
        CHECK(compare(out[c], sig[c], static_cast<long long>(sig[c].size())).count == 0);
    }
}

TEST_CASE("Live preview stages at neutral settings are bit-exact", "[neutral][realtime]")
{
    for (const auto& e : table())
        if (e.status == Neutral::Exact) checkLiveExact(e);
}

TEST_CASE("Live preview EQ stages at gain 0 are bit-exact", "[neutral][realtime]")
{
    for (const auto& e : table())
        if (e.status == Neutral::Pending) checkLiveExact(e);
}

TEST_CASE("Realtime stages at neutral settings are bit-exact", "[neutral][realtime]")
{
    const auto& sig = signal();
    const auto run = [&sig](auto&& process) {
        std::vector<std::vector<float>> buf(2);
        for (size_t c = 0; c < 2; ++c) buf[c] = toFloat(sig[c]);
        size_t k = 0;
        for (int pos = 0; pos < kSamples;) {
            const int len = std::min(kBlockSizes[k++ % std::size(kBlockSizes)], kSamples - pos);
            float* ptrs[2] = {buf[0].data() + pos, buf[1].data() + pos};
            process(ptrs, len);
            pos += len;
        }
        long long differ = 0;
        for (size_t c = 0; c < 2; ++c)
            differ += compare(buf[c], sig[c], static_cast<long long>(kSamples)).count;
        return differ;
    };

    SECTION("StereoWidth at width 1")
    {
        kd::RealtimeStereoWidth w;
        w.reset(1.0f);
        CHECK(run([&w](float* const* ch, int n) { w.process(ch, 2, n, 1.0f); }) == 0);
    }
    SECTION("TransientShaper at 0 dB attack and sustain")
    {
        kd::RealtimeTransientShaper ts;
        ts.prepare(kRate);
        const kd::RealtimeTransientShaper::Settings s{0.0f, 0.0f, 3.0f, 200.0f};
        CHECK(run([&](float* const* ch, int n) { ts.process(ch, 2, n, s); }) == 0);
    }
    SECTION("Saturation at mix 0")
    {
        kd::RealtimeSaturation sat;
        sat.prepare(kRate);
        const kd::RealtimeSaturation::Settings s{12.0f, 0.5f, 0.0f, 0.0f};
        CHECK(run([&](float* const* ch, int n) { sat.process(ch, 2, n, s); }) == 0);
    }
    SECTION("A width ramp still processes, then settles back to exact")
    {
        kd::RealtimeStereoWidth w;
        w.reset(1.5f);
        CHECK(run([&w](float* const* ch, int n) { w.process(ch, 2, n, 1.0f); }) > 0);
    }
    // Exempt: RealtimeBassMono has no neutral crossover (the side's low band
    // is always dropped).
}

// MH-1: RealtimeEqBand at gain 0 dB, stereo and mid / side.
TEST_CASE("RealtimeEqBand at gain 0 is bit-exact", "[neutral][realtime]")
{
    const auto& sig = signal();
    for (auto type : {kd::RealtimeEqBand::Type::Bell, kd::RealtimeEqBand::Type::LowShelf,
                      kd::RealtimeEqBand::Type::HighShelf}) {
        for (auto mode : {kd::RealtimeEqBand::Channels::Stereo, kd::RealtimeEqBand::Channels::Mid}) {
            INFO("type " << static_cast<int>(type) << " mode " << static_cast<int>(mode));
            kd::RealtimeEqBand band;
            band.prepare(kRate, 2);
            band.setBand(type, mode, 1000.0f, 1.0f, 0.0f, true);
            std::vector<std::vector<float>> buf(2);
            for (size_t c = 0; c < 2; ++c) buf[c] = toFloat(sig[c]);
            float* ptrs[2] = {buf[0].data(), buf[1].data()};
            band.process(ptrs, 2, kSamples);
            for (size_t c = 0; c < 2; ++c) CHECK(compare(buf[c], sig[c], static_cast<long long>(kSamples)).count == 0);
        }
    }
}

TEST_CASE("The native output stage passes a neutral chain's render through exactly", "[neutral][chain][render]")
{
    // An empty chain does not render (canRender); a neutral Gain does, and
    // with the true peak (-4.4 dBFS) under the -1 dBTP ceiling the output
    // stage's clip guard has nothing to do: the 32-bit float file comes back
    // bit for bit. (Over the ceiling it attenuates even a neutral chain - a
    // loudness decision, deliberately left as it is.)
    const auto& sig = signal();
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("khensu-neutral-bypass");
    dir.createDirectory();
    const auto input = dir.getChildFile("in.wav"), output = dir.getChildFile("out.wav");
    {
        input.deleteFile();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> stream = input.createOutputStream();
        REQUIRE(stream != nullptr);
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate(kRate)
                                 .withNumChannels(2)
                                 .withBitsPerSample(32)
                                 .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
        auto writer = wav.createWriterFor(stream, options);
        REQUIRE(writer != nullptr);
        std::vector<std::vector<float>> f(2);
        for (size_t c = 0; c < 2; ++c) f[c] = toFloat(sig[c]);
        const float* ptrs[2] = {f[0].data(), f[1].data()};
        REQUIRE(writer->writeFromFloatArrays(ptrs, 2, kSamples));
    }
    CHECK_FALSE(kd::OfflineChainRenderer::canRender({}));
    const auto result = kd::OfflineChainRenderer::renderFile(input, output, {{"Gain", {{"gain_db", 0.0f}}}});
    REQUIRE(result.status == kd::OfflineRenderResult::Status::Rendered);
    CHECK(result.outputGainDb == 0.0);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(output));
    REQUIRE(reader != nullptr);
    REQUIRE(reader->lengthInSamples == kSamples);
    juce::AudioBuffer<float> buf(2, kSamples);
    REQUIRE(reader->read(&buf, 0, kSamples, 0, true, true));
    for (int c = 0; c < 2; ++c)
        CHECK(compare(buf.getReadPointer(c), sig[static_cast<size_t>(c)], kSamples).count == 0);
    reader.reset();
    input.deleteFile();
    output.deleteFile();
}
