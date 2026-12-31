// shared-core/include/khensu/recommendations/MeasurabilityRecommender.h
// AUD-FALSE-003: is there anything in this file to judge?
#pragma once
#include <khensu/analysis/AnalysisResult.h>
#include <khensu/recommendations/LoudnessRecommender.h>
#include <khensu/recommendations/Recommendation.h>
#include <khensu/recommendations/RecommenderCommon.h>
#include <khensu/targets/CreativeTarget.h>
#include <khensu/targets/GenreEntry.h>
#include <string>
#include <vector>

namespace khensu {

/// One verdict every recommender is gated on (AUD-FALSE-003). Digital
/// silence used to read "too dark" and "over-compressed" at full severity and
/// a 50 ms tone "too loud", each with a rendered fix: the level guard the
/// loudness rules had (AUDIT-069) was never applied to the tone, dynamics and
/// low-end rules. A file that is silent, or shorter than one loudness block,
/// now gets one finding that says so and no others.
class MeasurabilityRecommender {
  public:
    /// One BS.1770 gating block. Under it there is no integrated loudness to
    /// speak of, and every spectrum is a single padded frame.
    static constexpr double kMinSeconds = 0.4;

    enum class Verdict { Measurable, Silent, TooShort };

    /// `duration_seconds` is 0 on a result the native pass did not measure
    /// (a hand-built or older stored one): no claim is made about those.
    static Verdict verdict(const AnalysisResult& result) noexcept
    {
        if (result.duration_seconds <= 0.0) return Verdict::Measurable;
        if (result.duration_seconds < kMinSeconds) return Verdict::TooShort;
        if (result.loudness.lufs_integrated <= LoudnessRecommender::kSilentLufs) return Verdict::Silent;
        return Verdict::Measurable;
    }

    /// Empty when the file can be judged; otherwise the one finding to show.
    std::vector<Recommendation> recommend(const AnalysisResult& result, const GenreEntry& /*genre*/,
                                          const CreativeTarget& /*target*/) const
    {
        std::vector<Recommendation> out;
        const auto v = verdict(result);
        if (v == Verdict::Measurable) return out;

        using namespace khensu::recommendations::common;
        auto r = makeRecommendation(result.file_id, "nothing_to_analyse", 50.0f, 0.95f, "Master",
                                    ProcessingStage::Unknown, 0);
        if (v == Verdict::Silent) {
            r.what = "Nothing to analyse: the file is silent.";
            r.why_helps = "No level in the file reaches the loudness meter's -70 LUFS gate, so tone, dynamics "
                          "and stereo readings would describe the noise floor, not a mix.";
            r.suggested_action = "Check the export: bounce the full song range with the master unmuted, then "
                                 "load the new file.";
            r.engineer_note = "Usual causes are a muted master or channel, an empty export range, or a "
                              "bounce taken before the first note.";
        } else {
            r.what = "Nothing to analyse: the file is too short (" + f2(static_cast<float>(result.duration_seconds)) +
                     " s).";
            r.why_helps = "Loudness is measured in 400 ms blocks and tone over many frames; a file shorter than "
                          "one block has no reading that means anything.";
            r.suggested_action = "Load the full bounce. For a one-shot or a sample, use a file of at least " +
                                 f1(static_cast<float>(kMinSeconds)) + " s.";
            r.engineer_note = "Usual causes are a truncated export or the wrong file.";
        }
        r.how_to_verify = "Load the corrected file: the findings and the meters fill in.";
        out.push_back(std::move(r));
        return out;
    }
};

} // namespace khensu
