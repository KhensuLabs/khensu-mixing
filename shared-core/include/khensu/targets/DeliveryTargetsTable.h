#pragma once
// Generated from resources/targets/delivery_targets.json by scripts/gen_delivery_targets.py (DT-1).
// Do not edit: change the JSON and rerun the script; check_doc_drift.py fails when this is stale.
// clang-format off
#include <cstddef>
#include <optional>

namespace khensu::delivery {

struct DeliveryTargetRow {
    const char* id;
    const char* name;
    const char* category;
    const char* measurement; ///< "as_delivered" or "mono"
    float lufsIntegrated;
    std::optional<float> integratedToleranceLu; ///< nullopt = advisory (normalised on playback)
    float truePeakDbtp;
    std::optional<float> lraMax;
    std::optional<float> shortTermMaxLufs;
    std::optional<float> plrMinDb;               ///< advisory, judged with hysteresis
    std::optional<float> lowEndCorrelationFloor; ///< advisory, judged with hysteresis
    bool hasPlayback; ///< a streaming platform that normalises on playback
    bool turnsUp;     ///< quieter tracks are turned up at all
    bool peakCapped;  ///< upward gain stops at the true-peak ceiling
    bool limited;     ///< upward gain goes through the platform's limiter
};

inline constexpr float kHysteresisSeconds = 30.0f;
inline constexpr float kLowEndCutoffHz = 200.0f;

inline constexpr DeliveryTargetRow kDeliveryTargets[] = {
    {"spotify", "Spotify", "streaming", "as_delivered", -14.0f, std::nullopt, -1.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, true, true, true, false},
    {"apple_music", "Apple Music", "streaming", "as_delivered", -16.0f, std::nullopt, -1.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, true, true, true, false},
    {"youtube", "YouTube", "streaming", "as_delivered", -14.0f, std::nullopt, -1.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, true, false, false, false},
    {"tidal", "Tidal", "streaming", "as_delivered", -14.0f, std::nullopt, -1.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, true, false, false, false},
    {"amazon_music", "Amazon Music", "streaming", "as_delivered", -14.0f, std::nullopt, -2.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, true, true, true, false},
    {"deezer", "Deezer", "streaming", "as_delivered", -15.0f, std::nullopt, -1.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, true, true, true, false},
    {"ebu_r128", "Broadcast - EBU R128", "broadcast", "as_delivered", -23.0f, std::optional<float>{0.5f}, -1.0f, std::optional<float>{20.0f}, std::optional<float>{-18.0f}, std::nullopt, std::nullopt, false, false, false, false},
    {"atsc_a85", "Broadcast - ATSC A/85 (US)", "broadcast", "as_delivered", -24.0f, std::optional<float>{2.0f}, -2.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, false, false, false, false},
    {"podcast_stereo", "Podcast - stereo", "podcast", "as_delivered", -16.0f, std::optional<float>{1.0f}, -1.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, false, false, false, false},
    {"podcast_mono", "Podcast - mono", "podcast", "mono", -19.0f, std::optional<float>{1.0f}, -1.0f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, false, false, false, false},
    {"club", "Club / PA System", "club", "as_delivered", -9.0f, std::nullopt, -0.3f, std::optional<float>{6.0f}, std::nullopt, std::optional<float>{5.0f}, std::optional<float>{0.0f}, false, false, false, false},
    {"vinyl", "Vinyl Pre-master", "physical", "as_delivered", -12.0f, std::nullopt, -3.0f, std::optional<float>{12.0f}, std::nullopt, std::nullopt, std::optional<float>{0.0f}, false, false, false, false},
    {"cd", "CD (Red Book)", "physical", "as_delivered", -10.0f, std::nullopt, -0.1f, std::nullopt, std::nullopt, std::nullopt, std::nullopt, false, false, false, false},
};

inline constexpr std::size_t kDeliveryTargetCount = sizeof(kDeliveryTargets) / sizeof(kDeliveryTargets[0]);

} // namespace khensu::delivery
// clang-format on
