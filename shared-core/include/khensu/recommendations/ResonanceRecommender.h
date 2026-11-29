#pragma once
#include <khensu/analysis/AnalysisResult.h>
#include <khensu/targets/GenreEntry.h>
#include <khensu/targets/CreativeTarget.h>
#include <khensu/recommendations/Recommendation.h>
#include <khensu/recommendations/RecommendationType.h>
#include <khensu/recommendations/ProcessingStage.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace khensu {

class ResonanceRecommender {
  public:
    /// FULL-3: prominence is the service's quarter-octave peak over its
    /// half-octave surroundings (extended_analyzer.RES_EDGE_DB). At 5 dB it
    /// fires on 12-17% of released tracks and finds ~80% of injected +12 dB,
    /// Q 8 bells, which read about 6.5 dB on this scale. (The old 10 dB edge
    /// was on a 1.3 Hz-bin scale and fired on 87% of released tracks.)
    /// RES-1: the service now sends only peaks that also stand out of their
    /// neighbourhood (z-score >= 2, from a 3 dB floor); this edge stays at
    /// 5 dB until the corpus run measures what lowering it toward the
    /// service's floor costs in false alarms (MEAS-4).
    static constexpr float kMinProminenceDb = 5.0f;
    /// Severity: minor at the edge, moderate from 7 dB, 100 at 13 dB.
    /// TUNE-6: moderate from 6.25 dB alarmed on 9% of released tracks; from
    /// 7 dB, 5.7% - an injected +12 dB, Q 8 bell (about 6.3 dB on this scale)
    /// is then mostly a minor note, still with its notch fix.
    static constexpr float kSeverityAtEdge = 20.0f;
    static constexpr float kSeverityPerDb = 10.0f;
    /// A peak within this fraction of n x a lower peak (n = 2..kMaxHarmonic)
    /// is that peak's harmonic.
    static constexpr float kHarmonicTolerance = 0.03f;
    static constexpr int kMaxHarmonic = 8;
    /// A peak with harmonics is most likely a sustained musical note, not a
    /// room or instrument resonance: its severity is scaled down.
    static constexpr float kPitchedSeverityScale = 0.6f;
    /// The lead vocal's presence range, named in the finding's text.
    static constexpr float kVocalPresenceLowHz = 1000.0f;
    static constexpr float kVocalPresenceHighHz = 3000.0f;

    /// RES-1: the cut's Q is the peak's measured Q (its width at half its dB
    /// height), held to what an EQ can realise on a mix: at least kMinQ, and
    /// at most kMaxQLow at kMaxQLowHz rising (log-linear in frequency) to
    /// kMaxQHigh at kMaxQHighHz - a Q 40 cut at 300 Hz is 7.5 Hz wide and
    /// rings for a quarter of a second. kFallbackQ when the service sent none.
    static constexpr float kMinQ = 2.0f;
    static constexpr float kMaxQLow = 6.0f;
    static constexpr float kMaxQLowHz = 300.0f;
    static constexpr float kMaxQHigh = 40.0f;
    static constexpr float kMaxQHighHz = 10000.0f;
    static constexpr float kFallbackQ = 6.0f;
    /// RES-1: the dynamic notch. The offline DynamicEQ's detector (5 ms
    /// attack / 120 ms release on the rectified band) reads about 4 dB over
    /// the band's RMS on noise-like material (2.3 dB on a sine); its
    /// threshold sits one prominence under the band's typical level on that
    /// scale - about where the band would sit without the peak - so the cut
    /// works whenever the peak is excited and relaxes when the band goes
    /// quiet. Ratio 4 (MaskingChain's) clears an injected +12 dB bell in the
    /// service's render (tests/test_resonance_detector.py); a threshold AT
    /// the typical level did not. Fix-check on the corpus before shipping
    /// (MEAS-4).
    static constexpr float kDetectorOverRmsDb = 4.0f;
    static constexpr float kThresholdMinDb = -60.0f; ///< DynamicEQ threshold range
    static constexpr float kThresholdMaxDb = 0.0f;
    static constexpr float kMinDynamicOctaveQ = 0.3f; ///< DynamicEQ "q" range (1/octaves)
    static constexpr float kMaxDynamicOctaveQ = 18.0f;

    /// Highest realisable Q at `hz` (see kMaxQLow / kMaxQHigh).
    static float maxQFor(float hz)
    {
        if (!(hz > kMaxQLowHz)) return kMaxQLow;
        if (hz >= kMaxQHighHz) return kMaxQHigh;
        const float t = std::log2(hz / kMaxQLowHz) / std::log2(kMaxQHighHz / kMaxQLowHz);
        return kMaxQLow * std::pow(kMaxQHigh / kMaxQLow, t);
    }

    /// The cut's Q for a peak: its measured Q held to the realisable range.
    static float cutQ(const AnalysisResult::ResonancePeak& p)
    {
        const float measured = p.q.has_value() && std::isfinite(*p.q) && *p.q > 0.0f ? *p.q : kFallbackQ;
        return std::clamp(measured, kMinQ, maxQFor(p.hz));
    }

    /// A bell Q as the DynamicEQ stage's width parameter (its band is 1/q
    /// octaves wide): bandwidth N = 2/ln2 * asinh(1/(2Q)) octaves, q = 1/N.
    static float dynamicOctaveQ(float bellQ)
    {
        const double octaves = 2.0 / std::log(2.0) * std::asinh(1.0 / (2.0 * static_cast<double>(bellQ)));
        return std::clamp(static_cast<float>(1.0 / octaves), kMinDynamicOctaveQ, kMaxDynamicOctaveQ);
    }

    /// Nearest note name with octave, e.g. 219 Hz -> "A3".
    static std::string noteName(float hz)
    {
        if (hz <= 0.0f) return {};
        static const char* const kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        const int midi = static_cast<int>(std::lround(69.0 + 12.0 * std::log2(static_cast<double>(hz) / 440.0)));
        const int pc = ((midi % 12) + 12) % 12;
        return std::string(kNames[pc]) + std::to_string(midi / 12 - 1);
    }

    /// Groups strong peaks into harmonic series: each group's first entry is
    /// the lowest peak (its fundamental), followed by the peaks at whole
    /// multiples of it. Real-song check 2026-11-14: 219, 440 and 880 Hz were
    /// one sustained A3 reported as three findings, the first at severity 100.
    static std::vector<std::vector<AnalysisResult::ResonancePeak>>
    harmonicGroups(const std::vector<AnalysisResult::ResonancePeak>& hotspots)
    {
        std::vector<AnalysisResult::ResonancePeak> strong;
        for (const auto& p : hotspots)
            if (p.prominence >= kMinProminenceDb && p.hz > 0.0f) strong.push_back(p);
        std::sort(strong.begin(), strong.end(), [](const auto& a, const auto& b) { return a.hz < b.hz; });

        std::vector<std::vector<AnalysisResult::ResonancePeak>> groups;
        for (const auto& p : strong) {
            bool placed = false;
            for (auto& g : groups) {
                const float root = g.front().hz;
                const float n = std::round(p.hz / root);
                if (n >= 2.0f && n <= static_cast<float>(kMaxHarmonic) &&
                    std::abs(p.hz / (n * root) - 1.0f) <= kHarmonicTolerance) {
                    g.push_back(p);
                    placed = true;
                    break;
                }
            }
            if (!placed) groups.push_back({p});
        }
        return groups;
    }

    std::vector<Recommendation> recommend(const AnalysisResult& result, const GenreEntry& /*genre*/,
                                          const CreativeTarget& /*target*/) const
    {
        std::vector<Recommendation> out;
        if (!result.resonance.has_value()) return out;

        for (const auto& group : harmonicGroups(result.resonance->hotspots)) {
            const auto& root = group.front();
            const bool pitched = group.size() > 1;
            float maxProminence = 0.0f;
            for (const auto& p : group) maxProminence = std::max(maxProminence, p.prominence);

            float sev = std::clamp(kSeverityAtEdge + (maxProminence - kMinProminenceDb) * kSeverityPerDb,
                                   kSeverityAtEdge, 100.0f);
            if (pitched) sev = std::max(10.0f, sev * kPitchedSeverityScale);

            const std::string hz = std::to_string(int(root.hz));
            std::string harmonicsList;
            for (std::size_t i = 1; i < group.size(); ++i)
                harmonicsList += (i > 1 ? ", " : "") + std::to_string(int(group[i].hz));

            Recommendation r;
            r.id = "resonance_hotspot_" + hz + "hz_" + result.file_id;
            r.type = RecommendationType::Technical;
            r.severity = sev;
            r.confidence = pitched ? 0.5f : 0.72f;
            r.stem_or_bus = "Master";
            r.is_target_relative = false;
            r.safe_to_auto_apply = false;
            r.stage = ProcessingStage::MixBus;
            r.chain_position = 4;
            r.is_taste_decision = false;
            if (pitched) {
                const std::string note = noteName(root.hz);
                r.what = "Tonal peak at " + hz + " Hz (" + note + ", " + std::to_string(int(root.prominence)) +
                         " dB prominence) with harmonics at " + harmonicsList +
                         " Hz - most likely one sustained note, not a resonance.";
                r.why_helps = "A note that stands this far out of the spectrum for the whole song can drone "
                              "and mask what plays around it, but it may be the part the song is built on.";
                r.suggested_action = "Find the part holding " + note +
                                     " (a pad, drone, bass or ringing string). If it sits too far forward, "
                                     "lower it or use a dynamic EQ at " +
                                     hz + " Hz that only cuts while it rings.";
                r.engineer_note = "Peaks at whole multiples of " + hz +
                                  " Hz were grouped as one harmonic series. A static notch on the master "
                                  "would thin every part that plays this note.";
                r.confidence_reason = "The harmonics point to a musical tone; 50% confidence because only "
                                      "listening tells whether it is too loud or the song's centre.";
                r.trade_off = "Cutting a musical note changes the part, not just the mix balance.";
                r.how_to_verify = "Solo " + hz +
                                  " Hz with a narrow boost: a steady pitched tone is the note. "
                                  "A/B any cut against the original at matched loudness.";
            } else {
                r.what = "Resonance hotspot detected at " + hz + " Hz (" + std::to_string(int(root.prominence)) +
                         " dB prominence).";
                r.why_helps = "Narrow spectral peaks cause pitch-specific loudness that can feel "
                              "unpleasant or mask other frequency content.";
                r.engineer_note = "Detected where the peak's prominence stands out of the bands around it; the "
                                  "cut's Q comes from the peak's measured width. Verify by listening - some "
                                  "prominences are intentional (kick fundamental, etc.).";
                r.confidence_reason = "Prominence computed from spectral magnitude; 72% confidence accounts for "
                                      "the possibility the peak is an intentional tonal element.";
                r.trade_off = "Over-notching a fundamental frequency can make the element sound thin. "
                              "Check by A/B comparing with and without the cut.";
                r.how_to_verify = "Solo the resonant frequency with a narrow band EQ boost - if it sounds "
                                  "like a 'singing' tone, it's an unwanted resonance. Cut until it blends.";
            }
            const float q = cutQ(root);
            const std::string qText = std::to_string(static_cast<int>(std::lround(q)));
            r.suggested_parameters["eq_center_hz"] = root.hz;
            r.suggested_parameters["eq_q"] = q;
            // A rendered fix only for a plain resonance: a pitched one is a
            // note, and its advice is a dynamic EQ on the part, not a cut on
            // the master. The quarter-octave average reads a bell at about
            // half its height: cut up to 1.5x the prominence (a +12 dB bell
            // reads ~6.5).
            const float maxCut = std::clamp(root.prominence * 1.5f, 3.0f, 12.0f);
            const bool dynamic = !pitched && root.level_db.has_value() && std::isfinite(*root.level_db);
            if (dynamic) {
                // RES-1: a self-keyed dynamic notch (MaskingChain's DynamicEQ
                // plan with no key stem), cutting only while the band is above
                // the level it would have without the peak.
                r.suggested_parameters["dyneq_freq_hz"] = root.hz;
                r.suggested_parameters["dyneq_q"] = dynamicOctaveQ(q);
                r.suggested_parameters["dyneq_threshold_db"] =
                    std::clamp(*root.level_db + kDetectorOverRmsDb - root.prominence, kThresholdMinDb, kThresholdMaxDb);
                r.suggested_parameters["dyneq_max_cut_db"] = maxCut;
                r.suggested_action = "Apply a dynamic EQ cut at " + hz + " Hz (Q " + qText +
                                     ") that only works while the band rises above its usual level, up to " +
                                     std::to_string(static_cast<int>(std::lround(maxCut))) + " dB.";
            } else if (!pitched) {
                // No band level (an older service): the static notch.
                r.suggested_parameters["eq_cut_db"] = maxCut;
                r.suggested_action = "Apply a narrow notch EQ (Q " + qText + ") at " + hz +
                                     " Hz. Start with 2-3 dB cut and listen for improvement.";
            }
            r.alternative_strategies = {
                dynamic ? "Use a static notch at the same frequency and Q if the resonance never changes level."
                        : "Use a dynamic EQ to cut the resonance only when it exceeds a threshold.",
                "Trace the resonance back to its source instrument and address it on the channel, not the master.",
            };
            // TUNE-7: what the old midrange_vocal_masking finding said, on the
            // one finding that measures the peak.
            if (root.hz >= kVocalPresenceLowHz && root.hz <= kVocalPresenceHighHz)
                r.why_helps += " At " + hz + " Hz it sits in the lead vocal's presence range (1-3 kHz), where a "
                               "build-up in the backing parts can bury the vocal.";
            out.push_back(std::move(r));
        }
        return out;
    }
};

} // namespace khensu
