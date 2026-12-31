#include "PlaybackTransportBar.h"
#include "../../IAppController.h"
#include "KhensuLookAndFeel.h"
#include "MonitorStateText.h"
#include "NavIcons.h"

namespace khensu {

// ---------------------------------------------------------------------------
// VectorIconButton Implementation
// ---------------------------------------------------------------------------

void VectorIconButton::paintButton(juce::Graphics& g, bool isMouseOver, bool isButtonDown)
{
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;
    const bool active = (type_ == IconType::Pause);
    auto b = getLocalBounds().toFloat().reduced(1.0f);

    // Subtle ambient teal glow behind active/hovered transport buttons.
    if (active || isMouseOver) {
        g.setColour(KhensuTheme::accentTeal.withAlpha(active ? 0.24f : 0.14f));
        g.fillEllipse(b.expanded(1.5f));
    }

    // Machined Liquid Glass round hardware button backplate.
    const auto topCol = isButtonDown ? KhensuTheme::bgVoid
                      : active       ? KhensuTheme::accentTeal.withAlpha(0.24f)
                      : isMouseOver  ? KhensuTheme::bgRaised.brighter(0.08f).withAlpha(0.88f)
                                     : KhensuTheme::bgSurface.withAlpha(0.75f);
    const auto botCol = isButtonDown ? KhensuTheme::bgVoid
                                     : KhensuTheme::bgVoid.withAlpha(active ? 0.72f : 0.85f);
    juce::ColourGradient fill(topCol, b.getCentreX(), b.getY(), botCol, b.getCentreX(), b.getBottom(), false);
    g.setGradientFill(fill);
    g.fillEllipse(b);

    // Top specular crescent glint.
    const auto specCol = KhensuTheme::specularWhite().withAlpha(light ? 0.45f : (isMouseOver ? 0.18f : 0.10f));
    juce::ColourGradient spec(specCol, b.getCentreX(), b.getY(), specCol.withAlpha(0.0f), b.getCentreX(),
                              b.getCentreY(), false);
    g.setGradientFill(spec);
    g.fillEllipse(b.reduced(1.5f));

    // Curved Fresnel rim.
    juce::ColourGradient rim(
        (active || isMouseOver) ? KhensuTheme::accentTeal.withAlpha(0.85f)
                                : KhensuTheme::specularWhite().withAlpha(light ? 0.70f : 0.22f),
        b.getTopLeft(), KhensuTheme::borderSubtle, b.getBottomRight(), false);
    g.setGradientFill(rim);
    g.drawEllipse(b, 1.15f);

    // Unified 24x24 vector icon geometry.
    auto iconArea = b.reduced(b.getWidth() * 0.26f);
    const auto iconCol = (active || isMouseOver) ? KhensuTheme::accentTeal : KhensuTheme::textPrimary;
    const auto icon = type_ == IconType::Play  ? nav_icons::Icon::Play
                    : type_ == IconType::Pause ? nav_icons::Icon::Pause
                                               : nav_icons::Icon::Stop;
    nav_icons::draw(g, icon, iconArea, iconCol, 1.6f);
}

// ---------------------------------------------------------------------------
// PlaybackTransportBar Implementation
// ---------------------------------------------------------------------------

// Cached palette colours for the transport, in one place (UI-01). The bar is
// on screen on every screen, so a stale palette here is permanently visible.
void PlaybackTransportBar::applyThemeColours()
{
    timeLabel_.setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    volumeSlider_.setColour(juce::Slider::trackColourId, KhensuTheme::bgVoid);
    volumeSlider_.setColour(juce::Slider::thumbColourId, KhensuTheme::textSecondary);
    undoButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::bgVoid);
    undoButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::textSecondary);
    redoButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::bgVoid);
    redoButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::textSecondary);
    monitorButton_.setColour(juce::TextButton::textColourOffId,
                             monitorBadge_.isNotEmpty() ? KhensuTheme::accentAmber : KhensuTheme::textSecondary);
}

PlaybackTransportBar::PlaybackTransportBar(IAppController& controller) : controller_(controller)
{
    setFocusContainerType(juce::Component::FocusContainerType::focusContainer);
    applyThemeColours();
    playPauseButton_.setTitle(TRANS("Play or pause"));
    playPauseButton_.setDescription(TRANS("Start or pause audio playback."));
    playPauseButton_.setHelpText(TRANS("Press Space or Return to start or pause playback."));
    playPauseButton_.setExplicitFocusOrder(1);
    stopButton_.setTitle(TRANS("Stop"));
    stopButton_.setDescription(TRANS("Stop audio playback and return to the beginning."));
    stopButton_.setExplicitFocusOrder(2);
    // Wire Play/Pause Button
    playPauseButton_.onClick = [this]() {
        if (controller_.playback().isPlaying()) {
            controller_.playback().pauseAudio();
        } else {
            controller_.playback().playAudio();
        }
        updateControls();
    };
    addAndMakeVisible(playPauseButton_);

    // Wire Stop Button
    stopButton_.onClick = [this]() {
        controller_.playback().stopAudio();
        updateControls();
    };
    addAndMakeVisible(stopButton_);

    // UX2-5: the waveform scrubber replaces the bare position slider.
    waveform_.setExplicitFocusOrder(3);
    addAndMakeVisible(waveform_);

    // Time readout label
    timeLabel_.setText("00:00 / 00:00", juce::dontSendNotification);
    timeLabel_.setTitle(TRANS("Playback time"));
    timeLabel_.setDescription(TRANS("Elapsed playback time and total duration."));
    timeLabel_.setFont(khensu::KhensuTheme::numericFont(khensu::KhensuTheme::kFontBody)); // UI-4: tabular
    timeLabel_.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(timeLabel_);

    // Volume slider (speaker vector icon is painted live in paint() to reflect level)
    volumeSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    volumeSlider_.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    volumeSlider_.setRange(0.0, 1.0, 0.01);
    volumeSlider_.setValue(kDefaultVolume, juce::dontSendNotification);
    volumeSlider_.setTitle(TRANS("Playback volume"));
    volumeSlider_.setDescription(TRANS("Adjust the playback volume."));
    volumeSlider_.setHelpText(TRANS("Use Left and Right arrows to adjust volume."));
    volumeSlider_.setExplicitFocusOrder(4);
    volumeSlider_.onValueChange = [this]() {
        controller_.playback().setPlaybackVolume(static_cast<float>(volumeSlider_.getValue()));
        repaint(volumeIconArea_);
    };
    // The initial level (kDefaultVolume) is applied by AppController's
    // constructor body, NOT here: this bar is constructed in AppController's
    // initializer list, so calling back into the controller now read members
    // that did not exist yet (an unconstructed std::string in
    // updatePlaybackGain) - an intermittent bad_alloc / heap-corruption crash
    // on launch.
    addAndMakeVisible(volumeSlider_);

    // Ritualized A/B comparison strip (kimi audit P1): replaces the small A/B
    // text buttons with Original/Processed/Δ/Blind + loudness-match indicator.
    comparisonStrip_.onAbToggled = [this](bool processed) {
        if (controller_.playback().isPlayingProcessed() != processed) controller_.playback().toggleAb();
        updateControls();
    };
    comparisonStrip_.onDeltaClicked = [this]() {
        if (controller_.playback().hasAbComparison()) controller_.renders().renderDeltaSolo({}, {});
    };
    comparisonStrip_.onAbxClicked = [this]() { controller_.shell().showAbxTrial(); };
    comparisonStrip_.onSnapshotSelected = [this](juce::String name) {
        // Switch the A/B "B" side to the selected render from history.
        for (int i = (int)controller_.renders().getAppliedRenderHistory().size() - 1; i >= 0; --i) {
            if (juce::File(controller_.renders().getAppliedRenderHistory()[(size_t)i]).getFileName() == name) {
                controller_.setAbProcessedPath(controller_.renders().getAppliedRenderHistory()[(size_t)i]);
                break;
            }
        }
    };
    comparisonStrip_.setComparisonAvailable(false);
    comparisonStrip_.setTitle(TRANS("A/B comparison"));
    comparisonStrip_.setDescription(TRANS("Switch between original, processed, delta, and blind audition modes."));
    comparisonStrip_.setExplicitFocusOrder(5);
    addAndMakeVisible(comparisonStrip_);

    // Undo/redo of applied copilot renders - audition history, not destructive
    // (each render is its own file on disk; these just switch what's loaded).
    undoButton_.setClickingTogglesState(false);
    undoButton_.setTitle(TRANS("Undo render"));
    undoButton_.setDescription(TRANS("Switch to the previous applied render."));
    undoButton_.setExplicitFocusOrder(6);
    undoButton_.onClick = [this]() {
        controller_.renders().undoRender();
        updateControls();
    };
    undoButton_.setVisible(false);
    addChildComponent(undoButton_);

    redoButton_.setClickingTogglesState(false);
    redoButton_.setTitle(TRANS("Redo render"));
    redoButton_.setDescription(TRANS("Switch to the next applied render."));
    redoButton_.setExplicitFocusOrder(7);
    redoButton_.onClick = [this]() {
        controller_.renders().redoRender();
        updateControls();
    };
    redoButton_.setVisible(false);
    addChildComponent(redoButton_);

    // WF-1: one app-wide "Start from" choice for every render (fix, EQ,
    // chain, mastering, chat). Read back in updateControls(), never set from
    // here: this bar is built before the controller's members exist.
    startFromBox_.addItem(TRANS("Start from current version"), 1);
    startFromBox_.addItem(TRANS("Start from original"), 2);
    startFromBox_.setSelectedId(1, juce::dontSendNotification);
    startFromBox_.setTitle(TRANS("Start renders from"));
    startFromBox_.setTooltip(TRANS("What the next fix or render processes: the current version, so fixes stack, "
                                   "or the original file."));
    startFromBox_.setExplicitFocusOrder(8);
    startFromBox_.onChange = [this] {
        controller_.renders().setRenderStart(startFromBox_.getSelectedId() == 2 ? IRenders::RenderStart::Original
                                                                                 : IRenders::RenderStart::CurrentVersion);
    };
    addChildComponent(startFromBox_);

    addChildComponent(meters_); // UI-5: shown with a session (updateControls)

    // STU-5: monitoring. A listening aid on the device output (after the A/B
    // match and the meters), never in a render or an export.
    monitorButton_.setButtonText(monitor_text::buttonText(IPlayback::MonitorMode::Full, false));
    monitorButton_.setTitle(TRANS("Monitoring"));
    monitorButton_.setTooltip(TRANS("Listen to the mono sum, the side signal or the sub below 120 Hz, or dim the "
                                    "output by 20 dB. Playback only: renders and exports are never affected."));
    monitorButton_.setExplicitFocusOrder(9);
    monitorButton_.onClick = [this] { showMonitorMenu(); };
    addAndMakeVisible(monitorButton_);

    startTimer(40); // 25 fps updates
}

PlaybackTransportBar::~PlaybackTransportBar() { stopTimer(); }

void PlaybackTransportBar::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds();

    // LG-10: frosted liquid-glass transport rail refracting the live smoke backdrop.
    auto* root = getTopLevelComponent();
    if (root != nullptr && root != this) {
        KhensuLookAndFeel::drawFrostedRail(g, bounds, root->getLocalBounds(),
                                           root->getLocalArea(this, bounds), true, false);
    } else {
        g.setColour(KhensuTheme::borderActive);
        g.drawHorizontalLine(0, 0.0f, (float)bounds.getWidth());
        g.setColour(KhensuTheme::bgBase.withAlpha(0.85f));
        g.fillRect(bounds.withTrimmedTop(1));
    }

    // Live vector speaker icon reflecting volume slider level (replaces OS emoji).
    if (!volumeIconArea_.isEmpty()) {
        const double vol = volumeSlider_.getValue();
        const auto volIcon = vol <= 0.005 ? nav_icons::Icon::VolumeMute
                           : vol < 0.35   ? nav_icons::Icon::VolumeLow
                           : vol < 0.72   ? nav_icons::Icon::VolumeMid
                                          : nav_icons::Icon::VolumeHigh;
        const auto col = vol <= 0.005 ? KhensuTheme::textTertiary : KhensuTheme::textSecondary;
        nav_icons::draw(g, volIcon, volumeIconArea_.toFloat().reduced(3.5f), col, 1.45f);
    }

    // STU-5: the monitoring badge - amber, so a forgotten Mono or Dim is
    // never mistaken for the mix.
    if (monitorBadge_.isNotEmpty() && !monitorBadgeArea_.isEmpty()) {
        const auto pill =
            monitorBadgeArea_.toFloat().withSizeKeepingCentre((float)monitorBadgeArea_.getWidth(), 22.0f);
        g.setColour(KhensuTheme::accentAmberDim);
        g.fillRoundedRectangle(pill, 11.0f);
        g.setColour(KhensuTheme::accentAmber);
        g.drawRoundedRectangle(pill.reduced(0.75f), 11.0f, 1.5f);
        g.setFont(KhensuTheme::uiFont(khensu::type::caption, juce::Font::bold));
        g.drawFittedText(monitorBadge_, pill.toNearestInt().reduced(6, 0), juce::Justification::centred, 1);
    }
}

void PlaybackTransportBar::showMonitorMenu()
{
    using Mode = IPlayback::MonitorMode;
    auto& playback = controller_.playback();
    const auto current = playback.monitorMode();
    juce::PopupMenu menu;
    const std::pair<Mode, juce::String> modes[] = {{Mode::Full, TRANS("Full (the mix)")},
                                                   {Mode::Mono, TRANS("Mono (L+R)/2")},
                                                   {Mode::Side, TRANS("Side (L-R)/2")},
                                                   {Mode::Sub, TRANS("Sub < 120 Hz")}};
    for (const auto& [mode, name] : modes) menu.addItem((int)mode + 1, name, true, mode == current);
    menu.addSeparator();
    menu.addItem(100, TRANS("Dim -20 dB"), true, playback.monitorDim());
    juce::Component::SafePointer<PlaybackTransportBar> self(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&monitorButton_), [self](int choice) {
        if (self == nullptr || choice == 0) return;
        auto& pb = self->controller_.playback();
        if (choice == 100)
            pb.setMonitorDim(!pb.monitorDim());
        else
            pb.setMonitorMode(static_cast<Mode>(juce::jlimit(0, 3, choice - 1)));
        self->updateControls();
    });
}

void PlaybackTransportBar::resized()
{
    auto b = getLocalBounds().reduced(8, 4);

    // Left controls: Play, Stop
    playPauseButton_.setBounds(b.removeFromLeft(36).withSizeKeepingCentre(28, 28));
    b.removeFromLeft(4);
    stopButton_.setBounds(b.removeFromLeft(36).withSizeKeepingCentre(28, 28));
    b.removeFromLeft(12);

    // Right controls: Start from, Redo, Undo, A/B comparison strip, then Volume slider
    if (b.getWidth() > 900) {
        startFromBox_.setBounds(b.removeFromRight(190).withSizeKeepingCentre(190, 26));
        b.removeFromRight(8);
    } else {
        startFromBox_.setBounds({});
    }
    // Wide enough for "Undo" / "Redo" at the 12 px floor (UX-4).
    redoButton_.setBounds(b.removeFromRight(52).withSizeKeepingCentre(52, 24));
    b.removeFromRight(2);
    undoButton_.setBounds(b.removeFromRight(52).withSizeKeepingCentre(52, 24));
    b.removeFromRight(8);
    // UI-6: A/B lives at the top of every session screen now; a second
    // strip here showed the same control twice. Kept (hidden) for the
    // listeners and the snapshot combo it still owns.
    comparisonStrip_.setBounds({});
    comparisonStrip_.setVisible(false);
    // UI-5: the compact meter rail.
    if (b.getWidth() > 700) {
        meters_.setBounds(b.removeFromRight(juce::jmin(400, b.getWidth() / 3)));
        b.removeFromRight(12);
    } else {
        meters_.setBounds({});
    }
    // STU-5: Monitor, with room for its badge beside it.
    if (b.getWidth() > 420) {
        monitorButton_.setBounds(b.removeFromRight(92).withSizeKeepingCentre(92, KhensuTheme::buttonHSmall));
        b.removeFromRight(6);
        monitorBadgeArea_ = b.getWidth() > 600 ? b.removeFromRight(170) : juce::Rectangle<int>();
        b.removeFromRight(monitorBadgeArea_.isEmpty() ? 6 : 12);
    } else {
        monitorButton_.setBounds({});
        monitorBadgeArea_ = {};
    }
    auto right = b.removeFromRight(150);
    volumeIconArea_ = right.removeFromLeft(24).withSizeKeepingCentre(24, 24);
    volumeSlider_.setBounds(right.withSizeKeepingCentre(right.getWidth(), 16));

    b.removeFromRight(16);

    // Center time counter
    timeLabel_.setBounds(b.removeFromRight(100));
    b.removeFromRight(12);

    // The waveform scrubber takes the rest of the row.
    waveform_.setBounds(b.withSizeKeepingCentre(b.getWidth(), juce::jmin(b.getHeight(), 34)));
}

void PlaybackTransportBar::timerCallback()
{
    const double pos = controller_.playback().getPlaybackPosition();
    const double dur = controller_.playback().getPlaybackDuration();

    waveform_.update();

    auto formatTime = [](double seconds) -> juce::String {
        if (seconds < 0.0) seconds = 0.0;
        const int min = (int)(seconds / 60.0);
        const int sec = (int)std::fmod(seconds, 60.0);
        return juce::String(min).paddedLeft('0', 2) + ":" + juce::String(sec).paddedLeft('0', 2);
    };

    timeLabel_.setText(formatTime(pos) + " / " + formatTime(dur), juce::dontSendNotification);
    updateControls();
}

void PlaybackTransportBar::updateControls()
{
    if (controller_.playback().isPlaying()) {
        playPauseButton_.setIconType(VectorIconButton::IconType::Pause);
        playPauseButton_.setTitle(TRANS("Pause"));
        playPauseButton_.setDescription(TRANS("Pause audio playback."));
    } else {
        playPauseButton_.setIconType(VectorIconButton::IconType::Play);
        playPauseButton_.setTitle(TRANS("Play"));
        playPauseButton_.setDescription(TRANS("Start audio playback."));
    }

    // UX-5: A / B / Delta / Blind mean nothing without a track.
    comparisonStrip_.setVisible(false); // UI-6: A/B is at the top of the session screens
    if (meters_.isVisible() != controller_.hasActiveSession()) meters_.setVisible(controller_.hasActiveSession());
    const bool ab = controller_.playback().hasAbComparison();
    comparisonStrip_.setComparisonAvailable(ab);
    if (ab) {
        comparisonStrip_.setMode(controller_.playback().isPlayingProcessed());
        // Loudness-match status: true once the processed render's LUFS has been
        // measured (the underlying setAbProcessedPath path does this in the
        // background). We show "matched" whenever a real measurement exists,
        // because toggleAb gain-matches to that measurement.
        comparisonStrip_.setLoudnessMatched(controller_.playback().abProcessedLufs().has_value(), {});
        // Populate snapshot combo from the render-tree history.
        // Rebuilt only when the history changes; the selection follows the
        // ACTUAL B side (DSK-12).
        std::vector<juce::String> snaps;
        for (const auto& p : controller_.renders().getAppliedRenderHistory())
            snaps.push_back(juce::File(p).getFileName());
        const auto bPath = controller_.playback().abProcessedPath();
        comparisonStrip_.setSnapshots(snaps, bPath.isNotEmpty() ? juce::File(bPath).getFileName() : juce::String());
    }

    // Undo/redo - visible whenever there's any render history at all (i.e.
    // there's something to undo OR something already undone to redo to).
    const bool canUndo = controller_.renders().canUndoRender();
    const bool canRedo = controller_.renders().canRedoRender();
    const bool showHistoryControls = canUndo || canRedo;
    undoButton_.setVisible(showHistoryControls);
    redoButton_.setVisible(showHistoryControls);
    undoButton_.setEnabled(canUndo);
    redoButton_.setEnabled(canRedo);
    undoButton_.setTooltip(canUndo ? TRANS("Undo: revert to") + " " + controller_.renders().describeRenderAt(-1)
                                   : TRANS("Nothing to undo"));
    redoButton_.setTooltip(canRedo ? TRANS("Redo: switch to") + " " + controller_.renders().describeRenderAt(1)
                                   : TRANS("Nothing to redo"));

    // STU-5: the monitoring state - button text and the amber badge.
    {
        const auto mode = controller_.playback().monitorMode();
        const bool dim = controller_.playback().monitorDim();
        const auto buttonText = monitor_text::buttonText(mode, dim);
        if (monitorButton_.getButtonText() != buttonText) monitorButton_.setButtonText(buttonText);
        const auto badge = monitor_text::badgeText(mode, dim);
        if (badge != monitorBadge_) {
            monitorBadge_ = badge;
            // The button turns amber too (a narrow window has no badge).
            monitorButton_.setColour(juce::TextButton::textColourOffId,
                                     badge.isNotEmpty() ? KhensuTheme::accentAmber : KhensuTheme::textSecondary);
            repaint(monitorBadgeArea_);
        }
    }

    // WF-1: the choice only matters once there is a version besides the
    // original (or the user already picked the original).
    const auto start = controller_.renders().renderStart();
    const bool showStartFrom = controller_.hasActiveSession() &&
                               (controller_.renders().currentRenderPath().isNotEmpty() ||
                                start == IRenders::RenderStart::Original);
    if (showStartFrom != startFromBox_.isVisible()) startFromBox_.setVisible(showStartFrom);
    const int wantId = start == IRenders::RenderStart::Original ? 2 : 1;
    if (startFromBox_.getSelectedId() != wantId) startFromBox_.setSelectedId(wantId, juce::dontSendNotification);
}

} // namespace khensu
