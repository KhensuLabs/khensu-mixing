// tests/plugin/SuggestionFeedLogicTest.cpp
// The plugin Suggestions feed's pure logic: the shared severity bands (green
// only for strengths) and the clipboard envelope's unit per parameter.
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/ui/SuggestionFeedLogic.h"

using khensu::Recommendation;
using khensu::RecommendationType;
using khensu::TimeRange;
using namespace khensu::plugin_ui;

TEST_CASE("Severity bands: red / amber / blue, green only for strengths", "[plugin][suggestions]")
{
    CHECK(severityBand(90.0f, false) == SeverityBand::Severe);
    CHECK(severityBand(70.0f, false) == SeverityBand::Severe);
    CHECK(severityBand(69.9f, false) == SeverityBand::Moderate);
    CHECK(severityBand(40.0f, false) == SeverityBand::Moderate);
    CHECK(severityBand(39.9f, false) == SeverityBand::Minor);
    CHECK(severityBand(0.0f, false) == SeverityBand::Minor); // a minor problem is not a win
    CHECK(severityBand(0.0f, true) == SeverityBand::Strength);
    CHECK(severityBand(95.0f, true) == SeverityBand::Strength);

    Recommendation rec;
    rec.type = RecommendationType::Strength;
    CHECK(severityBand(rec) == SeverityBand::Strength);
    CHECK(juce::String(severityName(SeverityBand::Minor)) == "Minor");
}

TEST_CASE("Envelope unit follows the parameter", "[plugin][suggestions]")
{
    CHECK(unitForParameter("freq_hz") == "Hz");
    CHECK(unitForParameter("eq_freq") == "Hz");
    CHECK(unitForParameter("attack_ms") == "ms");
    CHECK(unitForParameter("release") == "ms");
    CHECK(unitForParameter("ratio") == ":1");
    CHECK(unitForParameter("q") == "Q");
    CHECK(unitForParameter("band_q") == "Q");
    CHECK(unitForParameter("gain_db") == "dB");
    CHECK(unitForParameter("threshold") == "dB");
    CHECK(unitForParameter("mix") == "value");
}

TEST_CASE("Envelope header names the parameter and its real unit", "[plugin][suggestions]")
{
    SECTION("a frequency is never written under Value (dB)")
    {
        Recommendation rec;
        rec.suggested_parameters["freq_hz"] = 250.0f;
        const auto env = buildEnvelope(rec);
        CHECK(env.unit == "Hz");
        CHECK(env.parameterName == "freq_hz");
        CHECK(env.text.contains("Value (Hz)"));
        CHECK_FALSE(env.text.contains("Value (dB)"));
        CHECK(env.text.contains("250.00"));
    }
    SECTION("a gain is preferred and rides relative to 0 inside the time range")
    {
        Recommendation rec;
        rec.suggested_parameters["freq_hz"] = 3000.0f;
        rec.suggested_parameters["gain_db"] = -3.0f;
        rec.time_range = TimeRange{10.0f, 20.0f};
        const auto env = buildEnvelope(rec);
        CHECK(env.parameterName == "gain_db");
        CHECK(env.unit == "dB");
        CHECK(env.text.contains("Value (dB)"));
        CHECK(env.text.contains("10.00\t0.00"));
        CHECK(env.text.contains("10.10\t-3.00"));
        CHECK(env.text.contains("20.10\t0.00"));
    }
    SECTION("an absolute parameter holds its value outside the range")
    {
        Recommendation rec;
        rec.suggested_parameters["ratio"] = 4.0f;
        rec.time_range = TimeRange{5.0f, 6.0f};
        const auto env = buildEnvelope(rec);
        CHECK(env.unit == ":1");
        CHECK(env.text.contains("0.00\t4.00"));
        CHECK_FALSE(env.text.contains("\t0.00\n"));
    }
    SECTION("no parameters: a gentle dB reduction")
    {
        Recommendation rec;
        const auto env = buildEnvelope(rec);
        CHECK(env.unit == "dB");
        CHECK(env.parameterName.isEmpty());
        CHECK(env.text.contains("-2.00"));
    }
}
