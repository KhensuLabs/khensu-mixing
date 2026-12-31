// desktop-app/Source/session/RecommendationChain.h
#pragma once
#include <juce_core/juce_core.h>
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/mixerchain/RecommendationDspMapper.h>
#include <khensu/recommendations/Recommendation.h>
#include <vector>

namespace khensu {

/// The effect chain that renders `rec`'s suggested parameters (the Feedback
/// Decoder's keys mapped onto dsp.py's effect vocabulary). Empty when the
/// finding is advice-only - nothing concrete to render. A tonal fix's
/// eq_makeup_gain_db (EQ-FIT: minus the EQ's predicted loudness change) joins
/// the chain's Gain. For a Master `target` the static EQ keeps the master
/// guard rails (mixerchain::kMasterEqMaxGainDb / kMasterEqMaxQ) and its
/// make-up shrinks with the capped gain. A desktop caller passes
/// IRenders::fixTarget() - the session's (AUD-WIRE-001): before, every one
/// took the Mix default, so a finished stereo file got shelves of 12-15 dB.
std::vector<ipc::HttpServiceBridge::EffectSpec> buildRecommendationChain(
    const Recommendation& rec, mixerchain::FixTarget target = mixerchain::FixTarget::Mix);

/// NEW-4: the finding's suggested move at `amount` of its size (0.5 = half):
/// every gain / drive / boost in dB scales toward 0, a compressor ratio and a
/// stereo width toward 1 (no change); levels (thresholds) and frequencies stay.
Recommendation scaledRecommendation(const Recommendation& rec, float amount);

/// The chain in a few words, for the fix's result card (AUD-UX-002):
/// "Low shelf 120 Hz +2.0 dB, Limiter at -1.0 dB".
juce::String describeChain(const std::vector<ipc::HttpServiceBridge::EffectSpec>& chain);

/// T3-A: whether the over_compressed finding renders its upward expander
/// (UpwardExpander, from upexp_threshold_db / upexp_ratio) instead of its
/// compressor. Off unless KHENSU_UPWARD_EXPANSION_FIX=1 (read once): the
/// expander has not cleared the MEAS-4 fix check yet - set it for the
/// fixcheck run on the limit_+8 defect, and make it the default only when
/// finding_evidence.json shows it clearing the finding.
bool upwardExpansionFixEnabled();

/// True when buildRecommendationChain(rec) would render something.
inline bool hasRenderableChain(const Recommendation& rec) { return !buildRecommendationChain(rec).empty(); }

} // namespace khensu
