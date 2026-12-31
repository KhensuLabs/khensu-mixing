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

// Every cached palette colour on this screen, in one place. Called from the
// constructor AND on every theme change - this is the screen that hosts the
// theme toggle, so a stale palette here is the first thing a user would see
// (kimi audit P1 #19 / UI-01).
void SettingsScreen::applyThemeColours()
{
    for (auto* t : {&master_, &acoustid_, &llm_, &downloads_, &hub_, &updateCheck_, &lanListening_,
                    &audioSecondListener_, &referenceIndex_})
        t->setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);

    keyLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    keyField_.setColour(juce::TextEditor::textColourId, KhensuTheme::textPrimary);
    keyField_.setTextToShowWhenEmpty(TRANS("get one free at acoustid.org/api-key"), KhensuTheme::textTertiary);
    restartNote_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    restartButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::accentTeal.withAlpha(0.15f));
    restartButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    providerLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    modelField_.setTextToShowWhenEmpty(TRANS("provider model (optional)"), KhensuTheme::textTertiary);
    llmKeyLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    llmKeyField_.setColour(juce::TextEditor::textColourId, KhensuTheme::textPrimary);
    llmKeyField_.setTextToShowWhenEmpty(TRANS("paste API key"), KhensuTheme::textTertiary);
    llmKeyNote_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    settingsFallbackNote_.setColour(juce::Label::textColourId, KhensuTheme::accentAmber);
    modelRegistryLabel_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    modelDetailsButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::bgOverlay);
    modelDetailsButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    watermarkButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::accentTeal.withAlpha(0.15f));
    watermarkButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    clearCacheButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::bgOverlay);
    clearCacheButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    forgetGenreExamplesButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::bgOverlay);
    forgetGenreExamplesButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    watermarkStatus_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    midiSectionLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    midiBackendLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    midiConnectButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::accentTeal.withAlpha(0.15f));
    midiConnectButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    macroMappingButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::accentTeal.withAlpha(0.15f));
    macroMappingButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    midiEventLabel_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
#if JUCE_WINDOWS
    renderingSectionLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    renderingNote_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
#endif
    backupSectionLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    // CE-DEL-2 content credentials.
    provenanceSectionLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    for (auto* l : {&provenanceCertLabel_, &provenanceKeyLabel_})
        l->setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    provenanceNote_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    for (auto* f : {&provenanceCertField_, &provenanceKeyField_}) {
        f->setColour(juce::TextEditor::textColourId, KhensuTheme::textPrimary);
        f->setTextToShowWhenEmpty(TRANS("not set - files get an unsigned sidecar only"), KhensuTheme::textTertiary);
    }
    for (auto* btn : {&provenanceCertBrowse_, &provenanceKeyBrowse_}) {
        btn->setColour(juce::TextButton::buttonColourId, KhensuTheme::bgOverlay);
        btn->setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    }
    scheduledBackupToggle_.setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);
    perfTracesToggle_.setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);
    backupNote_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    outboxStatusLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    for (auto* btn : {&outboxDetailsButton_, &outboxRetryButton_, &revokeConsentButton_, &diagnosticsBundleButton_}) {
        btn->setColour(juce::TextButton::buttonColourId, KhensuTheme::bgOverlay);
        btn->setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    }
    shareContextToggle_.setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);
    consentStatusLabel_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    accelSectionLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    monitoringSectionLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    for (auto* sec : {&displaySection_, &privacySection_, &aiSection_, &modelsSection_, &audioSection_, &dataSection_,
                      &advancedSection_}) {
        sec->title.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
        sec->description.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    }
    monitoringNote_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    accelStatus_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    // BUG-6 / AUTO-4.
    themeLabel_.setColour(juce::Label::textColourId, KhensuTheme::textSecondary);
    reduceMotionToggle_.setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);
    ambientBackdropToggle_.setColour(juce::ToggleButton::textColourId, KhensuTheme::textPrimary);
    displayNote_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    for (auto* l : {&cacheStatusLabel_, &registryStatusLabel_, &genreExamplesLabel_})
        l->setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
    serviceDiagTitle_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    serviceDiagRefreshButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::bgOverlay);
    serviceDiagRefreshButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    serviceDiagText_.setColour(juce::TextEditor::textColourId, KhensuTheme::textSecondary);
    serviceDiagText_.setColour(juce::TextEditor::backgroundColourId, KhensuTheme::bgSurface);
    serviceDiagText_.setColour(juce::TextEditor::outlineColourId, KhensuTheme::borderSubtle);
    serviceDiagText_.applyColourToAllText(KhensuTheme::textSecondary);
}

void SettingsScreen::refreshAccelStatus()
{
    accelStatus_.setText(TRANS("Checking compute devices..."), juce::dontSendNotification);
    juce::Component::SafePointer<SettingsScreen> self(this);
    controller_.runInBackground([self, baseUrl = baseUrl_]() {
        const auto res = ipc::HttpServiceBridge(baseUrl).accelDiagnostics();
        juce::MessageManager::callAsync([self, res]() {
            if (self == nullptr) return;
            namespace F = api::fields;
            if (res.is_err()) {
                self->accelStatus_.setText(TRANS("Compute devices unavailable: service not reachable."),
                                           juce::dontSendNotification);
                return;
            }
            const auto& v = res.value();
            const auto ort = v[F::AccelResponse::onnxruntime];
            const auto torch = v[F::AccelResponse::torch];
            juce::String onnx = TRANS("not installed");
            if (static_cast<bool>(ort[F::OnnxAccelInfo::installed])) {
                juce::StringArray chosen;
                if (auto* arr = ort[F::OnnxAccelInfo::chosen_providers].getArray())
                    for (const auto& p : *arr) chosen.add(p.toString().replace("ExecutionProvider", ""));
                onnx = chosen.joinIntoString(" + ");
            }
            juce::String device = static_cast<bool>(torch[F::TorchAccelInfo::installed])
                                      ? torch[F::TorchAccelInfo::chosen_device].toString()
                                      : TRANS("not installed");
            const auto deviceName = torch[F::TorchAccelInfo::device_name].toString();
            if (deviceName.isNotEmpty()) device << " (" << deviceName << ")";
            juce::String text = TRANS("ONNX:") + " " + onnx + "   " + TRANS("Torch:") + " " + device;
            if (auto* notes = v[F::AccelResponse::notes].getArray(); notes != nullptr && !notes->isEmpty())
                text << "  -  " << notes->getFirst().toString();
            self->accelStatus_.setText(text, juce::dontSendNotification);
            self->accelStatus_.setTooltip(text);
        });
    });
}

void SettingsScreen::refreshConsentStatus()
{
    const auto consented = controller_.cloudChat().cloudChatConsentedProvider();
    consentStatusLabel_.setText(consented.isEmpty()
                                    ? TRANS("Cloud-chat consent: not granted (asked on first cloud message)")
                                    : TRANS("Cloud-chat consent: granted for") + " " + providerDisplayName(consented),
                                juce::dontSendNotification);
    revokeConsentButton_.setEnabled(consented.isNotEmpty());
}

void SettingsScreen::refreshOutboxStatus()
{
    juce::Component::SafePointer<SettingsScreen> self(this);
    controller_.runInBackground([self]() {
        if (self == nullptr) return;
        const int n = self->controller_.sessions().sessionManagerPtr()->undeliveredOutboxCount();
        juce::MessageManager::callAsync([self, n]() {
            if (self == nullptr) return;
            self->outboxStatusLabel_.setText(
                n == 0 ? juce::String("Event sync: all events delivered")
                       : juce::String("Event sync: ") + juce::String(n) + " undelivered",
                juce::dontSendNotification);
        });
    });
}

SettingsScreen::SettingsScreen(IAppController& c, std::string baseUrl, juce::File configDir)
    : controller_(c), baseUrl_(std::move(baseUrl)),
      configDir_(configDir == juce::File() ? juce::File(juce::String(AppPaths::dataDirectory())) : std::move(configDir))
{
    applyThemeColours();
    viewport_.setViewedComponent(&content_, false);
    viewport_.setScrollBarsShown(true, false);
    viewport_.setTitle(TRANS("Settings"));
    addAndMakeVisible(viewport_);
    setupSection(displaySection_, TRANS("Display"), TRANS("How Khensu looks: the theme, and how much it moves."));
    setupSection(privacySection_, TRANS("Privacy & online"),
                 TRANS("What may leave this computer. Audio processing always stays local."));
    setupSection(aiSection_, TRANS("AI providers"), TRANS("Which model the copilot uses, its key, and what it may see."));
    setupSection(modelsSection_, TRANS("Models & components"),
                 TRANS("The optional models installed, and the analysis engine."));
    setupSection(audioSection_, TRANS("Audio & MIDI"),
                 TRANS("What you listen on, monitor calibration and MIDI / OSC control."));
    setupSection(dataSection_, TRANS("Data"),
                 TRANS("Backups, the feedback outbox, caches, what the engine holds, and diagnostics."));
    setupSection(advancedSection_, TRANS("Advanced"), TRANS("Rendering engine and where ML models run."));
    // BUG-6: Display. The ids follow KhensuTheme::Theme (Dark, HighContrast, Light) + 1.
    themeLabel_.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(themeLabel_);
    themeCombo_.addItem(TRANS("Dark"), 1);
    themeCombo_.addItem(TRANS("High contrast"), 2);
    themeCombo_.addItem(TRANS("Light"), 3);
    themeCombo_.setTitle(TRANS("Theme"));
    themeCombo_.setTooltip(TRANS("Applies at once and is kept for the next launch. Ctrl+K's Cycle theme changes it too."));
    themeCombo_.onChange = [this] {
        const int id = themeCombo_.getSelectedId();
        if (id < 1 || id > 3) return;
        const auto theme = static_cast<KhensuTheme::Theme>(id - 1);
        if (theme != KhensuTheme::currentTheme()) KhensuTheme::setTheme(theme); // themeChanged() saves it
    };
    content_.addAndMakeVisible(themeCombo_);
    reduceMotionToggle_.setTooltip(TRANS("Nothing moves on its own: transitions, morphs and sliding notices jump "
                                         "to their end. Until you choose, it follows Windows' Show animations."));
    reduceMotionToggle_.onClick = [this] {
        ui::motion::setReduced(reduceMotionToggle_.getToggleState()); // saved by ReducedMotion
    };
    content_.addAndMakeVisible(reduceMotionToggle_);
    ambientBackdropToggle_.setTooltip(TRANS("Slowly drifting dark liquid smoke behind glass panels. Pauses "
                                            "automatically when Reduce motion is on or the window is inactive."));
    ambientBackdropToggle_.onClick = [this] {
        settings_.ambientBackdrop = ambientBackdropToggle_.getToggleState();
        LiquidSmokeBackdrop::setAmbientMotionEnabled(settings_.ambientBackdrop);
        writeToDisk();
    };
    content_.addAndMakeVisible(ambientBackdropToggle_);
    displayNote_.setFont(KhensuTheme::labelFont(type::caption));
    displayNote_.setText(TRANS("High contrast uses a black background and brighter accents."),
                         juce::dontSendNotification);
    content_.addAndMakeVisible(displayNote_);

    for (auto* t : {&master_, &acoustid_, &llm_, &downloads_, &hub_, &updateCheck_, &lanListening_,
                    &audioSecondListener_, &referenceIndex_}) {
        t->onClick = [this] {
            writeToDisk();
            syncEnabledState();
        };
        content_.addAndMakeVisible(t);
    }
    keyLabel_.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(keyLabel_);
    keyField_.onFocusLost = [this] { writeToDisk(); };
    keyField_.onReturnKey = [this] { writeToDisk(); };
    content_.addAndMakeVisible(keyField_);
    restartNote_.setFont(KhensuTheme::labelFont(type::caption));
    restartNote_.setText(TRANS("Model-download changes take effect after a restart."), juce::dontSendNotification);
    content_.addAndMakeVisible(restartNote_);

    restartButton_.onClick = [this] { controller_.lifecycle().restartPythonService(); };
    content_.addAndMakeVisible(restartButton_);
    content_.addAndMakeVisible(providerLabel_);
    // DAW Phase 4: Autopilot level selector (1..4).
    autopilotLabel_.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(autopilotLabel_);
    autopilotCombo_.addItem(TRANS("1 - Suggest (findings & proposals only)"), 1);
    autopilotCombo_.addItem(TRANS("2 - Auto-render in Khensu (guardrail-checked)"), 2);
    autopilotCombo_.addItem(TRANS("3 - Write to DAW (confirm plan per run)"), 3);
    autopilotCombo_.addItem(TRANS("4 - Full DAW clean-up (dry-run & confirm)"), 4);
    autopilotCombo_.onChange = [this] {
        settings_.autopilotLevel = juce::jlimit(1, 4, autopilotCombo_.getSelectedId());
        writeToDisk();
    };
    autopilotCombo_.setTooltip(TRANS("The highest level anything may run - Copilot > Autopilot and the khensu-mcp "
                                     "tools. At level 3 or 4 those tools can write to the DAW too. The analysis engine "
                                     "refuses a higher level; it can only be raised here."));
    content_.addAndMakeVisible(autopilotCombo_);
    // "local" = a detected local model only; "auto" = local first, then a
    // cloud key saved here; the named local servers pin one (CE-AG-2).
    providerCombo_.addItemList({"local", "auto", "ollama", "lmstudio", "llamacpp_server", "llamacpp", "anthropic",
                                "gemini", "openai", "deepseek", "moonshot"},
                               1);
    providerCombo_.onChange = [this] {
        stashLlmKeyInto(shownKeyProvider_); // keep the key we were showing
        settings_.llmProvider = providerCombo_.getText();
        showLlmKeyFieldForProvider(settings_.llmProvider);
        writeToDisk();
        syncEnabledState();
        resized(); // key field visibility changed - re-lay-out
    };
    content_.addAndMakeVisible(providerCombo_);
    modelField_.onFocusLost = [this] { writeToDisk(); };
    content_.addAndMakeVisible(modelField_);

    // Per-provider LLM API key (audit F1). Masked; the field follows the
    // selected provider and each provider's key is stored in its own slot.
    llmKeyLabel_.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(llmKeyLabel_);
    llmKeyField_.setPasswordCharacter((juce::juce_wchar)0x2022); // bullet mask
    llmKeyField_.onFocusLost = [this] {
        stashLlmKeyInto(shownKeyProvider_);
        writeToDisk();
    };
    llmKeyField_.onReturnKey = [this] {
        stashLlmKeyInto(shownKeyProvider_);
        writeToDisk();
    };
    content_.addAndMakeVisible(llmKeyField_);
    llmKeyNote_.setFont(KhensuTheme::labelFont(type::caption));
    llmKeyNote_.setText(TRANS("Stored locally in the OS credential store when available; settings.json keeps only "
                        "a reference. Leave blank to use an environment variable instead."),
                        juce::dontSendNotification);
    content_.addAndMakeVisible(llmKeyNote_);

    // Cloud-chat privacy controls (audit DATA-03).
    shareContextToggle_.onClick = [this] {
        settings_.llmShareSessionContext = shareContextToggle_.getToggleState();
        writeToDisk();
    };
    content_.addAndMakeVisible(shareContextToggle_);
    consentStatusLabel_.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(consentStatusLabel_);
    revokeConsentButton_.onClick = [this] {
        controller_.cloudChat().revokeCloudChatConsent();
        refreshConsentStatus();
    };
    content_.addAndMakeVisible(revokeConsentButton_);
    refreshConsentStatus();
    checkUpdatesNowButton_.setTooltip(TRANS("Ask GitHub now whether a newer Khensu Mixing has been released"));
    checkUpdatesNowButton_.onClick = [this] { controller_.shell().checkForAppUpdates(); };
    content_.addAndMakeVisible(checkUpdatesNowButton_);

    settingsFallbackNote_.setFont(KhensuTheme::labelFont(type::caption));
    settingsFallbackNote_.setJustificationType(juce::Justification::centredLeft);
    content_.addAndMakeVisible(settingsFallbackNote_);

    modelRegistryLabel_.setText(TRANS("Offline models: scanning..."), juce::dontSendNotification);
    content_.addAndMakeVisible(modelRegistryLabel_);
    modelDetailsButton_.onClick = [ctl = &controller_] {
        auto* dialog = new ModelDetailsDialog([ctl](std::function<void()> job) { ctl->runInBackground(std::move(job)); });
        juce::DialogWindow::LaunchOptions options;
        options.content.setOwned(dialog);
        options.dialogTitle = "Model Details & Updates";
        options.dialogBackgroundColour = KhensuTheme::bgSurface;
        options.escapeKeyTriggersCloseButton = true;
        options.useNativeTitleBar = true;
        options.resizable = true;
        options.content->setSize(560, 420);
        options.launchAsync();
    };
    content_.addAndMakeVisible(modelDetailsButton_);

    clearCacheButton_.setTooltip(TRANS("Delete every cached analysis result. The next analysis of each "
                                       "track measures it again."));
    clearCacheButton_.onClick = [this] { clearAnalysisCache(); };
    content_.addAndMakeVisible(clearCacheButton_);

    forgetGenreExamplesButton_.setTooltip(TRANS("The genre suggestion learns from the genres you confirm or choose "
                                                "for your tracks. This forgets all of them."));
    forgetGenreExamplesButton_.onClick = [this] { forgetGenreExamples(); };
    content_.addAndMakeVisible(forgetGenreExamplesButton_);

    // AUTO-4: what the service holds, filled by refreshServiceDiagnostics().
    for (auto* l : {&cacheStatusLabel_, &registryStatusLabel_, &genreExamplesLabel_}) {
        l->setFont(KhensuTheme::labelFont(type::caption));
        l->setText(TRANS("Checking..."), juce::dontSendNotification);
        content_.addAndMakeVisible(l);
    }
    serviceDiagTitle_.setFont(KhensuTheme::uiFont(type::body, juce::Font::bold));
    content_.addAndMakeVisible(serviceDiagTitle_);
    serviceDiagRefreshButton_.setTooltip(TRANS("Ask the analysis engine again for its memory, job queues, "
                                               "security events, cache and model registry."));
    serviceDiagRefreshButton_.onClick = [this] { refreshServiceDiagnostics(); };
    content_.addAndMakeVisible(serviceDiagRefreshButton_);
    serviceDiagText_.setMultiLine(true, false);
    serviceDiagText_.setReadOnly(true);
    serviceDiagText_.setScrollbarsShown(true);
    serviceDiagText_.setCaretVisible(false);
    serviceDiagText_.setFont(KhensuTheme::monoFont(type::caption));
    serviceDiagText_.setTitle(TRANS("Service diagnostics"));
    serviceDiagText_.setTooltip(TRANS("The engine's memory, job queues and security events. Nothing is sent anywhere."));
    content_.addAndMakeVisible(serviceDiagText_);

    watermarkButton_.setEnabled(false); // enabled once status resolves
    watermarkButton_.onClick = [this] { startWatermarkPrecache(); };
    content_.addAndMakeVisible(watermarkButton_);
    watermarkStatus_.setFont(KhensuTheme::labelFont(type::caption));
    watermarkStatus_.setText(TRANS("Watermark models: checking..."), juce::dontSendNotification);
    content_.addAndMakeVisible(watermarkStatus_);

    midiSectionLabel_.setFont(KhensuTheme::uiFont(type::body, juce::Font::bold));
    content_.addAndMakeVisible(midiSectionLabel_);
    midiBackendLabel_.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(midiBackendLabel_);
    midiInputCombo_.setTextWhenNothingSelected(TRANS("No MIDI input selected"));
    midiInputCombo_.onChange = [this] {
        const auto index = midiInputCombo_.getSelectedItemIndex();
        const auto& endpoints = controller_.shell().midi2DeviceManager().endpoints();
        settings_.midiInputIdentifier = index >= 0 && index < static_cast<int>(endpoints.size())
                                            ? endpoints[static_cast<std::size_t>(index)].sourceIdentifier
                                            : juce::String();
        writeToDisk();
        updateMidiConnectionState();
    };
    content_.addAndMakeVisible(midiInputCombo_);
    midiConnectButton_.onClick = [this] {
        auto& manager = controller_.shell().midi2DeviceManager();
        if (manager.isInputConnected()) {
            manager.disconnectInput();
        } else if (settings_.midiInputIdentifier.isNotEmpty()) {
            if (!manager.connectInput(settings_.midiInputIdentifier))
                midiEventLabel_.setText(TRANS("Could not open the selected MIDI input."), juce::dontSendNotification);
        }
        updateMidiConnectionState();
    };
    content_.addAndMakeVisible(midiConnectButton_);
    macroMappingButton_.setTooltip(TRANS("Map MIDI controls or OSC addresses to the vocal macros (learn mode)."));
    macroMappingButton_.onClick = [this] { controller_.shell().showMacroMappingWindow(); };
    content_.addAndMakeVisible(macroMappingButton_);
    midiCiToggle_.setTooltip(TRANS("Answer MIDI-CI discovery and Property Exchange on the connected MIDI port, so a "
                                   "MIDI 2.0 tool can read the mappable controls, their values and mappings (read-only). "
                                   "MIDI 1.0 control mapping works the same either way."));
    midiCiToggle_.setToggleState(controller_.shell().macroRouter().midiCiEnabled(), juce::dontSendNotification);
    midiCiToggle_.onClick = [this] {
        auto& router = controller_.shell().macroRouter();
        router.setMidiCiEnabled(midiCiToggle_.getToggleState());
        router.save();
    };
    content_.addAndMakeVisible(midiCiToggle_);
    midiEventLabel_.setFont(KhensuTheme::labelFont(type::caption));
    midiEventLabel_.setText(TRANS("No MIDI messages received."), juce::dontSendNotification);
    content_.addAndMakeVisible(midiEventLabel_);

#if JUCE_WINDOWS
    renderingSectionLabel_.setFont(KhensuTheme::uiFont(type::body, juce::Font::bold));
    content_.addAndMakeVisible(renderingSectionLabel_);
    gpuRenderingToggle_.onClick = [this] {
        settings_.useGpuRendering = gpuRenderingToggle_.getToggleState();
        writeToDisk();
        applyRenderingEnginePreference();
    };
    content_.addAndMakeVisible(gpuRenderingToggle_);
    renderingNote_.setFont(KhensuTheme::labelFont(type::caption));
    renderingNote_.setText(TRANS("Turn off only if you see rendering glitches or artifacts - takes effect immediately."),
                           juce::dontSendNotification);
    content_.addAndMakeVisible(renderingNote_);
#endif

    // CE-PLT-1: ML acceleration preference + live readout.
    // NEW-10: what the user listens on.
    monitoringSectionLabel_.setFont(KhensuTheme::uiFont(type::body, juce::Font::bold));
    content_.addAndMakeVisible(monitoringSectionLabel_);
    for (int i = 0; i < (int)std::size(monitoring::kProfiles); ++i)
        monitoringCombo_.addItem(monitoring_text::label(monitoring::kProfiles[i].id), i + 1);
    monitoringCombo_.setTitle(TRANS("What you listen on"));
    monitoringCombo_.setTooltip(TRANS("Findings below what this reproduces are marked in the issue list, so you do "
                                      "not fix or dismiss what you cannot hear."));
    monitoringCombo_.onChange = [this] {
        const int i = monitoringCombo_.getSelectedId() - 1;
        if (i < 0 || i >= (int)std::size(monitoring::kProfiles)) return;
        settings_.monitoring = monitoring::kProfiles[i].id;
        writeToDisk();
    };
    content_.addAndMakeVisible(monitoringCombo_);
    monitoringNote_.setFont(KhensuTheme::labelFont(type::caption));
    monitoringNote_.setText(TRANS("Typical limits for each kind, not a measurement of your speakers."),
                            juce::dontSendNotification);
    content_.addAndMakeVisible(monitoringNote_);
    calibrationPanel_ = std::make_unique<CalibrationPanel>(controller_);
    content_.addAndMakeVisible(*calibrationPanel_);
    componentsPanel_ = std::make_unique<ComponentsPanel>(controller_); // FEAT-10
    content_.addAndMakeVisible(*componentsPanel_);

    accelSectionLabel_.setFont(KhensuTheme::uiFont(type::body, juce::Font::bold));
    content_.addAndMakeVisible(accelSectionLabel_);
    accelCombo_.addItem(TRANS("Auto (GPU when available)"), 1);
    accelCombo_.addItem(TRANS("CPU only"), 2);
    accelCombo_.addItem(TRANS("GPU"), 3);
    accelCombo_.setTitle(TRANS("ML acceleration"));
    accelCombo_.setTooltip(TRANS("Where stem separation and ML models run. CPU only avoids GPU driver problems."));
    accelCombo_.onChange = [this] {
        const int id = accelCombo_.getSelectedId();
        settings_.accelMode = id == 2 ? "cpu" : (id == 3 ? "gpu" : "auto");
        writeToDisk();
        refreshAccelStatus();
    };
    content_.addAndMakeVisible(accelCombo_);
    accelStatus_.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(accelStatus_);

    // Automatic daily backup (audit DATA-02).
    backupSectionLabel_.setFont(KhensuTheme::uiFont(type::body, juce::Font::bold));
    content_.addAndMakeVisible(backupSectionLabel_);
    scheduledBackupToggle_.onClick = [this] {
        settings_.scheduledBackup = scheduledBackupToggle_.getToggleState();
        writeToDisk();
        if (settings_.scheduledBackup) controller_.sessions().runScheduledBackupIfDue();
    };
    content_.addAndMakeVisible(scheduledBackupToggle_);
    const auto showBackupResult = [safe = juce::Component::SafePointer<SettingsScreen>(this)](const juce::String& text) {
        if (safe != nullptr) safe->backupNote_.setText(text, juce::dontSendNotification);
    };
    backupNowButton_.setTooltip(TRANS("Saves a copy of every session, setting and fix record to a file you choose."));
    backupNowButton_.onClick = [this, showBackupResult] {
        controller_.sessions().backupDatabaseToFile([showBackupResult](bool ok, juce::String message) {
            showBackupResult(ok ? TRANS("Backed up to") + " " + message : TRANS("Backup failed:") + " " + message);
        });
    };
    restoreButton_.setTooltip(TRANS("Replaces Khensu's data with a backup the next time Khensu opens. The data you "
                                    "have now is kept in the backups folder."));
    restoreButton_.onClick = [this, showBackupResult] {
        controller_.sessions().restoreDatabaseFromFile(
            [showBackupResult](bool, juce::String message) { showBackupResult(message); });
    };
    content_.addAndMakeVisible(backupNowButton_);
    content_.addAndMakeVisible(restoreButton_);
    backupNote_.setMinimumHorizontalScale(0.8f);
    backupNote_.setFont(KhensuTheme::labelFont(type::caption));
    backupNote_.setText(TRANS("Keeps the newest 7 daily copies in the app data folder's backups directory."),
                        juce::dontSendNotification);
    content_.addAndMakeVisible(backupNote_);

    // AUD-UI-001: generated audio has one home, and separation is a choice.
    filesLabel_.setFont(KhensuTheme::uiFont(type::body));
    content_.addAndMakeVisible(filesLabel_);
    filesWhereCombo_.addItem(TRANS("In one Khensu Mixing folder"), 1);
    filesWhereCombo_.addItem(TRANS("Next to each song"), 2);
    filesWhereCombo_.setTitle(TRANS("Where generated files are saved"));
    filesWhereCombo_.setTooltip(TRANS("Stems, fix renders and previews. One folder keeps them out of your song and "
                                      "project folders; each song gets its own sub-folder."));
    filesWhereCombo_.onChange = [this] {
        settings_.generatedFilesBesideSource = filesWhereCombo_.getSelectedId() == 2;
        writeToDisk();
        refreshFilesRow();
    };
    content_.addAndMakeVisible(filesWhereCombo_);
    filesChooseButton_.onClick = [this] {
        filesChooser_ = std::make_unique<juce::FileChooser>(TRANS("Folder for stems, renders and previews"),
                                                            generated_files::root());
        juce::Component::SafePointer<SettingsScreen> self(this);
        filesChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                                   [self](const juce::FileChooser& chooser) {
                                       if (self == nullptr) return;
                                       const auto dir = chooser.getResult();
                                       if (dir == juce::File()) return;
                                       self->settings_.generatedFilesDir = dir.getFullPathName();
                                       self->writeToDisk();
                                       self->refreshFilesRow();
                                   });
    };
    content_.addAndMakeVisible(filesChooseButton_);
    filesShowButton_.onClick = [] {
        const auto dir = generated_files::root();
        dir.createDirectory();
        dir.revealToUser();
    };
    content_.addAndMakeVisible(filesShowButton_);
    filesPathLabel_.setFont(KhensuTheme::labelFont(type::caption));
    content_.addAndMakeVisible(filesPathLabel_);
    stemsPolicyLabel_.setFont(KhensuTheme::uiFont(type::body));
    content_.addAndMakeVisible(stemsPolicyLabel_);
    stemsPolicyCombo_.addItem(TRANS("Ask before separating stems"), 1);
    stemsPolicyCombo_.addItem(TRANS("Separate stems for every song"), 2);
    stemsPolicyCombo_.addItem(TRANS("Separate only when I ask"), 3);
    stemsPolicyCombo_.setTitle(TRANS("Stem separation when a song opens"));
    stemsPolicyCombo_.setTooltip(TRANS("Separating takes a few minutes and about five times the song's size on disk."));
    stemsPolicyCombo_.onChange = [this] {
        const int id = stemsPolicyCombo_.getSelectedId();
        settings_.autoSeparateStems = id == 2 ? "always" : (id == 3 ? "never" : "ask");
        writeToDisk();
    };
    content_.addAndMakeVisible(stemsPolicyCombo_);

    // CE-ENG-4: opt-in Chrome-trace spans in the service, and the local zip.
    perfTracesToggle_.setTooltip(TRANS("Write timing traces of each analysis stage to the local traces folder "
                                       "(open them in chrome://tracing). Nothing is sent anywhere."));
    perfTracesToggle_.onClick = [this] {
        settings_.perfTraces = perfTracesToggle_.getToggleState();
        writeToDisk();
    };
    content_.addAndMakeVisible(perfTracesToggle_);
    diagnosticsBundleButton_.setTooltip(TRANS("Save a zip of crash reports, logs, traces, versions and settings "
                                              "(credentials and the service token removed) to attach to a bug report "
                                              "yourself. Nothing is uploaded."));
    diagnosticsBundleButton_.onClick = [this] { exportDiagnosticsBundle(); };
    content_.addAndMakeVisible(diagnosticsBundleButton_);

    // Undelivered-events diagnostics (audit ARCH-03).
    outboxStatusLabel_.setFont(KhensuTheme::labelFont(type::caption));
    outboxStatusLabel_.setText(TRANS("Event sync: checking..."), juce::dontSendNotification);
    content_.addAndMakeVisible(outboxStatusLabel_);
    outboxDetailsButton_.onClick = [this] {
        juce::Component::SafePointer<SettingsScreen> self(this);
        controller_.runInBackground([self]() {
            if (self == nullptr) return;
            auto entries = self->controller_.sessions().sessionManagerPtr()->pendingOutboxEntries(50);
            juce::MessageManager::callAsync([self, entries = std::move(entries)]() {
                if (self == nullptr) return;
                juce::String text;
                if (entries.empty()) {
                    text = "Every recorded feedback/provenance event has been delivered to the "
                           "local analysis service.";
                } else {
                    text << juce::String((int)entries.size())
                         << " event(s) recorded locally but not yet delivered (oldest first):\n\n";
                    for (const auto& e : entries) {
                        text << "- " << juce::String(e.kind) << "  (" << juce::String(e.createdAt)
                             << ", attempts: " << e.attempts << ")";
                        if (!e.lastError.empty()) text << "\n    last error: " << juce::String(e.lastError);
                        text << "\n";
                    }
                    text << "\nNothing is lost - the outbox retries whenever the service is "
                            "reachable, and Retry Now forces an attempt.";
                }
                juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon, "Undelivered Events", text);
            });
        });
    };
    content_.addAndMakeVisible(outboxDetailsButton_);
    outboxRetryButton_.onClick = [this] {
        controller_.lifecycle().dispatchOutboxIfNeeded();
        // Dispatch is async; re-count after a beat so the label reflects it.
        juce::Component::SafePointer<SettingsScreen> self(this);
        juce::Timer::callAfterDelay(1500, [self]() {
            if (self != nullptr) self->refreshOutboxStatus();
        });
    };
    content_.addAndMakeVisible(outboxRetryButton_);
    refreshOutboxStatus();
    setupProvenanceControls(); // CE-DEL-2
    llmProviderPanel_ = std::make_unique<LlmProviderPanel>(controller_, baseUrl_, configDir_); // CE-AG-2
    content_.addAndMakeVisible(*llmProviderPanel_);

    controller_.shell().midi2DeviceManager().addListener(*this);
    loadFromDisk();
    loadDisplayPrefs(); // BUG-6: the saved theme, applied at launch (this screen is built eagerly)
    refreshMidiControls();
    if (settings_.midiInputIdentifier.isNotEmpty() &&
        !controller_.shell().midi2DeviceManager().connectInput(settings_.midiInputIdentifier)) {
        midiEventLabel_.setText(TRANS("Saved MIDI input is currently unavailable."), juce::dontSendNotification);
    }
    updateMidiConnectionState();
    refreshWatermarkStatus();
    refreshAccelStatus();
    if (componentsPanel_ != nullptr) componentsPanel_->refresh();
    refreshServiceDiagnostics();
}

SettingsScreen::~SettingsScreen()
{
    controller_.shell().midi2DeviceManager().removeListener(*this);
    stopTimer();
}

void SettingsScreen::loadFromDisk()
{
    settings_ = OnlineSettings::load(configDir_);
    master_.setToggleState(settings_.enabled, juce::dontSendNotification);
    acoustid_.setToggleState(settings_.acoustidLookup, juce::dontSendNotification);
    llm_.setToggleState(settings_.llmCopilot, juce::dontSendNotification);
    downloads_.setToggleState(settings_.modelDownloads, juce::dontSendNotification);
    hub_.setToggleState(settings_.hfHub, juce::dontSendNotification);
    updateCheck_.setToggleState(settings_.updateCheck, juce::dontSendNotification);
    lanListening_.setToggleState(settings_.lanListening, juce::dontSendNotification);
    audioSecondListener_.setToggleState(settings_.audioSecondListener, juce::dontSendNotification);
    referenceIndex_.setToggleState(settings_.referenceIndex, juce::dontSendNotification);
    autopilotCombo_.setSelectedId(juce::jlimit(1, 4, settings_.autopilotLevel), juce::dontSendNotification);
    keyField_.setText(settings_.acoustidApiKey, juce::dontSendNotification);
    providerCombo_.setText(settings_.llmProvider, juce::dontSendNotification);
    modelField_.setText(settings_.llmModel, juce::dontSendNotification);
    showLlmKeyFieldForProvider(settings_.llmProvider);
#if JUCE_WINDOWS
    gpuRenderingToggle_.setToggleState(settings_.useGpuRendering, juce::dontSendNotification);
    applyRenderingEnginePreference();
#endif
    scheduledBackupToggle_.setToggleState(settings_.scheduledBackup, juce::dontSendNotification);
    perfTracesToggle_.setToggleState(settings_.perfTraces, juce::dontSendNotification);
    filesWhereCombo_.setSelectedId(settings_.generatedFilesBesideSource ? 2 : 1, juce::dontSendNotification);
    stemsPolicyCombo_.setSelectedId(settings_.autoSeparateStems == "always" ? 2
                                                                              : (settings_.autoSeparateStems == "never" ? 3 : 1),
                                    juce::dontSendNotification);
    refreshFilesRow();
    ambientBackdropToggle_.setToggleState(settings_.ambientBackdrop, juce::dontSendNotification);
    LiquidSmokeBackdrop::setAmbientMotionEnabled(settings_.ambientBackdrop);
    accelCombo_.setSelectedId(settings_.accelMode == "cpu" ? 2 : (settings_.accelMode == "gpu" ? 3 : 1),
                              juce::dontSendNotification);
    for (int i = 0; i < (int)std::size(monitoring::kProfiles); ++i)
        if (settings_.monitoring == monitoring::kProfiles[i].id)
            monitoringCombo_.setSelectedId(i + 1, juce::dontSendNotification);
    shareContextToggle_.setToggleState(settings_.llmShareSessionContext, juce::dontSendNotification);
    provenanceCertField_.setText(settings_.provenanceCertPath, juce::dontSendNotification); // CE-DEL-2
    provenanceKeyField_.setText(settings_.provenanceKeyPath, juce::dontSendNotification);

    // F9: warn only when a settings.json existed but could not be parsed, so
    // opt-out defaults (all online ON) were silently applied.
    if (settings_.source == OnlineSettings::Source::CorruptFallback) {
        settingsFallbackNote_.setText(TRANS("settings.json was unreadable - default settings "
                                      "(online features ON) are in effect. Re-save to repair."),
                                      juce::dontSendNotification);
        settingsFallbackNote_.setVisible(true);
    } else {
        settingsFallbackNote_.setVisible(false);
    }

    updateModelRegistryLabel();
    syncEnabledState();
}

juce::String SettingsScreen::llmKeyForProvider(const juce::String& p) const
{
    if (p == "anthropic") return settings_.anthropicApiKey;
    if (p == "gemini") return settings_.geminiApiKey;
    if (p == "openai") return settings_.openaiApiKey;
    if (p == "deepseek") return settings_.deepseekApiKey;
    if (p == "moonshot") return settings_.moonshotApiKey;
    return {};
}

void SettingsScreen::stashLlmKeyInto(const juce::String& p)
{
    const auto k = llmKeyField_.getText().trim();
    if (p == "anthropic")
        settings_.anthropicApiKey = k;
    else if (p == "gemini")
        settings_.geminiApiKey = k;
    else if (p == "openai")
        settings_.openaiApiKey = k;
    else if (p == "deepseek")
        settings_.deepseekApiKey = k;
    else if (p == "moonshot")
        settings_.moonshotApiKey = k;
    // "local" needs no key — nothing to stash.
}

void SettingsScreen::showLlmKeyFieldForProvider(const juce::String& p)
{
    // Only the cloud providers take a key ("auto" and the local choices don't).
    const bool needsKey = p == "anthropic" || p == "gemini" || p == "openai" || p == "deepseek" || p == "moonshot";
    llmKeyLabel_.setVisible(needsKey);
    llmKeyField_.setVisible(needsKey);
    llmKeyNote_.setVisible(needsKey);
    if (needsKey) {
        llmKeyLabel_.setText(p + " API key", juce::dontSendNotification);
        llmKeyField_.setText(llmKeyForProvider(p), juce::dontSendNotification);
    }
    shownKeyProvider_ = p.isNotEmpty() ? p : juce::String("local");
}

void SettingsScreen::updateModelRegistryLabel()
{
    // Resolve the offline-model directory relative to the executable, not the
    // process CWD (audit F6): the old getCurrentWorkingDirectory() path was
    // wrong whenever the app was launched from a shortcut/installer, and it
    // looked in repo-root resources/models - the real weights live in
    // local-services/resources/models. Walk up from the exe like
    // PythonServiceManager::findLauncherScript() does.
    juce::File modelsDir;
    auto dir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    for (int depth = 0; depth < 8; ++depth) {
        auto candidate = dir.getChildFile("local-services/resources/models");
        if (candidate.isDirectory()) {
            modelsDir = candidate;
            break;
        }
        dir = dir.getParentDirectory();
    }

    if (!modelsDir.isDirectory()) {
        modelRegistryLabel_.setText(TRANS("Offline models: none installed yet"), juce::dontSendNotification);
    } else {
        // Instant, service-free count as the fallback (F6). The richer manifest
        // below replaces this once the service answers.
        const int n = modelsDir.getNumberOfChildFiles(juce::File::findFiles, "*.onnx");
        modelRegistryLabel_.setText(TRANS("Offline models:") + " " + juce::String(n) + " " +
                                        (n == 1 ? TRANS("model installed") : TRANS("models installed")),
                                    juce::dontSendNotification);
    }

    // Fetch the real manifest (provenance + validation) off the message thread
    // and fold it into the label when it lands.
    juce::Component::SafePointer<SettingsScreen> self(this);
    controller_.runInBackground([self, baseUrl = baseUrl_] {
        ipc::HttpServiceBridge bridge(baseUrl);
        auto res = bridge.getModelManifest();
        if (!res.is_ok()) return; // keep the local fallback text
        auto manifest = res.value();
        juce::MessageManager::callAsync([self, manifest] {
            if (self == nullptr) return;
            if (manifest.models.empty()) {
                self->modelRegistryLabel_.setText(TRANS("Offline models: none installed yet"), juce::dontSendNotification);
                return;
            }
            int validated = 0;
            juce::StringArray names;
            juce::StringArray unavailable;
            for (const auto& m : manifest.models) {
                if (m.intervention_validated) ++validated;
                if (m.installed) names.add(m.name);
                if (!m.available) {
                    unavailable.add(m.name + ": " + m.remediation_hint);
                }
            }
            if (names.isEmpty()) {
                juce::String text = "Offline models: none installed yet";
                if (!unavailable.isEmpty())
                    text += "\nUnavailable: " + unavailable.joinIntoString(" | ");
                self->modelRegistryLabel_.setText(text, juce::dontSendNotification);
                return;
            }
            juce::String text = "Offline models: " + juce::String(manifest.available_count) + " available, " +
                                juce::String(names.size()) + " installed, " + juce::String(validated) +
                                " validated (" + names.joinIntoString(", ") + ")";
            if (!unavailable.isEmpty())
                text += "\nUnavailable: " + unavailable.joinIntoString(" | ");
            self->modelRegistryLabel_.setText(text, juce::dontSendNotification);
        });
    });
}


} // namespace khensu

namespace khensu {

void SettingsScreen::refreshFilesRow()
{
    const bool beside = settings_.generatedFilesBesideSource;
    filesChooseButton_.setEnabled(!beside);
    filesShowButton_.setEnabled(!beside);
    filesPathLabel_.setText(beside ? TRANS("Each song's own folder") : generated_files::root().getFullPathName(),
                            juce::dontSendNotification);
}

} // namespace khensu
