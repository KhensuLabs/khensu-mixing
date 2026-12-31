// desktop-app/Source/AppController_Navigation.cpp
#include "AppController.h"
#include "JsonSchemaKeys.h"
#include "ui/shared/ReducedMotion.h"
#include "ui/shared/AppFileDrop.h"
#include "ui/shared/DecisionNotices.h"
#include <khensu/dsp/DemoSong.h>
#include "BundledResources.h"
#include "session/KeyedListeners.h"
#include "ui/shared/AbxTrialOverlay.h"
#include "ui/shared/ChainReasoningOverlay.h"
#include "ui/shared/ExplainerOverlay.h"
#include "ui/shared/ModalCardHost.h"
#include "ui/shared/TransportKeys.h"
#include "ui/shared/ErrorBannerTiming.h"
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
#include "ui/shared/LiquidSmokeBackdrop.h"
#include <cmath>
#include <thread>
#include <khensu/common/AppPaths.h>
#include <khensu/common/FileAcl.h>
#include <khensu/common/SecureRandom.h>
#include <khensu/feedback/FeedbackManager.h>
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/analysis/AudioAnalyzer.h>
#include <khensu/recommendations/RecommendationEngine.h>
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
#include "analysis/ResultDerivedData.h"  // UX2-4: the sidebar's readiness
#include "ui/shared/GenreInUse.h"        // BUG-1: the target the findings used
#include "ui/Dashboard/FindingCardMap.h" // ENH-7
#include "ui/shared/IssueQueuePanel.h"   // STU-7: a finding's title
#include "ui/ReferenceLibrary/ReferenceLibraryScreen.h"
#include "session/WorkspaceRecoveryState.h"
#include "ui/Settings/SettingsScreen.h"
#include "ui/ProvenanceSource/AiDetectionScreen.h"
#include "midi/Midi2DeviceManager.h"
#include "ui/shared/RenderPaths.h"
#include "CrashReporter.h"
#include "ui/shared/JobPoller.h"
#include <khensu/ipc/generated/ApiSchema.h>

// Service JSON field names, generated from resources/api/openapi.json:
// a renamed Python field is a compile error here, not a silent 0.
namespace apif = khensu::api::fields;

namespace khensu {

namespace {
// Screen names for a crash report's "Last screen" line (not user-facing).
const char* crashScreenName(ScreenType s) noexcept
{
    switch (s) {
    case ScreenType::Intake:
        return "Intake";
    case ScreenType::Dashboard:
        return "Dashboard";
    case ScreenType::VocalWorkspace:
        return "VocalWorkspace";
    case ScreenType::MixMaster:
        return "MixMaster";
    case ScreenType::SystemBrain:
        return "SystemBrain";
    case ScreenType::Export:
        return "Export";
    case ScreenType::Copilot:
        return "Copilot";
    case ScreenType::Issues:
        return "Issues";
    case ScreenType::ReferenceLibrary:
        return "ReferenceLibrary";
    case ScreenType::Settings:
        return "Settings";
    case ScreenType::AiDetection:
        return "AiDetection";
    }
    return "Unknown";
}
} // namespace

void AppController::showIssue(const std::string& key)
{
    showScreen(ScreenType::Issues);
    if (issuesScreen) issuesScreen->selectIssue(key);
}

bool AppController::revealCardForFinding(const std::string& findingKeyOrCode)
{
    // ENH-7: only switch screens when a card shows the finding.
    if (dashboardScreen == nullptr || finding_card::forFinding(findingKeyOrCode).empty()) return false;
    showScreen(ScreenType::Dashboard);
    return dashboardScreen->revealCardForFinding(findingKeyOrCode);
}

// ---- STU-7: what the command palette finds besides commands ------------------------

std::vector<ICommandPaletteHost::SearchTarget> AppController::searchableCards()
{
    std::vector<SearchTarget> out;
    if (dashboardScreen != nullptr)
        for (auto& card : dashboardScreen->searchableCards())
            out.push_back({card.title, card.keywords, card.id});
    return out;
}

void AppController::revealCard(const std::string& cardId)
{
    showScreen(ScreenType::Dashboard);
    // Without a session the screen opens; there is no card to reveal yet.
    if (dashboardScreen != nullptr) juce::ignoreUnused(dashboardScreen->revealCard(cardId));
}

std::vector<ICommandPaletteHost::SearchTarget> AppController::searchableFindings()
{
    std::vector<SearchTarget> out;
    if (!hasAnalysis()) return out;
    for (const auto& issue : issues_.list()) {
        if (issue.settled()) continue; // open findings only
        const std::string key = issue.recId.empty() ? issue.code : issue.recId;
        if (key.empty()) continue;
        juce::String keywords = juce::String(issue.code).replaceCharacter('_', ' ');
        keywords << " " << juce::String(issue.rec.stem_or_bus) << " " << juce::String(issue.rec.section) << " "
                 << IssueQueuePanel::severityWord(issue.rec.severity) << " finding issue problem";
        out.push_back({IssueQueuePanel::titleFor(issue), keywords, key});
    }
    return out;
}

std::vector<ICommandPaletteHost::SearchTarget> AppController::searchableGenres()
{
    std::vector<SearchTarget> out;
    const auto& db = genreDatabase();
    out.reserve(db.listAll().size());
    for (const auto& g : db.listAll()) {
        juce::String keywords = juce::String(g.id).replaceCharacter('-', ' ');
        if (!g.parent.empty())
            if (const auto parent = db.findById(g.parent)) keywords << " " << juce::String(parent->name);
        keywords << " genre style target";
        out.push_back({juce::String(g.name.empty() ? g.id : g.name), keywords, g.id});
    }
    return out;
}

void AppController::showGenre(const std::string& genreId)
{
    // Non-destructive: the genre's profile in the Reference Library, not a
    // new target for the session. Shown first, so the screen's first-visit
    // default pick does not replace this one.
    showScreen(ScreenType::ReferenceLibrary);
    if (referenceLibraryScreen != nullptr) referenceLibraryScreen->selectGenre(juce::String(genreId));
}

void AppController::runCoreVerb(CoreVerb verb)
{
    switch (verb) {
    case CoreVerb::OpenFile:
        showScreen(ScreenType::Intake);
        if (intakeScreen) intakeScreen->browseForFiles();
        return;
    case CoreVerb::Analyse:
        if (hasActiveSession())
            analysis_.reanalyzeActiveSession();
        else
            runCoreVerb(CoreVerb::OpenFile);
        return;
    case CoreVerb::FixTopIssue:
        // CON-1: fixed in the issue queue, where its check then shows.
        if (!hasAnalysis()) return;
        showScreen(ScreenType::Issues);
        if (issuesScreen) issuesScreen->fixTopIssue();
        if (coachCard_) coachCard_->markDone(CoachMarkCard::FixTopIssue); // UX-15
        return;
    case CoreVerb::FixAllSafe:
        // ENH-2: one version from every validated fix, checked like any fix.
        if (!hasAnalysis()) return;
        showScreen(ScreenType::Issues);
        if (issuesScreen) issuesScreen->fixAllSafe();
        return;
    case CoreVerb::ToggleAb:
        if (playback_.hasAbComparison()) {
            playback_.toggleAb();
            if (coachCard_) coachCard_->markDone(CoachMarkCard::HearAb);
        }
        return;
    case CoreVerb::Export:
        showScreen(ScreenType::Export);
        if (coachCard_) coachCard_->markDone(CoachMarkCard::Export);
        return;
    case CoreVerb::Settings:
        showScreen(ScreenType::Settings);
        return;
    case CoreVerb::SeekBack:
    case CoreVerb::SeekForward: {
        if (!hasActiveSession()) return;
        const double step = verb == CoreVerb::SeekBack ? -kSeekStepSeconds : kSeekStepSeconds;
        playback_.setPlaybackPosition(
            transport_keys::seekTarget(playback_.getPlaybackPosition(), step, playback_.getPlaybackDuration()));
        return;
    }
    case CoreVerb::GoToStart:
        if (!hasActiveSession()) return;
        playback_.setPlaybackPosition(transport_keys::startTarget(loopEnd_ > loopStart_, loopStart_));
        return;
    case CoreVerb::ToggleLoop:
        // FEAT-8: off while looping; else the last range looped (a drag on a
        // timeline, a finding's region) again.
        if (!hasActiveSession()) return;
        if (loopEnd_ > loopStart_)
            stopLoopRegion();
        else if (lastLoopEnd_ > lastLoopStart_)
            loopRegion(lastLoopStart_, lastLoopEnd_);
        return;
    }
}

void AppController::loopRegion(double startSec, double endSec)
{
    if (endSec <= startSec) return stopLoopRegion();
    loopStart_ = lastLoopStart_ = startSec;
    loopEnd_ = lastLoopEnd_ = endSec;
    playback_.setPlaybackPosition(startSec);
    if (!playback_.isPlaying()) playback_.playAudio();
}

void AppController::stopLoopRegion() { loopStart_ = loopEnd_ = 0.0; }

bool AppController::isLoopingRegion(double startSec, double endSec) const noexcept
{
    return loopEnd_ > loopStart_ && std::abs(loopStart_ - startSec) < 1e-3 && std::abs(loopEnd_ - endSec) < 1e-3;
}

void AppController::focusNextIssue()
{
    showScreen(ScreenType::MixMaster);
    if (mixMasterScreen) mixMasterScreen->focusNextIssue();
}

void AppController::enqueueProvenanceEvent(const juce::String& sessionId, const juce::String& eventType,
                                           const juce::String& summary, const juce::String& recommendationId,
                                           const juce::var& payload)
{
    if (!sessions_.sharedManager()) return;

    auto* d = new juce::DynamicObject();
    d->setProperty("session_id", sessionId);
    d->setProperty("event_type", eventType);
    d->setProperty("summary", summary);
    d->setProperty("rec_id", recommendationId);
    d->setProperty("payload", payload);
    sessions_.manager().enqueueOutboxEvent((juce::Uuid().toString() + "-event").toStdString(), "event",
                                           juce::JSON::toString(juce::var(d), false).toStdString());
    lifecycle_.dispatchOutboxIfNeeded();
}

void AppController::setReportMode(ReportMode mode)
{
    if (mode == reportMode_) return;
    reportMode_ = mode;
    // UI-10: the six-stage strip is engineer detail; otherwise one calm line.
    intakeProgressHud_.setDetailed(reportMode_ == ReportMode::EngineerDetail);
    applyReportModeButtonStyle();
    notifyKeyedListeners(reportModeListeners_, reportMode_);
}

void AppController::addReportModeListener(void* key, std::function<void(ReportMode)> cb)
{
    reportModeListeners_[key] = std::move(cb);
}

void AppController::removeReportModeListener(void* key) { reportModeListeners_.erase(key); }

/// Colours reportModeButton_ so the current mode is glanceable without reading
/// the label. Theme tokens, not literals (UI-01); re-run on every mode change,
/// so it also re-resolves the colour after a theme switch.
void AppController::applyReportModeButtonStyle()
{
    const bool engineer = reportMode_ == ReportMode::EngineerDetail;
    reportModeButton_.setButtonText(engineer ? TRANS("Engineer Detail") : TRANS("Client Summary"));
    // UX2-3: a neutral secondary button - the label says the mode; amber /
    // teal fills read as a warning and a second accent.
    reportModeButton_.removeColour(juce::TextButton::buttonColourId);
    reportModeButton_.removeColour(juce::TextButton::textColourOffId);
}

std::vector<std::pair<juce::String, std::function<void()>>> AppController::navigationCommands()
{
    std::vector<std::pair<juce::String, std::function<void()>>> result;
    result.reserve(SidebarComponent::kNumScreens);
    for (int i = 0; i < SidebarComponent::kNumScreens; ++i) {
        const juce::String label = SidebarComponent::navLabelForVisualIndex(i);
        const ScreenType dest = SidebarComponent::screenTypeForVisualIndex(i);
        result.push_back({label, [this, dest]() { showScreen(dest); }});
    }
    return result;
}

void AppController::toggleReportMode()
{
    setReportMode(reportMode_ == ReportMode::EngineerDetail ? ReportMode::ClientSummary : ReportMode::EngineerDetail);
}

void AppController::cycleTheme()
{
    juce::ignoreUnused(KhensuTheme::cycleTheme());
    if (auto* top = getTopLevelComponent()) top->repaint();
    repaint();
}

template <typename ScreenT> juce::Component* AppController::ensureLazyScreen(std::unique_ptr<ScreenT>& slot)
{
    if (slot == nullptr) {
        slot = std::make_unique<ScreenT>(*this);
        contentContainer.addChildComponent(slot.get());
        slot->setBounds(contentContainer.getLocalBounds());
        AccessibilityCoverage::apply(*slot);
    }
    return slot.get();
}

juce::Component* AppController::ensureScreenBuilt(ScreenType screen)
{
    switch (screen) {
    case ScreenType::Copilot:
        return ensureLazyScreen(copilotScreen);
    case ScreenType::ReferenceLibrary:
        return ensureLazyScreen(referenceLibraryScreen);
    case ScreenType::AiDetection:
        return ensureLazyScreen(aiDetectionScreen);
    default:
        return nullptr;
    }
}

void AppController::showScreen(ScreenType screen)
{
    // CUT-4: Help opens (or, pressed again, closes) the drawer over the
    // current screen; any other screen closes it.
    if (screen == ScreenType::SystemBrain) {
        if (helpDrawerOpen_)
            closeHelpDrawer();
        else
            openHelpDrawer();
        return;
    }
    if (helpDrawerOpen_) closeHelpDrawer();
    juce::Component* selectedScreen = nullptr;

    // Cancel an interrupted transition before changing the visible screen.
    // Hidden screens are restored to full alpha so the next transition always
    // starts from a known state.
    screenAnimator_.cancelAllAnimations(false);
    intakeScreen->setVisible(false);
    intakeScreen->setAlpha(1.0f);
    dashboardScreen->setVisible(false);
    dashboardScreen->setAlpha(1.0f);
    vocalWorkspaceScreen->setVisible(false);
    vocalWorkspaceScreen->setAlpha(1.0f);
    mixMasterScreen->setVisible(false);
    mixMasterScreen->setAlpha(1.0f);
    systemBrainPanel->setVisible(false);
    systemBrainPanel->setAlpha(1.0f);
    exportScreen->setVisible(false);
    exportScreen->setAlpha(1.0f);
    if (copilotScreen != nullptr) {
        copilotScreen->setVisible(false);
        copilotScreen->setAlpha(1.0f);
    }
    issuesScreen->setVisible(false);
    issuesScreen->setAlpha(1.0f);
    if (referenceLibraryScreen != nullptr) {
        referenceLibraryScreen->setVisible(false);
        referenceLibraryScreen->setAlpha(1.0f);
    }
    settingsScreen->setVisible(false);
    settingsScreen->setAlpha(1.0f);
    if (aiDetectionScreen != nullptr) {
        aiDetectionScreen->setVisible(false);
        aiDetectionScreen->setAlpha(1.0f);
    }

    currentScreen = screen;
    crash::setCurrentScreen(crashScreenName(screen)); // recorded in a crash report's summary
    switch (currentScreen) {
    case ScreenType::Intake:
        selectedScreen = intakeScreen.get();
        break;
    case ScreenType::Dashboard:
        selectedScreen = dashboardScreen.get();
        break;
    case ScreenType::VocalWorkspace:
        selectedScreen = vocalWorkspaceScreen.get();
        break;
    case ScreenType::MixMaster:
        selectedScreen = mixMasterScreen.get();
        break;
    case ScreenType::SystemBrain: // the help drawer, handled at the top (CUT-4)
        break;
    case ScreenType::Export:
        selectedScreen = exportScreen.get();
        break;
    case ScreenType::Copilot:
        selectedScreen = ensureLazyScreen(copilotScreen);
        break;
    case ScreenType::Issues:
        selectedScreen = issuesScreen.get();
        break;
    case ScreenType::ReferenceLibrary:
        selectedScreen = ensureLazyScreen(referenceLibraryScreen);
        break;
    case ScreenType::Settings:
        selectedScreen = settingsScreen.get();
        break;
    case ScreenType::AiDetection:
        selectedScreen = ensureLazyScreen(aiDetectionScreen);
        break;
    }

    if (selectedScreen != nullptr) {
        // The fade targets the screen's current bounds (see resized()), so
        // make sure they are the content area's before it starts.
        if (!contentContainer.getLocalBounds().isEmpty()) selectedScreen->setBounds(contentContainer.getLocalBounds());
        selectedScreen->setVisible(true);
        selectedScreen->toFront(false);
        if (ui::motion::reduced()) {
            selectedScreen->setAlpha(1.0f); // VIS-7: no fade
        } else {
            selectedScreen->setAlpha(0.0f);
            screenAnimator_.fadeIn(selectedScreen, 180);
        }
        // Every interactive control gets a spoken name and tooltip, including
        // rows built since the screen was last shown (see AccessibilityCoverage).
        AccessibilityCoverage::apply(*selectedScreen);
    }

    sidebar_.setActiveScreen(SidebarComponent::visualIndexForScreenType(screen));
    updateResultsOverlay();
}

juce::Rectangle<int> AppController::helpDrawerBounds() const
{
    const auto area = contentContainer.getLocalBounds();
    const int w = juce::jlimit(juce::jmin(420, area.getWidth()), area.getWidth(), area.getWidth() * 55 / 100);
    return area.withTrimmedLeft(area.getWidth() - juce::jmin(w, 820));
}

void AppController::openHelpDrawer()
{
    if (systemBrainPanel == nullptr) return;
    systemBrainPanel->updateState();
    systemBrainPanel->setAlpha(1.0f);
    systemBrainPanel->setBounds(helpDrawerBounds());
    systemBrainPanel->setVisible(true);
    systemBrainPanel->toFront(true);
    AccessibilityCoverage::apply(*systemBrainPanel);
    if (!helpDrawerOpen_) crash::setCurrentScreen(crashScreenName(ScreenType::SystemBrain));
    helpDrawerOpen_ = true;
    sidebar_.setActiveScreen(SidebarComponent::visualIndexForScreenType(ScreenType::SystemBrain));
}

void AppController::closeHelpDrawer()
{
    if (systemBrainPanel != nullptr) systemBrainPanel->setVisible(false);
    helpDrawerOpen_ = false;
    crash::setCurrentScreen(crashScreenName(currentScreen));
    sidebar_.setActiveScreen(SidebarComponent::visualIndexForScreenType(currentScreen));
}

void AppController::cycleFocusRegion(bool backwards)
{
    // F6 regions, in visual order: sidebar navigation, the active screen,
    // the transport bar.
    juce::Component* regions[] = {&sidebar_, &contentContainer, &playbackBar};
    int current = -1;
    if (auto* focused = juce::Component::getCurrentlyFocusedComponent())
        for (int i = 0; i < 3; ++i)
            if (regions[i] == focused || regions[i]->isParentOf(focused)) current = i;
    const int next = current < 0 ? 0 : (current + (backwards ? 2 : 1)) % 3;
    auto* region = regions[next];
    if (auto traverser = region->createKeyboardFocusTraverser())
        if (auto* first = traverser->getDefaultComponent(region)) {
            first->grabKeyboardFocus();
            return;
        }
    region->grabKeyboardFocus();
}

void AppController::showKeyboardHelp()
{
    showExplainer(TRANS("Keyboard shortcuts"), TRANS("Accessibility"),
                  TRANS("Ctrl+K  command palette (every screen and action)\n"
                        "Ctrl+1..9, Ctrl+0  go to the Nth screen in the sidebar\n"
                        "F6 / Shift+F6  move between sidebar, screen, and transport\n"
                        "Tab / Shift+Tab  next / previous control;  Return or Space activates\n"
                        "Space or Ctrl+Space  play / pause\n"
                        "Ctrl+O  open an audio file;  Ctrl+R  analyze again\n"
                        "F  fix the top issue;  Shift+F  fix all safe issues;  B  switch A/B (original / fix)\n"
                        "Left / Right  seek back / forward 5 seconds;  Home  go to the start (or the loop start)\n"
                        "L  loop on / off (drag across a timeline to choose the range)\n"
                        "(Single-key shortcuts are off while typing in a text field or while a dialog is open.)\n"
                        "Ctrl+E  export;  Ctrl+,  settings\n"
                        "Ctrl+Z / Ctrl+Y or Ctrl+Shift+Z  undo / redo: the focused editor, else the render history "
                        "(vocal edits on Vocal)\n"
                        "Drop an audio file on any screen  open it as a session\n"
                        "N  next unresolved issue\n"
                        "Esc  close a dialog or overlay\n"
                        "F1  this list"));
}

void AppController::showExplainer(const juce::String& title, const juce::String& category,
                                  const juce::String& description, const juce::String& systemBrainFeatureId)
{
    // Create overlay
    activeOverlay = std::make_unique<ExplainerOverlay>(title, category, description, systemBrainFeatureId);
    activeOverlay->onDismiss = [this]() { hideExplainer(); };
    activeOverlay->onViewSystemBrain = [this, systemBrainFeatureId]() {
        hideExplainer();
        showSystemBrainFeature(systemBrainFeatureId);
    };
    addAndMakeVisible(activeOverlay.get());

    // Position it
    activeOverlay->setBounds(getLocalBounds());
}

void AppController::showSystemBrainFeature(const juce::String& featureId)
{
    openHelpDrawer();
    if (systemBrainPanel != nullptr) {
        systemBrainPanel->selectFeature(featureId.toStdString());
    }
}

void AppController::showMixMasterCard(int tabIdx)
{
    showScreen(ScreenType::MixMaster);
    if (mixMasterScreen != nullptr) {
        mixMasterScreen->jumpToCard(tabIdx);
    }
}

void AppController::showExportStep(int step)
{
    showScreen(ScreenType::Export);
    if (exportScreen != nullptr) exportScreen->showStep(step);
}

void AppController::hideExplainer()
{
    if (activeOverlay != nullptr) {
        removeChildComponent(activeOverlay.get());
        activeOverlay.reset();
    }
}

void AppController::showChainReasoning(const Recommendation& rec)
{
    activeReasoningOverlay_ = std::make_unique<ChainReasoningOverlay>(rec);
    activeReasoningOverlay_->onDismiss = [this]() { hideChainReasoning(); };
    addAndMakeVisible(activeReasoningOverlay_.get());
    activeReasoningOverlay_->setBounds(getLocalBounds());

    // "In plain words" + myth check from /copilot/explain: an LLM when one is
    // configured, otherwise the service's deterministic text_factory narrative
    // with myth_guardrail context. Best-effort - the trace above stands alone.
    const std::string fileId = hasAnalysis() ? currentAnalysis().file_id : std::string{};
    const juce::String issueCode(issueCodeOf(rec, fileId));
    const juce::String what(rec.what), action(rec.suggested_action), why(rec.why_helps), note(rec.engineer_note);
    const float severity01 = juce::jlimit(0.0f, 1.0f, rec.severity / 100.0f);
    // The engine's confidence (0..1), only when it set one.
    const float confidence01 = rec.confidence > 0.0f ? juce::jlimit(0.0f, 1.0f, rec.confidence) : -1.0f;
    // The advice is relative to the genre the findings were judged against
    // (the session's stated target, else the detected blend - BUG-1); the
    // raw detected genre only when neither is known.
    juce::String genre, mood;
    double bpm = 0.0;
    const AnalysisResult* result = hasAnalysis() ? &currentAnalysis() : nullptr;
    if (const auto* s = getActiveSession()) {
        genre = genre_in_use::resolve(s->target.primary_genre, result, genreDatabase()).name;
        mood = juce::String(juce::CharPointer_UTF8(s->target.mood.c_str()));
    }
    if (result != nullptr) {
        if (genre.isEmpty()) genre = juce::String(result->python_data.genre_detected);
        bpm = result->python_data.bpm_detected;
    }
    juce::Component::SafePointer<ChainReasoningOverlay> overlay(activeReasoningOverlay_.get());
    runInBackground([overlay, issueCode, what, action, why, note, severity01, genre, bpm, confidence01, mood]() {
        ipc::HttpServiceBridge bridge;
        auto reply = bridge.explainRecommendation(issueCode, what, action, severity01, why, note, genre, bpm,
                                                  confidence01, mood);
        if (reply.is_err()) return;
        juce::MessageManager::callAsync([overlay, r = reply.value()]() {
            if (overlay == nullptr) return; // closed meanwhile
            // Alternatives fill the section only when the engine named none.
            overlay->setPlainLanguage(r.explanation, r.isMythAdjacent ? r.mythClarification : juce::String(),
                                      r.mostLikelyCause, r.tradeOff, r.howToVerify, r.alternativeStrategies);
        });
    });
}

void AppController::hideChainReasoning()
{
    if (activeReasoningOverlay_ != nullptr) {
        removeChildComponent(activeReasoningOverlay_.get());
        activeReasoningOverlay_.reset();
    }
}

void AppController::showReferenceTrackRitual()
{
    if (activeReferenceRitual_ != nullptr) return;

    auto* overlay = new ReferenceTrackRitualOverlay();
    activeReferenceRitual_.reset(overlay);
    overlay->onClose = [this] { hideReferenceTrackRitual(); };
    overlay->onReferenceDropped = [this](const juce::String& path) { analysis_.setReferenceTrack(path); };
    overlay->onReferenceCleared = [this]() { analysis_.setReferenceTrack({}); };
    overlay->onApplyMatchEq = [this](const juce::String& /*path*/) {
        // Match-EQ render path: trigger ReferenceComparePanel's existing apply.
        if (dashboardScreen) dashboardScreen->applyReferenceMatchEq();
    };
    overlay->onAbCompare = [this]() { playback_.toggleAb(); };

    // Seed with any existing reference path.
    overlay->setCurrentReference(analysis_.getReferenceTrack());

    addAndMakeVisible(overlay);
    overlay->setBounds(getLocalBounds());
    overlay->toFront(true);
    overlay->grabKeyboardFocus();
}

void AppController::hideReferenceTrackRitual()
{
    if (activeReferenceRitual_ != nullptr) {
        removeChildComponent(activeReferenceRitual_.get());
        activeReferenceRitual_.reset();
    }
}

void AppController::openDemoSessionOnFirstRun()
{
    // --screenshot / --ui-bench / --a11y-audit own the session (and the store's first run).
    for (const auto& a : juce::JUCEApplicationBase::getCommandLineParameterArray())
        if (a.startsWith("--screenshot") || a.startsWith("--ui-bench") || a.startsWith("--a11y-audit") ||
            a.startsWith("--soak-audio"))
            return;
    auto offered = sessionManager().getUserPreference("demo_session_offered");
    if (offered.is_ok() && !offered.value().empty()) return;
    sessionManager().setUserPreference("demo_session_offered", "1");
    const auto file = juce::File(juce::String(khensu::AppPaths::dataDirectory()))
                          .getChildFile("demo")
                          .getChildFile("Khensu Demo Song.wav");
    juce::Component::SafePointer<AppController> self(this);
    runInBackground([self, file] {
        const bool ok = file.existsAsFile() || demo_song::write(file);
        juce::MessageManager::callAsync([self, file, ok] {
            if (self == nullptr || !ok || self->hasActiveSession()) return;
            AudioFileRef ref;
            ref.id = juce::Uuid().toString().toStdString();
            ref.path = file.getFullPathName().toStdString();
            ref.format = "wav";
            CreativeTarget target;
            target.primary_genre = "synthpop";
            target.playback_intent = "streaming";
            if (self->startSession(TRANS("Demo song"), {ref}, target)) {
                AppNoticeBar::Notice n;
                n.id = "demo_session";
                n.text = TRANS("This is a demo song, made by Khensu to show what the analysis finds. Load your own "
                               "track with Open (Ctrl+O).");
                self->noticeBar_.post(std::move(n));
            }
        });
    });
}

void AppController::refreshSessionStateStrip()
{
    SessionStateStrip::State st;
    st.hasSession = hasActiveSession();
    if (st.hasSession) {
        st.versionNode = renders().currentRenderTreeNode();
        st.versionCount = static_cast<int>(renders().renderTree().size());
        for (const auto& i : issues().list()) {
            if (i.settled() || i.rec.type == RecommendationType::Strength) continue;
            if (i.rec.severity >= 66.0f)
                ++st.severe;
            else if (i.rec.severity >= 33.0f)
                ++st.moderate;
            else
                ++st.minor;
        }
        if (const auto* s = getActiveSession()) {
            // BUG-1: the genre the findings were judged against - the stated
            // one, the detected one (said so), or the generic target.
            const auto genre = genre_in_use::resolve(
                s->target.primary_genre, hasAnalysis() ? &currentAnalysis() : nullptr, analysis_.genreDatabase());
            juce::StringArray parts;
            parts.add(genre_in_use::label(genre));
            if (!s->target.playback_intent.empty())
                parts.add(juce::String(s->target.playback_intent).substring(0, 1).toUpperCase() +
                          juce::String(s->target.playback_intent).substring(1));
            st.target = parts.joinIntoString(", ");
        }
        st.analysis = analysisState_ == SessionStateStrip::State::Analysis::None && hasAnalysis()
                          ? SessionStateStrip::State::Analysis::Ready
                          : analysisState_;
    }
    sessionStateStrip_.setState(st);
}

void AppController::updateSessionStatusLabel()
{
    refreshSessionStateStrip();
    if (hasActiveSession()) {
        auto* s = getActiveSession();
        // BUG-1: the genre's display name (UX2-4), the detected one said so.
        juce::String genre;
        if (s != nullptr)
            genre = genre_in_use::label(genre_in_use::resolve(
                s->target.primary_genre, hasAnalysis() ? &currentAnalysis() : nullptr, analysis_.genreDatabase()));
        sidebar_.setSessionName(s ? juce::String(s->name) : juce::String(), genre);
        sidebar_.setAnalysisStatus(hasAnalysis() ? TRANS("Ready") : TRANS("Pending"), hasAnalysis());
        // UX2-4: the session block's readiness - the verdict's one number.
        const bool scored = hasAnalysis() && !currentAnalysis().is_partial;
        sidebar_.setReadiness(scored ? analysis_.derivedResultData().scorecard.overall_score : 0.0f, scored);
    } else {
        sidebar_.setSessionName({}, {});
        sidebar_.setAnalysisStatus(TRANS("No session"), false);
        sidebar_.setReadiness(0.0f, false);
    }
    updateSessionChrome();
}

void AppController::selectSystemBrainFeature(const std::string& id)
{
    if (systemBrainPanel != nullptr) {
        systemBrainPanel->selectFeature(id);
        openHelpDrawer();
    }
}

void AppController::handleShowReasoningEvent(const juce::String& recId)
{
    if (auto* mainWin = juce::TopLevelWindow::getTopLevelWindow(0)) {
        mainWin->toFront(true);
        juce::Process::makeForegroundProcess();
    }
    if (recId.isNotEmpty() && hasAnalysis()) {
        for (const auto& rec : currentAnalysis().recommendations) {
            if (rec.id == recId.toStdString()) {
                showChainReasoning(rec);
                return;
            }
        }
    }
    showScreen(ScreenType::MixMaster);
}

void AppController::showServiceGaveUpNotice(bool portTaken)
{
    // DSK-17: name the real cause when another program
    // owns the service port - "check Python" sent users
    // after the wrong problem.
    const juce::String cause = portTaken ? TRANS("Port") + " " + juce::String(PythonServiceManager::kPort) + " " +
                                               TRANS("is in use by another process, so the analysis service cannot "
                                                     "start. Close the program using that port, then restart the "
                                                     "service.")
                                         : TRANS("Check that Python 3 is installed and local-services dependencies "
                                                 "are set up, then try restarting it.");
    showServiceError(TRANS("Local analysis service failed to start after several attempts.") + " " + cause);
    // A passive banner alone left the user with no way to act on "it gave
    // up" short of knowing to open the command palette (audit ARCH-06):
    // offer the same restart path that command does. A notice, not a modal
    // box - the decision is single-action and non-destructive - posted under
    // the engine-state id, so the next status change withdraws it.
    juce::Component::SafePointer<AppController> self(this);
    decision_notices::postReplacing(
        noticeBar_, decision_notices::serviceGaveUp(cause, [self] {
            if (self == nullptr) return;
            self->lifecycle_.resetGaveUpNotice();
            self->lifecycle_.restartPythonService(); // off the message thread; resets the backoff
        }));
}

// ---- Results gate ----------------------------------------------------------

bool AppController::screenShowsResults(ScreenType s) const noexcept
{
    switch (s) {
    case ScreenType::Dashboard:
    case ScreenType::AiDetection:
    case ScreenType::VocalWorkspace:
    case ScreenType::MixMaster:
    case ScreenType::SystemBrain:
    case ScreenType::Export:
    case ScreenType::Copilot:
    case ScreenType::Issues:
        return true;
    case ScreenType::Intake:
    case ScreenType::ReferenceLibrary:
    case ScreenType::Settings:
        return false;
    }
    return false;
}

void AppController::applyResultsGate(AnalysisService::ResultsGate gate)
{
    using ResultsGate = AnalysisService::ResultsGate;
    switch (gate) {
    case ResultsGate::Analyzing:
        analysisState_ = SessionStateStrip::State::Analysis::Analysing;
        refreshSessionStateStrip();
        resultsOverlay_.setMode(AnalysisPendingOverlay::Mode::Analyzing);
        break;
    case ResultsGate::Cancelled:
        analysisState_ =
            hasAnalysis() ? SessionStateStrip::State::Analysis::Ready : SessionStateStrip::State::Analysis::None;
        refreshSessionStateStrip();
        resultsOverlay_.setMode(AnalysisPendingOverlay::Mode::Cancelled);
        break;
    case ResultsGate::Open:
        if (hasAnalysis()) {
            analysisState_ = SessionStateStrip::State::Analysis::Ready;
            refreshSessionStateStrip();
            updateSessionStatusLabel(); // "Ready"
        }
        startStemsOnceChecksAreDone();
        break;
    case ResultsGate::Failed: // the failure text comes from onFailed / the caller
        break;
    }
    updateResultsOverlay();
}

void AppController::updateResultsOverlay()
{
    const bool show = analysis_.resultsGate() != AnalysisService::ResultsGate::Open && hasActiveSession() &&
                      screenShowsResults(currentScreen);
    if (show) {
        resultsOverlay_.setBounds(contentContainer.getBounds());
        resultsOverlay_.toFront(false);
        serviceErrorBanner_.toFront(false);
        serviceErrorCloseButton_.toFront(false);
    }
    if (show != resultsOverlay_.isVisible()) resultsOverlay_.setVisible(show);
}

} // namespace khensu
