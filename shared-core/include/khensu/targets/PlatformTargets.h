#pragma once
#include <khensu/targets/DeliveryTargetsTable.h>

#include <algorithm>
#include <string>
#include <vector>

namespace khensu {

struct PlatformLoudnessTarget {
    std::string name;
    float lufs;
    float dbtp;
    /// Whether the platform's playback normalisation ever turns a QUIET track
    /// up (UIX-12). YouTube and Tidal only turn loud tracks down; Spotify,
    /// Apple Music (Sound Check), Amazon and Deezer also raise quiet ones, but
    /// only as far as the true-peak headroom allows - none limits to get louder.
    bool turnsUp = false;
};

/// The streaming platforms that normalise on playback, in table order
/// (Spotify first). Built from the generated table
/// (khensu/targets/DeliveryTargetsTable.h, DT-1), whose single source is
/// resources/targets/delivery_targets.json - the same rows the service reads.
inline const std::vector<PlatformLoudnessTarget>& getPlatformLoudnessTargets()
{
    static const std::vector<PlatformLoudnessTarget> targets = [] {
        std::vector<PlatformLoudnessTarget> out;
        for (const auto& row : delivery::kDeliveryTargets)
            if (row.hasPlayback) out.push_back({row.name, row.lufsIntegrated, row.truePeakDbtp, row.turnsUp});
        return out;
    }();
    return targets;
}

/// The gain (dB) platform `p`'s loudness normalisation applies at playback to
/// a track measuring `lufs` integrated with `truePeakDbtp`. Negative = turned
/// down. Upward gain only on platforms that turn up, and never past the
/// platform's true-peak ceiling (UIX-12: the preview used to apply
/// `target - lufs` raw, boosting a -20 LUFS mix 6 dB "as YouTube hears it"
/// and pushing it into clipping). An unmeasurable / silent level gets 0.
inline float platformPlaybackGainDb(const PlatformLoudnessTarget& p, float lufs, float truePeakDbtp) noexcept
{
    if (!(lufs > -70.0f)) return 0.0f; // silent or not measured (NaN fails the test too)
    const float adj = p.lufs - lufs;
    if (adj <= 0.0f) return adj;
    if (!p.turnsUp) return 0.0f;
    const float headroom = p.dbtp - truePeakDbtp;
    return std::max(0.0f, std::min(adj, headroom));
}

} // namespace khensu
