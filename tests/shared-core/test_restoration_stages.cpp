// T3-A UpwardExpander and T3-B PhaseRotation: the native chain stages
// (ExtendedChainStages.cpp, UpwardExpanderCore.h) against the service's
// processors (copilot/dsp_dynamics._apply_upward_expander,
// dsp_spatial._apply_phase_rotation). The signals are rebuilt sample for
// sample from local-services/tests/test_restoration_stages.py (same LCG,
// same recipes, stored as float32) and the probes are the service's outputs,
// pinned there too - change a processor on purpose and move both copies.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <khensu/dsp/ChainProcessor.h>
#include <khensu/dsp/ExtendedChainStages.h>
#include <khensu/dsp/RealtimeChain.h>
#include <khensu/recommendations/MaskingChain.h>
#include <khensu/recommendations/RecommendedGainRange.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace kd = khensu::dsp;
using Catch::Approx;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSr = 48000.0;
using Signal = std::vector<std::vector<double>>;

struct Lcg {
    std::uint32_t seed;
    double operator()()
    {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / 16777216.0 * 2.0 - 1.0;
    }
};

Signal limitedDrums(double seconds = 2.0)
{
    const int n = static_cast<int>(kSr * seconds);
    Lcg rnd{0x2468ACEu};
    Signal out(2, std::vector<double>(static_cast<size_t>(n)));
    const double norm = std::tanh(3.0);
    for (int i = 0; i < n; ++i) {
        const double t = i / kSr;
        const double env = std::exp(-static_cast<double>(i % 12000) / 1440.0);
        const double tone = 0.15 * std::sin(2.0 * kPi * 110.0 * t);
        for (size_t c = 0; c < 2; ++c) {
            const double v = 0.9 * env * rnd() + tone;
            out[c][static_cast<size_t>(i)] = static_cast<float>(std::tanh(3.0 * v) / norm * 0.9);
        }
    }
    return out;
}

Signal bassLine(double seconds = 1.5)
{
    const int n = static_cast<int>(kSr * seconds);
    Lcg rnd{0x13579Bu};
    Signal out(2, std::vector<double>(static_cast<size_t>(n)));
    for (int i = 0; i < n; ++i) {
        const double t = i / kSr;
        const double base = 0.5 * std::cos(2.0 * kPi * 55.0 * t + 0.7) + 0.2 * std::cos(2.0 * kPi * 110.0 * t);
        for (size_t c = 0; c < 2; ++c)
            out[c][static_cast<size_t>(i)] = static_cast<float>(base * (c == 0 ? 1.0 : 0.8) + 0.05 * rnd());
    }
    return out;
}

constexpr int kBlockSizes[] = {1, 7, 64, 333, 4096, 17, 1024, 9999, 512};

/// The signal in the varying block sizes.
template <typename Fn> void forEachBlock(const Signal& sig, Fn&& consume)
{
    const int n = static_cast<int>(sig.front().size());
    size_t k = 0;
    for (int pos = 0; pos < n;) {
        const int len = std::min(kBlockSizes[k++ % std::size(kBlockSizes)], n - pos);
        kd::PlanarBlock b;
        for (const auto& c : sig)
            b.ch.emplace_back(c.begin() + pos, c.begin() + pos + len);
        consume(std::move(b));
        pos += len;
    }
}

/// The native offline render of one stage (profile pass included).
Signal renderOffline(const std::string& effect, const std::map<std::string, float>& params, const Signal& sig)
{
    kd::ChainProcessor proc;
    std::string error;
    REQUIRE(proc.prepare({{effect, params}}, kSr, static_cast<int>(sig.size()), error));
    if (proc.needsProfilePass()) {
        REQUIRE(proc.runProfilePasses(
            [&sig](const std::function<void(kd::PlanarBlock&&)>& consume) {
                forEachBlock(sig, consume);
                return true;
            },
            error));
    }
    Signal out(sig.size());
    const auto sink = [&out](const kd::PlanarBlock& b) {
        for (size_t c = 0; c < out.size(); ++c) out[c].insert(out[c].end(), b.ch[c].begin(), b.ch[c].end());
    };
    forEachBlock(sig, [&](kd::PlanarBlock&& b) { proc.process(std::move(b), sink); });
    proc.finish(sink);
    REQUIRE(out[0].size() == sig[0].size());
    return out;
}

const std::vector<long long> kProbeIndices = {0, 5, 777, 12000, 30001, 47999, -6, -1};

void checkProbes(const Signal& y, const std::vector<double>& samples, const std::vector<double>& energies)
{
    const auto n = static_cast<long long>(y[0].size());
    for (size_t k = 0; k < kProbeIndices.size(); ++k) {
        const long long i = kProbeIndices[k] < 0 ? n + kProbeIndices[k] : kProbeIndices[k];
        INFO("sample " << i);
        CHECK(y[0][static_cast<size_t>(i)] == Approx(samples[k]).margin(1e-6));
    }
    for (size_t c = 0; c < energies.size(); ++c) {
        double e = 0.0;
        for (double v : y[c]) e += v * v;
        INFO("channel " << c);
        CHECK(e == Approx(energies[c]).epsilon(1e-8));
    }
}

double crestDb(const std::vector<double>& x)
{
    double peak = 0.0, sq = 0.0;
    for (double v : x) {
        peak = std::max(peak, std::abs(v));
        sq += v * v;
    }
    return 20.0 * std::log10(peak / std::sqrt(sq / static_cast<double>(x.size())));
}

double energy(const Signal& s)
{
    double e = 0.0;
    for (const auto& c : s)
        for (double v : c) e += v * v;
    return e;
}

const std::map<std::string, float> kExpanderParams = {
    {"threshold_db", -12.0f}, {"ratio", 1.4f},         {"knee_db", 6.0f},
    {"attack_ms", 1.0f},      {"release_ms", 100.0f},  {"max_gain_db", 6.0f},
    {"detector_highpass_frequency_hz", 80.0f}, {"auto_gain", 1.0f}};

} // namespace

TEST_CASE("UpwardExpander matches the service's render", "[t3][chain][parity]")
{
    const auto y = renderOffline("UpwardExpander", kExpanderParams, limitedDrums());
    checkProbes(y,
                {-0.596252268423788, -0.31943517047733283, -0.29281468703267927, -0.10846299504536432,
                 -0.371022814247602, -0.004334204620933296, -0.02644038413503424, -0.004226818486014927},
                {11501.331283460117, 11453.205181974969});
}

TEST_CASE("UpwardExpander's crest solve matches the service's render (TD-13)", "[t3][chain][parity][td13]")
{
    // local-services/tests/test_restoration_stages.py SOLVE_PARAMS /
    // SOLVE_PROBES: a 1.5 dB crest gain, solved to 1.4:1 on the grid.
    const std::map<std::string, float> params = {
        {"threshold_db", -12.0f}, {"ratio", 3.0f},      {"knee_db", 0.0f},     {"attack_ms", 1.0f},
        {"release_ms", 10.0f},    {"max_gain_db", 12.0f}, {"auto_gain", 1.0f}, {"crest_gain_db", 1.5f}};
    const auto x = limitedDrums();
    const auto y = renderOffline("UpwardExpander", params, x);
    checkProbes(y,
                {-0.656980137200244, -0.35196941502891027, -0.29747485096196197, -0.11966137517559111,
                 -0.3458994871590792, -0.004755729728259308, -0.029126590679417245, -0.004638051502466359},
                {11499.312910660257, 11455.22355477482});
    CHECK(std::max(crestDb(y[0]), crestDb(y[1])) - std::max(crestDb(x[0]), crestDb(x[1])) >= 1.5);
    CHECK(std::abs(10.0 * std::log10(energy(y) / energy(x))) < 0.01);
}

TEST_CASE("UpwardExpander raises the crest factor of a limited signal at matched level", "[t3][chain]")
{
    const auto x = limitedDrums();
    const auto y = renderOffline("UpwardExpander", kExpanderParams, x);
    CHECK(crestDb(y[0]) > crestDb(x[0]) + 0.5);
    CHECK(std::abs(10.0 * std::log10(energy(y) / energy(x))) < 0.01);

    // Without the level match it only ever adds gain.
    auto params = kExpanderParams;
    params["auto_gain"] = 0.0f;
    const auto z = renderOffline("UpwardExpander", params, x);
    for (size_t c = 0; c < 2; ++c)
        for (size_t i = 0; i < x[c].size(); ++i) REQUIRE(std::abs(z[c][i]) >= std::abs(x[c][i]) - 1e-12);
    CHECK(energy(z) > energy(x));
}

TEST_CASE("UpwardExpander's live stand-in runs the render's law", "[t3][realtime]")
{
    // Without the level match the stand-in is the render's stage, in float.
    auto params = kExpanderParams;
    params["auto_gain"] = 0.0f;
    const auto x = limitedDrums(1.0);
    const auto offline = renderOffline("UpwardExpander", params, x);

    kd::RealtimeChain live;
    live.setLoudnessMatch(false);
    std::string error;
    REQUIRE(live.prepare({{"UpwardExpander", params}}, kSr, 2, 512, error));
    REQUIRE(live.plan().size() == 1);
    CHECK(live.plan()[0].mode == kd::RealtimeChain::StageMode::CausalEquivalent);
    CHECK(live.latencySamples() == 0);
    std::vector<std::vector<float>> buf(2);
    for (size_t c = 0; c < 2; ++c)
        for (double v : x[c]) buf[c].push_back(static_cast<float>(v)); // exact: stored as floats
    const int n = static_cast<int>(x[0].size());
    for (int pos = 0; pos < n; pos += 512) {
        float* ptrs[2] = {buf[0].data() + pos, buf[1].data() + pos};
        live.process(ptrs, 2, std::min(512, n - pos));
    }
    double maxDiff = 0.0;
    for (size_t c = 0; c < 2; ++c)
        for (size_t i = 0; i < x[c].size(); ++i)
            maxDiff = std::max(maxDiff, std::abs(static_cast<double>(buf[c][i]) - offline[c][i]));
    CHECK(maxDiff < 1e-6);
}

TEST_CASE("PhaseRotation matches the service's render", "[t3][chain][parity]")
{
    const auto sig = bassLine();
    SECTION("full band")
    {
        const auto y = renderOffline("PhaseRotation", {{"angle_deg", 63.0f}}, sig);
        checkProbes(y,
                    {-1.1323562406483865, -1.1063306975961615, 0.12564480987730473, 0.43359424539197094,
                     -0.08112036507161807, -0.027423147621477684, -0.015639338219417667, 0.0926000976196678},
                    {10997.690753696435, 7036.158126155204});
    }
    SECTION("band-limited")
    {
        const auto y = renderOffline("PhaseRotation", {{"angle_deg", -120.0f}, {"band_frequency_hz", 200.0f}}, sig);
        checkProbes(y,
                    {1.0561767649338425, 1.0565798155256378, -0.15133200419268114, -0.4093679643124799,
                     0.12165632895040243, -0.04868173630695649, 1.0056520167246554, 1.020707252054855},
                    {11151.855735262505, 7110.02530419536});
    }
}

TEST_CASE("PhaseRotation is a constant phase shift that can align a bass to a kick", "[t3][chain]")
{
    const int n = static_cast<int>(kSr);
    const double offset = 1.1; // the bass leads the kick by 63 degrees
    Signal kick(1, std::vector<double>(static_cast<size_t>(n)));
    Signal bass(1, std::vector<double>(static_cast<size_t>(n)));
    for (int i = 0; i < n; ++i) {
        const double w = 2.0 * kPi * 60.0 * i / kSr;
        kick[0][static_cast<size_t>(i)] = std::cos(w);
        bass[0][static_cast<size_t>(i)] = 0.8 * std::cos(w + offset);
    }
    const float angle = static_cast<float>(-offset * 180.0 / kPi);
    const auto rotated = renderOffline("PhaseRotation", {{"angle_deg", angle}}, bass);
    double before = 0.0, after = 0.0, err = 0.0;
    for (int i = n / 4; i < 3 * n / 4; ++i) {
        const auto k = static_cast<size_t>(i);
        before += (kick[0][k] + bass[0][k]) * (kick[0][k] + bass[0][k]);
        after += (kick[0][k] + rotated[0][k]) * (kick[0][k] + rotated[0][k]);
        err = std::max(err, std::abs(rotated[0][k] - 0.8 * kick[0][k]));
    }
    CHECK(err < 1e-3);         // cos(w + offset) rotated by -offset is cos(w)
    CHECK(after > 1.2 * before); // the low-band sum is louder
}

TEST_CASE("The kick/bass rotation is offered on the bass stem only when it matters", "[t3][masking]")
{
    CHECK_FALSE(khensu::kickBassPhaseRotation(5.0f, 3.0f).has_value());   // too small an angle
    CHECK_FALSE(khensu::kickBassPhaseRotation(90.0f, 0.2f).has_value());  // too little gain
    CHECK_FALSE(khensu::kickBassPhaseRotation(std::nanf(""), 3.0f).has_value());
    const auto fix = khensu::kickBassPhaseRotation(-120.0f, 2.5f);
    REQUIRE(fix.has_value());
    CHECK(fix->targetStem == "bass");
    CHECK(fix->referenceStem == "drums");
    CHECK(fix->stage.effect == "PhaseRotation");
    CHECK(fix->stage.parameters.at("angle_deg") == Approx(-120.0f));
    CHECK(kd::isNativeChainEffect(fix->stage.effect));
}

TEST_CASE("The recommended output-gain range lands the loudness target", "[t3][range]")
{
    using khensu::outputGainRangeForTarget;
    // Measured -18 LUFS after +2 dB of gain, target -14 +/- 1: +6 dB lands it.
    auto r = outputGainRangeForTarget(-18.0, 2.0, -14.0, 1.0, -24.0, 24.0);
    REQUIRE(r.has_value());
    CHECK(r->lo == Approx(5.0));
    CHECK(r->hi == Approx(7.0));
    // Already on target: the band straddles the current setting.
    r = outputGainRangeForTarget(-14.0, -3.0, -14.0, 1.0, -24.0, 24.0);
    REQUIRE(r.has_value());
    CHECK(r->lo == Approx(-4.0));
    CHECK(r->hi == Approx(-2.0));
    // Clipped to the control; nothing when it lies wholly outside it.
    r = outputGainRangeForTarget(-38.0, 0.0, -14.0, 1.0, -24.0, 24.0); // lands +24 +/- 1
    REQUIRE(r.has_value());
    CHECK(r->lo == Approx(23.0));
    CHECK(r->hi == Approx(24.0));
    CHECK_FALSE(outputGainRangeForTarget(-45.0, 0.0, -14.0, 1.0, -24.0, 24.0).has_value());
    // Silence or no measurement: no recommendation.
    CHECK_FALSE(outputGainRangeForTarget(-70.0, 0.0, -14.0, 1.0, -24.0, 24.0).has_value());
    CHECK_FALSE(outputGainRangeForTarget(std::nan(""), 0.0, -14.0, 1.0, -24.0, 24.0).has_value());
}

TEST_CASE("PhaseRotation's Hilbert FIR and its live plan", "[t3][realtime]")
{
    const auto h = kd::hilbertFirTaps(kSr);
    REQUIRE(h.size() == 2 * 4800 + 1);
    CHECK(h[4800] == 0.0);
    for (size_t k = 0; k < h.size(); ++k) REQUIRE(h[k] == Approx(-h[h.size() - 1 - k]).margin(1e-15));
    CHECK(h[4801] == Approx(2.0 / kPi).epsilon(1e-6)); // k = 1, window ~1

    // 0.1 s of lookahead: heard in the render only.
    kd::RealtimeChain live;
    std::string error;
    REQUIRE(live.prepare({{"PhaseRotation", {{"angle_deg", 45.0f}}}}, kSr, 2, 512, error));
    REQUIRE(live.plan().size() == 1);
    CHECK(live.plan()[0].mode == kd::RealtimeChain::StageMode::Skipped);
}
