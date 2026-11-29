// tests/shared-core/test_resonance_recommender.cpp
// RES-1: the resonance finding takes the peak's measured Q (held to a
// frequency-dependent realisable range) and fixes it with a self-keyed
// dynamic notch - MaskingChain's DynamicEQ plan with no key stem - that the
// native renderer, the service and the plugin mapping all handle.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <khensu/dsp/ChainProcessor.h>
#include <khensu/mixerchain/RecommendationDspMapper.h>
#include <khensu/recommendations/MaskingChain.h>
#include <khensu/recommendations/ResonanceRecommender.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace khensu;
using Catch::Approx;
namespace kd = khensu::dsp;

namespace {

AnalysisResult::ResonancePeak peak(float hz, float prominence, std::optional<float> q = std::nullopt,
                                   std::optional<float> levelDb = std::nullopt)
{
    AnalysisResult::ResonancePeak p;
    p.hz = hz;
    p.db = -20.0f;
    p.prominence = prominence;
    p.q = q;
    p.level_db = levelDb;
    p.z_score = 4.0f;
    return p;
}

std::vector<Recommendation> recommendFor(std::vector<AnalysisResult::ResonancePeak> hotspots)
{
    AnalysisResult r;
    r.file_id = "f_res1";
    r.resonance = AnalysisResult::ResonanceData{};
    r.resonance->hotspots = std::move(hotspots);
    return ResonanceRecommender{}.recommend(r, {}, {});
}

float param(const Recommendation& rec, const char* key)
{
    const auto it = rec.suggested_parameters.find(key);
    REQUIRE(it != rec.suggested_parameters.end());
    return it->second;
}

constexpr double kPi = 3.14159265358979323846;

std::vector<double> sine(double freq, double amp, double sr, int n)
{
    std::vector<double> y(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) y[static_cast<size_t>(i)] = amp * std::sin(2.0 * kPi * freq * i / sr);
    return y;
}

/// Runs one mono signal through `chain` in 4096-sample blocks.
std::vector<double> render(const std::vector<kd::ChainStageSpec>& chain, const std::vector<double>& in, double sr)
{
    kd::ChainProcessor proc;
    std::string error;
    REQUIRE(proc.prepare(chain, sr, 1, error));
    const size_t n = in.size(), block = 4096;
    const auto sliceAt = [&in, n](size_t pos, size_t len) {
        kd::PlanarBlock b;
        b.ch.emplace_back(in.begin() + static_cast<std::ptrdiff_t>(pos),
                          in.begin() + static_cast<std::ptrdiff_t>(std::min(n, pos + len)));
        return b;
    };
    if (proc.needsProfilePass()) {
        const auto replay = [&](const std::function<void(kd::PlanarBlock&&)>& consume) {
            for (size_t pos = 0; pos < n; pos += block) consume(sliceAt(pos, block));
            return true;
        };
        REQUIRE(proc.runProfilePasses(replay, error));
    }
    std::vector<double> out;
    const auto sink = [&out](const kd::PlanarBlock& b) { out.insert(out.end(), b.ch[0].begin(), b.ch[0].end()); };
    for (size_t pos = 0; pos < n; pos += block) proc.process(sliceAt(pos, block), sink);
    proc.finish(sink);
    REQUIRE(out.size() == n);
    return out;
}

double rmsDb(const std::vector<double>& x, size_t from, size_t to)
{
    double acc = 0.0;
    for (size_t i = from; i < to; ++i) acc += x[i] * x[i];
    return 10.0 * std::log10(std::max(acc / static_cast<double>(to - from), 1e-30));
}

} // namespace

TEST_CASE("RES-1: the realisable Q cap rises with frequency", "[recommenders][resonance][res1]")
{
    using RR = ResonanceRecommender;
    CHECK(RR::maxQFor(100.0f) == Approx(RR::kMaxQLow));
    CHECK(RR::maxQFor(300.0f) == Approx(RR::kMaxQLow));
    CHECK(RR::maxQFor(10000.0f) == Approx(RR::kMaxQHigh));
    CHECK(RR::maxQFor(16000.0f) == Approx(RR::kMaxQHigh));
    // Log-linear: the geometric middle of 300 Hz..10 kHz gets the geometric
    // middle of the caps.
    CHECK(RR::maxQFor(std::sqrt(300.0f * 10000.0f)) == Approx(std::sqrt(6.0f * 40.0f)).epsilon(0.001));
    float last = 0.0f;
    for (float hz = 200.0f; hz < 12000.0f; hz *= 1.25f) {
        CHECK(RR::maxQFor(hz) >= last);
        last = RR::maxQFor(hz);
    }
}

TEST_CASE("RES-1: the finding uses the measured Q, clamped by frequency", "[recommenders][resonance][res1]")
{
    SECTION("inside the range: as measured")
    {
        const auto recs = recommendFor({peak(2500.0f, 7.0f, 9.5f, -30.0f)});
        REQUIRE(recs.size() == 1);
        CHECK(param(recs[0], "eq_q") == Approx(9.5f));
    }
    SECTION("too narrow for a low frequency: held to the low cap")
    {
        const auto recs = recommendFor({peak(400.0f, 7.0f, 30.0f, -30.0f)});
        REQUIRE(recs.size() == 1);
        CHECK(param(recs[0], "eq_q") == Approx(ResonanceRecommender::maxQFor(400.0f)));
        CHECK(param(recs[0], "eq_q") < 8.0f);
    }
    SECTION("the same measured Q passes higher up")
    {
        const auto recs = recommendFor({peak(8000.0f, 7.0f, 30.0f, -30.0f)});
        REQUIRE(recs.size() == 1);
        CHECK(param(recs[0], "eq_q") == Approx(30.0f));
    }
    SECTION("extremes: at most the top cap, at least the minimum")
    {
        CHECK(param(recommendFor({peak(9000.0f, 7.0f, 200.0f, -30.0f)})[0], "eq_q") ==
              Approx(ResonanceRecommender::maxQFor(9000.0f)));
        CHECK(param(recommendFor({peak(2000.0f, 7.0f, 0.8f, -30.0f)})[0], "eq_q") ==
              Approx(ResonanceRecommender::kMinQ));
    }
    SECTION("no measured Q (an older service): the fallback, clamped")
    {
        CHECK(param(recommendFor({peak(2000.0f, 7.0f)})[0], "eq_q") == Approx(ResonanceRecommender::kFallbackQ));
    }
    SECTION("the reported frequency is the cut's centre")
    {
        CHECK(param(recommendFor({peak(2486.4f, 7.0f, 9.0f, -30.0f)})[0], "eq_center_hz") == Approx(2486.4f));
    }
}

TEST_CASE("RES-1: bell Q to the DynamicEQ's 1/octave width", "[recommenders][resonance][res1]")
{
    // A bell of Q 6 is 0.240 octaves wide at half its dB height.
    CHECK(ResonanceRecommender::dynamicOctaveQ(6.0f) == Approx(4.16f).epsilon(0.01));
    for (const float q : {2.0f, 4.0f, 10.0f, 20.0f}) {
        const double octaves = 1.0 / ResonanceRecommender::dynamicOctaveQ(q);
        const double back = 1.0 / (2.0 * std::sinh(std::log(2.0) / 2.0 * octaves));
        CHECK(back == Approx(q).epsilon(0.001));
    }
    // Held to the stage's q range.
    CHECK(ResonanceRecommender::dynamicOctaveQ(40.0f) == Approx(ResonanceRecommender::kMaxDynamicOctaveQ));
}

TEST_CASE("RES-1: a plain resonance's fix is a self-keyed DynamicEQ stage", "[recommenders][resonance][res1]")
{
    const float prominence = 6.0f, level = -30.0f, q = 8.0f;
    const auto recs = recommendFor({peak(2500.0f, prominence, q, level)});
    REQUIRE(recs.size() == 1);
    const auto& rec = recs[0];
    CHECK(rec.suggested_parameters.count("eq_cut_db") == 0); // no static notch besides it
    CHECK(param(rec, "dyneq_freq_hz") == Approx(2500.0f));
    CHECK(param(rec, "dyneq_q") == Approx(ResonanceRecommender::dynamicOctaveQ(q)));
    CHECK(param(rec, "dyneq_threshold_db") ==
          Approx(level + ResonanceRecommender::kDetectorOverRmsDb - prominence));
    CHECK(param(rec, "dyneq_max_cut_db") == Approx(9.0f)); // 1.5 x the prominence
    CHECK(rec.suggested_parameters.count("dyneq_key_stem") == 0);
    CHECK(rec.is_complete());

    const auto plan = maskingDynamicEq(rec);
    REQUIRE(plan.has_value());
    CHECK(plan->keyStem.empty());
    CHECK(plan->stage.effect == "DynamicEQ");
    CHECK(plan->stage.parameters.at("use_key") == 0.0f);
    CHECK(plan->stage.parameters.at("frequency_hz") == Approx(2500.0f));
    CHECK(plan->stage.parameters.at("q") == Approx(ResonanceRecommender::dynamicOctaveQ(q)));
    CHECK(plan->stage.parameters.at("max_reduction_db") == Approx(9.0f));

    // The threshold stays inside the stage's range on a very quiet band.
    const auto quiet = recommendFor({peak(2500.0f, prominence, q, -75.0f)});
    CHECK(param(quiet[0], "dyneq_threshold_db") == Approx(ResonanceRecommender::kThresholdMinDb));
}

TEST_CASE("RES-1: without a band level the fix stays a static notch", "[recommenders][resonance][res1]")
{
    const auto recs = recommendFor({peak(1500.0f, 8.0f, 10.0f)});
    REQUIRE(recs.size() == 1);
    CHECK(param(recs[0], "eq_cut_db") == Approx(12.0f));
    CHECK(recs[0].suggested_parameters.count("dyneq_freq_hz") == 0);
    CHECK_FALSE(maskingDynamicEq(recs[0]).has_value());
}

TEST_CASE("RES-1: a pitched series gets neither a notch nor a dynamic cut", "[recommenders][resonance][res1]")
{
    const auto recs = recommendFor({peak(440.0f, 12.0f, 20.0f, -20.0f), peak(880.0f, 9.0f, 20.0f, -24.0f)});
    REQUIRE(recs.size() == 1);
    CHECK(recs[0].suggested_parameters.count("eq_cut_db") == 0);
    CHECK(recs[0].suggested_parameters.count("dyneq_freq_hz") == 0);
}

TEST_CASE("RES-1: the plugin maps the dynamic notch to a dynamic band at the bell Q",
          "[recommenders][resonance][res1][mapper]")
{
    const auto recs = recommendFor({peak(2500.0f, 6.0f, 8.0f, -30.0f)});
    REQUIRE(recs.size() == 1);
    const auto fix = mixerchain::mapRecommendationToDsp(recs[0], 1.0f, [](const std::string&) { return 0.0f; });
    CHECK(fix.values.at("eq_on") == 1.0f);
    CHECK(fix.values.at("eq_freq") == Approx(2500.0f));
    CHECK(fix.values.at("eq_gain_db") == Approx(0.0f));
    CHECK(fix.values.at("eq_q") == Approx(8.0f)); // the bell Q, not the stage's 1/octave width
    CHECK(fix.values.at("eq_dyn_on") == 1.0f);
    CHECK(fix.values.at("eq_dyn_thresh_db") == Approx(-30.0f + ResonanceRecommender::kDetectorOverRmsDb - 6.0f));
    CHECK(fix.values.at("eq_dyn_range_db") == Approx(9.0f));
    // Only one band: the notch branch (eq_cut_db) is not taken as well.
    CHECK(fix.values.count("eq2_on") == 0);
}

TEST_CASE("RES-1: the native renderer cuts the resonance only above the threshold",
          "[recommenders][resonance][res1][render]")
{
    const double sr = 44100.0;
    const int n = 3 * 44100;
    const size_t from = 44100, to = static_cast<size_t>(n) - 44100;
    // A steady 2.5 kHz tone at 0.1 peak: band RMS -23 dBFS.
    const auto recs = recommendFor({peak(2500.0f, 6.0f, 8.0f, -23.0f)});
    REQUIRE(recs.size() == 1);
    const auto plan = maskingDynamicEq(recs[0]);
    REQUIRE(plan.has_value());

    const auto loud = sine(2500.0, 0.1, sr, n);
    const auto cut = render({plan->stage}, loud, sr);
    CHECK(rmsDb(cut, from, to) - rmsDb(loud, from, to) < -2.0);

    const auto soft = sine(2500.0, 0.001, sr, n); // 40 dB under: under the threshold
    const auto kept = render({plan->stage}, soft, sr);
    double worst = 0.0;
    for (size_t i = 0; i < soft.size(); ++i) worst = std::max(worst, std::abs(kept[i] - soft[i]));
    CHECK(worst < 1e-9);
}
