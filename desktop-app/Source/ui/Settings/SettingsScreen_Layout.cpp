// desktop-app/Source/ui/Settings/SettingsScreen_Layout.cpp
// desktop-app/Source/ui/Settings/SettingsScreen.cpp
#include "SettingsScreen.h"
#include "../../settings/GeneratedFilesSettings.h"
#include "../shared/ScreenHeader.h"
#include "../../IAppController.h"
#include "../../midi/MacroControlRouter.h"
#include "../shared/KhensuTheme.h"
#include "../shared/ModelDetailsDialog.h"
#include "../shared/ServiceErrorHint.h"
#include "../../CrashReporter.h"
#include "../../PythonServiceManager.h"
#include "../../diagnostics/DiagnosticsBundle.h"
#include <khensu/common/Version.h>
#include <khensu/common/AppPaths.h>
#include <khensu/recommendations/MonitoringReach.h>
#include "../shared/MonitoringText.h"
#include "DisplayPrefs.h"
#include "ServiceDiagnosticsText.h"
#include "../shared/ReducedMotion.h"
#include "../shared/LiquidSmokeBackdrop.h"
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/ipc/generated/ApiSchema.h>

namespace khensu {
namespace {

const char* midiEventKindName(midi::EventKind kind) noexcept
{
    switch (kind) {
    case midi::EventKind::NoteOff:
        return "Note off";
    case midi::EventKind::NoteOn:
        return "Note on";
    case midi::EventKind::PolyPressure:
        return "Poly pressure";
    case midi::EventKind::ControlChange:
        return "Control change";
    case midi::EventKind::RegisteredPerNoteController:
        return "Registered per-note controller";
    case midi::EventKind::AssignablePerNoteController:
        return "Assignable per-note controller";
    case midi::EventKind::RegisteredController:
        return "Registered controller";
    case midi::EventKind::AssignableController:
        return "Assignable controller";
    case midi::EventKind::RelativeRegisteredController:
        return "Relative registered controller";
    case midi::EventKind::RelativeAssignableController:
        return "Relative assignable controller";
    case midi::EventKind::PerNotePitchBend:
        return "Per-note pitch bend";
    case midi::EventKind::ProgramChange:
        return "Program change";
    case midi::EventKind::ChannelPressure:
        return "Channel pressure";
    case midi::EventKind::PitchBend:
        return "Pitch bend";
    case midi::EventKind::PerNoteManagement:
        return "Per-note management";
    case midi::EventKind::Unknown:
        return "UMP message";
    }
    return "UMP message";
}

} // namespace

void SettingsScreen::refreshMidiControls()
{
    const auto& manager = controller_.shell().midi2DeviceManager();
    const auto selectedIdentifier = settings_.midiInputIdentifier;
    midiInputCombo_.clear(juce::dontSendNotification);

    int selectedId = 0;
    int itemId = 1;
    for (const auto& endpoint : manager.endpoints()) {
        juce::String label = endpoint.name;
        if (endpoint.sourceProtocol == midi::SourceProtocol::Midi2)
            label += " (MIDI 2.0)";
        else if (endpoint.sourceProtocol == midi::SourceProtocol::Midi1)
            label += " (MIDI 1.0)";
        midiInputCombo_.addItem(label, itemId);
        if (endpoint.sourceIdentifier == selectedIdentifier) selectedId = itemId;
        ++itemId;
    }
    midiInputCombo_.setSelectedId(selectedId, juce::dontSendNotification);
    midiBackendLabel_.setText(TRANS("Backend:") + " " + manager.backendName() + " - " +
                                  (manager.nativeMidi2BackendAvailable()
                                       ? TRANS("native UMP available")
                                       : TRANS("MIDI 1.0 devices are converted into the UMP pipeline")),
                              juce::dontSendNotification);
    updateMidiConnectionState();
}

void SettingsScreen::updateMidiConnectionState()
{
    const auto& manager = controller_.shell().midi2DeviceManager();
    const bool connected = manager.isInputConnected();
    midiConnectButton_.setButtonText(connected ? TRANS("Disconnect") : TRANS("Connect"));
    midiConnectButton_.setEnabled(connected || settings_.midiInputIdentifier.isNotEmpty());
}

void SettingsScreen::midiEndpointsChanged() { refreshMidiControls(); }

void SettingsScreen::midiConnectionChanged() { updateMidiConnectionState(); }

void SettingsScreen::midiEventReceived(const midi::MidiUmpEvent& event)
{
    const juce::String source = event.sourceProtocol == midi::SourceProtocol::Midi2 ? TRANS("native MIDI 2.0")
                                : event.sourceProtocol == midi::SourceProtocol::Midi1
                                    ? TRANS("MIDI 1.0 converted to UMP")
                                    : TRANS("UMP source protocol unknown");
    midiEventLabel_.setText(juce::String(midiEventKindName(event.kind)) + " - group " + juce::String(event.group + 1) +
                                ", channel " + juce::String(event.channel + 1) + ", index " +
                                juce::String(event.index) + ", value " +
                                juce::String(static_cast<juce::int64>(event.value)) + " (" +
                                juce::String(event.valueBits) + "-bit, " + source + ")",
                            juce::dontSendNotification);
}

void SettingsScreen::writeToDisk()
{
    settings_.enabled = master_.getToggleState();
    settings_.acoustidLookup = acoustid_.getToggleState();
    settings_.llmCopilot = llm_.getToggleState();
    settings_.modelDownloads = downloads_.getToggleState();
    settings_.hfHub = hub_.getToggleState();
    settings_.updateCheck = updateCheck_.getToggleState();
    settings_.lanListening = lanListening_.getToggleState();
    settings_.audioSecondListener = audioSecondListener_.getToggleState();
    settings_.referenceIndex = referenceIndex_.getToggleState();
    if (autopilotCombo_.getSelectedId() >= 1)
        settings_.autopilotLevel = juce::jlimit(1, 4, autopilotCombo_.getSelectedId());
    settings_.acoustidApiKey = keyField_.getText().trim();
    settings_.llmProvider = providerCombo_.getText();
    settings_.llmModel = modelField_.getText().trim();
    stashLlmKeyInto(shownKeyProvider_);                                   // capture any pending edit in the key field
    settings_.provenanceCertPath = provenanceCertField_.getText().trim(); // CE-DEL-2
    settings_.provenanceKeyPath = provenanceKeyField_.getText().trim();

    // DSK-11: read-modify-write ONLY the fields this screen owns. Saving the
    // whole struct loaded at construction overwrote what other writers had
    // changed since - the scheduled backup's timestamp (extra same-day
    // backups, "keep newest 7" shrinking to hours) and the dismissed-update
    // version among them.
    const juce::File configDir = configDir_;
    const OnlineSettings mine = settings_;
    const auto saved = OnlineSettings::update(configDir, [&mine](OnlineSettings& s) {
        s.enabled = mine.enabled;
        s.acoustidLookup = mine.acoustidLookup;
        s.llmCopilot = mine.llmCopilot;
        s.modelDownloads = mine.modelDownloads;
        s.hfHub = mine.hfHub;
        s.updateCheck = mine.updateCheck;
        s.lanListening = mine.lanListening;
        s.audioSecondListener = mine.audioSecondListener;
        s.referenceIndex = mine.referenceIndex;
        s.autopilotLevel = mine.autopilotLevel;
        s.acoustidApiKey = mine.acoustidApiKey;
        s.llmProvider = mine.llmProvider;
        s.llmModel = mine.llmModel;
        s.llmShareSessionContext = mine.llmShareSessionContext;
        s.anthropicApiKey = mine.anthropicApiKey;
        s.geminiApiKey = mine.geminiApiKey;
        s.openaiApiKey = mine.openaiApiKey;
        s.deepseekApiKey = mine.deepseekApiKey;
        s.moonshotApiKey = mine.moonshotApiKey;
        s.midiInputIdentifier = mine.midiInputIdentifier;
        s.useGpuRendering = mine.useGpuRendering;
        s.ambientBackdrop = mine.ambientBackdrop;
        s.scheduledBackup = mine.scheduledBackup;
        s.perfTraces = mine.perfTraces;
        s.generatedFilesDir = mine.generatedFilesDir; // AUD-UI-001
        s.generatedFilesBesideSource = mine.generatedFilesBesideSource;
        s.autoSeparateStems = mine.autoSeparateStems;
        s.accelMode = mine.accelMode;
        s.monitoring = mine.monitoring;                 // NEW-10
        s.provenanceCertPath = mine.provenanceCertPath; // CE-DEL-2
        s.provenanceKeyPath = mine.provenanceKeyPath;
    });
    applyGeneratedFilesSettings(saved); // AUD-UI-001: takes effect for the next render
    // Keep the screen's copy in step with disk (fields it does not own included).
    settings_.dismissedUpdateVersion = saved.dismissedUpdateVersion;
    settings_.lastScheduledBackupIso = saved.lastScheduledBackupIso;
    settings_.releasesUrl = saved.releasesUrl;
}

#if JUCE_WINDOWS
void SettingsScreen::applyRenderingEnginePreference()
{
    // Index 0 = GDIRenderContext, 1 = D2DRenderContext (juce_Windowing_windows.cpp's
    // contextDescriptors list) - JUCE 8 already defaults every peer to index 1
    // unless running under Wine, so this only needs to act when the user opts
    // OUT to the software fallback (or back in after doing so).
    if (auto* top = getTopLevelComponent())
        if (auto* peer = top->getPeer()) peer->setCurrentRenderingEngine(settings_.useGpuRendering ? 1 : 0);
}
#endif

void SettingsScreen::syncEnabledState()
{
    const bool on = master_.getToggleState();
    for (auto* t : {&acoustid_, &llm_, &downloads_, &hub_, &updateCheck_, &lanListening_, &audioSecondListener_,
                    &referenceIndex_})
        t->setEnabled(on);
    checkUpdatesNowButton_.setEnabled(on && updateCheck_.getToggleState());
    keyField_.setEnabled(on && acoustid_.getToggleState());
    llmKeyField_.setEnabled(on && llm_.getToggleState() && shownKeyProvider_ != "local");
}

void SettingsScreen::refreshWatermarkStatus()
{
    if (watermarkRequestInFlight_) return;
    watermarkRequestInFlight_ = true;
    juce::Component::SafePointer<SettingsScreen> self(this);
    controller_.runInBackground([self, baseUrl = baseUrl_] {
        ipc::HttpServiceBridge bridge(baseUrl);
        auto res = bridge.getWatermarkModelStatus();
        juce::MessageManager::callAsync([self, res] {
            if (self == nullptr) return;
            self->watermarkRequestInFlight_ = false;
            if (res.is_ok()) {
                self->applyWatermarkStatus(res.value());
            } else {
                self->stopTimer();
                self->watermarkButton_.setEnabled(false);
                self->watermarkStatus_.setText(TRANS("Watermark models: ") + serviceErrorLine(res.error()),
                                               juce::dontSendNotification);
            }
        });
    });
}

void SettingsScreen::applyWatermarkStatus(const ipc::HttpServiceBridge::WatermarkModelStatus& s)
{
    const bool packages = s.audioseal_available && s.wavmark_available;
    const bool bothCached = s.audioseal_cached && s.wavmark_cached;

    if (s.status == "downloading") {
        startTimer(1500); // poll until the background job finishes
        watermarkButton_.setEnabled(false);
        watermarkButton_.setButtonText(TRANS("Downloading..."));
        juce::String t =
            "Downloading watermark models (" + juce::String(s.done) + "/" + juce::String(juce::jmax(1, s.total)) + ")";
        if (s.current_model.isNotEmpty()) t += " - " + s.current_model;
        watermarkStatus_.setText(t + "...", juce::dontSendNotification);
        return;
    }

    stopTimer(); // terminal state (idle/completed/failed)
    watermarkButton_.setButtonText(TRANS("Download watermark models"));

    if (!packages) {
        watermarkButton_.setEnabled(false);
        watermarkStatus_.setText(TRANS("Watermark detection needs the ai_detect extra "
                                       "(pip install -e \".[ai_detect]\" in local-services)."),
                                 juce::dontSendNotification);
        return;
    }
    if (s.status == "failed") {
        watermarkButton_.setEnabled(true);
        watermarkButton_.setButtonText(TRANS("Retry download"));
        watermarkStatus_.setText(TRANS("Download failed:") + " " + s.error_message, juce::dontSendNotification);
        return;
    }
    if (bothCached) {
        watermarkButton_.setEnabled(true);
        watermarkButton_.setButtonText(TRANS("Re-download"));
        watermarkStatus_.setText(TRANS("Watermark models installed - AI-watermark detection "
                                       "auto-enabled, no scan hang."),
                                 juce::dontSendNotification);
        return;
    }
    // Partially or not cached.
    watermarkButton_.setEnabled(true);
    juce::String miss;
    if (!s.audioseal_cached) miss += "AudioSeal";
    if (!s.wavmark_cached) miss += (miss.isEmpty() ? "" : " + ") + juce::String("WavMark");
    watermarkStatus_.setText(
        TRANS("Not downloaded") + " (" + miss + ") - " +
            TRANS("fetches the AudioSeal/WavMark weights so detection runs without hanging a scan."),
        juce::dontSendNotification);
}

void SettingsScreen::startWatermarkPrecache()
{
    watermarkButton_.setEnabled(false);
    watermarkButton_.setButtonText(TRANS("Starting..."));
    watermarkStatus_.setText(TRANS("Starting watermark model download..."), juce::dontSendNotification);
    juce::Component::SafePointer<SettingsScreen> self(this);
    controller_.runInBackground([self, baseUrl = baseUrl_] {
        ipc::HttpServiceBridge bridge(baseUrl);
        const auto started = bridge.startWatermarkModelPrecache();
        juce::MessageManager::callAsync([self, started] {
            if (self == nullptr) return;
            if (started.is_ok()) {
                self->startTimer(1500); // begin polling for progress
                self->refreshWatermarkStatus();
            } else {
                // A 403 here means model downloads are off in Settings, not
                // that the service is down - say which (ServiceErrorHint.h).
                self->watermarkButton_.setEnabled(true);
                self->watermarkButton_.setButtonText(TRANS("Download watermark models"));
                self->watermarkStatus_.setText(TRANS("Could not start download: ") + serviceErrorLine(started.error()),
                                               juce::dontSendNotification);
            }
        });
    });
}

void SettingsScreen::clearAnalysisCache()
{
    clearCacheButton_.setEnabled(false);
    clearCacheButton_.setButtonText(TRANS("Clearing..."));
    juce::Component::SafePointer<SettingsScreen> self(this);
    controller_.runInBackground([self, baseUrl = baseUrl_] {
        const auto removed = ipc::HttpServiceBridge(baseUrl).clearAnalysisCache();
        juce::MessageManager::callAsync([self, removed] {
            if (self == nullptr) return;
            auto& button = self->clearCacheButton_;
            button.setEnabled(true);
            if (removed.is_ok()) {
                button.setButtonText(TRANS("Cache cleared") + " (" + juce::String(removed.value()) + ")");
                button.setTooltip(juce::String(removed.value()) + " " +
                                  TRANS("cached results deleted. Click to clear again."));
                self->refreshServiceDiagnostics(); // the size beside it
            } else {
                button.setButtonText(TRANS("Clear failed - retry"));
                button.setTooltip(serviceErrorLine(removed.error()));
            }
        });
    });
}

void SettingsScreen::forgetGenreExamples()
{
    forgetGenreExamplesButton_.setEnabled(false);
    juce::Component::SafePointer<SettingsScreen> self(this);
    controller_.runInBackground([self, baseUrl = baseUrl_] {
        const auto removed = ipc::HttpServiceBridge(baseUrl).clearGenreExamples();
        juce::MessageManager::callAsync([self, removed] {
            if (self == nullptr) return;
            auto& button = self->forgetGenreExamplesButton_;
            button.setEnabled(true);
            if (removed.is_ok()) {
                button.setButtonText(TRANS("Genre examples forgotten") + " (" + juce::String(removed.value()) + ")");
                self->refreshServiceDiagnostics(); // the counts beside it
            } else {
                button.setButtonText(TRANS("Forget failed - retry"));
                button.setTooltip(serviceErrorLine(removed.error()));
            }
        });
    });
}

void SettingsScreen::loadDisplayPrefs()
{
    const auto prefs = display_prefs::load(configDir_);
    reduceMotionToggle_.setToggleState(ui::motion::reduced(), juce::dontSendNotification);
    if (prefs.theme.has_value() && *prefs.theme != KhensuTheme::currentTheme())
        KhensuTheme::setTheme(*prefs.theme); // the listener re-syncs the combo
    themeCombo_.setSelectedId(static_cast<int>(KhensuTheme::currentTheme()) + 1, juce::dontSendNotification);
}

void SettingsScreen::saveDisplayPrefs() const
{
    display_prefs::Prefs prefs;
    prefs.theme = KhensuTheme::currentTheme();
    display_prefs::save(configDir_, prefs);
}

void SettingsScreen::themeChanged()
{
    // Whatever changed the theme (this combo, Ctrl+K's cycle), it is the user's choice: keep it.
    themeCombo_.setSelectedId(static_cast<int>(KhensuTheme::currentTheme()) + 1, juce::dontSendNotification);
    saveDisplayPrefs();
}

void SettingsScreen::visibilityChanged()
{
    if (isShowing()) refreshServiceDiagnostics(); // AUTO-4: current numbers each time it opens
}

void SettingsScreen::refreshServiceDiagnostics()
{
    if (serviceDiagInFlight_) return;
    serviceDiagInFlight_ = true;
    serviceDiagRefreshButton_.setEnabled(false);
    juce::Component::SafePointer<SettingsScreen> self(this);
    controller_.runInBackground([self, baseUrl = baseUrl_] {
        ipc::HttpServiceBridge bridge(baseUrl);
        auto memory = bridge.diagnosticsMemory();
        auto queues = bridge.diagnosticsQueues();
        auto security = bridge.diagnosticsSecurityEvents();
        auto cache = bridge.analysisCacheStats();
        auto registry = bridge.modelRegistry();
        auto genres = bridge.genreExamplesSummary();
        juce::MessageManager::callAsync([self, memory, queues, security, cache, registry, genres] {
            if (self == nullptr) return;
            namespace sd = service_diagnostics;
            self->serviceDiagInFlight_ = false;
            self->serviceDiagRefreshButton_.setEnabled(true);
            const auto unreachable = [](const ipc::BridgeError& e) { return serviceErrorLine(e); };

            self->cacheStatusLabel_.setText(cache.is_ok() ? sd::cacheLine(cache.value())
                                                          : TRANS("Analysis cache:") + " " + unreachable(cache.error()),
                                            juce::dontSendNotification);
            self->registryStatusLabel_.setText(registry.is_ok()
                                                   ? sd::registryLine(registry.value())
                                                   : TRANS("Model registry:") + " " + unreachable(registry.error()),
                                               juce::dontSendNotification);
            self->registryStatusLabel_.setTooltip(registry.is_ok() ? sd::registryTooltip(registry.value())
                                                                   : juce::String());
            self->genreExamplesLabel_.setText(genres.is_ok()
                                                  ? sd::genreExamplesLine(genres.value())
                                                  : TRANS("Genre examples:") + " " + unreachable(genres.error()),
                                              juce::dontSendNotification);

            juce::StringArray lines;
            if (memory.is_ok())
                lines.addArray(sd::memoryLines(memory.value()));
            else
                lines.add(TRANS("Memory:") + " " + unreachable(memory.error()));
            if (queues.is_ok())
                lines.addArray(sd::queueLines(queues.value()));
            else
                lines.add(TRANS("Job queues:") + " " + unreachable(queues.error()));
            if (security.is_ok())
                lines.addArray(sd::securityLines(security.value()));
            else
                lines.add(TRANS("Security events:") + " " + unreachable(security.error()));
            lines.add(TRANS("Checked at") + " " + juce::Time::getCurrentTime().formatted("%H:%M:%S"));
            self->serviceDiagText_.setText(lines.joinIntoString("\n"), false);
        });
    });
}

void SettingsScreen::timerCallback() { refreshWatermarkStatus(); }

void SettingsScreen::paint(juce::Graphics& g)
{
    g.fillAll(KhensuTheme::bgBase);
    auto b = getLocalBounds().reduced(24);
    screen_header::paint(g, b.removeFromTop(36), screen_header::title(ScreenType::Settings),
                         screen_header::purpose(ScreenType::Settings)); // UX-3
    b.removeFromTop(20); // the controls below were laid out under a second line
}

void SettingsScreen::setupProvenanceControls()
{
    provenanceSectionLabel_.setFont(KhensuTheme::uiFont(type::body, juce::Font::bold));
    for (auto* l : {&provenanceCertLabel_, &provenanceKeyLabel_, &provenanceNote_})
        l->setFont(KhensuTheme::labelFont(type::caption));
    // Two short sentences in a box three lines high: the one long line was
    // cut mid-word at every scale (AUD-UI-003).
    provenanceNote_.setText(TRANS("Signs delivered files with C2PA content credentials. The key stays on this "
                                  "machine. A self-signed certificate works but shows as untrusted."),
                            juce::dontSendNotification);
    provenanceNote_.setMinimumHorizontalScale(1.0f);
    provenanceNote_.setJustificationType(juce::Justification::topLeft);
    provenanceCertField_.setTitle(TRANS("Signing certificate chain"));
    provenanceCertField_.setTooltip(TRANS("PEM file with the signing certificate followed by its issuing chain."));
    provenanceKeyField_.setTitle(TRANS("Signing private key"));
    provenanceKeyField_.setTooltip(TRANS("PEM file with the private key that matches the certificate."));
    for (auto* f : {&provenanceCertField_, &provenanceKeyField_}) {
        f->onFocusLost = [this] { writeToDisk(); };
        f->onReturnKey = [this] { writeToDisk(); };
    }
    provenanceCertBrowse_.setTooltip(TRANS("Choose the certificate chain file."));
    provenanceKeyBrowse_.setTooltip(TRANS("Choose the private key file."));
    provenanceCertBrowse_.onClick = [this] { browseProvenanceFile(false); };
    provenanceKeyBrowse_.onClick = [this] { browseProvenanceFile(true); };
    for (auto* c : std::initializer_list<juce::Component*>{
             &provenanceSectionLabel_, &provenanceCertLabel_, &provenanceCertField_, &provenanceCertBrowse_,
             &provenanceKeyLabel_, &provenanceKeyField_, &provenanceKeyBrowse_, &provenanceNote_})
        content_.addAndMakeVisible(c);
}

void SettingsScreen::browseProvenanceFile(bool key)
{
    provenanceChooser_ = std::make_unique<juce::FileChooser>(
        key ? TRANS("Select the private key (PEM)") : TRANS("Select the certificate chain (PEM)"),
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.pem;*.crt;*.cer;*.key");
    juce::Component::SafePointer<SettingsScreen> self(this);
    provenanceChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                    [self, key](const juce::FileChooser& fc) {
                                        if (self == nullptr) return;
                                        const auto file = fc.getResult();
                                        if (!file.existsAsFile()) return;
                                        (key ? self->provenanceKeyField_ : self->provenanceCertField_)
                                            .setText(file.getFullPathName(), juce::dontSendNotification);
                                        self->writeToDisk();
                                    });
}

void SettingsScreen::setupSection(Section& sec, const juce::String& title, const juce::String& description)
{
    sec.title.setText(title, juce::dontSendNotification);
    sec.title.setFont(KhensuTheme::uiFont(type::subtitle, juce::Font::bold));
    sec.description.setText(description, juce::dontSendNotification);
    sec.description.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(sec.title);
    content_.addAndMakeVisible(sec.description);
}

namespace {
// Title 22, two fields of 50, the three-line note 48. The block used to be
// 140 high, which left the note 18 px: one line, cut mid-word (AUD-UI-003).
constexpr int kProvenanceHeight = 22 + 2 * 50 + 48 + 2;
} // namespace

void SettingsScreen::layoutProvenance(juce::Rectangle<int> a)
{
    provenanceSectionLabel_.setBounds(a.removeFromTop(22));
    auto field = [&a](juce::Label& label, juce::TextEditor& editor, juce::TextButton& browse) {
        label.setBounds(a.removeFromTop(16));
        a.removeFromTop(2);
        auto r = a.removeFromTop(26);
        browse.setBounds(r.removeFromRight(80));
        r.removeFromRight(6);
        editor.setBounds(r);
        a.removeFromTop(6);
    };
    field(provenanceCertLabel_, provenanceCertField_, provenanceCertBrowse_);
    field(provenanceKeyLabel_, provenanceKeyField_, provenanceKeyBrowse_);
    provenanceNote_.setBounds(a.removeFromTop(48));
}

void SettingsScreen::resized()
{
    // The header is painted in the top 88 px; the rows scroll below it (UI-SET-1).
    auto area = getLocalBounds().withTrimmedTop(88);
    viewport_.setBounds(area);
    const int width = juce::jmax(0, area.getWidth() - viewport_.getScrollBarThickness());
    content_.setSize(width, juce::jmax(area.getHeight(), layoutContent(width)));
}

int SettingsScreen::layoutContent(int width)
{
    // Laid out as before the viewport (24 px margins, unbounded height); the
    // content is then as tall as its lowest row.
    auto b = juce::Rectangle<int>(24, 0, juce::jmax(0, width - 48), 100000);
    // CE-DEL-2: content credentials in a right-hand column when the screen is
    // wide enough (the left column's rows are at most ~660 px wide); otherwise
    // they take the last rows below.
    const bool provenanceRight = b.getWidth() >= 1100;
    if (provenanceRight) layoutProvenance(b.withTrimmedLeft(b.getWidth() - 400).withHeight(kProvenanceHeight));
    // CE-AG-2: local LLM detection in the right column under it when wide,
    // otherwise inline after the cloud-consent row.
    if (provenanceRight && llmProviderPanel_ != nullptr)
        llmProviderPanel_->setBounds(b.withTrimmedLeft(b.getWidth() - 400)
                                         .withTrimmedTop(kProvenanceHeight + 16)
                                         .withHeight(LlmProviderPanel::kPreferredHeight));
    // F9: corrupt-settings warning banner (only reserves space when shown).
    if (settingsFallbackNote_.isVisible()) {
        settingsFallbackNote_.setBounds(b.removeFromTop(18));
        b.removeFromTop(6);
    }
    auto row = [&](juce::Component& c, int h = 26) {
        c.setBounds(b.removeFromTop(h));
        b.removeFromTop(6);
    };
    // UX-15: a section title and its one-line description, at the left margin
    // even where the rows under it are indented.
    const int left = b.getX();
    bool firstSection = true;
    auto section = [&](Section& sec) {
        if (!firstSection) b.removeFromTop(22);
        firstSection = false;
        const int w = b.getRight() - left;
        sec.title.setBounds(juce::Rectangle<int>(left, b.getY(), w, 24));
        b.removeFromTop(24);
        sec.description.setBounds(juce::Rectangle<int>(left, b.getY(), w, 16));
        b.removeFromTop(16 + 10);
    };

    section(displaySection_); // BUG-6
    {
        auto themeRow = b.removeFromTop(26);
        themeLabel_.setBounds(themeRow.removeFromLeft(60));
        themeCombo_.setBounds(themeRow.removeFromLeft(200));
        b.removeFromTop(6);
    }
    row(reduceMotionToggle_);
    row(ambientBackdropToggle_);
    displayNote_.setBounds(b.removeFromTop(16));
    b.removeFromTop(4);

    section(privacySection_);
    row(master_);
    b.removeFromTop(6);
    auto indent = b;
    indent.removeFromLeft(20);
    b = indent;
    row(acoustid_);
    keyLabel_.setBounds(b.removeFromTop(16));
    b.removeFromTop(2);
    keyField_.setBounds(b.removeFromTop(26).removeFromLeft(320));
    b.removeFromTop(10);
    row(llm_);
    row(downloads_);
    row(hub_);
    {
        // The toggle, with "Check now" after its text.
        auto updateRow = b.removeFromTop(26);
        b.removeFromTop(6);
        updateCheck_.setBounds(updateRow.removeFromLeft(juce::jmin(updateRow.getWidth() - 110, 600)));
        updateRow.removeFromLeft(8);
        checkUpdatesNowButton_.setBounds(
            updateRow.removeFromLeft(100).withSizeKeepingCentre(100, KhensuTheme::buttonHSmall));
    }
    row(lanListening_);
    row(audioSecondListener_);
    row(referenceIndex_);

    section(aiSection_);
    autopilotLabel_.setBounds(b.removeFromTop(18));
    b.removeFromTop(2);
    autopilotCombo_.setBounds(b.removeFromTop(26).removeFromLeft(360));
    b.removeFromTop(8);
    providerLabel_.setBounds(b.removeFromTop(18));
    b.removeFromTop(2);
    auto llmRow = b.removeFromTop(26);
    providerCombo_.setBounds(llmRow.removeFromLeft(140));
    llmRow.removeFromLeft(8);
    modelField_.setBounds(llmRow.removeFromLeft(240));
    b.removeFromTop(8);
    // F1: per-provider key field (only reserves space for a non-local provider).
    if (llmKeyField_.isVisible()) {
        llmKeyLabel_.setBounds(b.removeFromTop(16));
        b.removeFromTop(2);
        llmKeyField_.setBounds(b.removeFromTop(26).removeFromLeft(320));
        b.removeFromTop(2);
        llmKeyNote_.setBounds(b.removeFromTop(16));
        b.removeFromTop(8);
    }
    row(shareContextToggle_);
    auto consentRow = b.removeFromTop(22);
    consentStatusLabel_.setBounds(consentRow.removeFromLeft(300));
    consentRow.removeFromLeft(8);
    revokeConsentButton_.setBounds(consentRow.removeFromLeft(110).reduced(0, 1));
    b.removeFromTop(8);
    if (!provenanceRight && llmProviderPanel_ != nullptr) {
        llmProviderPanel_->setBounds(b.removeFromTop(LlmProviderPanel::kPreferredHeight).removeFromLeft(640));
        b.removeFromTop(8);
    }

    section(modelsSection_);
    auto modelRow = b.removeFromTop(22);
    modelDetailsButton_.setBounds(modelRow.removeFromLeft(120).reduced(0, 1));
    modelRow.removeFromLeft(8);
    modelRegistryLabel_.setBounds(modelRow);
    b.removeFromTop(8);
    auto wmRow = b.removeFromTop(26);
    watermarkButton_.setBounds(wmRow.removeFromLeft(200).reduced(0, 1));
    b.removeFromTop(2);
    watermarkStatus_.setBounds(b.removeFromTop(28));
    b.removeFromTop(10);
    if (componentsPanel_ != nullptr) { // FEAT-10, above the engine restart it needs
        componentsPanel_->setBounds(b.removeFromTop(componentsPanel_->preferredHeight()).removeFromLeft(720));
        b.removeFromTop(8);
    }
    auto noteRow = b.removeFromTop(24);
    restartButton_.setBounds(noteRow.removeFromLeft(130).reduced(0, 1));
    noteRow.removeFromLeft(8);
    restartNote_.setBounds(noteRow);

    section(audioSection_);
    monitoringSectionLabel_.setBounds(b.removeFromTop(22));
    monitoringCombo_.setBounds(b.removeFromTop(26).removeFromLeft(320));
    b.removeFromTop(4);
    monitoringNote_.setBounds(b.removeFromTop(16));
    if (calibrationPanel_ != nullptr) {
        b.removeFromTop(6);
        calibrationPanel_->setBounds(b.removeFromTop(180).withWidth(juce::jmin(560, b.getWidth())));
    }
    b.removeFromTop(14);
    midiSectionLabel_.setBounds(b.removeFromTop(22));
    midiBackendLabel_.setBounds(b.removeFromTop(18));
    b.removeFromTop(4);
    auto midiRow = b.removeFromTop(28);
    midiInputCombo_.setBounds(midiRow.removeFromLeft(360));
    midiRow.removeFromLeft(8);
    midiConnectButton_.setBounds(midiRow.removeFromLeft(110));
    midiRow.removeFromLeft(8);
    macroMappingButton_.setBounds(midiRow.removeFromLeft(170));
    b.removeFromTop(4);
    midiEventLabel_.setBounds(b.removeFromTop(22));
    b.removeFromTop(4);
    midiCiToggle_.setBounds(b.removeFromTop(24).removeFromLeft(juce::jmin(520, b.getWidth())));

    section(dataSection_);
    backupSectionLabel_.setBounds(b.removeFromTop(22));
    row(scheduledBackupToggle_);
    {
        auto backupRow = b.removeFromTop(26);
        backupNowButton_.setBounds(backupRow.removeFromLeft(140));
        backupRow.removeFromLeft(8);
        restoreButton_.setBounds(backupRow.removeFromLeft(110));
        b.removeFromTop(4);
    }
    backupNote_.setBounds(b.removeFromTop(16));
    b.removeFromTop(6);
    {
        auto filesRow = b.removeFromTop(26); // AUD-UI-001
        filesLabel_.setBounds(filesRow.removeFromLeft(270));
        filesWhereCombo_.setBounds(filesRow.removeFromLeft(230));
        filesRow.removeFromLeft(8);
        filesChooseButton_.setBounds(filesRow.removeFromLeft(130));
        filesRow.removeFromLeft(8);
        filesShowButton_.setBounds(filesRow.removeFromLeft(110));
        filesPathLabel_.setBounds(b.removeFromTop(16));
        b.removeFromTop(6);
        auto stemsRow = b.removeFromTop(26);
        stemsPolicyLabel_.setBounds(stemsRow.removeFromLeft(270));
        stemsPolicyCombo_.setBounds(stemsRow.removeFromLeft(280));
        b.removeFromTop(6);
    }
    auto outboxRow = b.removeFromTop(24);
    outboxStatusLabel_.setBounds(outboxRow.removeFromLeft(260));
    outboxRow.removeFromLeft(8);
    outboxDetailsButton_.setBounds(outboxRow.removeFromLeft(80));
    outboxRow.removeFromLeft(8);
    outboxRetryButton_.setBounds(outboxRow.removeFromLeft(90));
    b.removeFromTop(6);
    auto diagRow = b.removeFromTop(24);
    perfTracesToggle_.setBounds(diagRow.removeFromLeft(240));
    diagRow.removeFromLeft(8);
    diagnosticsBundleButton_.setBounds(diagRow.removeFromLeft(220));
    b.removeFromTop(6);
    // AUTO-4: the cache's size and the model registry beside Clear cache...
    {
        auto cacheRow = b.removeFromTop(24);
        clearCacheButton_.setBounds(cacheRow.removeFromLeft(220));
        cacheRow.removeFromLeft(10);
        cacheStatusLabel_.setBounds(cacheRow);
        auto registryRow = b.removeFromTop(18);
        registryRow.removeFromLeft(230);
        registryStatusLabel_.setBounds(registryRow);
        b.removeFromTop(6);
    }
    // ...and the genre examples beside Forget.
    {
        auto forgetRow = b.removeFromTop(24);
        forgetGenreExamplesButton_.setBounds(forgetRow.removeFromLeft(220));
        forgetRow.removeFromLeft(10);
        genreExamplesLabel_.setBounds(forgetRow);
        b.removeFromTop(10);
    }
    {
        auto titleRow = b.removeFromTop(24);
        serviceDiagTitle_.setBounds(titleRow.removeFromLeft(180));
        titleRow.removeFromLeft(8);
        serviceDiagRefreshButton_.setBounds(
            titleRow.removeFromLeft(90).withSizeKeepingCentre(90, KhensuTheme::buttonHSmall));
        b.removeFromTop(4);
        serviceDiagText_.setBounds(b.removeFromTop(150).withWidth(juce::jmin(900, b.getWidth())));
    }

    section(advancedSection_);
#if JUCE_WINDOWS
    renderingSectionLabel_.setBounds(b.removeFromTop(22));
    row(gpuRenderingToggle_);
    renderingNote_.setBounds(b.removeFromTop(16));
    b.removeFromTop(14);
#endif
    accelSectionLabel_.setBounds(b.removeFromTop(22));
    accelCombo_.setBounds(b.removeFromTop(26).removeFromLeft(240));
    b.removeFromTop(4);
    accelStatus_.setBounds(b.removeFromTop(16));
    if (!provenanceRight) { // CE-DEL-2 on a narrow screen
        b.removeFromTop(14);
        layoutProvenance(b.removeFromTop(juce::jlimit(0, juce::jmax(0, b.getHeight()), kProvenanceHeight))
                             .withWidth(juce::jmin(560, b.getWidth())));
    }
    int bottom = 0;
    for (auto* child : content_.getChildren())
        if (child->isVisible()) bottom = juce::jmax(bottom, child->getBottom());
    return bottom + 24;
}

void SettingsScreen::exportDiagnosticsBundle()
{
    const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S");
    diagnosticsChooser_ =
        std::make_unique<juce::FileChooser>(TRANS("Save diagnostics bundle"),
                                            juce::File::getSpecialLocation(juce::File::userDesktopDirectory)
                                                .getChildFile("khensu-diagnostics-" + stamp + ".zip"),
                                            "*.zip");
    juce::Component::SafePointer<SettingsScreen> self(this);
    diagnosticsChooser_->launchAsync(
        juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
            juce::FileBrowserComponent::warnAboutOverwriting,
        [self](const juce::FileChooser& chooser) {
            if (self == nullptr) return;
            auto target = chooser.getResult();
            if (target == juce::File()) return;
            if (!target.hasFileExtension(".zip")) target = target.withFileExtension(".zip");

            const auto configDir = self->configDir_;
            diagnostics::BundleInputs in;
            in.configDir = configDir;
            in.crashesDir = crash::defaultCrashesDir();
            in.tracesDir = crash::defaultCrashesDir().getSiblingFile("traces");
            in.logsDir = configDir.getChildFile("logs");
            in.redactedSettings = OnlineSettings::load(configDir).redactedJson();
            in.versionsText =
                diagnostics::describeVersions(KHENSU_VERSION_STRING, PythonServiceManager::kExpectedServiceVersion);
            self->diagnosticsBundleButton_.setEnabled(false);
            self->controller_.runInBackground([self, in, target, baseUrl = self->baseUrl_]() mutable {
                in.serviceSnapshots = ipc::HttpServiceBridge(baseUrl).diagnosticsSnapshots(); // REF-9
                const auto result = diagnostics::writeBundle(in, target);
                juce::MessageManager::callAsync([self, result] {
                    if (self == nullptr) return;
                    self->diagnosticsBundleButton_.setEnabled(true);
                    if (!result.ok) {
                        self->controller_.shell().showServiceError( // UX-10
                            TRANS("The diagnostics bundle could not be written:") + " " + result.error);
                        return;
                    }
                    result.file.revealToUser();
                });
            });
        });
}

} // namespace khensu
