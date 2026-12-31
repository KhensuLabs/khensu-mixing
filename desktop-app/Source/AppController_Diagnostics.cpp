// desktop-app/Source/AppController_Diagnostics.cpp
// The diagnostics host (IDiagnosticsHost): what --screenshot, --ui-bench and
// --screenshot-audio drive - the screen list, a throwaway session, the
// results-gate snapshot, an Intake drop and fixing the top issue.
// Split out of AppController.cpp (REF-8).
#include "AppController.h"
#include "session/KeyedListeners.h"
#include "ui/shared/AbxTrialOverlay.h"
#include "ui/shared/ChainReasoningOverlay.h"
#include "ui/shared/ExplainerOverlay.h"
#include "ui/shared/FixCardModel.h"
#include "ui/shared/MetricDiffOverlay.h"
#include "ui/shared/OnboardingWizard.h"
#include "ui/shared/ReferenceTrackRitualOverlay.h"
#include "diagnostics/AppDiagnostics.h"
#include "midi/MacroControlRouter.h"
#include "ui/Settings/MacroMappingPanel.h"
#include "ui/shared/AccessibilityCoverage.h"
#include "BackgroundReadKey.h"
#include "ui/shared/KhensuTheme.h"
#include "ui/shared/KhensuLookAndFeel.h"
#include <cmath>
#include <thread>
#include <khensu/common/AppPaths.h>
#include <khensu/common/Version.h>
#include "UpdateNotice.h"
#include <khensu/common/FileAcl.h>
#include <khensu/common/SecureRandom.h>
#include <khensu/feedback/FeedbackManager.h>
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/analysis/AudioAnalyzer.h>
#include <khensu/recommendations/RecommendationEngine.h>
#include <khensu/recommendations/RecommendationEvidence.h>
#include <khensu/recommendations/MixReportBuilder.h>
#include <khensu/recommendations/ScoreWeightProfile.h>
#include <khensu/targets/UserPreferenceModel.h>
#include <juce_core/juce_core.h>
#include "ui/SessionIntake/IntakeScreen.h"
#include "ui/Dashboard/DashboardScreen.h"
#include "ui/VocalWorkspace/VocalWorkspaceScreen.h"
#include "ui/MixMasterEngine/MixMasterScreen.h"
#include "ui/SystemBrain/SystemBrainPanel.h"
#include "ui/ExportDelivery/ExportScreen.h"
#include "ui/Copilot/CopilotScreen.h"
#include "ui/Issues/IssuesScreen.h"
#include "ui/ReferenceLibrary/ReferenceLibraryScreen.h"
#include "session/WorkspaceRecoveryState.h"
#include "ui/Settings/SettingsScreen.h"
#include "ui/ProvenanceSource/AiDetectionScreen.h"
#include "midi/Midi2DeviceManager.h"
#include "ui/shared/RenderPaths.h"
#include "CrashReporter.h"
#include "ui/shared/JobPoller.h"
#include <khensu/ipc/generated/ApiSchema.h>

namespace apif = khensu::api::fields;

namespace khensu {

std::vector<IDiagnosticsHost::Screen> AppController::diagnosticScreens()
{
    return {{"Intake", "01-intake", ScreenType::Intake, intakeScreen.get()},
            {"Dashboard", "02-dashboard", ScreenType::Dashboard, dashboardScreen.get()},
            {"AI Detection", "03-ai-detection", ScreenType::AiDetection, ensureScreenBuilt(ScreenType::AiDetection)},
            {"Vocal", "04-vocal", ScreenType::VocalWorkspace, vocalWorkspaceScreen.get()},
            {"Mix / Master", "05-mix-master", ScreenType::MixMaster, mixMasterScreen.get()},
            {"Reference Library", "06-reference-library", ScreenType::ReferenceLibrary, ensureScreenBuilt(ScreenType::ReferenceLibrary)},
            {"System Brain", "07-system-brain", ScreenType::SystemBrain, systemBrainPanel.get(), true},
            {"Export", "08-export", ScreenType::Export, exportScreen.get()},
            {"Copilot", "09-copilot", ScreenType::Copilot, ensureScreenBuilt(ScreenType::Copilot)},
            {"Issues", "10-issues", ScreenType::Issues, issuesScreen.get()},
            {"Settings", "11-settings", ScreenType::Settings, settingsScreen.get()}};
}

void AppController::publishAnalysisForDiagnostics(const AnalysisResult& result)
{
    refreshSessionStateStrip();
    analysis_.analysisModel().setResult(result);
}

bool AppController::startDiagnosticSession(const juce::File& audio, const juce::String& genreId)
{
    AudioFileRef ref;
    ref.id = juce::Uuid().toString().toStdString();
    ref.path = audio.getFullPathName().toStdString();
    ref.format = audio.getFileExtension().trimCharactersAtStart(".").toLowerCase().toStdString();
    suppressCoach_ = true; // a throwaway session, not the user's first (UX-15)
    CreativeTarget target;
    if (genreId.isNotEmpty()) {
        target.primary_genre = genreId.toStdString();
        target.playback_intent = "streaming";
    }
    // VIZ-F3: the demo song is synthpop - with its genre the screenshots
    // show the genre window and the released-track spread.
    const bool demo = audio.getFileName().startsWithIgnoreCase("demo-song")
                      || audio.getFileName().startsWithIgnoreCase("Khensu Demo");
    if (demo) {
        target.primary_genre = "synthpop";
        target.playback_intent = "streaming";
    }
    // The visual baselines carry the demo's session name; a real song shows its own.
    return startSession(demo ? "screenshot check" : audio.getFileNameWithoutExtension().toStdString(), {ref}, target);
}

void AppController::deleteDiagnosticSession(std::function<void()> done)
{
    deleteActiveSessionAndDerivedData([done = std::move(done)](bool, juce::String) {
        if (done) done();
    });
}

IDiagnosticsHost::GateSnapshot AppController::gateSnapshot() const
{
    GateSnapshot g;
    const auto gate = analysis_.resultsGate();
    g.pending = analysis_.resultsPending();
    g.overlayCovers = resultsOverlay_.isVisible() && resultsOverlay_.getBounds() == contentContainer.getBounds();
    g.gate = static_cast<int>(gate);
    g.open = gate == AnalysisService::ResultsGate::Open;
    g.ended = gate == AnalysisService::ResultsGate::Failed || gate == AnalysisService::ResultsGate::Cancelled;
    g.pendingScans = analysis_.followUpPending();
    g.inFlight = analysis_.analysisInFlight();
    g.hasResult = hasAnalysis();
    g.deep = g.hasResult && currentAnalysis().has_python_analysis();
    g.stemsRunning = stems_.isSeparatingStems() || stemsAutoStartPending_;
    g.stemsAvailable = stems_.hasStemsAvailable();
    g.stemMessage = stems_.lastAutoStemMessage();
    g.currentRender = renders_.currentRenderPath();
    g.verifying = analysis_.verificationRunning();
    if (const auto* v = analysis_.currentVerification()) g.verification = juce::String(fix_verification::summary(*v));
    return g;
}

void AppController::dropIntoIntakeForDiagnostics(const juce::File& audio)
{
    if (intakeScreen) intakeScreen->dropFilesForDiagnostics({audio});
}

bool AppController::intakeReadyForDiagnostics() const
{
    return intakeScreen != nullptr && intakeScreen->createSessionReady();
}

std::vector<std::pair<juce::String, juce::Component*>> AppController::dashboardCardsForDiagnostics()
{
    return dashboardScreen != nullptr ? dashboardScreen->groupCardsForDiagnostics()
                                      : std::vector<std::pair<juce::String, juce::Component*>>{};
}

int AppController::showExportStepForDiagnostics(int step)
{
    showScreen(ScreenType::Export);
    if (exportScreen == nullptr) return 0;
    exportScreen->showStep(step);
    return ExportScreen::kStepCount;
}

int AppController::showMixMasterViewForDiagnostics(int view)
{
    showScreen(ScreenType::MixMaster);
    if (mixMasterScreen == nullptr) return 0;
    mixMasterScreen->showView(view);
    return MixMasterScreen::kViewCount;
}

void AppController::playForDiagnostics(double fromSec, bool play)
{
    if (!play) {
        playback().stopAudio();
        return;
    }
    playback().setPlaybackPosition(fromSec);
    playback().playAudio();
}

void AppController::fixTopIssueForDiagnostics(std::function<void(bool, juce::String)> done)
{
    if (!issues_.fixTopIssue(done) && done) done(false, "no open issue has a one-click fix");
}

IDiagnosticsHost::FixCardCheck AppController::checkFixCardForDiagnostics()
{
    FixCardCheck out;
    for (const auto& issue : issues_.list()) {
        if (!issue.fix || !issue.fix->current) continue;
        const auto card = fix_card::build(issue, analysis_.currentVerification());
        out.line = juce::String(issue.code) + " - " + fix_card::headline(card) + ", target " + card.target
                   + "; side effects: " + card.sideEffects + "; " + card.what + "; issue "
                   + (issue.state == IIssues::State::Open ? "open" : "done");
        if (fix_card::stillRaised(card.verdict) != (issue.state == IIssues::State::Open)
            && card.verdict != fix_card::Verdict::NotChecked)
            out.problem = "the card says \"" + card.state + "\" but the issue is "
                          + (issue.state == IIssues::State::Open ? "open" : "done");
        if (card.measure.isEmpty()) return out; // a judgement: no single number to hold it to
        AudioFileRef ref;
        ref.id = "fix-card-check";
        ref.path = card.path.toStdString();
        const auto again = AudioAnalyzer{}.analyze(ref);
        if (!again.is_ok()) {
            out.problem = "the fixed file could not be measured again: " + card.path;
            return out;
        }
        const auto measured = evidenceForCode(issue.code, again.value(), GenreEntry{});
        const auto expected = measured.empty() ? juce::String()
                                               : fix_card::formatted(measured.front().value, measured.front().measurement,
                                                                     measured.front().unit);
        if (expected != card.after)
            out.problem = "the card's After is " + card.after + " but the file measures " + expected;
        return out;
    }
    out.problem = "the current version has no fix card";
    return out;
}

std::vector<IDiagnosticsHost::Overlay> AppController::diagnosticOverlays()
{
    // Each opens the dialog the way the user's click or shortcut does.
    std::vector<IDiagnosticsHost::Overlay> out;
    // AUD-CI-002: every one is closed by the host, at once. Several are plain
    // child components (not ModalCardHost dialogs), and their own close
    // buttons defer to the next message-loop turn, so the harness could
    // neither see them as open nor close them: they stayed over every later
    // screenshot.
    const auto closeAll = [this] {
        onboardingWizard_.reset();
        commandPaletteController_.hide();
        hideExplainer();
        hideChainReasoning();
        hideMetricDiff();
        hideAbxTrial();
        hideReferenceTrackRitual();
    };
    out.push_back({"first-run-setup", [this] {
                       showOnboardingWizard();
                       return true;
                   }, closeAll});
    out.push_back({"keyboard-help", [this] {
                       showKeyboardHelp();
                       return true;
                   }, closeAll});
    out.push_back({"command-palette", [this] {
                       commandPaletteController_.show();
                       return true;
                   }, closeAll});
    out.push_back({"reference-ritual", [this] {
                       showReferenceTrackRitual();
                       return true;
                   }, closeAll});
    out.push_back({"metric-explanation", [this] {
                       if (!hasAnalysis()) return false;
                       showMetricExplanation(0);
                       return true;
                   }, closeAll});
    out.push_back({"chain-reasoning", [this] {
                       for (const auto& issue : issues().list())
                           if (!issue.settled()) {
                               showChainReasoning(issue.rec);
                               return true;
                           }
                       return false;
                   }, closeAll});
    out.push_back({"abx-trial", [this] {
                       if (!hasActiveSession()) return false;
                       showAbxTrial();
                       return true;
                   }, closeAll});
    // The update notice in its three states, from a canned answer: a
    // diagnostics run asks GitHub nothing and downloads nothing.
    const auto sampleUpdate = [] {
        ipc::HttpServiceBridge::UpdateCheckResult u;
        u.status = "update_available";
        u.currentVersion = KHENSU_VERSION_STRING;
        u.latestVersion = "9.9.0";
        u.releaseName = "Khensu Mixing 9.9.0 - a sample release";
        u.publishedAt = "2026-12-16";
        u.url = "https://github.com/KhensuLabs/khensu-mixing/releases";
        u.downloadUrl = "https://github.com/KhensuLabs/khensu-mixing/releases/download/v9.9.0/khensu-setup-9.9.0.exe";
        u.downloadSize = 139289507;
        u.downloadVerifiable = true;
        ipc::HttpServiceBridge::ReleaseChanges newest;
        newest.version = "9.9.0";
        newest.publishedAt = "2026-12-16";
        newest.summary = "A sample of the update notice, drawn by the screenshot harness.";
        newest.sections.push_back({"New features", {{"Update notice", "the release, its version and what changed, in one box."},
                                           {"", "Install now shows the download, its speed and the time left."}}});
        newest.sections.push_back({"Bug fixes", {{"", "Nothing downloads or installs until you choose to."}}});
        ipc::HttpServiceBridge::ReleaseChanges older;
        older.version = "9.8.0";
        older.publishedAt = "2026-12-01";
        older.sections.push_back({"ML models & analysis", {{"Engine", "a busy engine is shown as busy, not as stopped."},
                                       {"", "Generated files go to one Khensu folder."}}});
        older.more = 3;
        u.changes = {newest, older};
        return u;
    };
    const auto closeUpdate = [this] { hideUpdatePanel(); };
    const auto openUpdate = [this, sampleUpdate](int state) {
        showUpdatePanel(sampleUpdate());
        // As an installed copy sees it, whatever this build is.
        updatePanel_->showUpdate(updateOffer_, update_notice::Offer::DownloadAndInstall);
        if (state == 1) updatePanel_->setDownloading(62700000, 139289507, 12.0 * 1024.0 * 1024.0);
        if (state == 2) updatePanel_->setReady();
        layoutUpdatePanel();
        return true;
    };
    out.push_back({"update-notice", [openUpdate] { return openUpdate(0); }, closeUpdate});
    out.push_back({"update-downloading", [openUpdate] { return openUpdate(1); }, closeUpdate});
    out.push_back({"update-ready", [openUpdate] { return openUpdate(2); }, closeUpdate});
    return out;
}

} // namespace khensu
