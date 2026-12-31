#pragma once
#include <khensu/ipc/BridgeTransport.h>

namespace khensu::ipc {

/// Release check (GET /updates/check) and the installer download the user
/// starts from the update notice (/updates/download) (ENG-4). Implemented in
/// src/ipc/HttpServiceBridge_Updates.cpp. Usable on its own (`UpdatesApi{}.method(...)`)
/// or through HttpServiceBridge, which derives from every domain client.
class UpdatesApi : public virtual BridgeTransport {
  public:
    UpdatesApi() = default;
    explicit UpdatesApi(std::string base_url, int timeout_ms = kDefaultTimeoutMs,
                        int retry_delay_ms = kDefaultRetryDelayMs)
        : BridgeTransport(std::move(base_url), timeout_ms, retry_delay_ms)
    {}

    // ---- Release-availability check (GET /updates/check) ----
    // Online-gated and throttled (an hour) by the service, unless forced -
    // the manual "Check for updates"; it only reads the public repository's
    // releases, never downloads anything. status is one of
    // "disabled", "update_available", "up_to_date", "unavailable".
    struct ChangeItem {
        juce::String lead; ///< a bullet's bold lead-in ("Safer to open"), or empty
        juce::String text;
    };
    struct ChangeSection {
        juce::String title; ///< the heading the bullets sat under, or empty
        std::vector<ChangeItem> items;
    };
    /// One release newer than the running version, with its notes in brief.
    struct ReleaseChanges {
        juce::String version;
        juce::String name;
        juce::String publishedAt; ///< YYYY-MM-DD, or empty
        juce::String summary;     ///< the notes' opening paragraph, or empty
        std::vector<ChangeSection> sections;
        int more = 0;             ///< bullets left out to keep the list short
    };
    struct UpdateCheckResult {
        juce::String status;
        juce::String currentVersion;
        juce::String latestVersion; ///< empty unless the manifest was read
        juce::String releaseName;   ///< the newest release's title on GitHub, or empty
        juce::String publishedAt;   ///< YYYY-MM-DD, or empty
        std::vector<ReleaseChanges> changes; ///< every release newer than the running one, newest first
        juce::String url;           ///< https release page, or empty
        juce::String downloadUrl;   ///< https link to the release's installer for this OS, or empty
        juce::int64 downloadSize = 0;    ///< bytes, 0 when unknown
        bool downloadVerifiable = false; ///< the release publishes a SHA-256 for the installer
        juce::String downloadState; ///< none | downloading | ready | failed (a download the user started)
        juce::int64 downloadedBytes = 0;
        juce::int64 downloadTotal = 0;
        juce::String downloadReason; ///< why a download failed
        juce::String installerPath; ///< the downloaded, SHA-256 verified installer once ready
        bool installerReady() const { return downloadState == "ready" && installerPath.isNotEmpty(); }
        bool fromCache = false;
        bool updateAvailable() const { return status == "update_available"; }
    };
    khensu::Result<UpdateCheckResult, BridgeError> checkForUpdates(const juce::String& currentVersion,
                                                                   bool force = false);

    // ---- The installer download (the user's "Install now") ----
    struct UpdateDownload {
        juce::String version;
        juce::String state; ///< none | downloading | ready | failed
        juce::int64 downloadedBytes = 0;
        juce::int64 totalBytes = 0;  ///< 0 when unknown
        juce::String installerPath;  ///< the verified installer once ready
        juce::String reason;         ///< why it failed
        bool ready() const { return state == "ready" && installerPath.isNotEmpty(); }
        bool running() const { return state == "downloading"; }
    };
    /// POST /updates/download: start downloading the installer of the release
    /// the last check found. The service takes the URL and digest from its own
    /// record of that check; a release without a digest is refused.
    khensu::Result<UpdateDownload, BridgeError> startUpdateDownload(const juce::String& version);
    /// GET /updates/download: bytes so far and in all, or the result.
    khensu::Result<UpdateDownload, BridgeError> updateDownloadStatus(const juce::String& version);
    /// POST /updates/download/cancel: stop it; the partial file is removed.
    khensu::Result<UpdateDownload, BridgeError> cancelUpdateDownload(const juce::String& version);
};

} // namespace khensu::ipc
