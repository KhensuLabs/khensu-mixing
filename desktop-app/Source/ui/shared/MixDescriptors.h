// desktop-app/Source/ui/shared/MixDescriptors.h
// Mix descriptors: four plain words for how a mix sounds - tone (Dark ...
// Very bright, from spectral tilt), width (Near mono ... Very wide), dynamics
// (Squashed ... Very dynamic, from crest factor) and loudness (Quiet ... Very
// loud, integrated LUFS).
//
// The cut-offs are not typed numbers: they are the 10th / 25th / 75th / 90th
// percentiles of the released tracks the genre corpus measured with the app's
// own analyzer (resources/genre_norms/genre_corpus_stats.json, "all";
// scripts/measure_genre_norms.py stats). A word therefore says "compared with
// released music", never "good" or "bad", and each comes with the measured
// value and roughly where it ranks, so the label can always be checked.
// THREAD_CONTEXT(Any) - pure functions over a parsed JSON var.
#pragma once
#include <JuceHeader.h>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace khensu::mix_descriptors {

/// Corpus quantiles of one metric: p10, p25, median, p75, p90.
struct Quantiles {
    std::array<double, 5> q{};
};

/// The corpus quantiles for `key` ("tilt_db_per_octave", "width",
/// "crest_factor_db", "lufs") from a genre_corpus_stats.json document, or
/// nothing when the document predates the quartiles.
inline std::optional<Quantiles> quantilesFor(const juce::var& stats, const char* key)
{
    const auto m = stats["all"][juce::Identifier(key)];
    if (!m.isObject()) return std::nullopt;
    static const char* const names[] = {"p10", "p25", "median", "p75", "p90"};
    Quantiles out;
    for (size_t i = 0; i < 5; ++i) {
        const auto v = m[juce::Identifier(names[i])];
        if (v.isVoid()) return std::nullopt;
        out.q[i] = static_cast<double>(v);
    }
    for (size_t i = 1; i < 5; ++i)
        if (!(out.q[i] >= out.q[i - 1])) return std::nullopt;
    return out;
}

/// Which of the five bands `v` falls in: 0 below p10, 1 p10-p25, 2 p25-p75,
/// 3 p75-p90, 4 above p90.
inline int bandOf(double v, const Quantiles& qs) noexcept
{
    if (v < qs.q[0]) return 0;
    if (v < qs.q[1]) return 1;
    if (v <= qs.q[3]) return 2;
    if (v <= qs.q[4]) return 3;
    return 4;
}

/// Approximate share of the corpus below `v` (0..100), interpolated between
/// the known quantiles and clamped to 10..90 outside them (the tails beyond
/// are not measured finely enough to say more).
inline int percentileOf(double v, const Quantiles& qs) noexcept
{
    static constexpr double ranks[] = {10.0, 25.0, 50.0, 75.0, 90.0};
    if (v <= qs.q[0]) return 10;
    if (v >= qs.q[4]) return 90;
    for (size_t i = 1; i < 5; ++i)
        if (v <= qs.q[i]) {
            const double span = qs.q[i] - qs.q[i - 1];
            const double t = span > 0.0 ? (v - qs.q[i - 1]) / span : 0.5;
            return juce::roundToInt(ranks[i - 1] + t * (ranks[i] - ranks[i - 1]));
        }
    return 90;
}

enum class Axis { Tone, Width, Dynamics, Loudness };

struct Descriptor {
    Axis axis = Axis::Tone;
    juce::String word;   ///< e.g. "Bright"
    juce::String reason; ///< e.g. "Tilt -0.4 dB/oct: brighter than about 85% of released tracks."
    int band = 2;        ///< 0..4, see bandOf
};

/// The measured inputs (the same fields the Genre Fit card plots). Leave a
/// field empty when it was not measured; that axis is then left out.
struct Inputs {
    std::optional<double> tiltDbPerOctave, width, crestDb, lufs;
};

namespace detail {
struct AxisSpec {
    Axis axis;
    const char* key;
    const char* metric; ///< how the value is named in the reason
    const char* unit;
    std::array<const char*, 5> words;
    const char* more; ///< comparative for a value above the median
    const char* less; ///< comparative for a value below it
};

inline const std::array<AxisSpec, 4>& specs()
{
    static const std::array<AxisSpec, 4> s{{
        {Axis::Tone,
         "tilt_db_per_octave",
         NEEDS_TRANS("Tilt"),
         "dB/oct",
         {NEEDS_TRANS("Dark"), NEEDS_TRANS("Warm"), NEEDS_TRANS("Balanced"), NEEDS_TRANS("Bright"),
          NEEDS_TRANS("Very bright")},
         NEEDS_TRANS("brighter"),
         NEEDS_TRANS("darker")},
        {Axis::Width,
         "width",
         NEEDS_TRANS("Width"),
         "",
         {NEEDS_TRANS("Near mono"), NEEDS_TRANS("Narrow"), NEEDS_TRANS("Typical width"), NEEDS_TRANS("Wide"),
          NEEDS_TRANS("Very wide")},
         NEEDS_TRANS("wider"),
         NEEDS_TRANS("narrower")},
        {Axis::Dynamics,
         "crest_factor_db",
         NEEDS_TRANS("Crest"),
         "dB",
         {NEEDS_TRANS("Squashed"), NEEDS_TRANS("Dense"), NEEDS_TRANS("Moderate dynamics"), NEEDS_TRANS("Open"),
          NEEDS_TRANS("Very dynamic")},
         NEEDS_TRANS("more dynamic"),
         NEEDS_TRANS("more compressed")},
        {Axis::Loudness,
         "lufs",
         NEEDS_TRANS("Loudness"),
         "LUFS",
         {NEEDS_TRANS("Quiet"), NEEDS_TRANS("Soft"), NEEDS_TRANS("Typical loudness"), NEEDS_TRANS("Loud"),
          NEEDS_TRANS("Very loud")},
         NEEDS_TRANS("louder"),
         NEEDS_TRANS("quieter")},
    }};
    return s;
}

inline juce::String formatValue(double v, const char* unit)
{
    const int dp = std::abs(v) >= 100.0 ? 0 : (std::abs(v) >= 1.0 ? 1 : 2);
    juce::String s(v, dp);
    if (unit != nullptr && *unit != 0) s << " " << unit;
    return s;
}
} // namespace detail

/// The descriptors for the measured inputs, in Tone, Width, Dynamics,
/// Loudness order. An axis is skipped when its value is missing or the
/// corpus document lacks its quartiles.
inline std::vector<Descriptor> describe(const juce::var& stats, const Inputs& in)
{
    std::vector<Descriptor> out;
    const std::optional<double> values[] = {in.tiltDbPerOctave, in.width, in.crestDb, in.lufs};
    const int n = static_cast<int>(stats["all"]["n"]);
    for (size_t i = 0; i < detail::specs().size(); ++i) {
        const auto& spec = detail::specs()[i];
        const auto& v = values[i];
        if (!v || !std::isfinite(*v)) continue;
        const auto qs = quantilesFor(stats, spec.key);
        if (!qs) continue;
        Descriptor d;
        d.axis = spec.axis;
        d.band = bandOf(*v, *qs);
        d.word = juce::translate(spec.words[static_cast<size_t>(d.band)]);
        const int pct = percentileOf(*v, *qs);
        const bool above = *v >= qs->q[2];
        const int share = above ? pct : 100 - pct;
        juce::String reason = juce::translate(spec.metric) + " " + detail::formatValue(*v, spec.unit) + ": ";
        if (share <= 55)
            reason << TRANS("close to the middle of");
        else
            reason << juce::translate(above ? spec.more : spec.less) << " " << TRANS("than about") << " "
                   << juce::String(share) << "% " << TRANS("of");
        reason << " " << (n > 0 ? juce::String(n) + " " : juce::String()) << TRANS("released tracks.");
        d.reason = reason;
        out.push_back(std::move(d));
    }
    return out;
}

} // namespace khensu::mix_descriptors
