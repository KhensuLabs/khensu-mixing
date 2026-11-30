// tests/ui/ExportPlanTest.cpp
// The Export screen's pure planning helpers (ui/ExportDelivery/ExportPlan.h,
// ExportPresets.h): the unmeasurable-loudness gain guard, the embedded
// metadata map and its ISRC handling, and the remembered output folder /
// format preference.
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <JuceHeader.h>
#include <cmath>
#include <limits>
#include "ui/ExportDelivery/ExportPlan.h"
#include "ui/ExportDelivery/ExportPresets.h"

using namespace khensu;
using Fmt = AudioExportOptions::Format;

TEST_CASE("isMeasurableLufs: the -70 LUFS gate is not a loudness", "[export][plan]")
{
    CHECK_FALSE(export_plan::isMeasurableLufs(-70.0f)); // silence / under 400 ms
    CHECK_FALSE(export_plan::isMeasurableLufs(-70.02f));
    CHECK_FALSE(export_plan::isMeasurableLufs(-120.0f));
    CHECK_FALSE(export_plan::isMeasurableLufs(-std::numeric_limits<float>::infinity()));
    CHECK_FALSE(export_plan::isMeasurableLufs(std::numeric_limits<float>::quiet_NaN()));
    CHECK(export_plan::isMeasurableLufs(-69.9f));
    CHECK(export_plan::isMeasurableLufs(-14.0f));
    CHECK(export_plan::isMeasurableLufs(-6.0f));
}

TEST_CASE("An unmeasurable loudness never drives the normalisation gain", "[export][plan]")
{
    // -70 LUFS toward -14 would be a 56 dB boost of silence: no gain at all.
    CHECK_FALSE(export_plan::normalizationGain(-70.0f, -14.0f, -60.0f, -1.0f).has_value());
    CHECK(export_plan::plannedGainDb(true, -70.0f, -14.0f, -60.0f, -1.0f) == Catch::Approx(0.0f));
    CHECK_FALSE(
        export_plan::normalizationGain(std::numeric_limits<float>::quiet_NaN(), -14.0f, -3.0f, -1.0f).has_value());
    // A non-finite peak can't bound the gain either.
    CHECK_FALSE(
        export_plan::normalizationGain(-20.0f, -14.0f, std::numeric_limits<float>::quiet_NaN(), -1.0f).has_value());

    // A measurable loudness gets exactly AudioExporter::computeGain.
    const auto gain = export_plan::normalizationGain(-20.0f, -14.0f, -10.0f, -1.0f);
    REQUIRE(gain.has_value());
    CHECK(*gain == Catch::Approx(AudioExporter::computeGain(-20.0f, -14.0f, -10.0f, -1.0f)));
    CHECK(export_plan::plannedGainDb(true, -20.0f, -14.0f, -10.0f, -1.0f) == Catch::Approx(6.0f).margin(0.01));
    // Peak-limited: -3 dBTP may only rise 2 dB to the -1 dBTP ceiling.
    CHECK(export_plan::plannedGainDb(true, -20.0f, -14.0f, -3.0f, -1.0f) == Catch::Approx(2.0f).margin(0.01));
    // "As mastered" applies none, measurable or not.
    CHECK(export_plan::plannedGainDb(false, -20.0f, -14.0f, -10.0f, -1.0f) == Catch::Approx(0.0f));
}

TEST_CASE("ISRC acceptance follows the album master's rule", "[export][plan]")
{
    CHECK(export_plan::isAcceptableIsrc(""));                // none
    CHECK(export_plan::isAcceptableIsrc("US-ABC-25-00001")); // hyphenated
    CHECK(export_plan::isAcceptableIsrc("us abc 25 00001")); // spaced, lower case
    CHECK(export_plan::isAcceptableIsrc("GBA1B2500001"));    // alphanumeric registrant
    CHECK_FALSE(export_plan::isAcceptableIsrc("US-ABC-25-0001"));  // too short
    CHECK_FALSE(export_plan::isAcceptableIsrc("1S-ABC-25-00001")); // country must be letters
    CHECK_FALSE(export_plan::isAcceptableIsrc("US-ABC-2X-00001")); // year must be digits
}

TEST_CASE("Tempo and key are tagged only when detected confidently", "[export][plan]")
{
    CHECK(export_plan::reliableBpm(120.0f, 0.9f) == Catch::Approx(120.0f));
    CHECK(export_plan::reliableBpm(120.0f, 0.7f) == Catch::Approx(0.0f)); // at the threshold: not above it
    CHECK(export_plan::reliableBpm(0.0f, 0.95f) == Catch::Approx(0.0f));
    CHECK(export_plan::reliableKey("A minor", 0.8f) == "A minor");
    CHECK(export_plan::reliableKey("A minor", 0.5f).isEmpty());
}

TEST_CASE("Metadata map: WAV carries RIFF INFO tags and the aXML ISRC", "[export][plan]")
{
    export_plan::ExportMetadata m;
    m.title = "  Night Drive ";
    m.artist = "Khensu";
    m.isrc = "us-abc-25-00001";
    m.bpm = 119.6f;
    m.key = "A minor";
    const auto map = export_plan::metadataMap(Fmt::WAV, m);
    REQUIRE(map.count(juce::WavAudioFormat::riffInfoTitle) == 1u);
    CHECK(map.at(juce::WavAudioFormat::riffInfoTitle) == "Night Drive");
    CHECK(map.at(juce::WavAudioFormat::riffInfoArtist) == "Khensu");
    CHECK(map.at(juce::WavAudioFormat::internationalStandardRecordingCode) == "USABC2500001"); // canonical, 12 chars
    CHECK(map.at(juce::WavAudioFormat::riffInfoComment) == "BPM 120; Key A minor");
    CHECK(map.size() == 4u);
}

TEST_CASE("Metadata map: empty fields write nothing", "[export][plan]")
{
    CHECK(export_plan::metadataMap(Fmt::WAV, {}).empty());
    CHECK(export_plan::metadataMap(Fmt::MP3, {}).empty());

    export_plan::ExportMetadata m;
    m.artist = "Khensu";
    const auto map = export_plan::metadataMap(Fmt::WAV, m);
    CHECK(map.size() == 1u);
    CHECK(map.count(juce::WavAudioFormat::riffInfoArtist) == 1u);
    CHECK(map.count(juce::WavAudioFormat::internationalStandardRecordingCode) == 0u);
    CHECK(map.count(juce::WavAudioFormat::riffInfoComment) == 0u);
}

TEST_CASE("Metadata map: an invalid ISRC is left out", "[export][plan]")
{
    export_plan::ExportMetadata m;
    m.title = "Song";
    m.isrc = "not-an-isrc";
    const auto wav = export_plan::metadataMap(Fmt::WAV, m);
    CHECK(wav.count(juce::WavAudioFormat::internationalStandardRecordingCode) == 0u);
    CHECK(wav.size() == 1u);
    const auto mp3 = export_plan::metadataMap(Fmt::MP3, m);
    CHECK(mp3.count("id3comment") == 0u);
}

TEST_CASE("Metadata map: MP3 uses LAME's ID3 keys; other formats carry none", "[export][plan]")
{
    export_plan::ExportMetadata m;
    m.title = "Say \"Hi\"";
    m.artist = "Khensu";
    m.isrc = "US-ABC-25-00001";
    m.bpm = 90.0f;
    const auto mp3 = export_plan::metadataMap(Fmt::MP3, m);
    CHECK(mp3.at("id3title") == "Say 'Hi'"); // no double quotes on lame's command line
    CHECK(mp3.at("id3artist") == "Khensu");
    CHECK(mp3.at("id3comment") == "BPM 90; ISRC USABC2500001");
    CHECK(mp3.count(juce::WavAudioFormat::riffInfoTitle) == 0u);

    CHECK(export_plan::formatCarriesMetadata(Fmt::WAV));
    CHECK(export_plan::formatCarriesMetadata(Fmt::MP3));
    for (auto f : {Fmt::AIFF, Fmt::FLAC, Fmt::AAC}) {
        CHECK_FALSE(export_plan::formatCarriesMetadata(f));
        CHECK(export_plan::metadataMap(f, m).empty());
    }
}

TEST_CASE("The last output folder and format survive a round trip", "[export][plan]")
{
    export_presets::LastOutput last;
    last.folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getFullPathName();
    last.format = Fmt::FLAC;
    const auto back = export_presets::parseLastOutput(export_presets::serializeLastOutput(last));
    CHECK(back.folder == last.folder);
    REQUIRE(back.format.has_value());
    CHECK(*back.format == Fmt::FLAC);

    // Nothing stored, malformed, or an unknown format: nothing is assumed.
    const auto empty = export_presets::parseLastOutput({});
    CHECK(empty.folder.isEmpty());
    CHECK_FALSE(empty.format.has_value());
    CHECK_FALSE(export_presets::parseLastOutput("not json").format.has_value());
    const auto unknown = export_presets::parseLastOutput(R"({"folder": "C:/x", "format": "ogg"})");
    CHECK(unknown.folder == "C:/x");
    CHECK_FALSE(unknown.format.has_value());
}
