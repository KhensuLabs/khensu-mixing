// desktop-app/Source/ui/ExportDelivery/ExportPlan.h
#pragma once
#include <JuceHeader.h>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <vector>
#include "../../export/AudioExporter.h"
#include "AlbumSequence.h"
#include <khensu/ipc/HttpServiceBridge.h>

/// Pure export-planning helpers for ExportScreen / FormatPanel - no UI, no
/// I/O beyond juce::File path arithmetic, so they are unit-tested directly
/// (tests/ui/ExportPlanTest.cpp).
namespace khensu::export_plan {

/// The file extension (with the dot) a format writes. The output path follows
/// the format, so picking FLAC after choosing "export.wav" can't write FLAC
/// bytes into a .wav (UIX-03).
inline juce::String extensionFor(AudioExportOptions::Format format)
{
    switch (format) {
    case AudioExportOptions::Format::MP3: return ".mp3";
    case AudioExportOptions::Format::AAC: return ".m4a";
    case AudioExportOptions::Format::AIFF: return ".aiff";
    case AudioExportOptions::Format::FLAC: return ".flac";
    case AudioExportOptions::Format::WAV: break;
    }
    return ".wav";
}

/// `path` with its extension replaced to match `format` (empty stays empty).
inline juce::String withFormatExtension(const juce::String& path, AudioExportOptions::Format format)
{
    if (path.isEmpty()) return {};
    return juce::File(path).withFileExtension(extensionFor(format)).getFullPathName();
}

/// A legal default file name for a session's export: the session name made
/// legal on every OS (UIX-04 / UIX-21: "Mix: v2?" broke Windows), or
/// "export" when nothing usable is left.
inline juce::String defaultFileName(const juce::String& sessionName, AudioExportOptions::Format format)
{
    juce::String base = juce::File::createLegalFileName(sessionName.trim()).trim();
    while (base.endsWithChar('.'))
        base = base.dropLastCharacters(1);
    if (base.isEmpty()) base = "export";
    return base + extensionFor(format);
}

/// Why an export must not write to `output`, or empty when it may. Never the
/// session's original, the file being exported, or any file the render
/// history references - those would destroy the session's own audio (UIX-04).
inline juce::String rejectOutputPath(const juce::String& output, const juce::String& sessionSource,
                                     const juce::String& exportSource, const std::vector<juce::String>& renderPaths)
{
    if (output.isEmpty()) return TRANS("Choose an output file path in the Format panel.");
    const juce::File out(output);
    if (sessionSource.isNotEmpty() && out == juce::File(sessionSource))
        return TRANS("That is the session's original file - choose a different export path.");
    if (exportSource.isNotEmpty() && out == juce::File(exportSource))
        return TRANS("That is the file being exported - choose a different export path.");
    for (const auto& r : renderPaths)
        if (r.isNotEmpty() && out == juce::File(r))
            return TRANS("That file is in the session's render history - choose a different export path.");
    return {};
}

/// The service reports -70 LUFS (the absolute gate) for silence and for audio
/// shorter than one 400 ms gating block.
inline constexpr float kUnmeasurableLufs = -70.0f;

/// Whether an integrated loudness can drive a normalisation gain. At or
/// below the -70 LUFS gate (or non-finite) it cannot: normalising "-70 LUFS"
/// to -14 would boost silence by 56 dB.
inline bool isMeasurableLufs(float lufs) noexcept { return std::isfinite(lufs) && lufs > kUnmeasurableLufs + 0.05f; }

/// The linear gain an export applies toward `targetLufs`, or nullopt when the
/// measured loudness (or peak) cannot drive one - the export then keeps unity
/// gain and says so.
inline std::optional<float> normalizationGain(float measuredLufs, float targetLufs, float truePeakDbtp,
                                              float ceilingDbtp)
{
    if (!isMeasurableLufs(measuredLufs) || !std::isfinite(truePeakDbtp)) return std::nullopt;
    return AudioExporter::computeGain(measuredLufs, targetLufs, truePeakDbtp, ceilingDbtp);
}

/// The gain (dB) the export applies. "As mastered" applies none (UIX-02),
/// and neither does an unmeasurable loudness (unity is written).
inline float plannedGainDb(bool normalize, float measuredLufs, float targetLufs, float truePeakDbtp, float ceilingDbtp)
{
    if (!normalize) return 0.0f;
    const auto lin = normalizationGain(measuredLufs, targetLufs, truePeakDbtp, ceilingDbtp);
    if (!lin.has_value()) return 0.0f;
    return 20.0f * std::log10(juce::jmax(1.0e-6f, *lin));
}

// ---- Embedded metadata --------------------------------------------------------

/// The tags an export writes. Empty fields write nothing.
struct ExportMetadata {
    juce::String title;
    juce::String artist;
    juce::String isrc;  ///< as typed; canonicalised (or dropped) by metadataMap()
    float bpm = 0.0f;   ///< 0 = unknown / not reliable enough to write
    juce::String key;   ///< empty = unknown / not reliable enough to write
};

/// The confidences above which the detected tempo / key are written - the
/// Dashboard summary's "Pass" thresholds (SummaryPanel).
inline constexpr float kReliableBpmConfidence = 0.7f;
inline constexpr float kReliableKeyConfidence = 0.6f;

/// The detected tempo when it is reliable enough to tag, else 0.
inline float reliableBpm(float bpm, float confidence) noexcept
{
    return std::isfinite(bpm) && bpm > 0.0f && confidence > kReliableBpmConfidence ? bpm : 0.0f;
}

/// The detected key when it is reliable enough to tag, else empty.
inline juce::String reliableKey(const juce::String& key, float confidence)
{
    return confidence > kReliableKeyConfidence ? key.trim() : juce::String();
}

/// An ISRC the export may write: empty (none) or a valid code in any spacing.
/// The rule is the album master's (album_seq::canonicalIsrc).
inline bool isAcceptableIsrc(const juce::String& raw) { return album_seq::canonicalIsrc(raw).has_value(); }

/// Whether `format`'s writer stores tags: WAV (RIFF INFO + the BWF aXML ISRC)
/// and MP3 (LAME's ID3). JUCE's AIFF, FLAC and AAC writers store none.
inline bool formatCarriesMetadata(AudioExportOptions::Format format) noexcept
{
    return format == AudioExportOptions::Format::WAV || format == AudioExportOptions::Format::MP3;
}

/// The writer metadata map for `format` (AudioExportOptions::metadata).
/// WAV: INAM title, IART artist, ICMT "BPM 120; Key A minor", and the ISRC in
/// the aXML chunk. MP3: ID3 title, artist and a comment carrying BPM / key /
/// ISRC (LAME's command line has no ISRC or BPM flag). An invalid ISRC is
/// left out (the screen refuses the export before that). Empty fields write
/// nothing, and formats without tags get an empty map.
inline std::unordered_map<juce::String, juce::String> metadataMap(AudioExportOptions::Format format,
                                                                  const ExportMetadata& m)
{
    std::unordered_map<juce::String, juce::String> out;
    if (!formatCarriesMetadata(format)) return out;

    const auto title = m.title.trim();
    const auto artist = m.artist.trim();
    const auto key = m.key.trim();
    const juce::String isrc = album_seq::canonicalIsrc(m.isrc).value_or(juce::String());
    const bool mp3 = format == AudioExportOptions::Format::MP3;

    juce::StringArray comment;
    if (m.bpm > 0.0f && std::isfinite(m.bpm)) comment.add("BPM " + juce::String(juce::roundToInt(m.bpm)));
    if (key.isNotEmpty()) comment.add("Key " + key);
    if (mp3 && isrc.isNotEmpty()) comment.add("ISRC " + isrc);
    const auto commentText = comment.joinIntoString("; ");

    if (mp3) {
        // The values go to lame.exe as command-line arguments: no double quotes.
        auto arg = [](const juce::String& s) { return s.replaceCharacter('"', '\''); };
        if (title.isNotEmpty()) out["id3title"] = arg(title);
        if (artist.isNotEmpty()) out["id3artist"] = arg(artist);
        if (commentText.isNotEmpty()) out["id3comment"] = arg(commentText);
        return out;
    }
    if (title.isNotEmpty()) out[juce::WavAudioFormat::riffInfoTitle] = title;
    if (artist.isNotEmpty()) out[juce::WavAudioFormat::riffInfoArtist] = artist;
    if (commentText.isNotEmpty()) out[juce::WavAudioFormat::riffInfoComment] = commentText;
    if (isrc.isNotEmpty()) out[juce::WavAudioFormat::internationalStandardRecordingCode] = isrc;
    return out;
}

/// Re-grades a compliance result measured on the SOURCE as it will read
/// after the export gain (UIX-05): integrated loudness, true peak and the
/// short-term max all move by `gainDb`; loudness range and channel count
/// don't. Mirrors delivery_targets.evaluate's rules: the integrated window
/// fails only when the target has a tolerance (else it warns, with a 0.5 LU
/// window), true peak over the ceiling fails, the short-term cap warns.
inline ipc::HttpServiceBridge::DeliveryTargetResult
predictAfterGain(ipc::HttpServiceBridge::DeliveryTargetResult measured, double gainDb,
                 std::optional<double> toleranceLu)
{
    if (std::abs(gainDb) < 1.0e-6) return measured;
    for (auto& c : measured.checks) {
        if (!c.measured.has_value()) continue;
        if (c.id == "integrated") {
            c.measured = *c.measured + gainDb;
            if (c.target.has_value()) {
                c.delta = *c.measured - *c.target;
                const bool within = std::abs(*c.delta) <= toleranceLu.value_or(0.5);
                c.status = within ? "pass" : (toleranceLu.has_value() ? "fail" : "warn");
                c.note = juce::String(*c.measured, 1).toStdString() + " LUFS after the export gain, against "
                         + juce::String(*c.target, 1).toStdString() + " LUFS.";
                c.fix = within ? std::string() : std::string("Adjust the export target or the master's level.");
            }
        } else if (c.id == "true_peak") {
            c.measured = *c.measured + gainDb;
            if (c.target.has_value()) {
                c.delta = *c.measured - *c.target;
                const bool over = *c.measured > *c.target;
                c.status = over ? "fail" : "pass";
                c.note = "True peak " + juce::String(*c.measured, 1).toStdString() + " dBTP after the export gain"
                         + (over ? std::string(" - over the ceiling.") : std::string(" - within the ceiling."));
                c.fix = over ? std::string("True-peak limit the master before exporting.") : std::string();
            }
        } else if (c.id == "short_term_max") {
            c.measured = *c.measured + gainDb;
            if (c.target.has_value()) {
                c.delta = *c.measured - *c.target;
                c.status = *c.measured > *c.target ? "warn" : "pass";
            }
        }
    }
    bool anyFail = false, anyWarn = false;
    for (const auto& c : measured.checks) {
        anyFail = anyFail || c.status == "fail";
        anyWarn = anyWarn || c.status == "warn";
    }
    measured.overall = anyFail ? "fail" : anyWarn ? "warn" : "pass";
    return measured;
}

} // namespace khensu::export_plan
