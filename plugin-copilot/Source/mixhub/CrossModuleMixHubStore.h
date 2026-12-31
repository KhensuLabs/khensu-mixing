#pragma once

#include "MixHubAnalysis.h"

#include <optional>
#include <vector>

namespace khensu::mixhub {

struct UnmaskRequest;
struct UnmaskStatus;

/// Cross-module backing store for plugin formats loaded from separate binary
/// images. It is accessed only by publisher/UI threads, never processBlock.
/// Each host process gets its own bounded file in the Khensu user data folder,
/// named for the process id and stamped with the process start time. The file
/// is deleted when its last frame, request and status go, and the files of
/// hosts that are no longer running are swept on first use (AUD-PLUG-002).
class CrossModuleMixHubStore final {
  public:
    /// This process's state file (it exists only while it holds something).
    static juce::File stateFile();
    /// Delete the state files of processes that are gone; returns the count.
    static int sweepStaleFiles();

    static void publishFrames(const std::vector<TrackFrame>& frames, double nowMs, double expiryMs);
    static std::vector<TrackFrame> snapshot(double nowMs, double expiryMs);
    static void removeInstance(juce::uint64 instanceId);

    static void postUnmask(const UnmaskRequest& request);
    static std::vector<UnmaskRequest> takeUnmaskRequests(juce::uint64 target);
    static void setUnmaskStatus(juce::uint64 source, juce::uint64 target, const UnmaskStatus& status);
    static void clearUnmaskStatus(juce::uint64 source, juce::uint64 target);
    static std::optional<UnmaskStatus> unmaskStatus(juce::uint64 source, juce::uint64 target);
    static bool hasPendingUnmask(juce::uint64 source, juce::uint64 target);
};

} // namespace khensu::mixhub
