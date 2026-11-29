// tests/ui/ReferenceBandsTest.cpp
// Reference by Band: the /analyze/reference_compare response is read through
// the generated field names, and the summary names the bands outside the
// tolerance.
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include "../../desktop-app/Source/ui/Dashboard/ReferenceBandsPanel.h"

using khensu::ReferenceBandsPanel;

namespace {
juce::var response(float highToneDb)
{
    return juce::JSON::parse(juce::String(R"({"tolerance_db": 3.0, "match_percent": 81.4,
        "mean_abs_tone_delta_db": 1.86, "bands": [
        {"lo_hz": 20, "hi_hz": 40, "tone_delta_db": -1.0, "width_delta_db": 0.5, "mix_correlation": 0.9,
         "ref_correlation": 0.95, "punch_delta_db": -0.2},
        {"lo_hz": 40, "hi_hz": 80, "tone_delta_db": 2.0, "width_delta_db": -3.0, "mix_correlation": -0.2,
         "ref_correlation": 0.8, "punch_delta_db": -2.5},
        {"lo_hz": 5000, "hi_hz": 10000, "tone_delta_db": )") +
                             juce::String(highToneDb) +
                             R"(, "width_delta_db": 4.0, "mix_correlation": 0.3, "ref_correlation": 0.4,
         "punch_delta_db": 1.0}]})");
}
} // namespace

TEST_CASE("Reference by Band reads every band field", "[refbands]")
{
    const auto d = ReferenceBandsPanel::parse(response(4.5f));
    REQUIRE(d.bands.size() == 3);
    CHECK(d.toleranceDb == Catch::Approx(3.0f));
    CHECK(d.matchPercent == Catch::Approx(81.4f));
    CHECK(d.bands[1].loHz == Catch::Approx(40.0f));
    CHECK(d.bands[1].widthDb == Catch::Approx(-3.0f));
    CHECK(d.bands[1].mixCorrelation == Catch::Approx(-0.2f));
    CHECK(d.bands[1].refCorrelation == Catch::Approx(0.8f));
    CHECK(d.bands[1].punchDb == Catch::Approx(-2.5f));
    CHECK(d.bands[2].toneDb == Catch::Approx(4.5f));
}

TEST_CASE("Reference by Band summary names the worst band outside the tolerance", "[refbands]")
{
    const auto s = ReferenceBandsPanel::summary(ReferenceBandsPanel::parse(response(4.5f)));
    CHECK(s.startsWith("Match 81%"));
    CHECK(s.contains("1 of 3 bands outside +-3 dB"));
    CHECK(s.contains("hot at 5.0 kHz-10 kHz"));

    const auto ok = ReferenceBandsPanel::summary(ReferenceBandsPanel::parse(response(-2.0f)));
    CHECK(ok.contains("every band within +-3 dB"));
}

TEST_CASE("Reference by Band ignores malformed bands and an empty response", "[refbands]")
{
    CHECK(ReferenceBandsPanel::parse(juce::var()).bands.empty());
    CHECK(ReferenceBandsPanel::summary({}).isEmpty());
    const auto bad = juce::JSON::parse(R"({"bands": [{"lo_hz": 100, "hi_hz": 50}]})");
    const auto d = ReferenceBandsPanel::parse(bad);
    CHECK(d.bands.empty());
    CHECK(d.toleranceDb == Catch::Approx(3.0f)); // missing tolerance falls back
}
