// tests/shared-core/test_eq_loudness.cpp
// EQ-FIT: an EQ's predicted K-weighted loudness change (EqLoudness.h), the
// tonal fixes' make-up gain, and the master guard rails in the plugin mapper.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <khensu/analysis/KWeighting.h>
#include <khensu/dsp/IirDesign.h>
#include <khensu/mixerchain/RecommendationDspMapper.h>
#include <khensu/recommendations/EqLoudness.h>
#include <khensu/recommendations/SpectralRecommender.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace khensu;
using Catch::Matchers::WithinAbs;

namespace {
constexpr double kSr = 48000.0;

/// Mean K-weighted power of `x` (one channel), the meter's ungated core.
double kWeightedPower(const std::vector<double>& x)
{
    analysis::KWeightingFilter k;
    k.setCoefficients(analysis::kWeightingCoefficients(kSr));
    double sum = 0.0;
    for (double v : x) {
        const double y = k.process(v);
        sum += y * y;
    }
    return sum / static_cast<double>(x.size());
}

std::vector<double> throughBand(const std::vector<double>& x, const eq_loudness::EqBand& b)
{
    const auto c = dsp::eqBand(b.shape, dsp::EqDesign::Matched, kSr, b.frequencyHz, b.q, b.gainDb);
    std::vector<double> y(x.size());
    double z1 = 0.0, z2 = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        const double out = c.b0 * x[i] + z1;
        z1 = c.b1 * x[i] - c.a1 * out + z2;
        z2 = c.b2 * x[i] - c.a2 * out;
        y[i] = out;
    }
    return y;
}

std::vector<double> whiteNoise(size_t n)
{
    std::mt19937 rng(42);
    std::normal_distribution<double> d(0.0, 0.1);
    std::vector<double> x(n);
    for (auto& v : x) v = d(rng);
    return x;
}

/// White noise's spectrum as SpectralData::fft_mid_magnitudes would read it.
std::vector<float> flatBins() { return std::vector<float>(2048, -30.0f); }
} // namespace

TEST_CASE("The predicted loudness change of a shelf matches the K-weighted meter", "[eq_fit][eq_loudness]")
{
    const auto x = whiteNoise(static_cast<size_t>(kSr * 8.0));
    const double before = kWeightedPower(x);
    for (const auto& band : {eq_loudness::EqBand{dsp::EqShape::HighShelf, 4000.0, 0.707, 6.0},
                             eq_loudness::EqBand{dsp::EqShape::HighShelf, 4000.0, 0.707, -6.0},
                             eq_loudness::EqBand{dsp::EqShape::LowShelf, 150.0, 0.707, 6.0},
                             eq_loudness::EqBand{dsp::EqShape::Peak, 1000.0, 1.0, 6.0}}) {
        const double measured = 10.0 * std::log10(kWeightedPower(throughBand(x, band)) / before);
        const double predicted = eq_loudness::predictLoudnessChangeDbFromBins(flatBins(), kSr, {band});
        INFO("gain " << band.gainDb << " at " << band.frequencyHz << " Hz");
        CHECK_THAT(predicted, WithinAbs(measured, 0.3));
    }
    // A +6 dB high shelf on white noise is clearly louder; a cut is quieter.
    CHECK(eq_loudness::predictLoudnessChangeDbFromBins(
              flatBins(), kSr, {{dsp::EqShape::HighShelf, 4000.0, 0.707, 6.0}}) > 2.0);
    CHECK(eq_loudness::predictLoudnessChangeDbFromBins(flatBins(), kSr, {{dsp::EqShape::Peak, 1000.0, 1.0, 0.0}}) ==
          0.0);
    CHECK(std::isnan(eq_loudness::predictLoudnessChangeDbFromBins({}, kSr, {{dsp::EqShape::Peak, 1000.0, 1.0, 3.0}})));
}

TEST_CASE("A tonal fix carries the make-up gain that holds its loudness", "[eq_fit][eq_loudness]")
{
    GenreEntry genre;
    genre.spectral_centroid_hz = 2000.0f; // a 4 kHz centroid is far too bright
    genre.spectral_tilt_target_db_per_octave = 0.0f;
    genre.low_end_weight = 0.4f;
    AnalysisResult r;
    r.file_id = "t";
    r.sample_rate = kSr;
    r.spectral.fft_mid_magnitudes = flatBins();
    r.spectral.centroid_hz = 4000.0f;
    r.spectral.balance_low = 0.4f;
    const auto recs = SpectralRecommender{}.recommend(r, genre, CreativeTarget{});
    const auto it = std::find_if(recs.begin(), recs.end(),
                                 [](const Recommendation& x) { return x.id.rfind("centroid_too_bright", 0) == 0; });
    REQUIRE(it != recs.end());
    const auto& p = it->suggested_parameters;
    REQUIRE(p.count("eq_gain_db") == 1);
    REQUIRE(p.count("eq_makeup_gain_db") == 1);
    const double dL = eq_loudness::predictLoudnessChangeDbFromBins(
        flatBins(), kSr, {{dsp::EqShape::HighShelf, p.at("eq_freq_hz"), p.at("eq_q"), p.at("eq_gain_db")}});
    CHECK(p.at("eq_gain_db") < 0.0f);
    CHECK(p.at("eq_makeup_gain_db") > 0.0f); // a cut is made up
    CHECK_THAT(p.at("eq_makeup_gain_db"), WithinAbs(-dL, 1e-4));

    // Without the bins there is no prediction, so no make-up.
    r.spectral.fft_mid_magnitudes.clear();
    const auto plain = SpectralRecommender{}.recommend(r, genre, CreativeTarget{});
    for (const auto& rec : plain) CHECK(rec.suggested_parameters.count("eq_makeup_gain_db") == 0);
}

namespace {
Recommendation recWith(std::map<std::string, float> params)
{
    Recommendation rec;
    rec.id = "r";
    rec.suggested_parameters = std::move(params);
    return rec;
}
float none(const std::string&) { return 0.0f; }
} // namespace

TEST_CASE("The plugin mapper keeps the master guard rails on a master", "[eq_fit][mapper]")
{
    using namespace mixerchain;
    const auto bell = recWith({{"eq_freq_hz", 3000.0f}, {"eq_gain_db", -9.0f}, {"eq_q", 4.0f}});
    const auto mix = mapRecommendationToDsp(bell, 1.0f, none);
    CHECK(mix.values.at("eq_gain_db") == -9.0f);
    CHECK(mix.values.at("eq_q") == 4.0f);
    const auto master = mapRecommendationToDsp(bell, 1.0f, none, FixTarget::Master);
    CHECK(master.values.at("eq_gain_db") == -kMasterEqMaxGainDb);
    CHECK(master.values.at("eq_q") == kMasterEqMaxQ);
    CHECK(std::any_of(master.notes.begin(), master.notes.end(),
                      [](const std::string& n) { return n.rfind("Master guard rails", 0) == 0; }));
    // A wide, small move is untouched (and gets no note).
    const auto gentle = mapRecommendationToDsp(recWith({{"eq_freq_hz", 200.0f}, {"eq_gain_db", 2.0f}, {"eq_q", 0.7f}}),
                                               1.0f, none, FixTarget::Master);
    CHECK(gentle.values.at("eq_gain_db") == 2.0f);
    CHECK(gentle.values.at("eq_q") == 0.7f);
    CHECK(gentle.notes.size() == 1);
    // A static resonance notch is skipped on a master, with a note; on a mix
    // it is placed as before.
    const auto notch =
        mapRecommendationToDsp(recWith({{"eq_center_hz", 2500.0f}, {"eq_cut_db", 6.0f}}), 1.0f, none, FixTarget::Master);
    CHECK(notch.values.count("eq_gain_db") == 0);
    CHECK(std::any_of(notch.notes.begin(), notch.notes.end(),
                      [](const std::string& n) { return n.rfind("Resonance notch", 0) == 0; }));
    const auto mixNotch = mapRecommendationToDsp(recWith({{"eq_center_hz", 2500.0f}, {"eq_cut_db", 6.0f}}), 1.0f, none);
    CHECK(mixNotch.values.at("eq_gain_db") == -6.0f);
}

TEST_CASE("The plugin mapper applies an EQ's make-up as a relative output gain", "[eq_fit][mapper]")
{
    using namespace mixerchain;
    const auto shelf = recWith(
        {{"eq_type", 1.0f}, {"eq_freq_hz", 4000.0f}, {"eq_gain_db", -8.0f}, {"eq_q", 0.707f}, {"eq_makeup_gain_db", 2.0f}});
    const auto base = [](const std::string& id) { return id == "out_gain_db" ? -1.0f : 0.0f; };
    const auto full = mapRecommendationToDsp(shelf, 1.0f, base);
    CHECK(full.values.at("out_gain_db") == Catch::Approx(1.0f)); // -1 + 2
    CHECK(std::find(full.mappedKeys.begin(), full.mappedKeys.end(), "eq_makeup_gain_db") != full.mappedKeys.end());
    // Half the amount: half the EQ, half the make-up.
    CHECK(mapRecommendationToDsp(shelf, 0.5f, base).values.at("out_gain_db") == Catch::Approx(0.0f));
    // On a master the -8 dB shelf is held to -4 dB, and its make-up halves with it.
    const auto master = mapRecommendationToDsp(shelf, 1.0f, base, FixTarget::Master);
    CHECK(master.values.at("eq_gain_db") == -kMasterEqMaxGainDb);
    CHECK(master.values.at("out_gain_db") == Catch::Approx(0.0f)); // -1 + 2 * 4/8
    // No free band: no EQ, so no make-up either.
    const auto busy = [](const std::string& id) {
        return id.find("_on") != std::string::npos && id.rfind("eq", 0) == 0 ? 1.0f : 0.0f;
    };
    const auto none_placed = mapRecommendationToDsp(shelf, 1.0f, busy);
    CHECK(none_placed.values.count("out_gain_db") == 0);
}
