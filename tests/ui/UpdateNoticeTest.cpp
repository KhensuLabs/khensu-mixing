// tests/ui/UpdateNoticeTest.cpp
// The release check's desktop half: the bridge parse of GET /updates/check,
// when the notice shows, and the notice bar's queue / action / dismiss flow.
#include <catch2/catch_test_macros.hpp>
#include "UpdateInstaller.h"
#include "UpdateNotice.h"
#include "ui/shared/AppNoticeBar.h"
#include "ui/shared/UpdatePanel.h"
#include "ui/shared/ServiceStatusText.h"
#include "support/FakeApplyChainServer.h"

using namespace khensu;
using khensu::test::FakeApplyChainServer;
using UpdateCheckResult = ipc::HttpServiceBridge::UpdateCheckResult;

namespace {
UpdateCheckResult available(const juce::String& latest, const juce::String& url = "https://github.com/x/y")
{
    UpdateCheckResult r;
    r.status = "update_available";
    r.currentVersion = "0.1.0";
    r.latestVersion = latest;
    r.url = url;
    return r;
}
} // namespace

TEST_CASE("Update notice: shows only for a newer release the user hasn't dismissed", "[update]")
{
    CHECK(update_notice::shouldShow(available("0.2.0"), {}));
    CHECK_FALSE(update_notice::shouldShow(available("0.2.0"), "0.2.0")); // dismissed this one
    CHECK(update_notice::shouldShow(available("0.3.0"), "0.2.0"));       // a later release shows again

    for (const char* status : {"up_to_date", "disabled", "unavailable"}) {
        auto r = available("0.2.0");
        r.status = status;
        CHECK_FALSE(update_notice::shouldShow(r, {}));
    }
    CHECK_FALSE(update_notice::shouldShow(available(""), {}));
}

TEST_CASE("Update notice: text names both versions; only https links are offered", "[update]")
{
    const auto r = available("0.2.0");
    CHECK(update_notice::text(r).contains("0.2.0"));
    CHECK(update_notice::text(r).contains("0.1.0"));
    CHECK(update_notice::hasSafeLink(r));
    CHECK_FALSE(update_notice::hasSafeLink(available("0.2.0", "http://github.com/x")));
    CHECK_FALSE(update_notice::hasSafeLink(available("0.2.0", "file:///C:/x.exe")));
    CHECK_FALSE(update_notice::hasSafeLink(available("0.2.0", "")));
}

TEST_CASE("Update notice: installer link is https only; a manual check words every outcome (SHIP-4)", "[update]")
{
    auto r = available("1.1.0");
    CHECK_FALSE(update_notice::hasSafeDownload(r)); // no installer asset
    r.downloadUrl = "http://github.com/x/khensu-setup-1.1.0.exe";
    CHECK_FALSE(update_notice::hasSafeDownload(r));
    r.downloadUrl = "https://github.com/x/khensu-setup-1.1.0.exe";
    CHECK(update_notice::hasSafeDownload(r));
    CHECK(update_notice::manualText(r).contains("1.1.0"));

    auto upToDate = available("0.1.0");
    upToDate.status = "up_to_date";
    CHECK(update_notice::manualText(upToDate).contains("up to date"));
    auto off = upToDate;
    off.status = "disabled";
    CHECK(update_notice::manualText(off).contains("Settings"));
    auto unknown = upToDate;
    unknown.status = "unavailable";
    CHECK(update_notice::manualText(unknown).contains("GitHub"));
}

TEST_CASE("Update check bridge: parses the typed /updates/check response", "[update]")
{
    FakeApplyChainServer server;
    server.setResponse("GET /updates/check?current_version=0.1.0",
                       {200, R"({"status":"update_available","current_version":"0.1.0","latest_version":"0.2.0",)"
                             R"("url":"https://github.com/KhensuLabs/r/v0.2.0",)"
                             R"("download_url":"https://github.com/KhensuLabs/r/releases/download/v0.2.0/khensu-setup-0.2.0.exe",)"
                             R"("checked_at":12.5,"from_cache":true})"});
    server.setResponse("GET /updates/check?current_version=0.1.0&force=true",
                       {200, R"({"status":"disabled","current_version":"0.1.0","latest_version":null,"url":null,)"
                             R"("checked_at":null,"from_cache":false})"});

    ipc::HttpServiceBridge bridge(server.baseUrl().toStdString());
    auto r = bridge.checkForUpdates("0.1.0");
    REQUIRE(r.is_ok());
    CHECK(r.value().updateAvailable());
    CHECK(r.value().latestVersion == "0.2.0");
    CHECK(r.value().url == "https://github.com/KhensuLabs/r/v0.2.0");
    CHECK(r.value().fromCache);
    CHECK(r.value().downloadUrl.endsWith("khensu-setup-0.2.0.exe"));
    CHECK(update_notice::hasSafeDownload(r.value()));

    auto off = bridge.checkForUpdates("0.1.0", /*force=*/true);
    REQUIRE(off.is_ok());
    CHECK(off.value().status == "disabled");
    CHECK(off.value().latestVersion.isEmpty()); // JSON null -> empty, not "null"
    CHECK(off.value().url.isEmpty());
    CHECK(off.value().downloadUrl.isEmpty());
    CHECK_FALSE(update_notice::shouldShow(off.value(), {}));
}

TEST_CASE("AppNoticeBar: queues notices, runs the action or dismiss, then hides", "[update]")
{
    AppNoticeBar bar;
    int layouts = 0;
    bar.onVisibilityChanged = [&] { ++layouts; };
    CHECK_FALSE(bar.isVisible());

    int actions = 0, dismissals = 0;
    bar.post({"crash-report", "crashed", "Open folder", [&] { ++actions; }, [&] { ++dismissals; }});
    bar.post({"crash-report", "duplicate", {}, {}, {}}); // same id: ignored
    bar.post({"update-0.2.0", "0.2.0 is out", "View release", [&] { ++actions; }, [&] { ++dismissals; }});
    CHECK(bar.isVisible());
    CHECK(layouts == 1);
    REQUIRE(bar.current() != nullptr);
    CHECK(bar.current()->text == "crashed");

    bar.triggerAction(); // "Open folder": runs, closes, next notice shows
    CHECK(actions == 1);
    REQUIRE(bar.current() != nullptr);
    CHECK(bar.current()->id == "update-0.2.0");
    CHECK(bar.isVisible());

    bar.triggerDismiss();
    CHECK(dismissals == 1);
    CHECK_FALSE(bar.hasNotice());
    CHECK_FALSE(bar.isVisible());
    CHECK(layouts == 2); // shown once, hidden once
}

TEST_CASE("AppNoticeBar: withdraw removes a notice without running its callbacks (UX-7)", "[update]")
{
    AppNoticeBar bar;
    int callbacks = 0;
    bar.post({"engine", "starting", {}, [&] { ++callbacks; }, [&] { ++callbacks; }});
    bar.post({"update-0.2.0", "0.2.0 is out", {}, {}, {}});
    bar.withdraw("missing"); // not queued: no-op
    REQUIRE(bar.current() != nullptr);
    CHECK(bar.current()->id == "engine");

    bar.withdraw("engine"); // the front: the next one shows
    CHECK(callbacks == 0);
    REQUIRE(bar.current() != nullptr);
    CHECK(bar.current()->id == "update-0.2.0");

    bar.post({"engine", "stopped", {}, {}, {}}); // re-posting after a withdraw is allowed
    bar.withdraw("engine"); // not the front: the visible notice stays
    CHECK(bar.current()->id == "update-0.2.0");
    bar.withdraw("update-0.2.0");
    CHECK_FALSE(bar.isVisible());
}

TEST_CASE("Service status text: one wording for every state (UX-7)", "[update]")
{
    using service_status::bannerText;
    using service_status::stateLine;
    CHECK(bannerText(PythonStatus::Running).isEmpty()); // no banner while it runs
    for (auto s : {PythonStatus::Starting, PythonStatus::Stopped, PythonStatus::GaveUp}) {
        CHECK(bannerText(s).startsWith("The analysis engine"));
        CHECK(stateLine(s).startsWith("Analysis engine: "));
    }
    CHECK(stateLine(PythonStatus::Starting, 2).contains("attempt 2"));
    CHECK(service_status::bannerOffersRestart(PythonStatus::GaveUp));
    CHECK_FALSE(service_status::bannerOffersRestart(PythonStatus::Starting));
    CHECK(service_status::waitingPlaceholder().contains("analysis engine"));
}

// ---- v1.0.0: install a downloaded update on restart (UpdateInstaller) ----

TEST_CASE("Update installer: only a Khensu installer in an updates folder is accepted", "[update]")
{
    auto root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                    .getChildFile("khensu-update-installer-test-" + juce::String(juce::Random::getSystemRandom().nextInt()));
    auto updates = root.getChildFile("updates");
    REQUIRE(updates.createDirectory());
#if JUCE_MAC
    const juce::String good = "khensu-1.1.0.pkg";
#else
    const juce::String good = "khensu-setup-1.1.0.exe";
#endif
    auto ok = updates.getChildFile(good);
    REQUIRE(ok.replaceWithText("x"));
    auto wrongName = updates.getChildFile("other-setup.exe");
    REQUIRE(wrongName.replaceWithText("x"));
    auto wrongDir = root.getChildFile(good);
    REQUIRE(wrongDir.replaceWithText("x"));

    CHECK(update_installer::isAcceptableInstaller(ok));
    CHECK_FALSE(update_installer::isAcceptableInstaller(wrongName));
    CHECK_FALSE(update_installer::isAcceptableInstaller(wrongDir));
    CHECK_FALSE(update_installer::isAcceptableInstaller(updates.getChildFile("missing.exe")));

    CHECK_FALSE(update_installer::setPending(wrongDir, "1.1.0"));
    REQUIRE(update_installer::setPending(ok, "1.1.0"));
    CHECK(update_installer::pendingInstaller() == ok);
    CHECK(update_installer::pendingVersion() == "1.1.0");
    // The test binary is not an installed copy: nothing is ever launched from a dev tree.
    CHECK_FALSE(update_installer::isInstalledCopy(juce::File::getSpecialLocation(juce::File::currentExecutableFile)));
    CHECK_FALSE(update_installer::launchPending(true));
    update_installer::clearPending();
    CHECK(update_installer::pendingInstaller() == juce::File());
    root.deleteRecursively();
}

TEST_CASE("Update installer: silent arguments keep the install mode and relaunch on request", "[update]")
{
    const auto log = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("install.log");
    const auto user = update_installer::windowsInstallerArgs(false, false, log);
    CHECK(user.contains("/VERYSILENT"));
    CHECK(user.contains("/SUPPRESSMSGBOXES"));
    CHECK(user.contains("/NORESTART"));
    CHECK(user.contains("/CURRENTUSER"));
    CHECK_FALSE(user.contains("/RELAUNCH=1"));
    const auto admin = update_installer::windowsInstallerArgs(true, true, log);
    CHECK(admin.contains("/ALLUSERS"));
    CHECK(admin.contains("/RELAUNCH=1"));

#if JUCE_WINDOWS
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("khensu-installed-copy-" + juce::String(juce::Random::getSystemRandom().nextInt()));
    REQUIRE(dir.createDirectory());
    const auto exe = dir.getChildFile("Khensu Mixing.exe");
    CHECK_FALSE(update_installer::isInstalledCopy(exe));
    REQUIRE(dir.getChildFile("unins000.exe").replaceWithText("x"));
    CHECK(update_installer::isInstalledCopy(exe));
    dir.deleteRecursively();
#endif
}


// ---- The update notice: release, version, what changed, download, restart ----

namespace {
UpdateCheckResult twoReleasesBehind()
{
    auto r = available("1.0.9", "https://github.com/KhensuLabs/khensu-mixing/releases/tag/v1.0.9");
    r.currentVersion = "1.0.7";
    r.releaseName = "Khensu 1.0.9 - a steadier engine";
    r.publishedAt = "2026-12-16";
    r.downloadUrl = "https://github.com/KhensuLabs/khensu-mixing/releases/download/v1.0.9/khensu-setup-1.0.9.exe";
    r.downloadSize = 139289507;
    r.downloadVerifiable = true;
    r.downloadState = "none";
    ipc::HttpServiceBridge::ReleaseChanges newest;
    newest.version = "1.0.9";
    newest.publishedAt = "2026-12-16";
    newest.summary = "A steadier engine.";
    newest.sections.push_back({"Fixed", {{"Engine", "busy is shown as busy."}, {"", "Stems go to one folder."}}});
    ipc::HttpServiceBridge::ReleaseChanges older;
    older.version = "1.0.8";
    older.sections.push_back({"", {{"", "A darker studio look."}}});
    older.more = 2;
    r.changes = {newest, older};
    return r;
}
} // namespace

TEST_CASE("Update notice: the main button downloads only what can be checked, for an installed copy", "[update]")
{
    using update_notice::Offer;
    auto r = twoReleasesBehind();
    CHECK(update_notice::offerFor(r, /*installedCopy=*/true) == Offer::DownloadAndInstall);
    CHECK(update_notice::offerFor(r, false) == Offer::OpenReleasePage); // a build from source never installs
    r.downloadVerifiable = false;                                        // AUD-SEC-001: no published SHA-256
    CHECK(update_notice::offerFor(r, true) == Offer::OpenReleasePage);
    r.downloadVerifiable = true;
    r.downloadUrl = "http://github.com/x/khensu-setup-1.0.9.exe";
    CHECK(update_notice::offerFor(r, true) == Offer::OpenReleasePage);
    r.url = "file:///C:/x";
    CHECK(update_notice::offerFor(r, true) == Offer::Nothing);
}

TEST_CASE("Update notice: name, version line, sizes and the grouped list of changes", "[update]")
{
    using Kind = update_notice::ChangeLine::Kind;
    const auto r = twoReleasesBehind();
    CHECK(update_notice::headline(r) == "Khensu Mixing 1.0.9 - a steadier engine");
    CHECK(update_notice::headline(available("0.2.0")) == "Khensu Mixing 0.2.0"); // no release name: the product and version
    CHECK(update_notice::versionLine(r) == "You have 1.0.7 -> new version 1.0.9 - released 2026-12-16");

    CHECK(update_notice::megabytes(139289507) == "132.8 MB");
    CHECK(update_notice::progressFraction(50, 200) == 0.25);
    CHECK(update_notice::progressFraction(50, 0) < 0.0);          // size unknown
    CHECK(update_notice::progressFraction(500, 200) == 1.0);
    CHECK(update_notice::progressText(69644753, 139289507) == "66.4 MB of 132.8 MB (50%)");
    CHECK(update_notice::progressText(1048576, 0) == "1.0 MB");

    CHECK(update_notice::speedText(0.0).isEmpty()); // not known yet: nothing made up
    CHECK(update_notice::speedText(12.0 * 1024 * 1024) == "12.0 MB/s (101 Mbps)");
    CHECK(update_notice::speedText(0.5 * 1024 * 1024) == "0.5 MB/s (4.2 Mbps)");
    CHECK(update_notice::timeLeftText(0, 100, 10.0) == "about 10 s left");
    CHECK(update_notice::timeLeftText(0, 1800, 10.0) == "about 3 min left");
    CHECK(update_notice::timeLeftText(0, 0, 10.0).isEmpty());
    CHECK(update_notice::timeLeftText(0, 100, 0.0).isEmpty());

    const auto lines = update_notice::changeLines(r);
    std::vector<Kind> kinds;
    for (const auto& l : lines) kinds.push_back(l.kind);
    // Two releases behind: each gets its heading; then summary, group, bullets, "more".
    CHECK(kinds == std::vector<Kind>{Kind::Release, Kind::Summary, Kind::Section, Kind::Bullet, Kind::Bullet,
                                     Kind::Release, Kind::Bullet, Kind::More});
    CHECK(lines[0].text == "1.0.9 - 2026-12-16");
    CHECK(lines[3].lead == "Engine");
    CHECK(lines[7].text.startsWith("2 more changes"));

    // One release behind: no release heading above its own changes.
    auto one = r;
    one.changes.erase(one.changes.begin() + 1);
    CHECK(update_notice::changeLines(one).front().kind == Kind::Summary);
    // Notes that could not be read: the list says where to look, it is never empty.
    one.changes.clear();
    REQUIRE(update_notice::changeLines(one).size() == 1);
    CHECK(update_notice::changeLines(one)[0].text.contains("release page"));
}

TEST_CASE("Update notice: the speed is the mean of the last seconds and restarts with a new download", "[update]")
{
    update_notice::TransferRate rate;
    CHECK(rate.bytesPerSecond() == 0.0);
    rate.add(0.0, 0);
    CHECK(rate.bytesPerSecond() == 0.0); // one poll says nothing
    rate.add(100.0, 5000);
    CHECK(rate.bytesPerSecond() == 0.0); // too close together
    rate.add(1000.0, 1000000);
    CHECK(rate.bytesPerSecond() == 1000000.0);
    for (int i = 2; i <= 12; ++i) rate.add(i * 1000.0, 1000000 + (i - 1) * 4000000LL);
    CHECK(rate.bytesPerSecond() == 4000000.0); // the slow start has left the window
    rate.add(13000.0, 500);                     // fewer bytes: another download
    CHECK(rate.bytesPerSecond() == 0.0);
}

TEST_CASE("Update panel: offer, live progress, restart - nothing runs but what the user clicks", "[update]")
{
    UpdatePanel panel;
    int skips = 0, laters = 0, downloads = 0, cancels = 0, restarts = 0, pages = 0;
    panel.onSkip = [&] { ++skips; };
    panel.onLater = [&] { ++laters; };
    panel.onDownload = [&] { ++downloads; };
    panel.onCancel = [&] { ++cancels; };
    panel.onRestart = [&] { ++restarts; };
    panel.onOpenPage = [&] { ++pages; };

    const auto update = twoReleasesBehind();
    panel.showUpdate(update, update_notice::Offer::DownloadAndInstall);
    panel.setSize(UpdatePanel::kWidth, panel.preferredHeight(600));
    CHECK(panel.getHeight() >= UpdatePanel::kMinHeight);
    CHECK(panel.getHeight() <= 600);
    CHECK(panel.stage() == UpdatePanel::Stage::Offer);
    CHECK(panel.version() == "1.0.9");
    CHECK(panel.lines().size() == 8);
    CHECK(panel.primaryText() == "Install now");
    CHECK(panel.statusText().contains("132.8 MB"));
    CHECK(panel.statusText().contains("Nothing is downloaded until you choose to"));
    CHECK(panel.skipButton().isVisible());
    CHECK(panel.laterButton().isVisible());
    CHECK(downloads + restarts + pages == 0); // showing it starts nothing

    panel.clickPrimary();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(downloads == 1);

    panel.setDownloading(69644753, 139289506);
    CHECK(panel.stage() == UpdatePanel::Stage::Downloading);
    CHECK(panel.progress() == 0.5);
    CHECK(panel.statusText() == "Downloading 66.4 MB of 132.8 MB (50%)");
    panel.setDownloading(69644753, 139289506, 10.0 * 1024 * 1024);
    CHECK(panel.statusText() == "Downloading 66.4 MB of 132.8 MB (50%)\n10.0 MB/s (84 Mbps) - about 7 s left");
    CHECK(panel.primaryText().isEmpty());               // only Cancel while it downloads
    CHECK_FALSE(panel.skipButton().isVisible());
    panel.setDownloading(1048576, 0);
    CHECK(panel.progress() < 0.0);                      // size unknown: bytes only, no made-up percentage
    CHECK(panel.statusText() == "Downloading 1.0 MB");

    panel.setReady();
    CHECK(panel.stage() == UpdatePanel::Stage::Ready);
    CHECK(panel.primaryText() == "Install and restart");
    CHECK(panel.statusText().contains("installs 1.0.9 and opens again"));
    CHECK(restarts == 0);                               // ready is an offer, not an install
    panel.clickPrimary();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(restarts == 1);

    // AUD-SEC-002: a DAW has the plug-in open.
    panel.setWaiting("Close FL Studio first");
    CHECK(panel.stage() == UpdatePanel::Stage::Ready);
    CHECK(panel.primaryText() == "Check again and install");
    CHECK(panel.statusText() == "Close FL Studio first");

    panel.setFailed("SHA-256 does not match the published digest");
    CHECK(panel.stage() == UpdatePanel::Stage::Failed);
    CHECK(panel.primaryText() == "Try again");
    CHECK(panel.statusText().contains("SHA-256"));
    panel.clickPrimary();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(downloads == 2);

    panel.skipButton().triggerClick();
    panel.laterButton().triggerClick();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(skips == 1);
    CHECK(laters == 1);
    CHECK(cancels == 0);
}

TEST_CASE("Update panel: a copy that cannot update itself is sent to the release page", "[update]")
{
    UpdatePanel panel;
    int downloads = 0, pages = 0;
    panel.onDownload = [&] { ++downloads; };
    panel.onOpenPage = [&] { ++pages; };
    auto update = twoReleasesBehind();
    panel.showUpdate(update, update_notice::Offer::OpenReleasePage);
    CHECK(panel.primaryText() == "Open release page");
    CHECK(panel.statusText().contains("not installed by the Khensu installer"));
    panel.clickPrimary();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    CHECK(pages == 1);
    CHECK(downloads == 0);

    update.downloadVerifiable = false; // AUD-SEC-001
    panel.showUpdate(update, update_notice::Offer::OpenReleasePage);
    CHECK(panel.statusText().contains("no checksum"));

    // An earlier run's finished download is offered as ready, a running one as running.
    update.downloadVerifiable = true;
    update.downloadState = "ready";
    update.installerPath = "C:/x/updates/khensu-setup-1.0.9.exe";
    panel.showUpdate(update, update_notice::Offer::DownloadAndInstall);
    CHECK(panel.stage() == UpdatePanel::Stage::Ready);
    update.downloadState = "downloading";
    update.installerPath.clear();
    update.downloadedBytes = 69644753;
    update.downloadTotal = 139289506;
    panel.showUpdate(update, update_notice::Offer::DownloadAndInstall);
    CHECK(panel.stage() == UpdatePanel::Stage::Downloading);
    CHECK(panel.progress() == 0.5);
}

TEST_CASE("Update bridge: changes, download progress and the three download calls", "[update]")
{
    FakeApplyChainServer server;
    server.setResponse(
        "GET /updates/check?current_version=1.0.7",
        {200, R"({"status":"update_available","current_version":"1.0.7","latest_version":"1.0.9",)"
              R"("release_name":"Khensu 1.0.9","published_at":"2026-12-16","url":"https://github.com/a/b",)"
              R"("download_url":"https://github.com/a/b/releases/download/v1.0.9/khensu-setup-1.0.9.exe",)"
              R"("download_size":139289507,"download_verifiable":true,"download_state":"downloading",)"
              R"("downloaded_bytes":1048576,"download_total":139289507,"download_reason":null,)"
              R"("changes":[{"version":"1.0.9","name":"Khensu 1.0.9","published_at":"2026-12-16","url":"",)"
              R"("summary":"A steadier engine.","more":1,"sections":[{"title":"Fixed","items":[)"
              R"({"lead":"Engine","text":"busy is shown as busy."},{"lead":"","text":""}]},{"title":"Empty","items":[]}]},)"
              R"({"version":"","sections":[]}],"checked_at":1.0,"from_cache":false})"});
    server.setResponse("POST /updates/download",
                       {200, R"({"version":"1.0.9","state":"downloading","downloaded_bytes":0,"total_bytes":139289507})"});
    server.setResponse("GET /updates/download?version=1.0.9",
                       {200, R"({"version":"1.0.9","state":"ready","downloaded_bytes":139289507,"total_bytes":139289507,)"
                             R"("installer_path":"C:\\x\\updates\\khensu-setup-1.0.9.exe","reason":null})"});
    server.setResponse("POST /updates/download/cancel",
                       {200, R"({"version":"1.0.9","state":"none","downloaded_bytes":0,"total_bytes":null})"});

    ipc::HttpServiceBridge bridge(server.baseUrl().toStdString());
    const auto check = bridge.checkForUpdates("1.0.7");
    REQUIRE(check.is_ok());
    const auto& u = check.value();
    CHECK(u.releaseName == "Khensu 1.0.9");
    CHECK(u.publishedAt == "2026-12-16");
    CHECK(u.downloadSize == 139289507);
    CHECK(u.downloadVerifiable);
    CHECK(u.downloadState == "downloading");
    CHECK(u.downloadedBytes == 1048576);
    CHECK(u.downloadReason.isEmpty()); // JSON null -> empty, not "null"
    REQUIRE(u.changes.size() == 1);     // the entry with no version is dropped
    CHECK(u.changes[0].summary == "A steadier engine.");
    CHECK(u.changes[0].more == 1);
    REQUIRE(u.changes[0].sections.size() == 1); // the empty group is dropped
    REQUIRE(u.changes[0].sections[0].items.size() == 1); // and the empty bullet
    CHECK(u.changes[0].sections[0].items[0].lead == "Engine");

    const auto started = bridge.startUpdateDownload("1.0.9");
    REQUIRE(started.is_ok());
    CHECK(started.value().running());
    CHECK(started.value().totalBytes == 139289507);
    const auto done = bridge.updateDownloadStatus("1.0.9");
    REQUIRE(done.is_ok());
    CHECK(done.value().ready());
    CHECK(done.value().installerPath.endsWith("khensu-setup-1.0.9.exe"));
    CHECK(done.value().reason.isEmpty());
    const auto stopped = bridge.cancelUpdateDownload("1.0.9");
    REQUIRE(stopped.is_ok());
    CHECK(stopped.value().state == "none");
    CHECK(stopped.value().totalBytes == 0);
}

#if JUCE_WINDOWS
TEST_CASE("Update installer: a file another program has open is reported, a free one is not (AUD-SEC-002)",
          "[update][sec002]")
{
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("khensu-files-in-use-" + juce::String(juce::Random::getSystemRandom().nextInt()));
    REQUIRE(dir.createDirectory());
    const auto held = dir.getChildFile("Khensu Copilot.vst3");
    const auto free = dir.getChildFile("free.vst3");
    REQUIRE(held.replaceWithText("x"));
    REQUIRE(free.replaceWithText("x"));
    {
        juce::FileInputStream open(held); // this process is the "DAW"
        REQUIRE(open.openedOk());
        CHECK(update_installer::programsUsing({held, free}, /*includeThisProcess=*/true).size() == 1);
        // The app never counts itself: it is about to close.
        CHECK(update_installer::programsUsing({held, free}).isEmpty());
    }
    CHECK(update_installer::programsUsing({held, free}, true).isEmpty());
    CHECK(update_installer::programsUsing({}, true).isEmpty());
    dir.deleteRecursively();
}
#endif
