// tests/ui/MixDescriptorsTest.cpp
// Mix descriptors: words cut at the measured corpus quartiles, each with the
// value and a rank that can be checked.
#include <catch2/catch_test_macros.hpp>
#include "../../desktop-app/Source/ui/shared/MixDescriptors.h"

using namespace khensu::mix_descriptors;

namespace {
juce::var corpus()
{
    // Shaped like genre_corpus_stats.json's "all" block.
    return juce::JSON::parse(R"({"all": {"n": 1000,
        "tilt_db_per_octave": {"median": -1.5, "p10": -3.0, "p25": -2.2, "p75": -0.9, "p90": -0.1},
        "width": {"median": 0.19, "p10": 0.01, "p25": 0.07, "p75": 0.37, "p90": 0.56},
        "crest_factor_db": {"median": 13.0, "p10": 9.3, "p25": 11.0, "p75": 15.5, "p90": 18.4},
        "lufs": {"median": -10.8, "p10": -18.5, "p25": -14.3, "p75": -8.0, "p90": -6.0}}})");
}
} // namespace

TEST_CASE("Descriptors pick the band between the corpus quartiles", "[descriptors]")
{
    Inputs in;
    in.tiltDbPerOctave = -0.5; // between p75 and p90
    in.width = 0.005;          // under p10
    in.crestDb = 8.0;          // under p10
    in.lufs = -11.0;           // middle half
    const auto d = describe(corpus(), in);
    REQUIRE(d.size() == 4);
    CHECK(d[0].axis == Axis::Tone);
    CHECK(d[0].word == "Bright");
    CHECK(d[1].word == "Near mono");
    CHECK(d[2].word == "Squashed");
    CHECK(d[3].word == "Typical loudness");
    CHECK(d[0].reason.contains("brighter than about"));
    CHECK(d[0].reason.contains("1000 released tracks"));
    CHECK(d[2].reason.contains("more compressed than about 90%"));
    CHECK(d[3].reason.contains("close to the middle"));
}

TEST_CASE("Descriptors skip what was not measured or not in the corpus", "[descriptors]")
{
    Inputs in;
    in.lufs = -5.0;
    auto d = describe(corpus(), in);
    REQUIRE(d.size() == 1);
    CHECK(d[0].word == "Very loud");

    // A corpus file from before the quartiles (median only): no words at all.
    const auto old = juce::JSON::parse(R"({"all": {"n": 10, "lufs": {"median": -10.8}}})");
    CHECK(describe(old, in).empty());
}

TEST_CASE("percentileOf interpolates between quantiles and clamps the tails", "[descriptors]")
{
    Quantiles q{{0.0, 1.0, 2.0, 3.0, 4.0}};
    CHECK(percentileOf(-5.0, q) == 10);
    CHECK(percentileOf(2.0, q) == 50);
    CHECK(percentileOf(2.6, q) == 65);
    CHECK(percentileOf(9.0, q) == 90);
    CHECK(bandOf(0.5, q) == 1);
    CHECK(bandOf(3.0, q) == 2);
    CHECK(bandOf(3.5, q) == 3);
}

TEST_CASE("The shipped corpus file carries the quartiles the descriptors need", "[descriptors]")
{
    auto f = juce::File::getCurrentWorkingDirectory();
    for (int up = 0; up < 6 && !f.getChildFile("resources/genre_norms/genre_corpus_stats.json").existsAsFile(); ++up)
        f = f.getParentDirectory();
    const auto file = f.getChildFile("resources/genre_norms/genre_corpus_stats.json");
    if (!file.existsAsFile()) SKIP("resources/ not reachable from the test's working directory");
    const auto stats = juce::JSON::parse(file);
    for (const char* key : {"tilt_db_per_octave", "width", "crest_factor_db", "lufs"})
        CHECK(quantilesFor(stats, key).has_value());
}
