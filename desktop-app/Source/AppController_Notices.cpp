// desktop-app/Source/AppController_Notices.cpp
// Launch-time notices: "a crash report was saved last time" and "a new
// version is available". Both are app-wide, not session-scoped, so they take
// no session epoch - switching tracks must not drop them.
#include "AppController.h"
#include "ui/shared/AbxTrialOverlay.h"
#include "ui/shared/ChainReasoningOverlay.h"
#include "ui/shared/ExplainerOverlay.h"
#include "ui/shared/MetricDiffOverlay.h"
#include "ui/shared/OnboardingWizard.h"
#include "ui/shared/ReferenceTrackRitualOverlay.h"
#include "CrashReporter.h"
#include "UpdateInstaller.h"
#include "UpdateNotice.h"
#include "settings/OnlineSettings.h"
#include "ui/shared/ServiceErrorHint.h"
#include "ui/shared/ServiceStatusText.h"
#include "ui/shared/DecisionNotices.h"
#include <khensu/common/AppPaths.h>
#include <khensu/common/Version.h>
#include <khensu/session/PluginCapture.h>
#include "session/PluginCaptureInbox.h"

namespace khensu {

namespace {
juce::File configDir()
{
    return juce::File(juce::String(AppPaths::dataDirectory()));
}
} // namespace

void AppController::scanPluginCaptures()
{
    if (captureScanRunning_->exchange(true)) return; // the last scan is still running
    auto db = sessions_.sharedManager();
    if (db == nullptr || !db->isOpen()) {
        captureScanRunning_->store(false);
        return;
    }
    const auto dir = plugin_capture::capturesDirectory();
    auto running = captureScanRunning_;
    juce::Component::SafePointer<AppController> self(this);
    runInBackground([self, db, dir, running] {
        // Cheap when idle: one folder listing.
        auto imported = plugin_capture::pending(dir).isEmpty() ? std::vector<capture_inbox::Imported>{}
                                                                : capture_inbox::importPending(*db, dir);
        running->store(false);
        if (imported.empty()) return;
        juce::MessageManager::callAsync([self, imported] {
            if (self == nullptr) return;
            for (const auto& cap : imported) {
                AppNoticeBar::Notice n;
                n.id = "plugin-capture-" + juce::String(cap.sessionId);
                n.text = TRANS("A capture from the plugin is ready as a session: %n").replace("%n", cap.name);
                n.actionLabel = TRANS("Open");
                const auto id = cap.sessionId;
                n.onAction = [self, id] {
                    if (self != nullptr) self->loadSessionById(id);
                };
                self->noticeBar_.post(std::move(n));
            }
        });
    });
}

void AppController::postCrashNoticeIfAny()
{
    const auto dir = crash::defaultCrashesDir();
    const auto pending = crash::pendingNotice(dir);
    if (!pending.show) return;

    // UI-10: a badge in the sidebar footer, not a banner across every screen
    // in the first five seconds; the same two actions live in its menu.
    sidebar_.setCrashNotice(
        [dir, report = pending.newestReport] {
            crash::acknowledge(dir);
            if (report.existsAsFile())
                report.revealToUser();
            else
                dir.startAsProcess();
        },
        [dir] { crash::acknowledge(dir); });
}

void AppController::updateServiceBanner(PythonStatus status, int restartAttempt)
{
    static const juce::String kId = decision_notices::kEngineStateId;
    const int generation = ++serviceBannerGeneration_;
    const juce::String text = service_status::bannerText(status, restartAttempt);
    if (text.isEmpty()) {
        noticeBar_.withdraw(kId);
        return;
    }
    juce::Component::SafePointer<AppController> self(this);
    auto show = [self, generation, status, text] {
        if (self == nullptr || self->serviceBannerGeneration_ != generation) return; // state moved on
        self->noticeBar_.withdraw(kId);
        AppNoticeBar::Notice n;
        n.id = kId;
        n.text = text;
        if (service_status::bannerOffersRestart(status)) {
            n.actionLabel = TRANS("Restart");
            n.onAction = [self] {
                if (self != nullptr) self->lifecycle_.restartPythonService();
            };
        }
        self->noticeBar_.post(std::move(n));
    };
    // A normal cold start is usually over in a few seconds: only a start that
    // is taking a while earns a banner, so a healthy launch doesn't flash one.
    if (status == PythonStatus::Starting && restartAttempt == 0)
        juce::Timer::callAfterDelay(3000, show);
    else
        show();
}

void AppController::updateSessionChrome()
{
    if (!sessionHealthStripEnabled_.has_value())
        sessionHealthStripEnabled_ = OnlineSettings::load(configDir()).showSessionHealthStrip;
    const bool session = hasActiveSession();
    const bool health = session && *sessionHealthStripEnabled_;
    if (sessionStateStrip_.isVisible() == session && sessionHealthStrip_.isVisible() == health
        && abControlStrip_.isVisible() == session)
        return;
    sessionStateStrip_.setVisible(session);
    abControlStrip_.setVisible(session); // UI-6 / UX-5: A/B means nothing without a track
    sessionHealthStrip_.setVisible(health);
    resized();
}

void AppController::toggleSessionHealthStrip()
{
    if (!sessionHealthStripEnabled_.has_value())
        sessionHealthStripEnabled_ = OnlineSettings::load(configDir()).showSessionHealthStrip;
    const bool on = !*sessionHealthStripEnabled_;
    sessionHealthStripEnabled_ = on;
    OnlineSettings::update(configDir(), [on](OnlineSettings& s) { s.showSessionHealthStrip = on; });
    updateSessionChrome();
    showExplainer(TRANS("Session health strip"), TRANS("Display"),
                  on ? TRANS("Shown above the transport while a session is open: session time, time since your "
                             "last break, ear fatigue and how many changes you made in the last 10 minutes.")
                     : TRANS("Hidden. Turn it back on from the command palette (Ctrl+K)."));
}

void AppController::checkForAppUpdates()
{
    if (manualUpdateCheckInFlight_) return;
    manualUpdateCheckInFlight_ = true;
    startUpdateCheck(true);
}

void AppController::startUpdateCheck(bool manual)
{
    juce::Component::SafePointer<AppController> self(this);
    runInBackground([self, manual] {
        // The service applies the online toggles (master + update_check) and
        // the hourly throttle (skipped when the user asked); "disabled" means
        // no request left the machine.
        auto result = ipc::HttpServiceBridge{}.checkForUpdates(KHENSU_VERSION_STRING, manual);
        juce::MessageManager::callAsync([self, manual, result] {
            if (self == nullptr) return;
            if (manual) {
                self->manualUpdateCheckInFlight_ = false;
                self->noticeBar_.withdraw("update-check-result"); // the last answer, if still shown
            }
            if (result.is_err()) {
                // Launch check: offline / old service, say nothing. Asked for: say why.
                if (manual) {
                    AppNoticeBar::Notice n;
                    n.id = "update-check-result";
                    n.text = TRANS("Could not check for updates: ") + serviceErrorLine(result.error());
                    self->noticeBar_.post(std::move(n));
                }
                return;
            }
            const auto& update = result.value();
            const auto settings = OnlineSettings::load(configDir());

            // A manual check shows a newer release even if it was skipped.
            const bool show = manual ? update.updateAvailable()
                                     : update_notice::shouldShow(update, settings.dismissedUpdateVersion);
            if (!show) {
                if (manual) {
                    AppNoticeBar::Notice n;
                    n.id = "update-check-result";
                    n.text = update_notice::manualText(update);
                    self->noticeBar_.post(std::move(n));
                }
                return;
            }
            self->showUpdatePanel(update);
        });
    });
}

// ---------------------------------------------------------------------------
// The update notice (ui/shared/UpdatePanel)
// ---------------------------------------------------------------------------
// The check only reports. Nothing is downloaded until the user chooses
// "Install now", and nothing is installed until they choose "Install and
// restart" (AUD-SEC-001: an update used to download in the background and
// install itself when the app closed).

void AppController::showUpdatePanel(const ipc::HttpServiceBridge::UpdateCheckResult& update)
{
    const bool installedCopy =
        update_installer::isInstalledCopy(juce::File::getSpecialLocation(juce::File::currentExecutableFile));
    const auto offer = update_notice::offerFor(update, installedCopy);
    juce::Logger::writeToLog("Update: " + update.latestVersion + " is available (running " + update.currentVersion +
                             "), " + juce::String(static_cast<int>(update.changes.size())) + " release(s) of changes");
    if (updatePanel_ == nullptr) {
        updatePanel_ = std::make_unique<UpdatePanel>();
        updatePanel_->onSkip = [this] {
            const auto version = updateOffer_.latestVersion;
            OnlineSettings::update(configDir(), [&version](OnlineSettings& s) { s.dismissedUpdateVersion = version; });
            juce::Logger::writeToLog("Update: " + version + " skipped by the user");
            hideUpdatePanel();
        };
        updatePanel_->onLater = [this] { hideUpdatePanel(); };
        updatePanel_->onDownload = [this] { startUpdateDownload(); };
        updatePanel_->onCancel = [this] { cancelUpdateDownload(); };
        updatePanel_->onRestart = [this] { restartToFinishUpdate(); };
        updatePanel_->onOpenPage = [this] {
            // Only an https release page is ever opened.
            if (update_notice::hasSafeLink(updateOffer_)) juce::URL(updateOffer_.url).launchInDefaultBrowser();
        };
        addChildComponent(*updatePanel_);
    }
    updateOffer_ = update;
    updatePanel_->showUpdate(update, offer);
    if (offer == update_notice::Offer::DownloadAndInstall) {
        if (update.installerReady()) {
            // Downloaded on an earlier run and still matching its digest.
            if (update_installer::setPending(juce::File(update.installerPath), update.latestVersion))
                updatePanel_->setReady();
            else
                updatePanel_->setFailed(TRANS("The downloaded installer was not accepted. Try the download again."));
        } else if (update.downloadState == "downloading" && !updateDownloadRunning_) {
            updateDownloadRunning_ = true;
            pollUpdateDownload(++updateFlowToken_);
        }
    }
    updatePanel_->setVisible(true);
    layoutUpdatePanel();
}

void AppController::hideUpdatePanel()
{
    // A running download carries on in the service and this keeps polling:
    // the notice comes back when the installer is ready. Not deleted here -
    // this runs inside one of its own buttons' click handlers.
    if (updatePanel_ != nullptr) updatePanel_->setVisible(false);
}

void AppController::layoutUpdatePanel()
{
    if (updatePanel_ == nullptr || !updatePanel_->isVisible()) return;
    const auto area = contentContainer.getBounds().reduced(KhensuTheme::sp3);
    const int w = juce::jmin(UpdatePanel::kWidth, area.getWidth());
    const int h = juce::jmin(area.getHeight(), updatePanel_->preferredHeight(area.getHeight()));
    updatePanel_->setBounds(area.getRight() - w, area.getY(), w, h);
    updatePanel_->toFront(false);
}

void AppController::startUpdateDownload()
{
    if (updatePanel_ == nullptr || updateOffer_.latestVersion.isEmpty()) return;
    const int token = ++updateFlowToken_;
    updatePollErrors_ = 0;
    updateRate_.reset();
    updateDownloadRunning_ = true;
    updatePanel_->setDownloading(0, updateOffer_.downloadSize);
    juce::Logger::writeToLog("Update: the user started the download of " + updateOffer_.latestVersion);
    juce::Component::SafePointer<AppController> self(this);
    runInBackground([self, token, version = updateOffer_.latestVersion] {
        const auto result = ipc::HttpServiceBridge{}.startUpdateDownload(version);
        juce::MessageManager::callAsync([self, token, result] {
            if (self != nullptr) self->applyUpdateDownload(token, result);
        });
    });
}

void AppController::cancelUpdateDownload()
{
    if (updatePanel_ == nullptr) return;
    const int token = ++updateFlowToken_; // answers of the polls in flight are dropped
    juce::Component::SafePointer<AppController> self(this);
    runInBackground([self, token, version = updateOffer_.latestVersion] {
        const auto result = ipc::HttpServiceBridge{}.cancelUpdateDownload(version);
        juce::MessageManager::callAsync([self, token, result] {
            if (self != nullptr) self->applyUpdateDownload(token, result);
        });
    });
}

void AppController::pollUpdateDownload(int token)
{
    juce::Component::SafePointer<AppController> self(this);
    juce::Timer::callAfterDelay(400, [self, token] {
        if (self == nullptr || token != self->updateFlowToken_) return;
        self->runInBackground([self, token, version = self->updateOffer_.latestVersion] {
            const auto result = ipc::HttpServiceBridge{}.updateDownloadStatus(version);
            juce::MessageManager::callAsync([self, token, result] {
                if (self != nullptr) self->applyUpdateDownload(token, result);
            });
        });
    });
}

void AppController::applyUpdateDownload(
    int token, const khensu::Result<ipc::HttpServiceBridge::UpdateDownload, ipc::BridgeError>& result)
{
    if (token != updateFlowToken_ || updatePanel_ == nullptr) return;
    if (result.is_err()) {
        // A busy engine misses a poll now and then; the download itself runs on.
        if (updateDownloadRunning_ && ++updatePollErrors_ < 25) {
            pollUpdateDownload(token);
            return;
        }
        updateDownloadRunning_ = false;
        updatePanel_->setFailed(TRANS("Could not reach the analysis engine: ") + serviceErrorLine(result.error()));
        updatePanel_->setVisible(true);
        layoutUpdatePanel();
        return;
    }
    updatePollErrors_ = 0;
    const auto& download = result.value();
    if (download.running()) {
        updateDownloadRunning_ = true;
        updateRate_.add(juce::Time::getMillisecondCounterHiRes(), download.downloadedBytes);
        updatePanel_->setDownloading(download.downloadedBytes,
                                     download.totalBytes > 0 ? download.totalBytes : updateOffer_.downloadSize,
                                     updateRate_.bytesPerSecond());
        pollUpdateDownload(token);
        return;
    }
    updateDownloadRunning_ = false;
    if (download.ready()) {
        juce::Logger::writeToLog("Update: installer downloaded and verified - " + download.installerPath);
        if (update_installer::setPending(juce::File(download.installerPath), updateOffer_.latestVersion))
            updatePanel_->setReady();
        else
            updatePanel_->setFailed(TRANS("The downloaded installer was not accepted. Try the download again."));
    } else if (download.state == "failed") {
        juce::Logger::writeToLog("Update: download failed - " + download.reason);
        updatePanel_->setFailed(TRANS("The download did not finish: ") + download.reason);
    } else {
        // Cancelled: back to the offer.
        const bool installedCopy =
            update_installer::isInstalledCopy(juce::File::getSpecialLocation(juce::File::currentExecutableFile));
        updateOffer_.downloadState = "none";
        updateOffer_.installerPath.clear();
        updatePanel_->showUpdate(updateOffer_, update_notice::offerFor(updateOffer_, installedCopy));
    }
    // Closed while it downloaded: the result brings the notice back.
    updatePanel_->setVisible(true);
    layoutUpdatePanel();
}

void AppController::restartToFinishUpdate()
{
    if (updatePanel_ == nullptr) return;
    // AUD-SEC-002: the installer cannot replace a plug-in a DAW has loaded,
    // and would leave the app and the plug-in on different versions. Asking
    // Windows who holds the files can take a moment: off the message thread.
    juce::Component::SafePointer<AppController> self(this);
    runInBackground([self] {
        const auto hosts = update_installer::pluginHostsRunning();
        juce::MessageManager::callAsync([self, hosts] {
            if (self == nullptr || self->updatePanel_ == nullptr) return;
            if (!hosts.isEmpty()) {
                juce::Logger::writeToLog("Update: install postponed, the plug-in is loaded in " +
                                         hosts.joinIntoString(", "));
                self->updatePanel_->setWaiting(
                    TRANS("Close") + " " + hosts.joinIntoString(", ") + " " +
                    TRANS("first: it has the Khensu Copilot plug-in loaded, and the installer cannot replace a "
                          "plug-in that is in use."));
                return;
            }
            juce::Logger::writeToLog("Update: installing " + update_installer::pendingVersion() +
                                     " at the user's request");
            if (update_installer::launchPending(/*relaunch=*/true)) {
                if (auto* app = juce::JUCEApplicationBase::getInstance()) app->systemRequestedQuit();
            } else {
                self->updatePanel_->setFailed(
                    TRANS("The installer could not be started. Open the release page and run it yourself."));
            }
        });
    });
}

} // namespace khensu
