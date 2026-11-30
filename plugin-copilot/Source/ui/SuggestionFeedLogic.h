// plugin-copilot/Source/ui/SuggestionFeedLogic.h
// Pure, component-free logic behind the plugin's Suggestions feed, kept apart
// so it can be unit-tested (tests/plugin/SuggestionFeedLogicTest.cpp):
//   - the red / amber / blue / green severity system shared with the desktop
//   - the clipboard automation envelope, with the right unit per parameter
// THREAD_CONTEXT(AnyThread)
#pragma once
#include <JuceHeader.h>
#include <khensu/recommendations/Recommendation.h>
#include <khensu/recommendations/RecommendationType.h>
#include <algorithm>

namespace khensu::plugin_ui {

// ---- Severity ----------------------------------------------------------------
/// One system everywhere (desktop Mix Notes, EQ annotations, plugin feed):
/// red = severe, amber = moderate, blue = minor, green = strength only. The
/// feed used to draw everything under 40 green, so minor problems read as wins.
enum class SeverityBand { Severe, Moderate, Minor, Strength };

inline SeverityBand severityBand(float severity, bool isStrength) noexcept
{
    if (isStrength) return SeverityBand::Strength;
    if (severity >= 70.0f) return SeverityBand::Severe;
    if (severity >= 40.0f) return SeverityBand::Moderate;
    return SeverityBand::Minor;
}

inline SeverityBand severityBand(const Recommendation& rec) noexcept
{
    return severityBand(rec.severity, rec.type == RecommendationType::Strength);
}

inline const char* severityName(SeverityBand b) noexcept
{
    switch (b) {
    case SeverityBand::Severe:
        return "Severe";
    case SeverityBand::Moderate:
        return "Moderate";
    case SeverityBand::Minor:
        return "Minor";
    case SeverityBand::Strength:
    default:
        return "Strength";
    }
}

// ---- Automation envelope -------------------------------------------------------
/// The value column's unit for a suggested-parameter key.
inline juce::String unitForParameter(const juce::String& key)
{
    const auto k = key.toLowerCase();
    if (k.contains("freq") || k.contains("hz")) return "Hz";
    if (k.contains("_ms") || k.endsWith("ms") || k.contains("attack") || k.contains("release")) return "ms";
    if (k.contains("ratio")) return ":1";
    if (k == "q" || k.endsWith("_q") || k.contains("_q_")) return "Q";
    if (k.contains("db") || k.contains("gain") || k.contains("thresh") || k.contains("ceiling")) return "dB";
    return "value";
}

struct Envelope {
    juce::String text;          ///< tab-separated, ready for the clipboard
    juce::String parameterName; ///< which suggested parameter it automates ("" = none)
    juce::String unit;          ///< the value column's unit
};

/// Builds a clipboard automation envelope for `rec`. Prefers a gain /
/// threshold parameter (what an automation lane usually rides); the header
/// names the parameter and its real unit, so a Hz value is never written
/// under "Value (dB)". dB moves are relative rides (0 = unchanged); absolute
/// parameters (Hz, ms, ratio, Q) hold their value outside the time range.
inline Envelope buildEnvelope(const Recommendation& rec)
{
    Envelope env;
    juce::String key;
    float value = 0.0f;
    bool found = false;
    for (const auto& [k, v] : rec.suggested_parameters) {
        const juce::String jk(k);
        if (jk.containsIgnoreCase("gain") || jk.containsIgnoreCase("thresh")) {
            key = jk;
            value = v;
            found = true;
            break;
        }
    }
    if (!found && !rec.suggested_parameters.empty()) {
        key = juce::String(rec.suggested_parameters.begin()->first);
        value = rec.suggested_parameters.begin()->second;
        found = true;
    }
    env.parameterName = key;
    env.unit = found ? unitForParameter(key) : juce::String("dB");

    const bool relative = env.unit == "dB";
    if (!found) value = -2.0f; // a gentle default reduction
    const float rest = relative ? 0.0f : value;

    env.text << "// Khensu Automation Envelope" << (key.isNotEmpty() ? " - " + key : juce::String()) << "\n"
             << "// Time (s)\tValue (" << env.unit << ")\n";
    auto line = [&env](float t, float v) { env.text << juce::String(t, 2) << "\t" << juce::String(v, 2) << "\n"; };
    if (rec.time_range.has_value()) {
        const float tStart = rec.time_range->start_sec;
        // LOW-17: a zero-length (or reversed) range still ramps forward in
        // time - the ramp-in and ramp-out points never cross.
        const float tEnd = std::max(rec.time_range->end_sec, tStart + 0.2f);
        line(0.0f, rest);
        line(tStart, rest);
        line(tStart + 0.1f, value);
        line(tEnd, value);
        line(tEnd + 0.1f, rest);
    } else {
        line(0.0f, value);
        line(120.0f, value);
    }
    return env;
}

} // namespace khensu::plugin_ui
