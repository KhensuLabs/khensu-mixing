// plugin-copilot/Source/PluginEditor.cpp
#include "PluginEditor.h"
#include <khensu/recommendations/ParameterLabels.h>
#include <khensu/ui/KhensuPalette.h>
#include <khensu/ui/StudioStyle.h>
#include <khensu/common/AppPaths.h>
#include <khensu/feedback/FeedbackManager.h>
#include <khensu/ipc/HttpServiceBridge.h>
#include "CopilotServiceJobs.h"
#include "CaptureToDesktop.h"
#include "PluginWorkerPool.h"
#include "ui/ButtonRoles.h"
#include "ui/ClickFocusPolicy.h"

namespace khensu {

namespace {
using ViewSize = KhensuCopilotProcessor::ViewSize;
constexpr int kHeaderH = 40;    // title row
constexpr int kSubHeaderH = 30; // presets + status row
constexpr int kFooterH = 34;    // A/B strip
constexpr int kPad = ui::studio::kPad;

void styleStatusLabel(juce::Label& label)
{
    label.setFont(ui::Palette::uiFont(ui::studio::kLabelSize));
    label.setColour(juce::Label::textColourId, PluginLookAndFeel::textMuted);
    label.setJustificationType(juce::Justification::centredLeft);
    label.setMinimumHorizontalScale(0.8f);
}
} // namespace

//==============================================================================
juce::String KhensuCopilotEditor::SuggestionsTabPage::desktopLinkText()
{
    return juce::CharPointer_UTF8("View full reasoning on Desktop \xe2\x86\x92"); // utf8-exempt(arrow)
}

KhensuCopilotEditor::SuggestionsTabPage::SuggestionsTabPage(IssueTimelinePanel& issues, SuggestionFeedPanel& feed,
                                                            KhensuCopilotProcessor& processor)
    : issues_(issues), feed_(feed), processor_(processor), topFix_(processor), desktopLinkButton_(desktopLinkText())
{
    addAndMakeVisible(topFix_);
    addAndMakeVisible(issues_);
    addAndMakeVisible(feed_);
    desktopLinkButton_.setColour(juce::TextButton::textColourOffId, PluginLookAndFeel::accentTeal);
    desktopLinkButton_.setTooltip(TRANS("Ask Khensu Mixing on the desktop to show the full reasoning for this session."));
    desktopLinkButton_.onClick = [this] {
        juce::String sessionId = processor_.getSessionId();
        if (sessionId.isNotEmpty()) {
            // LOW-23: the result comes back, so a desktop app that is not
            // running is said, not silently ignored.
            juce::Component::SafePointer<SuggestionsTabPage> safePage(this);
            processor_.runShortInBackground([sessionId, safePage]() {
                auto bridge = copilot::ServiceClient::bridge();
                const bool ok = bridge.postEvent(sessionId, "show_reasoning", "View full reasoning request from plugin");
                juce::MessageManager::callAsync([safePage, ok] {
                    if (auto* page = safePage.getComponent()) page->showDesktopLinkResult(ok);
                });
            });
        } else {
            juce::NativeMessageBox::showMessageBoxAsync(
                juce::MessageBoxIconType::InfoIcon, TRANS("Full Reasoning on Desktop"),
                TRANS("Open Khensu Mixing on the desktop and select this session's Mix/Master screen to see the full "
                      "Chain Reasoning View for each recommendation (Detected -> Cause -> Fix -> Trade-off -> "
                      "Alternative Strategies -> How to Verify) - there's more room for it there than the plugin "
                      "window allows."));
        }
    };
    addAndMakeVisible(desktopLinkButton_);
}

void KhensuCopilotEditor::SuggestionsTabPage::showDesktopLinkResult(bool ok)
{
    const int notice = ++desktopLinkNotice_;
    desktopLinkButton_.setButtonText(ok ? TRANS("Sent - see Khensu Mixing on the desktop")
                                        : TRANS("Khensu Mixing is not running - open it first"));
    desktopLinkButton_.setColour(juce::TextButton::textColourOffId,
                                 ok ? PluginLookAndFeel::accentTeal : PluginLookAndFeel::statusWarn);
    juce::Component::SafePointer<SuggestionsTabPage> safePage(this);
    juce::Timer::callAfterDelay(4000, [safePage, notice] {
        auto* page = safePage.getComponent();
        if (page == nullptr || page->desktopLinkNotice_ != notice) return;
        page->desktopLinkButton_.setButtonText(desktopLinkText());
        page->desktopLinkButton_.setColour(juce::TextButton::textColourOffId, PluginLookAndFeel::accentTeal);
    });
}

void KhensuCopilotEditor::SuggestionsTabPage::resized()
{
    auto b = getLocalBounds().reduced(0, 6);
    desktopLinkButton_.setBounds(b.removeFromBottom(24).removeFromRight(260));
    b.removeFromBottom(4);
    topFix_.setBounds(b.removeFromTop(64));
    b.removeFromTop(ui::studio::kGap);
    // The feed keeps at least ~45% at every size (Small included).
    issues_.setBounds(b.removeFromTop(juce::jlimit(110, 260, b.getHeight() * 11 / 20)));
    b.removeFromTop(4);
    feed_.setBounds(b);
}

//==============================================================================
juce::Point<int> KhensuCopilotEditor::sizeFor(ViewSize size) noexcept
{
    switch (size) {
        case ViewSize::Small: return {kSmallWidth, kSmallHeight};
        case ViewSize::Large: return {kLargeWidth, kLargeHeight};
        case ViewSize::Medium: break;
    }
    return {kMediumWidth, kMediumHeight};
}

KhensuCopilotEditor::KhensuCopilotEditor(KhensuCopilotProcessor& p)
    : AudioProcessorEditor(&p),
#if JucePlugin_Enable_ARA
      AudioProcessorEditorARAExtension(&p),
#endif
      processor_(p), presetBar_(p), meterSection_(p),
      systemBrainPanel_([&p](std::function<void()> job) { p.runShortInBackground(std::move(job)); }),
      mixerChainPanel_(&p), chatPanel_(p), dspGridPanel_(p),
      dspMorePanel_(p, DspControlGridPanel::Page::More), eqCurvePanel_(p), hostedChainPanel_(p), mixHubPanel_(p),
      issuePanel_(p), referencePanel_(p), compactTopFix_(p)
{
    setLookAndFeel(&editorLookAndFeel_); // UX-4: 12 px button text floor
    PluginLookAndFeel::registerRoot(*this); // VIS-9: a palette switch reaches this editor
    titleLabel_.setText("Khensu Copilot", juce::dontSendNotification);
    titleLabel_.setFont(ui::Palette::uiFont(ui::studio::kTitleSize, juce::Font::bold));
    titleLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::textPrimary);
    titleLabel_.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(titleLabel_);
    // VER-8: which format this instance runs as. The ARA variant is its own
    // binary; the CLAP wrapper creates the processor without a JUCE wrapper
    // type (clap-juce-extensions), where every JUCE format sets one.
#if JucePlugin_Enable_ARA
    formatTag_.setOutstandingCheck("ARA2 (CE-DAW-1): testing in an ARA host.");
    addAndMakeVisible(formatTag_);
#else
    if (processor_.wrapperType == juce::AudioProcessor::wrapperType_Undefined) {
        formatTag_.setOutstandingCheck("CLAP (CE-DAW-2): a check in a CLAP host.");
        addAndMakeVisible(formatTag_);
    }
#endif

    loadButton_.setButtonText(TRANS("Load Session..."));
    loadButton_.onClick = [this]() { onLoadClicked(); };
    addAndMakeVisible(loadButton_);
    captureButton_.setButtonText(TRANS("Capture..."));
    captureButton_.setTitle(TRANS("Capture to Khensu Mixing"));
    captureButton_.setTooltip(TRANS("Record the next 4, 8 or 16 bars (or the loop region) as the host plays, and "
                                    "send them to Khensu Mixing as a new session."));
    captureButton_.onClick = [this]() { onCaptureClicked(); };
    addAndMakeVisible(captureButton_);

    bypassButton_.setButtonText(TRANS("Bypass"));
    bypassButton_.setClickingTogglesState(true);
    // Bypass on is a warning state, not the accent.
    bypassButton_.setColour(juce::TextButton::buttonOnColourId, PluginLookAndFeel::statusWarn);
    bypassButton_.setColour(juce::TextButton::textColourOnId, PluginLookAndFeel::bgDark);
    bypassButton_.setColour(juce::TextButton::textColourOffId, PluginLookAndFeel::textMuted);
    addAndMakeVisible(bypassButton_);
    bypassAttachment_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(processor_.getAPVTS(),
                                                                                               "bypass", bypassButton_);

    viewButton_.setButtonText(TRANS("View"));
    viewButton_.setComponentID("viewButton");
    viewButton_.setTitle(TRANS("Editor view"));
    viewButton_.setTooltip(TRANS("Compact (fits an insert slot), or the Small / Medium / Large full editor"));
    viewButton_.onClick = [this] { showViewMenu(); };
    addAndMakeVisible(viewButton_);

    presetBar_.setComponentID("presetBar");
    addAndMakeVisible(presetBar_);

    statusLabel_.setText(TRANS("Ready"), juce::dontSendNotification);
    styleStatusLabel(statusLabel_);
    addAndMakeVisible(statusLabel_);

    addAndMakeVisible(meterSection_);

    // HUD Labels
    mappingHudLabel_.setText(TRANS("Auto-Map: Idle"), juce::dontSendNotification);
    styleStatusLabel(mappingHudLabel_);
    addAndMakeVisible(mappingHudLabel_);
    serviceHealthLabel_.setText(TRANS("Service: Connecting..."), juce::dontSendNotification);
    styleStatusLabel(serviceHealthLabel_);
    serviceHealthLabel_.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(serviceHealthLabel_);

    // Comparison Strip
    addAndMakeVisible(comparisonStrip_);
    comparisonStrip_.onModeChanged = [this](int mode) { processor_.setAbMode(mode); };
    comparisonStrip_.isBlindTrialProcessed = [this] { return processor_.isBlindTrialProcessed(); };
    comparisonStrip_.onNextBlindTrial = [this] { processor_.nextBlindTrial(); };
    comparisonStrip_.monitorTrimDb = [this] { return processor_.getMonitorTrimDb(); };

    // ENH-10: the reference and the monitoring solo, beside the A/B.
    refButton_.setButtonText(TRANS("Ref"));
    refButton_.setComponentID("refButton");
    refButton_.setTitle(TRANS("Hear reference"));
    refButton_.setTooltip(TRANS("Hear the reference track, loudness matched to this track (load one on the "
                                "Reference tab). Never in an offline render."));
    refButton_.setClickingTogglesState(true);
    refButton_.onClick = [this] {
        processor_.setReferenceListening(refButton_.getToggleState() && processor_.getReference() != nullptr);
        updateMonitorButtons();
    };
    addAndMakeVisible(refButton_);
    soloButton_.setComponentID("soloButton");
    soloButton_.setTitle(TRANS("Monitoring solo"));
    soloButton_.setTooltip(TRANS("Listen to part of the output: Mono sum, Side only, Sub below 120 Hz, or a low / "
                                 "mid / high band. For monitoring only - not automatable, not saved, never in an "
                                 "offline render."));
    // A solo that is on is a warning state, like Bypass.
    soloButton_.setColour(juce::TextButton::buttonOnColourId, PluginLookAndFeel::statusWarn);
    soloButton_.setColour(juce::TextButton::textColourOnId, PluginLookAndFeel::bgDark);
    soloButton_.onClick = [this] { showSoloMenu(); };
    addAndMakeVisible(soloButton_);
    updateMonitorButtons();

    // Continuous A/B blend: what the B position plays, A .. B, level matched.
    abBlendSlider_.setComponentID("abBlendSlider");
    abBlendSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    abBlendSlider_.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    abBlendSlider_.setTitle(TRANS("A/B blend"));
    abBlendSlider_.setTooltip(TRANS("Blend what B plays from A (the original, loudness matched) at the left to B "
                                    "(processed) at the right. Automatable; for monitoring only - offline bounces "
                                    "always render B. Double-click returns to B."));
    if (auto* parameter = processor_.getAPVTS().getParameter(KhensuCopilotProcessor::ParamIDs::abBlend)) {
        abBlendAttachment_ = std::make_unique<juce::SliderParameterAttachment>(*parameter, abBlendSlider_);
        abBlendGuard_ = std::make_unique<SliderGestureGuard>(abBlendSlider_, *parameter); // LOW-07
    }
    abBlendSlider_.setDoubleClickReturnValue(true, 1.0);
    addAndMakeVisible(abBlendSlider_);

    // A finding's state lives in the desktop's issue queue (CON-1): the same
    // feedback row, written with the same notes, so Done here reads done on
    // the Issues screen and reopening here reopens it there. Dismissing stays
    // a desktop action; a dismissed finding shows as such and reopens on click.
    suggestionPanel_.setOnIssueStateChanged([this](const std::string& recId, issue_state::State state) {
        processor_.setIssueState(recId, state);
        refreshFindings();

        // Save to the shared khensu.db on a background thread, then mirror to
        // the Python service store best-effort so reports see it too. Short
        // pool + short timeout (AUDIT-029): never queued behind a long job.
        const FeedbackRow row = issue_state::rowFor(state);
        processor_.runShortInBackground([recId, row]() {
            const auto fail = [&recId](const juce::String& why) {
                // Fail-soft: a corrupt/locked shared database must not break the
                // plugin, but log it so degraded feedback isn't invisible (F8).
                juce::Logger::writeToLog("Plugin issue state for " + juce::String(recId) + " not stored: " + why);
            };
            try {
                FeedbackManager fbMgr(AppPaths::databaseFile(), FeedbackManager::OpenMode::NoProvision); // PLG-10: no DDL/import
                if (const auto stored = fbMgr.recordActedOn(recId, row.acted_on, row.note); stored.is_err()) {
                    fail(juce::String(stored.error()));
                    return; // mirror only what was stored
                }
            } catch (const std::exception& e) {
                fail(e.what());
                return;
            } catch (...) {
                fail("unknown error");
                return;
            }
            auto bridge = copilot::ServiceClient::bridge();
            bridge.postFeedback(juce::String(recId), row.acted_on, juce::String(row.note));
        });
    });

    suggestionPanel_.setOnRowClicked([this](const Recommendation& rec) {
        juce::String sessionId = processor_.getSessionId();
        if (sessionId.isNotEmpty()) {
            juce::Component::SafePointer<KhensuCopilotEditor> safeThis(this);
            processor_.runShortInBackground([sessionId, recId = rec.id, safeThis]() {
                auto bridge = copilot::ServiceClient::bridge();
                const bool ok = bridge.postEvent(sessionId, "show_reasoning",
                                                 "Show reasoning for recommendation from plugin", juce::String(recId));
                if (ok) return;
                // LOW-23: say why nothing opened on the desktop.
                juce::MessageManager::callAsync([safeThis] {
                    if (auto* self = safeThis.getComponent()) {
                        self->statusLabel_.setText(TRANS("Khensu Mixing is not running - the reasoning opens there"),
                                                   juce::dontSendNotification);
                        self->statusLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::statusWarn);
                    }
                });
            });
        }
    });

    // Auto-Apply (OVH-8): the shared mapper routes the fix into the built-in
    // chain and keeps it live under Amount; the rest is listed to dial in by
    // hand. Writing a fix as host automation over a time span is the Issues
    // list's job (CE-DAW-4).
    suggestionPanel_.setOnAutomateSuggestion([this](const Recommendation& rec) { return applySuggestion(rec); });
    for (auto* topFix : {&suggestionsPage_.topFix_, &compactTopFix_}) {
        topFix->onApply = [this](const Recommendation& rec) { return applySuggestion(rec); };
        topFix->onApplyAll = [this](const std::vector<Recommendation>& recs) { return applyAllFixes(recs); };
    }

    // UX-18 / VIS-9: six sections under the persistent meter strip
    // (Ctrl+1..6), named like the desktop: Issues / DSP / Plugins / Mix Hub /
    // Chat / Reference. The views that belong together share a section with a
    // small switch between them.
    suggestTab_.addView(TRANS("Findings"), suggestionsPage_);
    suggestTab_.addView(TRANS("Hooks / Brain"), hooksBrainPage_);
    dspTab_.addView(TRANS("Chain"), dspGridPanel_);
    // Only the EQ curve of the Dashboard's visual panels fits the plugin's
    // small host-embedded window; the others stay desktop-only.
    dspTab_.addView(TRANS("EQ curve"), eqCurvePanel_);
    // STU-10: EQ bands 4-6, each band's filter / channels / dynamics, and the
    // transient, saturation, bass mono and width stages (after the existing
    // views, so their indices keep their meaning).
    dspTab_.addView(TRANS("More stages"), dspMorePanel_);
    pluginsTab_.addView(TRANS("Mixer chain"), mixerChainPanel_);
    // WF-9: the DSP tab's Chain view is the plugin chain's one editor.
    // STU-17: the recipe goes in through the apply strip, which lists what
    // could not be mapped and why (the same list Apply all shows).
    mixerChainPanel_.onApplyRecipe = [this](const mixerchain::RecipeDspMapping& mapping) {
        return applyChainRecipe(mapping);
    };
    mixerChainPanel_.onLoadedIntoDsp = [this] {
        tabs_.setCurrentTabIndex(1);
        dspTab_.show(0);
    };
    // Third-party VST3s hosted inside the copilot - processed after the
    // corrective DSP and before the output stage (limiter, A/B).
    pluginsTab_.addView(TRANS("Hosted"), hostedChainPanel_);
    // VIS-9: a segmented control, the desktop's look. The order is the saved
    // tab index's meaning (UI-8), so new sections go last.
    tabs_.addTab(TRANS("Issues"), suggestTab_);
    tabs_.addTab(TRANS("DSP"), dspTab_);
    tabs_.addTab(TRANS("Plugins"), pluginsTab_);
    // Every Copilot instance in this process: masking between tracks and the
    // summed balance (mixhub/MixHub.h). "Mix Hub", so it does not read as the
    // desktop's Mix / Master.
    tabs_.addTab(TRANS("Mix Hub"), mixHubPanel_);
    tabs_.addTab(TRANS("Chat"), chatPanel_);
    tabs_.addTab(TRANS("Reference"), referencePanel_); // ENH-10
    addAndMakeVisible(tabs_);

    // UI-8 Compact view parts (hidden in the full view).
    compactTopFix_.setComponentID("compactTopFix");
    compactTopFix_.setCompact(true);
    addChildComponent(compactFindings_);
    addChildComponent(compactTopFix_);

    // UX-10: the inline apply strip (hidden until an Apply).
    applyStripLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::accentTeal);
    applyStripLabel_.setFont(ui::Palette::uiFont(ui::studio::kBodySize));
    addChildComponent(applyStripLabel_);
    applyUndoButton_.setButtonText(TRANS("Undo"));
    applyUndoButton_.setTooltip(TRANS("Put back every parameter the last Apply changed"));
    applyUndoButton_.onClick = [this] { undoLastApply(); };
    addChildComponent(applyUndoButton_);
    applyOverrideButton_.setButtonText(TRANS("Apply anyway"));
    applyOverrideButton_.setTooltip(TRANS("Apply this fix although it is not marked safe to apply automatically"));
    applyOverrideButton_.onClick = [this] {
        if (auto rec = pendingOverride_) applySuggestion(*rec, false);
    };
    addChildComponent(applyOverrideButton_);
    applyDismissButton_.setTitle(TRANS("Dismiss"));
    applyDismissButton_.setTooltip(TRANS("Hide this message"));
    applyDismissButton_.onClick = [this] {
        applyStripLabel_.setVisible(false);
        applyUndoButton_.setVisible(false);
        applyOverrideButton_.setVisible(false);
        applyDismissButton_.setVisible(false);
        resized();
    };
    addChildComponent(applyDismissButton_);

    configureKeyboardAccess();
    // LOW-14: clicking a knob, combo box or button does not take keyboard
    // focus, so the arrow keys pressed afterwards still reach the DAW.
    click_focus::release(*this);

    // UI-8: the saved view (mode, size, tab) of this instance.
    const auto view = processor_.getEditorViewState();
    if (view.tab >= 0 && view.tab < tabs_.getNumTabs()) tabs_.setCurrentTabIndex(view.tab);
    tabs_.onTabChanged = [this](int index) {
        auto state = processor_.getEditorViewState();
        state.tab = index;
        processor_.setEditorViewState(state);
    };
    setResizable(true, true);
    setView(view.compact, view.size);
    // LOW-16: the full view's free-resized size, when it fits the limits
    // (read before setView, which saves the preset size it applies).
    if (!view.compact && view.width >= kMinWidth && view.width <= kMaxWidth && view.height >= kMinHeight
        && view.height <= kMaxHeight)
        setSize(view.width, view.height);
    viewRestored_ = true;
    saveFreeSize();
    refreshFindings();
    startTimerHz(5);
}

KhensuCopilotEditor::~KhensuCopilotEditor()
{
    // LOW-07: a blend drag still open ends its host gesture (the panels end
    // their own in their destructors).
    abBlendGuard_.reset();
    PluginLookAndFeel::unregisterRoot(*this);
    setLookAndFeel(nullptr);
}

void KhensuCopilotEditor::setHighContrast(bool on)
{
    processor_.setUiPalette(on ? 1 : 0);
    // Every registered editor (this one included) is remapped and gets
    // lookAndFeelChanged(), where each instance saves the palette (MED-12).
    PluginLookAndFeel::setPalette(on ? PluginLookAndFeel::Palette::HighContrast : PluginLookAndFeel::Palette::Dark);
    editorLookAndFeel_.applyPalette();
    sendLookAndFeelChange();
    repaint();
}

void KhensuCopilotEditor::lookAndFeelChanged()
{
    juce::AudioProcessorEditor::lookAndFeelChanged();
    background_.invalidate();
    // MED-12: the palette is process-wide; this instance saves the one it shows.
    processor_.setUiPalette(isHighContrast() ? 1 : 0);
}

void KhensuCopilotEditor::setView(bool compact, ViewSize size)
{
    auto state = processor_.getEditorViewState();
    state.compact = compact;
    if (!compact) state.size = size;
    processor_.setEditorViewState(state);

    compact_ = compact;
    background_.invalidate(); // the header hairline moves
    for (juce::Component* full : {static_cast<juce::Component*>(&tabs_), static_cast<juce::Component*>(&captureButton_),
                                  static_cast<juce::Component*>(&presetBar_), static_cast<juce::Component*>(&statusLabel_),
                                  static_cast<juce::Component*>(&mappingHudLabel_),
                                  static_cast<juce::Component*>(&serviceHealthLabel_)})
        full->setVisible(!compact);
    compactFindings_.setVisible(compact);
    compactTopFix_.setVisible(compact);
    meterSection_.setCompact(compact);
    // LOW-16: the corner resizer only where the window can be resized (it
    // was drawn in the fixed-size Compact view too). Before the limits, which
    // re-attach the corner and set what the host may resize.
    setResizable(!compact, !compact);
    if (compact) {
        // Fixed: a DAW insert slot, not a window to drag around.
        setResizeLimits(kCompactWidth, kCompactHeight, kCompactWidth, kCompactHeight);
        setSize(kCompactWidth, kCompactHeight);
    } else {
        setResizeLimits(kMinWidth, kMinHeight, kMaxWidth, kMaxHeight);
        const auto wanted = sizeFor(state.size);
        setSize(wanted.x, wanted.y);
    }
    resized();
}

void KhensuCopilotEditor::showViewMenu()
{
    const auto state = processor_.getEditorViewState();
    juce::PopupMenu menu;
    menu.addItem(1, TRANS("Compact") + " (560 x 380)", true, state.compact);
    menu.addSeparator();
    menu.addItem(2, TRANS("Small") + " (720 x 540)", true, !state.compact && state.size == ViewSize::Small);
    menu.addItem(3, TRANS("Medium") + " (960 x 720)", true, !state.compact && state.size == ViewSize::Medium);
    menu.addItem(4, TRANS("Large") + " (1280 x 960)", true, !state.compact && state.size == ViewSize::Large);
    menu.addSeparator();
    // VIS-9 / MED-12: the desktop's High-Contrast values; one choice for
    // every open Copilot editor, saved with each instance.
    menu.addItem(10, TRANS("High contrast"), true, isHighContrast());
    juce::Component::SafePointer<KhensuCopilotEditor> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&viewButton_), [safeThis](int choice) {
        auto* self = safeThis.getComponent();
        if (self == nullptr || choice <= 0) return;
        if (choice == 10) {
            self->setHighContrast(!self->isHighContrast());
            return;
        }
        const auto current = self->processor_.getEditorViewState().size;
        if (choice == 1) self->setView(true, current);
        else self->setView(false, choice == 2 ? ViewSize::Small : choice == 4 ? ViewSize::Large : ViewSize::Medium);
    });
}

void KhensuCopilotEditor::configureKeyboardAccess()
{
    // Audit AUD-UX-01: hosts hand the editor keyboard focus with Tab, so the
    // header -> tabs -> A/B strip order must be deterministic and every
    // focusable control needs a spoken name.
    setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
    setWantsKeyboardFocus(true);
    setTitle("Khensu Copilot");
    setDescription(TRANS("Mix copilot: meters, suggestions, and the corrective DSP chain."));
    setHelpText(TRANS("Ctrl+1 to Ctrl+6 select a section; Ctrl+Tab cycles them; Ctrl+B toggles bypass."));

    loadButton_.setComponentID("loadButton");
    loadButton_.setTitle(TRANS("Load last session"));
    loadButton_.setDescription(TRANS("Load the most recent analysis from Khensu Mixing."));
    loadButton_.setExplicitFocusOrder(1);
    loadButton_.setTooltip(TRANS("Load the most recent analysis from Khensu Mixing."));
    bypassButton_.setTooltip(TRANS("Bypass everything the Copilot does: the corrective DSP, the hosted plugins and "
                                   "the output limiter. The input passes through, delayed by the reported latency "
                                   "(Ctrl+B)."));

    bypassButton_.setComponentID("bypassButton");
    bypassButton_.setTitle(TRANS("Bypass"));
    bypassButton_.setDescription(TRANS("Bypass the corrective DSP, the hosted plugins and the output limiter."));
    bypassButton_.setExplicitFocusOrder(2);
    viewButton_.setExplicitFocusOrder(3);
    presetBar_.setExplicitFocusOrder(4);

    tabs_.setComponentID("tabs");
    tabs_.setTitle(TRANS("Copilot sections"));
    tabs_.setExplicitFocusOrder(5);
    compactFindings_.setExplicitFocusOrder(6);
    compactTopFix_.setExplicitFocusOrder(7);

    comparisonStrip_.setComponentID("comparisonStrip");
    comparisonStrip_.setExplicitFocusOrder(8);
    refButton_.setExplicitFocusOrder(9);
    soloButton_.setExplicitFocusOrder(10);
    abBlendSlider_.setExplicitFocusOrder(11);

    // Read-only status text stays in the accessibility tree (screen readers
    // announce it) but out of the Tab order.
    statusLabel_.setTitle(TRANS("Status"));
    serviceHealthLabel_.setTitle(TRANS("Service health"));
    mappingHudLabel_.setTitle(TRANS("Auto-map status"));
    titleLabel_.setAccessible(false);
}

bool KhensuCopilotEditor::selectTabByShortcut(int index)
{
    if (index < 0 || index >= tabs_.getNumTabs()) return false;
    tabs_.setCurrentTabIndex(index);
    return true;
}

bool KhensuCopilotEditor::keyPressed(const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    if (!mods.isCommandDown()) return false;
    const int code = key.getKeyCode();
    // UX2-6b: Ctrl+Z undo, Ctrl+Shift+Z / Ctrl+Y redo (Cmd on macOS). A text
    // field with focus (chat, a knob's value editor) takes them first.
    // MED-13: consumed only when the plugin's history had a step to take;
    // otherwise the key goes back to the host, whose own Ctrl+Z / Ctrl+Y
    // (track edits, clip moves) must keep working with this window focused.
    if (code == 'Z' || code == 'z') {
        const bool stepped = mods.isShiftDown() ? processor_.undoHistory().redo() : processor_.undoHistory().undo();
        if (stepped) presetBar_.refresh();
        return stepped;
    }
    if ((code == 'Y' || code == 'y') && !mods.isShiftDown()) {
        const bool stepped = processor_.undoHistory().redo();
        if (stepped) presetBar_.refresh();
        return stepped;
    }
    if (code >= '1' && code <= '9') return selectTabByShortcut(code - '1');
    if (code == juce::KeyPress::tabKey) {
        const int n = tabs_.getNumTabs();
        const int step = mods.isShiftDown() ? n - 1 : 1;
        return selectTabByShortcut((tabs_.getCurrentTabIndex() + step) % n);
    }
    if (code == 'B' || code == 'b') {
        bypassButton_.setToggleState(!bypassButton_.getToggleState(), juce::sendNotificationSync);
        return true;
    }
    return false;
}

void KhensuCopilotEditor::onLoadClicked()
{
    // LOW-13: the session list comes from khensu.db, which a checkpoint, an
    // AV scan or a slow disk can hold up - read it on the worker pool and
    // show the picker when it is back, never in the click handler.
    if (sessionListPending_) return; // a second click while it is read
    sessionListPending_ = true;
    juce::Component::SafePointer<KhensuCopilotEditor> safeThis(this);
    const bool queued = copilot::PluginWorkerPool::submitShort([safeThis] {
        auto sessions = CopilotAnalysisController::recentSessions();
        juce::MessageManager::callAsync([safeThis, sessions] {
            if (auto* self = safeThis.getComponent()) self->showSessionMenu(sessions);
        });
    });
    // No worker thread: the picker still offers the newest session.
    if (!queued) showSessionMenu({});
}

void KhensuCopilotEditor::showSessionMenu(const std::vector<std::pair<std::string, std::string>>& sessions)
{
    sessionListPending_ = false;
    // WF-8: choose which desktop session this instance follows; the choice is
    // saved with the plugin state, so a project reopens on the same session.
    juce::PopupMenu menu;
    const auto bound = processor_.boundSessionId();
    menu.addItem(1, TRANS("Newest desktop session"), true, bound.empty());
    if (!sessions.empty()) menu.addSeparator();
    for (size_t i = 0; i < sessions.size(); ++i)
        menu.addItem((int)i + 2, juce::String(juce::CharPointer_UTF8(sessions[i].second.c_str())), true,
                     sessions[i].first == bound);
    juce::Component::SafePointer<KhensuCopilotEditor> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&loadButton_),
                       [safeThis, sessions](int choice) {
                           auto* self = safeThis.getComponent();
                           if (self == nullptr || choice <= 0) return;
                           self->processor_.setBoundSessionId(choice == 1 ? std::string{}
                                                                         : sessions[(size_t)(choice - 2)].first);
                           self->startLoad();
                       });
}

void KhensuCopilotEditor::startLoad()
{
    loadButton_.setEnabled(false);
    statusLabel_.setText(TRANS("Analyzing..."), juce::dontSendNotification);
    statusLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::textMuted);
    suggestionPanel_.setLoading(true);

    juce::Component::SafePointer<KhensuCopilotEditor> safeThis(this);
    processor_.loadLastSessionAsync([safeThis]() {
        if (auto* self = safeThis.getComponent()) self->onAnalysisLoaded();
    });
}

void KhensuCopilotEditor::refreshFindings()
{
    AnalysisResult analysis;
    std::vector<Recommendation> recs;
    if (processor_.hasAnalysis()) processor_.getAnalysisSnapshot(analysis, recs);
    const copilot::IssueStateLookup stateOf = [this](const std::string& id) { return processor_.issueState(id); };
    suggestionsPage_.topFix_.setRecommendations(recs, stateOf);
    compactTopFix_.setRecommendations(recs, stateOf);
    compactFindings_.setFindings(copilot::topFindings(recs, stateOf, 3));
}

void KhensuCopilotEditor::onAnalysisLoaded()
{
    loadButton_.setEnabled(true);

    if (!processor_.hasAnalysis()) {
        statusLabel_.setText(TRANS("No session found in database"), juce::dontSendNotification);
        statusLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::statusWarn);
        suggestionPanel_.clearData();
        hookPanel_.clearData();
        refreshFindings();
        return;
    }

    AnalysisResult analysis;
    std::vector<Recommendation> recs;
    processor_.getAnalysisSnapshot(analysis, recs);

    if (analysis.has_python_analysis()) {
        const auto& hooks = analysis.python_data.hooks;
        hookPanel_.setData(hooks.hook_strength, hooks.hook_count, hooks.hook_density);
    } else {
        // Native-only pass succeeded but the deep (Python-service) analysis
        // didn't run or the service was unavailable - show the panel's real
        // empty state rather than a confident-looking all-zero reading.
        hookPanel_.clearData();
    }
    suggestionPanel_.setData(recs, [this](const std::string& recId) { return processor_.issueState(recId); });
    eqCurvePanel_.pushAnalysis(analysis);
    refreshFindings();

    statusLabel_.setText(TRANS("Loaded:") + " " + juce::String(recs.size()) + " " + TRANS("suggestions"),
                         juce::dontSendNotification);
    statusLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::statusGood);
}

void KhensuCopilotEditor::paint(juce::Graphics& g)
{
    // LOW-12: from the cache - the meters repaint at display rate over it.
    background_.draw(g, {getWidth(), getHeight()}, [this](juce::Graphics& bg) { paintBackground(bg); });
}

void KhensuCopilotEditor::paintBackground(juce::Graphics& g) const
{
    // LG-16: subtle static ambient liquid-teal studio wash (zero DAW animation cost).
    const auto b = getLocalBounds().toFloat();
    g.fillAll(PluginLookAndFeel::bgDark);
    if (!b.isEmpty() && PluginLookAndFeel::currentPalette() != PluginLookAndFeel::Palette::HighContrast) {
        juce::ColourGradient ambient(PluginLookAndFeel::accentTeal.withAlpha(0.065f), b.getWidth() * 0.14f,
                                     -b.getHeight() * 0.05f, juce::Colours::transparentBlack, b.getWidth() * 0.65f,
                                     b.getHeight() * 0.65f, true);
        g.setGradientFill(ambient);
        g.fillRect(b);
    }
    // Luminous hairline under the header.
    const int hy = compact_ ? kHeaderH - 4 : kHeaderH + kSubHeaderH;
    juce::ColourGradient hair(PluginLookAndFeel::textPrimary.withAlpha(0.06f), 0.0f, (float)hy,
                              PluginLookAndFeel::textPrimary.withAlpha(0.06f), b.getWidth(), (float)hy, false);
    hair.addColour(0.35, PluginLookAndFeel::accentTeal.withAlpha(0.18f));
    g.setGradientFill(hair);
    g.fillRect(0, hy, getWidth(), 1);
}

bool KhensuCopilotEditor::applySuggestion(const Recommendation& rec, bool requireSafe)
{
    // UX-10: what every parameter was before, for the strip's Undo.
    std::vector<float> before;
    for (auto* param : processor_.getParameters()) before.push_back(param->getValue());

    const auto result = processor_.applyLiveFix(rec, requireSafe);
    const auto& mapped = result.mapped;

    juce::StringArray appliedLines, manualLines;
    for (const auto& note : mapped.notes) appliedLines.add("  - " + juce::String(juce::CharPointer_UTF8(note.c_str())));
    for (const auto& key : mapped.unmappedKeys) {
        const auto it = rec.suggested_parameters.find(key);
        const float v = it != rec.suggested_parameters.end() ? it->second : 0.0f;
        manualLines.add("  - " + juce::String(parameter_labels::describe(key, v)));
    }

    juce::String details;
    if (!appliedLines.isEmpty())
        details << (result.applied ? TRANS("Applied to the built-in DSP chain (host-automatable, live under Amount):")
                                   : TRANS("Would apply to the built-in DSP chain:"))
                << "\n" << appliedLines.joinIntoString("\n") << "\n\n";
    if (!manualLines.isEmpty())
        details << TRANS("Dial these into the relevant device manually:") << "\n" << manualLines.joinIntoString("\n")
                << "\n\n";
    if (appliedLines.isEmpty() && manualLines.isEmpty())
        details << TRANS("This recommendation has no concrete parameter targets.") << "\n\n";
    details << TRANS("To record a fix as automation over its time span, select the finding in the Issues list "
                     "above and use Write as automation.");

    if (!result.applied) {
        // OVH-8: not safe to auto-apply (or nothing maps) - say why, and offer
        // Apply anyway when there is something to apply.
        const bool canOverride = requireSafe && !mapped.empty() && rec.safe_to_auto_apply == false;
        pendingOverride_ = canOverride ? std::optional<Recommendation>(rec) : std::nullopt;
        auto why = result.blockedReason.isNotEmpty() ? result.blockedReason : TRANS("No concrete parameter targets");
        if (!manualLines.isEmpty() && mapped.empty())
            why << " - " << manualLines.size() << " " << TRANS("to dial in by hand");
        showApplyStrip(why, details, false, canOverride);
        return false;
    }

    applyUndoSnapshot_ = std::move(before);
    pendingOverride_.reset();
    const int applied = static_cast<int>(mapped.mappedKeys.size());
    juce::String summary;
    summary << TRANS("Applied") << " " << applied << " " << (applied == 1 ? TRANS("parameter") : TRANS("parameters"));
    if (!manualLines.isEmpty()) summary << " - " << manualLines.size() << " " << TRANS("to dial in by hand");
    showApplyStrip(summary + " " + TRANS("(hover for details)"), details, true);
    return true;
}

bool KhensuCopilotEditor::applyAllFixes(const std::vector<Recommendation>& recs)
{
    std::vector<float> before;
    for (auto* param : processor_.getParameters()) before.push_back(param->getValue());
    const auto result = processor_.applyAllSafeFixes(recs);
    const auto& batch = result.batch;
    const auto details =
        applyBatchDetails(batch, TRANS("Applied to the built-in DSP chain (host-automatable, live under Amount):"));
    const int skipped = static_cast<int>(batch.skipped.size());
    if (!result.applied) {
        pendingOverride_.reset();
        showApplyStrip(TRANS("No open finding is both safe to apply automatically and renderable here") + " - "
                           + juce::String(skipped) + " " + TRANS("skipped") + " " + TRANS("(hover for details)"),
                       details, false);
        return false;
    }
    applyUndoSnapshot_ = std::move(before);
    pendingOverride_.reset();
    const int applied = static_cast<int>(batch.appliedIds.size());
    juce::String summary;
    summary << TRANS("Applied") << " " << applied << " " << (applied == 1 ? TRANS("fix") : TRANS("fixes"));
    if (skipped > 0) summary << " - " << skipped << " " << TRANS("skipped");
    showApplyStrip(summary + " " + TRANS("(hover for details)"), details, true);
    return true;
}

juce::String KhensuCopilotEditor::applyBatchDetails(const copilot::FixBatchResult& batch, const juce::String& appliedHeading)
{
    const auto utf8 = [](const std::string& s) { return juce::String(juce::CharPointer_UTF8(s.c_str())); };
    juce::String details;
    if (!batch.notes.empty()) {
        details << appliedHeading << "\n";
        for (const auto& note : batch.notes) details << "  - " << utf8(note) << "\n";
        details << "\n";
    }
    if (!batch.unmappedKeys.empty()) {
        details << TRANS("Dial these into the relevant device manually:") << "\n";
        for (const auto& key : batch.unmappedKeys) details << "  - " << utf8(key) << "\n";
        details << "\n";
    }
    if (!batch.skipped.empty()) {
        details << TRANS("Skipped:") << "\n";
        for (const auto& s : batch.skipped) details << "  - " << s.what << ": " << s.reason << "\n";
    }
    return details;
}

bool KhensuCopilotEditor::applyChainRecipe(const mixerchain::RecipeDspMapping& mapping)
{
    std::vector<float> before;
    for (auto* param : processor_.getParameters()) before.push_back(param->getValue());
    const auto batch = copilot::recipeBatch(mapping);
    const auto details = applyBatchDetails(batch, TRANS("Loaded into the built-in DSP chain (an approximation - load the "
                                                  "listed plugins for their exact character):"));
    const int skipped = static_cast<int>(batch.skipped.size());
    if (batch.values.empty()) {
        // Nothing maps: leave the chain as it is rather than switching it off.
        pendingOverride_.reset();
        showApplyStrip(TRANS("Nothing in this chain maps onto the built-in DSP") + " - " + juce::String(skipped) + " "
                           + TRANS("skipped") + " " + TRANS("(hover for details)"),
                       details, false);
        return false;
    }
    // One complete set: stages the recipe does not map are switched off (PLG-19).
    processor_.applyAiParameterSet(batch.values);
    applyUndoSnapshot_ = std::move(before);
    pendingOverride_.reset();
    const int loaded = static_cast<int>(batch.appliedIds.size());
    juce::String summary;
    summary << TRANS("Loaded") << " " << loaded << " " << (loaded == 1 ? TRANS("plugin") : TRANS("plugins")) << " "
            << TRANS("into the DSP chain");
    if (skipped > 0) summary << " - " << skipped << " " << TRANS("skipped");
    showApplyStrip(summary + " " + TRANS("(hover for details)"), details, true);
    return true;
}

void KhensuCopilotEditor::showApplyStrip(const juce::String& summary, const juce::String& details, bool canUndo,
                                         bool canOverride)
{
    applyStripLabel_.setText(summary, juce::dontSendNotification);
    applyStripLabel_.setTooltip(details);
    applyStripLabel_.setColour(juce::Label::textColourId,
                               canUndo ? PluginLookAndFeel::accentTeal : PluginLookAndFeel::textPrimary);
    applyStripLabel_.setVisible(true);
    applyUndoButton_.setVisible(canUndo);
    applyOverrideButton_.setVisible(canOverride);
    applyDismissButton_.setVisible(true);
    resized();
}

void KhensuCopilotEditor::undoLastApply()
{
    // One undo step of its own (UX2-6b).
    const copilot::ParamUndoHistory::ScopedTransaction step(processor_.undoHistory(), TRANS("Undo top fix"));
    // The live fix goes first, or putting fix_amount back would re-apply it.
    processor_.clearLiveFix();
    const auto params = processor_.getParameters();
    for (int i = 0; i < params.size() && i < (int)applyUndoSnapshot_.size(); ++i) {
        auto* param = params[i];
        const float before = applyUndoSnapshot_[(size_t)i];
        if (std::abs(param->getValue() - before) < 1.0e-6f) continue;
        param->beginChangeGesture(); // the host records the undo as an edit
        param->setValueNotifyingHost(before);
        param->endChangeGesture();
    }
    applyUndoSnapshot_.clear();
    applyStripLabel_.setText(TRANS("Undone - the parameters are back where they were"), juce::dontSendNotification);
    applyUndoButton_.setVisible(false);
}

void KhensuCopilotEditor::layoutApplyStrip(juce::Rectangle<int>& b)
{
    // UX-10: the apply strip, above the comparison strip while it shows.
    if (!applyStripLabel_.isVisible()) return;
    auto strip = b.removeFromBottom(28).reduced(kPad, 2);
    applyDismissButton_.setBounds(strip.removeFromRight(28));
    strip.removeFromRight(6);
    if (applyUndoButton_.isVisible()) {
        applyUndoButton_.setBounds(strip.removeFromRight(70));
        strip.removeFromRight(6);
    }
    if (applyOverrideButton_.isVisible()) {
        applyOverrideButton_.setBounds(strip.removeFromRight(110));
        strip.removeFromRight(6);
    }
    applyStripLabel_.setBounds(strip);
    b.removeFromBottom(2);
}

void KhensuCopilotEditor::layoutCompact(juce::Rectangle<int> b)
{
    auto header = b.removeFromTop(kHeaderH - 4).reduced(kPad, 6);
    titleLabel_.setFont(ui::Palette::uiFont(ui::studio::kBodySize + 1.0f, juce::Font::bold));
    titleLabel_.setBounds(header.removeFromLeft(130));
    bypassButton_.setBounds(header.removeFromRight(70));
    header.removeFromRight(6);
    viewButton_.setBounds(header.removeFromRight(60));
    header.removeFromRight(6);
    loadButton_.setBounds(header.removeFromRight(110));
    formatTag_.setBounds({});

    layoutFooter(b.removeFromBottom(30).reduced(kPad, 2));
    layoutApplyStrip(b);
    b.reduce(kPad, 0);
    b.removeFromTop(4);
    meterSection_.setBounds(b.removeFromTop(112));
    b.removeFromTop(6);
    compactTopFix_.setBounds(b.removeFromBottom(58));
    b.removeFromBottom(6);
    compactFindings_.setBounds(b);
}

void KhensuCopilotEditor::layoutFull(juce::Rectangle<int> b)
{
    // Row 1: title (+ format tag) ... Capture, Load, View, Bypass.
    auto header = b.removeFromTop(kHeaderH).reduced(kPad, 6);
    titleLabel_.setFont(ui::Palette::uiFont(ui::studio::kTitleSize, juce::Font::bold));
    titleLabel_.setBounds(header.removeFromLeft(140));
    if (formatTag_.isVisible()) {
        auto tag = header.removeFromLeft(khensu::ui::ExperimentalTag::preferredWidth() + 8);
        formatTag_.setBounds(tag.withSizeKeepingCentre(khensu::ui::ExperimentalTag::preferredWidth(),
                                                      khensu::ui::ExperimentalTag::kHeight));
    }
    bypassButton_.setBounds(header.removeFromRight(76));
    header.removeFromRight(6);
    viewButton_.setBounds(header.removeFromRight(64));
    header.removeFromRight(6);
    loadButton_.setBounds(header.removeFromRight(124));
    header.removeFromRight(6);
    captureButton_.setBounds(header.removeFromRight(116));

    // Row 2: presets | status ... auto-map, service health.
    auto sub = b.removeFromTop(kSubHeaderH).reduced(kPad, 3);
    presetBar_.setBounds(sub.removeFromLeft(juce::jmin(PresetBar::kPreferredWidth, sub.getWidth() * 3 / 5)));
    sub.removeFromLeft(kPad);
    serviceHealthLabel_.setBounds(sub.removeFromRight(juce::jmin(190, sub.getWidth() / 3)));
    sub.removeFromRight(8);
    mappingHudLabel_.setBounds(sub.removeFromRight(juce::jmin(120, sub.getWidth() / 2)));
    sub.removeFromRight(8);
    statusLabel_.setBounds(sub);

    b.removeFromTop(ui::studio::kGap);
    // Persistent meter strip - spans the full width, visible under every tab.
    const int meterH = getHeight() >= kLargeHeight ? 150 : getHeight() >= kMediumHeight ? 128 : 112;
    meterSection_.setBounds(b.removeFromTop(meterH).reduced(kPad, 0));
    b.removeFromTop(4);

    // Global Comparison Strip at bottom, with the reference and solo (ENH-10).
    layoutFooter(b.removeFromBottom(kFooterH).reduced(kPad, 4));
    b.removeFromBottom(2);
    layoutApplyStrip(b);
    tabs_.setBounds(b.reduced(kPad / 2, 0));
}

void KhensuCopilotEditor::layoutFooter(juce::Rectangle<int> footer)
{
    refButton_.setBounds(footer.removeFromLeft(52).reduced(1, 1));
    footer.removeFromLeft(4);
    soloButton_.setBounds(footer.removeFromLeft(compact_ ? 104 : 136).reduced(1, 1));
    footer.removeFromLeft(6);
    abBlendSlider_.setBounds(footer.removeFromLeft(compact_ ? 72 : 110).reduced(1, 4));
    footer.removeFromLeft(4);
    comparisonStrip_.setBounds(footer);
}

void KhensuCopilotEditor::showSoloMenu()
{
    using Mode = copilot::MonitorSolo::Mode;
    const auto current = processor_.getMonitorSolo();
    juce::PopupMenu menu;
    menu.addSectionHeader(TRANS("Monitoring solo (not saved, never rendered)"));
    for (int m = 0; m < copilot::MonitorSolo::kNumModes; ++m) {
        const auto mode = static_cast<Mode>(m);
        menu.addItem(m + 1, copilot::MonitorSolo::modeName(mode), true, mode == current);
        if (mode == Mode::Off || mode == Mode::Sub) menu.addSeparator();
    }
    juce::Component::SafePointer<KhensuCopilotEditor> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&soloButton_), [safeThis](int choice) {
        auto* self = safeThis.getComponent();
        if (self == nullptr || choice <= 0) return;
        self->processor_.setMonitorSolo(static_cast<copilot::MonitorSolo::Mode>(choice - 1));
        self->updateMonitorButtons();
    });
}

void KhensuCopilotEditor::updateMonitorButtons()
{
    using Mode = copilot::MonitorSolo::Mode;
    const auto mode = processor_.getMonitorSolo();
    const auto text = mode == Mode::Off ? TRANS("Solo: Off") : TRANS("Solo:") + " " + copilot::MonitorSolo::modeName(mode);
    if (soloButton_.getButtonText() != text) soloButton_.setButtonText(text);
    soloButton_.setToggleState(mode != Mode::Off, juce::dontSendNotification);
    const bool haveRef = processor_.getReference() != nullptr;
    refButton_.setEnabled(haveRef);
    refButton_.setToggleState(haveRef && processor_.isReferenceListening(), juce::dontSendNotification);
}

void KhensuCopilotEditor::resized()
{
    if (compact_)
        layoutCompact(getLocalBounds());
    else
        layoutFull(getLocalBounds());
    saveFreeSize();
}

void KhensuCopilotEditor::saveFreeSize()
{
    // LOW-16: the full view's size, saved with the instance. Not the
    // fixed Compact view, and not before the saved view has been restored
    // (the constructor's first layouts would overwrite it).
    if (!viewRestored_ || compact_ || getWidth() <= 0 || getHeight() <= 0) return;
    auto state = processor_.getEditorViewState();
    if (state.width == getWidth() && state.height == getHeight()) return;
    state.width = getWidth();
    state.height = getHeight();
    processor_.setEditorViewState(state);
}

void KhensuCopilotEditor::onCaptureClicked()
{
    using State = copilot::CaptureRecorder::State;
    auto& capture = processor_.capture();
    const auto state = capture.state();
    if (state == State::Armed || state == State::Recording) {
        capture.cancel();
        captureNote_ = TRANS("Capture cancelled");
        captureNoteTicks_ = 30;
        return;
    }
    const double bpm = processor_.getBpm() > 0.0f ? (double)processor_.getBpm() : 120.0;
    const double loopBeats = processor_.getLoopBeats();
    juce::PopupMenu menu;
    menu.addSectionHeader(TRANS("Capture to Khensu Mixing, from the next play"));
    menu.addItem(4, TRANS("4 bars"));
    menu.addItem(8, TRANS("8 bars"));
    menu.addItem(16, TRANS("16 bars"));
    menu.addItem(100, TRANS("The loop region") + (loopBeats > 0.0 ? " (" + juce::String(loopBeats / 4.0, 1) + " bars)"
                                                                 : " (" + TRANS("none set") + ")"),
                 loopBeats > 0.0);
    juce::Component::SafePointer<KhensuCopilotEditor> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&captureButton_),
                       [safeThis, bpm, loopBeats](int choice) {
                           auto* self = safeThis.getComponent();
                           if (self == nullptr || choice <= 0) return;
                           const double sr = self->processor_.getSampleRate();
                           const auto samples = choice == 100
                                                    ? plugin_capture::samplesForBeats(loopBeats, bpm, sr)
                                                    : plugin_capture::samplesForBars(choice, bpm, sr);
                           self->captureLabel_ = choice == 100 ? juce::String("loop") : juce::String(choice) + " bars";
                           // MED-16: the processor sends the finished capture
                           // (with or without this editor) under this name.
                           self->processor_.setCaptureLabel(self->captureLabel_);
                           const int channels = juce::jmax(1, self->processor_.getTotalNumInputChannels());
                           auto& recorder = self->processor_.capture();
                           // HIGH-04: capped at the session rate; a failed
                           // allocation is reported, never thrown.
                           if (!recorder.arm(samples, juce::jmin(2, channels), sr)) {
                               self->captureNote_ = captureArmFailureText(recorder.lastArmResult());
                               self->captureNoteTicks_ = 30;
                           }
                       });
}

juce::String KhensuCopilotEditor::captureArmFailureText(copilot::CaptureRecorder::ArmResult why)
{
    using Why = copilot::CaptureRecorder::ArmResult;
    switch (why) {
    case Why::TooLong: return TRANS("Too long (15 min max)");
    case Why::OutOfMemory: return TRANS("Not enough memory");
    case Why::Invalid: return TRANS("No tempo or rate yet");
    case Why::Busy:
    case Why::None:
    default: return TRANS("Capture busy");
    }
}

void KhensuCopilotEditor::updateCapture()
{
    using State = copilot::CaptureRecorder::State;
    auto& capture = processor_.capture();
    // MED-16: ONE path writes a finished capture - the processor's
    // sendFinishedCapture() (its 500 ms timer, with or without this editor).
    // Called here too only so the send starts without waiting for that
    // timer; both run on the message thread and the first one empties the
    // recorder, so a capture is never written twice.
    if (capture.state() == State::Done) processor_.sendFinishedCapture();
    const auto state = capture.state();
    // The processor's progress for the last capture ("Sending...", "Sent to
    // Khensu Mixing", "Capture failed"), also one that finished while the
    // editor was closed: lastCaptureStatusSerial_ starts at 0, so a status
    // set before this editor opened is shown once.
    if (const int serial = processor_.getCaptureStatusSerial(); serial != lastCaptureStatusSerial_) {
        lastCaptureStatusSerial_ = serial;
        const auto status = processor_.getCaptureStatus();
        if (status.isNotEmpty()) {
            captureNote_ = status;
            // "Sending..." stays until the result replaces it.
            captureNoteTicks_ = status == TRANS("Sending...") ? 1000 : 40;
        }
    }
    juce::String text = TRANS("Capture...");
    if (state == State::Armed)
        text = TRANS("Waiting for play");
    else if (state == State::Recording)
        text = TRANS("Capturing") + " " + juce::String(juce::roundToInt(capture.progress() * 100.0)) + "%";
    else if (captureNoteTicks_ > 0) {
        --captureNoteTicks_;
        text = captureNote_;
    }
    if (captureButton_.getButtonText() != text) captureButton_.setButtonText(text);
}

void KhensuCopilotEditor::timerCallback()
{
    updateCapture();
    presetBar_.refresh();
    suggestionsPage_.topFix_.refresh();
    compactTopFix_.refresh();
    // 1. Update service health label. Distinguishes "never seen the Khensu
    // Mixing desktop app this session" from "it was connected and dropped" -
    // the two point the user at different fixes (audit ARCH-05).
    switch (processor_.serviceHealthStatus()) {
        case ipc::ServiceHealthStatus::Connected:
            serviceHealthLabel_.setText(TRANS("Service: Connected"), juce::dontSendNotification);
            serviceHealthLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::textMuted);
            serviceHealthLabel_.setTooltip({});
            break;
        case ipc::ServiceHealthStatus::Lost:
            serviceHealthLabel_.setText(TRANS("Service: Disconnected"), juce::dontSendNotification);
            serviceHealthLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::statusBad);
            serviceHealthLabel_.setTooltip(TRANS("The Khensu Mixing service was connected and dropped."));
            break;
        case ipc::ServiceHealthStatus::NeverConnected:
            serviceHealthLabel_.setText(TRANS("Service: Not Started - open Khensu Mixing"), juce::dontSendNotification);
            serviceHealthLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::statusBad);
            serviceHealthLabel_.setTooltip(TRANS("Open Khensu Mixing on the desktop; it starts the analysis service."));
            break;
    }

    // 2. Update mapping HUD label
    int aiCount = 0;
    for (int i = 0; i < KhensuCopilotProcessor::kNumDspParams; ++i) {
        if (processor_.isAiSet(KhensuCopilotProcessor::kDspParamIds[static_cast<size_t>(i)])) {
            ++aiCount;
        }
    }
    if (aiCount > 0) {
        mappingHudLabel_.setText(TRANS("Auto-Map:") + " " + juce::String(aiCount) + " " + TRANS("params"),
                                 juce::dontSendNotification);
        mappingHudLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::accentTeal);
    } else {
        mappingHudLabel_.setText(TRANS("Auto-Map: Idle"), juce::dontSendNotification);
        mappingHudLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::textMuted);
    }

    // 3. Keep comparison strip synchronized with processor
    comparisonStrip_.selectMode(processor_.getAbMode());
    updateMonitorButtons(); // ENH-10
}

bool KhensuCopilotEditor::isInterestedInFileDrag(const juce::StringArray& files)
{
    if (files.isEmpty()) return false;
    juce::File file(files[0]);
    juce::String ext = file.getFileExtension().toLowerCase();
    return ext == ".wav" || ext == ".mp3" || ext == ".flac" || ext == ".m4a" || ext == ".aif" || ext == ".aiff";
}

void KhensuCopilotEditor::fileDragEnter(const juce::StringArray&, int, int) {}
void KhensuCopilotEditor::fileDragMove(const juce::StringArray&, int, int) {}
void KhensuCopilotEditor::fileDragExit(const juce::StringArray&) {}

void KhensuCopilotEditor::filesDropped(const juce::StringArray& files, int, int)
{
    if (files.isEmpty()) return;
    juce::String path = files[0];
    statusLabel_.setText(TRANS("Ingesting:") + " " + juce::File(path).getFileName(), juce::dontSendNotification);
    statusLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::accentTeal);
    suggestionPanel_.setLoading(true);

    juce::Component::SafePointer<KhensuCopilotEditor> safeThis(this);
    processor_.runInBackground([safeThis, path]() {
        try {
            // Job + short polls instead of a 60 s blocking request, so a
            // plugin unload (pool shouldExit) cancels it promptly (audit H3).
            const copilot::ShouldCancel shouldCancel = [] { return copilot::currentBackgroundJobShouldExit(); };
            const bool success = copilot::runFullIntakeCancellable(path, shouldCancel);
            if (shouldCancel()) return;
            if (success) {
                juce::MessageManager::callAsync([safeThis]() {
                    if (auto* self = safeThis.getComponent()) {
                        self->statusLabel_.setText(TRANS("Intake complete"), juce::dontSendNotification);
                        self->statusLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::accentTeal);
                        self->onLoadClicked();
                    }
                });
            } else {
                juce::MessageManager::callAsync([safeThis]() {
                    if (auto* self = safeThis.getComponent()) {
                        self->statusLabel_.setText(TRANS("Intake failed"), juce::dontSendNotification);
                        self->statusLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::statusBad);
                        self->suggestionPanel_.setLoading(false);
                    }
                });
            }
        } catch (...) {
            juce::MessageManager::callAsync([safeThis]() {
                if (auto* self = safeThis.getComponent()) {
                    self->statusLabel_.setText(TRANS("Intake failed (exception)"), juce::dontSendNotification);
                    self->statusLabel_.setColour(juce::Label::textColourId, PluginLookAndFeel::statusBad);
                    self->suggestionPanel_.setLoading(false);
                }
            });
        }
    });
}

} // namespace khensu
