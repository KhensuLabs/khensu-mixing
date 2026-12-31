// desktop-app/Source/UpdateNotice.h
#pragma once
#include <JuceHeader.h>
#include <khensu/ipc/HttpServiceBridge.h>
#include <cmath>
#include <deque>

namespace khensu::update_notice {

/// Whether the launch-time release check should put "Version X is available"
/// in front of the user: only for a real newer release, and never again for a
/// version the user already dismissed.
inline bool shouldShow(const ipc::HttpServiceBridge::UpdateCheckResult& result,
                       const juce::String& dismissedVersion) noexcept
{
    return result.updateAvailable() && result.latestVersion.isNotEmpty() &&
           result.latestVersion != dismissedVersion;
}

inline juce::String text(const ipc::HttpServiceBridge::UpdateCheckResult& result)
{
    return TRANS("Khensu Mixing") + " " + result.latestVersion + " " + TRANS("is available (you have") + " " +
           result.currentVersion + ").";
}

/// Only an https release page is ever opened from the notice.
inline bool hasSafeLink(const ipc::HttpServiceBridge::UpdateCheckResult& result) noexcept
{
    return result.url.startsWithIgnoreCase("https://");
}

/// SHIP-4: the release's installer, only over https. The notice opens it in
/// the browser, which downloads it; nothing runs without the user.
inline bool hasSafeDownload(const ipc::HttpServiceBridge::UpdateCheckResult& result) noexcept
{
    return result.downloadUrl.startsWithIgnoreCase("https://");
}

/// What the update notice's main button does. The app downloads and installs
/// only an installed copy's update, and only an installer the release
/// publishes a SHA-256 for (AUD-SEC-001); otherwise it shows the release page.
enum class Offer { DownloadAndInstall, OpenReleasePage, Nothing };

inline Offer offerFor(const ipc::HttpServiceBridge::UpdateCheckResult& result, bool installedCopy) noexcept
{
    if (installedCopy && hasSafeDownload(result) && result.downloadVerifiable) return Offer::DownloadAndInstall;
    return hasSafeLink(result) ? Offer::OpenReleasePage : Offer::Nothing;
}

/// The notice's title: always the application's name and the new version,
/// with the release's tagline when its GitHub title has one ("Khensu 1.0.9 -
/// a steadier engine" -> "Khensu Mixing 1.0.9 - a steadier engine").
inline juce::String headline(const ipc::HttpServiceBridge::UpdateCheckResult& result)
{
    auto line = TRANS("Khensu Mixing") + " " + result.latestVersion;
    const auto tagline = result.releaseName.fromFirstOccurrenceOf(" - ", false, false).trim();
    if (tagline.isNotEmpty()) line << " - " << tagline;
    return line;
}

/// "You have 1.0.8 -> new version 1.0.9 - released 2026-11-30"
inline juce::String versionLine(const ipc::HttpServiceBridge::UpdateCheckResult& result)
{
    auto line = TRANS("You have") + " " + result.currentVersion + " -> " + TRANS("new version") + " " +
                result.latestVersion;
    if (result.publishedAt.isNotEmpty()) line << " - " << TRANS("released") << " " << result.publishedAt;
    return line;
}

/// "139.3 MB" (one decimal; "0.4 MB" for a small file).
inline juce::String megabytes(juce::int64 bytes)
{
    return juce::String(static_cast<double>(juce::jmax<juce::int64>(0, bytes)) / (1024.0 * 1024.0), 1) + " MB";
}

/// 0..1, or -1 when the size is not known.
inline double progressFraction(juce::int64 done, juce::int64 total) noexcept
{
    if (total <= 0) return -1.0;
    return juce::jlimit(0.0, 1.0, static_cast<double>(done) / static_cast<double>(total));
}

/// "62.3 MB of 139.3 MB (45%)", or "62.3 MB" when the size is not known.
inline juce::String progressText(juce::int64 done, juce::int64 total)
{
    if (total <= 0) return megabytes(done);
    return megabytes(done) + " " + TRANS("of") + " " + megabytes(total) + " (" +
           juce::String(juce::roundToInt(progressFraction(done, total) * 100.0)) + "%)";
}

/// How fast the download runs: the mean over the last few seconds of polls, so
/// one late poll does not make the number jump.
class TransferRate {
  public:
    void reset() { samples_.clear(); }
    void add(double nowMs, juce::int64 bytesDone)
    {
        // Fewer bytes than before: another download.
        if (!samples_.empty() && (bytesDone < samples_.back().bytes || nowMs < samples_.back().ms)) samples_.clear();
        samples_.push_back({nowMs, bytesDone});
        while (samples_.size() > 2 && nowMs - samples_[1].ms >= kWindowMs) samples_.pop_front();
    }
    /// 0 until two polls are far enough apart to tell.
    double bytesPerSecond() const
    {
        if (samples_.size() < 2) return 0.0;
        const double ms = samples_.back().ms - samples_.front().ms;
        if (ms < 250.0) return 0.0;
        return static_cast<double>(samples_.back().bytes - samples_.front().bytes) * 1000.0 / ms;
    }

  private:
    static constexpr double kWindowMs = 3000.0;
    struct Sample {
        double ms;
        juce::int64 bytes;
    };
    std::deque<Sample> samples_;
};

/// "12.0 MB/s (101 Mbps)": the file manager's unit and the one connections are
/// sold in. Empty while the speed is not known yet.
inline juce::String speedText(double bytesPerSecond)
{
    if (bytesPerSecond <= 0.0) return {};
    const double mbps = bytesPerSecond * 8.0 / 1.0e6;
    // juce::String(double, 0) means "default formatting", not "no decimals".
    return juce::String(bytesPerSecond / (1024.0 * 1024.0), 1) + " MB/s (" +
           (mbps < 10.0 ? juce::String(mbps, 1) : juce::String(juce::roundToInt(mbps))) + " Mbps)";
}

/// "about 8 s left" / "about 3 min left", or empty when it cannot be known.
inline juce::String timeLeftText(juce::int64 done, juce::int64 total, double bytesPerSecond)
{
    if (total <= done || bytesPerSecond <= 0.0) return {};
    const double seconds = static_cast<double>(total - done) / bytesPerSecond;
    if (seconds > 24.0 * 3600.0) return {};
    const auto amount = seconds < 90.0 ? juce::String(juce::jmax(1, juce::roundToInt(std::ceil(seconds)))) + " s"
                                       : juce::String(juce::roundToInt(seconds / 60.0)) + " min";
    return TRANS("about") + " " + amount + " " + TRANS("left");
}

/// One line of the "what changed" list, in the order it is drawn.
struct ChangeLine {
    enum class Kind { Release, Summary, Section, Bullet, More };
    Kind kind = Kind::Bullet;
    juce::String lead; ///< a bullet's bold lead-in, or empty
    juce::String text;
};

/// Every release newer than the running version, newest first, as lines: a
/// release heading (only when there is more than one release, or its name
/// says more than the version), its summary, group headings and bullets.
inline std::vector<ChangeLine> changeLines(const ipc::HttpServiceBridge::UpdateCheckResult& result)
{
    std::vector<ChangeLine> lines;
    const bool several = result.changes.size() > 1;
    for (const auto& release : result.changes) {
        if (several) {
            auto heading = release.version;
            if (release.publishedAt.isNotEmpty()) heading << " - " << release.publishedAt;
            lines.push_back({ChangeLine::Kind::Release, {}, heading});
        }
        if (release.summary.isNotEmpty()) lines.push_back({ChangeLine::Kind::Summary, {}, release.summary});
        for (const auto& section : release.sections) {
            if (section.title.isNotEmpty()) lines.push_back({ChangeLine::Kind::Section, {}, section.title});
            for (const auto& item : section.items) lines.push_back({ChangeLine::Kind::Bullet, item.lead, item.text});
        }
        if (release.more > 0)
            lines.push_back({ChangeLine::Kind::More, {},
                             juce::String(release.more) + " " +
                                 (release.more == 1 ? TRANS("more change on the release page")
                                                    : TRANS("more changes on the release page"))});
    }
    if (lines.empty())
        lines.push_back({ChangeLine::Kind::Summary, {},
                         TRANS("The release page lists what changed in this version.")});
    return lines;
}

/// What a manual "Check for updates" says when there is no newer release.
inline juce::String manualText(const ipc::HttpServiceBridge::UpdateCheckResult& result)
{
    if (result.updateAvailable()) return text(result);
    if (result.status == "up_to_date")
        return TRANS("Khensu Mixing") + " " + result.currentVersion + " " + TRANS("is up to date.");
    if (result.status == "disabled")
        return TRANS("Update checks are turned off. Turn on online features and \"Check for new versions\" in "
                     "Settings.");
    return TRANS("Could not reach the release page on GitHub. Check your internet connection and try again.");
}

} // namespace khensu::update_notice
