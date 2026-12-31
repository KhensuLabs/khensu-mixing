// desktop-app/Source/ui/Dashboard/DashboardScreen_Layout.cpp
// desktop-app/Source/ui/Dashboard/DashboardScreen.cpp
#include "../shared/GenreInUse.h"
#include "../shared/BandSoloChain.h"
#include "../shared/TimelineCache.h"
#include "DashboardScreen.h"
#include "../shared/PanelRunState.h"
#include "../shared/CardFindingRow.h"
#include "../shared/NoSessionPrompt.h"
#include "../../IAppController.h"
#include "../shared/KhensuLookAndFeel.h"
#include "../shared/PanelCard.h"
#include "../shared/FeatureMaturity.h"
#include "EssentialsSelection.h"
#include "FindingCardMap.h"
#include "../shared/UndoToast.h"
#include <khensu/targets/GenreEntry.h>
#include <khensu/recommendations/MixReportBuilder.h>
#include <khensu/recommendations/MixScorecard.h>
#include <khensu/recommendations/ScoreWeightProfile.h>
#include "WeightProfileOverlay.h"
#include <cmath>
#include <algorithm>
#include "../shared/KhensuTheme.h"
#include "../../session/AnalysisResultModel.h"
#include "../../analysis/ResultDerivedData.h"
#include <khensu/targets/GenreDatabase.h>
#include "DashboardCategory.h"
#include "VerdictModel.h"
#include "../shared/ServiceStatusText.h"
#include "../shared/ValueAnimator.h"

namespace khensu {

void DashboardScreen::layoutZone3()
{
    // Grid content width (scrollbar gutter = 16px)
    const int w = juce::jmax(0, viewport.getWidth() - 16);
    if (w == 0) return;

    const int gap = KhensuTheme::cardGap;
    int y = 0;

    const bool active = controller.hasActiveSession();
    const bool results = active && controller.hasAnalysis();

    // UX2-1, in reading order: the verdict (one number + "Fix this"), the
    // hero spectrum with the findings, the readiness breakdown, then the
    // detailed cards; the measurements and the editor below them.
    verdictCard_.setVisible(results);
    if (results) {
        verdictCard_.setBounds(0, y, w, KhensuVerdictCard::kHeight);
        y += KhensuVerdictCard::kHeight + gap;
    }

    hero_.setVisible(results);
    if (results) {
        // VIZ-P2: the strip under the spectrum is two rows (measurements,
        // then the findings), so the hero is taller than the spectrum alone.
        const int heroH = juce::jlimit(360, 460, w * 34 / 100);
        hero_.setBounds(0, y, w, heroH);
        y += heroH + gap;
    }

    // VIZ-2: where in the song, right under the spectrum.
    songTimeline_.setVisible(results);
    if (results) {
        const int tlH = juce::jlimit(320, 420, w * 28 / 100);
        songTimeline_.setBounds(0, y, w, tlH);
        y += tlH + gap;
    }

    // The readiness breakdown (Mix Craft, with the weighting it is scored
    // under) beside the Summary - the verdict above carries the one number.
    mixCraft_.setVisible(active);
    weightProfileCombo_.setVisible(active);
    summary_.setVisible(active);
    if (active) {
        const int col1W = w * 58 / 100;
        const int col2W = w - col1W - gap;
        const int rowH = mixCraft_.preferredHeight();
        mixCraft_.setBounds(0, y, col1W, rowH);
        weightProfileCombo_.setBounds(mixCraft_.weightControlArea() + mixCraft_.getPosition());
        weightProfileCombo_.toFront(false);
        summary_.setBounds(col1W + gap, y, col2W, rowH);
        y += rowH + gap;
    }

    // Detailed cards: the category tabs (Essentials by default) and the grid.
    // ENH-7: the caption and, on its right, the view row (Essentials | All
    // cards | More views). Order and per-card visibility come from the
    // current Dashboard Layout (applyWorkspaceLayout()).
    detailCaption_.setVisible(active);
    for (juce::Component* c : std::initializer_list<juce::Component*>{&viewCaption_, &essentialsViewButton_,
                                                                      &allViewButton_, &moreViewsButton_})
        c->setVisible(active);
    if (active) {
        auto row = juce::Rectangle<int>(0, y + KhensuTheme::sp2, w, KhensuTheme::buttonH);
        const auto font = KhensuTheme::uiFont(type::body);
        auto widthFor = [&font](const juce::TextButton& b) {
            return juce::GlyphArrangement::getStringWidthInt(font, b.getButtonText()) + 28;
        };
        const int moreW = juce::jmax(widthFor(moreViewsButton_), 110);
        moreViewsButton_.setBounds(row.removeFromRight(moreW));
        row.removeFromRight(KhensuTheme::sp1);
        allViewButton_.setBounds(row.removeFromRight(widthFor(allViewButton_)));
        row.removeFromRight(KhensuTheme::sp1);
        essentialsViewButton_.setBounds(row.removeFromRight(widthFor(essentialsViewButton_)));
        row.removeFromRight(KhensuTheme::sp2);
        viewCaption_.setBounds(row.removeFromRight(48));
        detailCaption_.setBounds(row);
        y += KhensuTheme::buttonH + KhensuTheme::sp2 + gap;
    }

    const bool essentialsOnly = (activeZone3Category_ == "Essentials");
    // CUT-3: "All" leaves out the song insights; they show only on their own tab.
    std::vector<juce::Component*> activePanels;
    std::map<juce::Component*, std::string> activeIds;
    for (const auto& id : zone3Order_) {
        if (zone3Visibility_.count(id) && !zone3Visibility_.at(id)) continue;
        if (!essentialsOnly && !dashboard_category::shownInTab(activeZone3Category_, id, showAdvancedCards_))
            continue; // OVH-7: advanced cards join "All" only when shown
        if (essentialsOnly && std::find(essentialIds_.begin(), essentialIds_.end(), id) == essentialIds_.end())
            continue;
        if (dock_ != nullptr && dock_->isPoppedOut(id)) continue; // lives in its own window
        if (auto* p = panelById(id)) {
            activePanels.push_back(p);
            activeIds[p] = id;
        }
    }

    // Update visibility dynamically (floating panels are owned by their window)
    for (size_t i = 0; i < zone3Panels_.size(); ++i) {
        auto* p = zone3Panels_[i];
        if (i < zone3PanelIds_.size() && groupOfMember_.count(zone3PanelIds_[i]) != 0) continue; // its group shows it
        if (dock_ != nullptr && i < zone3PanelIds_.size() && dock_->isPoppedOut(zone3PanelIds_[i])) continue;
        bool isActive = std::find(activePanels.begin(), activePanels.end(), p) != activePanels.end();
        p->setVisible(controller.hasActiveSession() && isActive);
    }
    for (auto& g : cardGroups_) {
        const bool isActive = std::find(activePanels.begin(), activePanels.end(), g.get()) != activePanels.end();
        g->setVisible(controller.hasActiveSession() && isActive);
    }

    {
        const int cols = 2;
        const int cardH = 260;
        const int cardW = (w - gap) / cols;
        int x = 0, col = 0;
        int rowMaxH = 0;
        // Buffered so every card in a row can be stretched to the row's
        // tallest card once that height is known - previously each card kept
        // its own requested height, so e.g. Memorability (260px) next to the
        // taller Structural panel (300px) left a bare 40px gap under
        // Memorability before the next row started (the "empty box"
        // Dashboard fix).
        std::vector<std::pair<juce::Component*, juce::Rectangle<int>>> rowCards;

        auto flushRow = [&]() {
            // A row interrupted by a full-width panel (or the final row, if
            // the panel count is odd) can leave exactly one card in
            // rowCards. Rather than draw it at half width with a blank cell
            // beside it, stretch it to the full row width - this is the
            // "empty box" gap reported above/below Reference Compare,
            // Chord Progression, and Heaviness.
            bool soloRow = rowCards.size() == 1;
            for (auto& [p, r] : rowCards)
                p->setBounds(r.getX(), r.getY(), soloRow ? w : r.getWidth(), rowMaxH);
            rowCards.clear();
        };

        for (auto* p : activePanels) {
            const bool wide = (p == &mixNotes_);
            if (wide && col != 0) {
                flushRow();
                col = 0;
                y += rowMaxH + gap;
                x = 0;
                rowMaxH = 0;
            }

            int pw = wide ? w : cardW;
            int ph = cardH;
            if (auto* group = dynamic_cast<CardGroup*>(p)) {
                ph = group->preferredHeight();
            } else if (wide) {
                ph = cardH + 60;
            } else if (p == &translation_) {
                ph = 360; // give environmental matrix plenty of room!
            } else if (p == &structural_ || p == &hooks_ || p == &chords_ || p == &spatialAudio_ ||
                       p == &drumPattern_ || p == &loudnessCurve_ || p == &grooveTiming_ || p == &harmonyTimeline_) {
                ph = 300; // timeline/chords panels and the 3D spatial-audio scene need more height
            } else if (p == &taxonomyEnergy_ || p == &taxonomyMasking_) {
                ph = 300; // 9 bucket rows / 8 collision rows need the extra height
            } else if (p == &aiArtifacts_) {
                ph = 360; // verdict + 9-service checklist + clipping + summary
            }
            if (dock_ != nullptr) ph = dock_->state().heightFor(activeIds[p], ph); // user-resized

            rowMaxH = juce::jmax(rowMaxH, ph);
            rowCards.emplace_back(p, juce::Rectangle<int>(x, y, pw, ph));

            if (wide) {
                flushRow();
                y += ph + gap;
                x = 0;
                col = 0;
                rowMaxH = 0;
            } else {
                if (++col >= cols) {
                    flushRow();
                    col = 0;
                    x = 0;
                    y += rowMaxH + gap;
                    rowMaxH = 0;
                } else {
                    x += cardW + gap;
                }
            }
        }
        if (col != 0) {
            flushRow();
            y += rowMaxH + gap;
        }
    }

    // Core measurements: the five headline tiles and the primary panels.
    measurementsCaption_.setVisible(active);
    if (active) {
        y += KhensuTheme::sp2;
        measurementsCaption_.setBounds(0, y, w, 28);
        y += 28 + KhensuTheme::sp2;
    }
    {
        const int tileH = 88;
        const int tileW = (w - 4 * gap) / 5;
        int tx = 0;
        // VIZ-P1: the hero's tiles are the one place for the analysed values;
        // this second row repeated them, so it stays hidden.
        juce::ignoreUnused(tileH, tileW, tx);
        for (auto* t : {&tileIntLufs_, &tileTruePeak_, &tileDynamicRange_, &tilePhase_, &tileClipping_})
            t->setVisible(false);
    }
    {
        for (juce::Component* p :
             std::initializer_list<juce::Component*>{&spectral_, &loudness_, &dynamics_, &stereo_, &fingerprint_})
            p->setVisible(active);
        const int col1W = w * 55 / 100;
        const int col2W = w - col1W - gap;
        const int rightX = col1W + gap;
        // Fixed heights sized to what each panel needs to draw its meters.
        const int spectralH = 380;
        const int loudnessH = 230;
        const int dynamicsH = 340; // fits the crest-factor distribution histogram
        const int leftColH = spectralH + gap + loudnessH + gap + dynamicsH;
        spectral_.setBounds(0, y, col1W, spectralH);
        loudness_.setBounds(0, y + spectralH + gap, col1W, loudnessH);
        dynamics_.setBounds(0, y + spectralH + gap + loudnessH + gap, col1W, dynamicsH);
        const int halfH = (leftColH - gap) / 2;
        stereo_.setBounds(rightX, y, col2W, halfH);
        fingerprint_.setBounds(rightX, y + halfH + gap, col2W, halfH);
        if (active) y += leftColH + gap;
    }

    // The waveform & spectrogram editor: a collapsible section (UX2-1).
    {
        const bool floating = dock_ != nullptr && dock_->isPoppedOut("waveform_editor");
        waveformToggle_.setVisible(active && !floating);
        if (active && !floating) {
            waveformToggle_.setBounds(0, y, juce::jmin(w, 300), KhensuTheme::buttonH);
            y += KhensuTheme::buttonH + gap;
        }
        if (!floating) waveformEditor_.setVisible(active && waveformOpen_);
        if (!floating && waveformEditor_.isVisible()) {
            const int editorH = dock_ != nullptr ? dock_->state().heightFor("waveform_editor", 300) : 300;
            waveformEditor_.setBounds(0, y, w, editorH);
            y += editorH + gap;
        }
    }

    grid.setSize(w, active ? y : 0); // no session: nothing to scroll (UX-5)

    // Shimmer overlays track their card's bounds so the sweep animation
    // lines up once shown, but visibility itself is NOT set here - it's
    // owned entirely by ShimmerComponent::start()/stop() (called from
    // updateHeader() based on the real isPartial loading state). This used
    // to unconditionally force shimmerX_.setVisible(x_.isVisible()) on every
    // layout pass, which reran after every stop() call and permanently
    // re-showed the shimmer the instant the real panel became visible -
    // independent of whether analysis had actually finished - permanently
    // hiding Hooks/Structural Flow/Translation/Mix Notes behind an opaque
    // loading placeholder forever once a session was loaded.
    if (hooks_.isVisible()) shimmerHooks_.setBounds(hooks_.getBounds());
    if (structural_.isVisible()) shimmerStructural_.setBounds(structural_.getBounds());
    if (translation_.isVisible()) shimmerTranslation_.setBounds(translation_.getBounds());
    if (mixNotes_.isVisible()) shimmerMixNotes_.setBounds(mixNotes_.getBounds());
}

void DashboardScreen::paint(juce::Graphics& g)
{
    // UI-7: no playhead in the backdrop - playback position shows on the
    // transport and the waveform only.
    KhensuLookAndFeel::drawGlassmorphicBackground(g, getLocalBounds(), controller.playback().getWaveformPeaks());
}

void DashboardScreen::resized()
{
    auto b = getLocalBounds().reduced(KhensuTheme::panelPadding, KhensuTheme::sp2);

    // Fixed header - always visible, never scrolls
    auto headerArea = b.removeFromTop(KhensuTheme::headerH);
    // Clamped (DSK-16): a header narrower than the fixed 525 px of controls
    // used to hand the title a NEGATIVE width.
    // UX2-3: the engine status at the width its words need, never ellipsized.
    snapshotsButton_.setBounds(headerArea.removeFromRight(110).reduced(2, 4));
    compareToggleButton_.setBounds(headerArea.removeFromRight(92).reduced(2, 4));
    headerArea.removeFromRight(KhensuTheme::sp3);
    serviceHealthWidget_.setBounds(headerArea.removeFromRight(ServiceHealthWidget::preferredWidth()).reduced(0, 6));
    headerArea.removeFromRight(KhensuTheme::sp3);
    titleLabel.setBounds(headerArea);

    auto statusRow = b.removeFromTop(26); // was 18px - sub-Fitts tap targets
    overflowButton_.setBounds(statusRow.removeFromRight(32));
    statusRow.removeFromRight(6);
    timelineToggleButton_.setBounds(statusRow.removeFromRight(112));
    statusRow.removeFromRight(6);
    if (completenessBadge_.isVisible()) {
        completenessBadge_.setBounds(statusRow.removeFromRight(84));
        statusRow.removeFromRight(12);
    }
    if (shortcutLegendLabel_.isVisible()) {
        shortcutLegendLabel_.setBounds(statusRow.removeFromRight(260));
        statusRow.removeFromRight(6);
    }
    if (btnRerunDeep_.isVisible()) {
        btnRerunDeep_.setBounds(statusRow.removeFromRight(160).reduced(2, 2));
        statusRow.removeFromRight(6);
    }
    statusLabel.setBounds(statusRow);
    b.removeFromTop(KhensuTheme::sp2);

    // Modal overlays cover the whole screen and must stay above every panel.
    // Being added last only puts them on top *at creation*; any later
    // addAndMakeVisible or toFront by another child would bury them, so assert
    // the z-order here rather than relying on child-list order (P1 #20).
    if (weightEditorOverlay_) {
        weightEditorOverlay_->setBounds(getLocalBounds());
        weightEditorOverlay_->toFront(false);
    }
    if (layoutEditorOverlay_) {
        layoutEditorOverlay_->setBounds(getLocalBounds());
        layoutEditorOverlay_->toFront(false);
    }

    if (conflictBanner_.isVisible()) {
        conflictBanner_.setBounds(b.removeFromTop(28));
        b.removeFromTop(KhensuTheme::sp2);
    }
    if (pipelineProgress_.isVisible()) {
        pipelineProgress_.setBounds(b.removeFromTop(48));
        b.removeFromTop(KhensuTheme::sp2);
    }

    const bool active = controller.hasActiveSession();

    // Viewport (or, in Timeline mode, the Issue Heatmap) fills the space below
    // the header. WarningLabel is a transparent text overlay drawn on the
    // same area when inactive.
    viewport.setBounds(b);
    issueHeatmap_.setBounds(b);
    viewport.setVisible(!showTimeline_);
    issueHeatmap_.setVisible(showTimeline_ && active);

    if (!active) {
        warningLabel.setText(no_session::message(), juce::dontSendNotification);
        warningLabel.setJustificationType(juce::Justification::centred);
        warningLabel.setVisible(true);
        warningLabel.setBounds(b);
        loadTrackButton_.setVisible(true);
        loadTrackButton_.setBounds(no_session::loadButtonBounds(b));

        for (auto* t : {&tileIntLufs_, &tileTruePeak_, &tileDynamicRange_, &tilePhase_, &tileClipping_}) {
            t->setMetric(t->currentLabel(), "-", {}, BadgeStatus::Neutral);
            t->setVisible(false); // UX-5: no "--" tiles posing as readings
        }

        mixCraft_.clear();
        verdictCard_.setEmpty();
        spectral_.setVisible(false);
        loudness_.setVisible(false);
        dynamics_.setVisible(false);
        stereo_.setVisible(false);
        fingerprint_.setVisible(false);
        summary_.setVisible(false);
        for (auto* p : zone3Panels_)
            p->setVisible(false);
    } else {
        warningLabel.setVisible(false);
        loadTrackButton_.setVisible(false);
        // layoutZone3() owns every section's visibility (UX2-1).
    }

    layoutZone3();
}

void DashboardScreen::saveDockState()
{
    if (dock_ == nullptr || !prefsLoaded_) return; // never overwrite the saved state before it was read
    writePreferenceAsync(kDockStatePrefKey, juce::JSON::toString(dock_->state().toVar(), true).toStdString());
}

void DashboardScreen::visibilityChanged()
{
    if (isVisible()) restorePoppedOutPanels();
    if (isVisible()) {
        // PERF-5: re-push (about 32 setData calls) only when the published
        // result changed since the panels last saw it.
        const bool has = controller.hasAnalysis();
        const auto pushed = std::make_pair(has, controller.analysis().analysisVersion());
        if (pushed != lastPushed_) {
            if (has)
                pushDataToPanels(controller.currentAnalysis());
            else
                pushDataToPanels(AnalysisResult{});
        }
        updateHeader();
    }
}

void DashboardScreen::openWeightEditor()
{
    std::string profileGenreId = "default";
    juce::String genreLabel = "Default";
    const int selId = weightProfileCombo_.getSelectedId();
    if (selId > 1) {
        const auto& allGenres = controller.genreDatabase().listAll();
        const size_t genreIndex = static_cast<size_t>(selId - 2);
        if (genreIndex < allGenres.size()) {
            profileGenreId = allGenres[genreIndex].id;
            genreLabel = juce::String(allGenres[genreIndex].name);
        }
    } else {
        if (controller.hasActiveSession()) {
            const auto& target = controller.getActiveSession()->target;
            if (auto g = controller.genreDatabase().findById(target.primary_genre)) {
                profileGenreId = g->id;
                genreLabel = juce::String(g->name);
            }
        }
    }
    const juce::String genreId = juce::String(profileGenreId);

    ScoreWeightProfile weights;
    if (auto* fm = controller.analysis().getFeedbackManager()) weights.loadFromDatabase(*fm, genreId.toStdString());

    auto* overlay = new WeightProfileOverlay(weights, genreLabel);
    weightEditorOverlay_.reset(overlay);
    overlay->onSave = [this, genreId](const ScoreWeightProfile& saved) {
        if (auto* fm = controller.analysis().getFeedbackManager()) saved.saveToDatabase(*fm, genreId.toStdString());
        weightEditorOverlay_.reset();
        resized();
        // New weights: the shared derived data must be recomputed.
        if (controller.hasAnalysis()) controller.analysis().analysisModel().setResult(controller.currentAnalysis());
    };
    overlay->onCancel = [this] {
        weightEditorOverlay_.reset();
        resized();
    };
    addAndMakeVisible(*weightEditorOverlay_);
    weightEditorOverlay_->setBounds(getLocalBounds());
}

void DashboardScreen::openLayoutEditor()
{
    // DSK-20: list the saved layouts off the message thread, then open.
    auto sm = controller.sessions().sessionManagerPtr();
    if (sm == nullptr) return;
    juce::Component::SafePointer<DashboardScreen> safe(this);
    controller.runInBackground([sm, safe] {
        auto savedKeys = sm->listUserPreferenceKeysWithPrefix("dashboard_layout_");
        std::vector<juce::String> savedNames;
        for (const auto& key : savedKeys) {
            const auto name = juce::String(key).fromFirstOccurrenceOf("dashboard_layout_", false, false);
            if (name != "active") savedNames.push_back(name); // the working layout is not a preset
        }
        juce::MessageManager::callAsync([safe, savedNames] {
            if (auto* self = safe.getComponent()) self->openLayoutEditorWith(savedNames);
        });
    });
}

void DashboardScreen::openLayoutEditorWith(const std::vector<juce::String>& savedNames)
{
    std::vector<std::pair<std::string, juce::String>> idsAndLabels;
    for (const auto& id : zone3Order_)
        idsAndLabels.push_back({id, panelLabel(id)});

    auto* overlay = new DashboardLayoutPanel(
        idsAndLabels, zone3Visibility_,
        controller.shell().getReportMode() == ReportMode::EngineerDetail ? "engineer" : "client",
        builtInLayoutPresets(), savedNames);
    layoutEditorOverlay_.reset(overlay);

    overlay->onApply = [this](const WorkspaceLayout& layout) {
        const auto before = currentLayout(); // UXR-9
        applyWorkspaceLayout(layout);
        const auto after = currentLayout();
        if (after.panelOrder != before.panelOrder || after.panelVisibility != before.panelVisibility ||
            after.reportMode != before.reportMode)
            offerCardUndo(TRANS("Card layout changed"), before);
    };
    overlay->onRequestSavedLayout = [this, overlay](const juce::String& name) {
        auto sm = controller.sessions().sessionManagerPtr();
        if (sm == nullptr) return;
        juce::Component::SafePointer<DashboardLayoutPanel> safeOverlay(overlay);
        const std::string key = ("dashboard_layout_" + name).toStdString();
        controller.runInBackground([sm, key, safeOverlay] {
            auto result = sm->getUserPreference(key);
            if (!result.is_ok()) return;
            const juce::String json(result.value());
            juce::MessageManager::callAsync([safeOverlay, json] {
                if (auto* o = safeOverlay.getComponent()) o->loadExternalLayout(WorkspaceLayout::fromJson(json));
            });
        });
    };
    overlay->onSaveAs = [this](const juce::String& name, const WorkspaceLayout& layout) {
        writePreferenceAsync(("dashboard_layout_" + name).toStdString(), layout.toJson().toStdString());
    };
    overlay->onClose = [this] {
        layoutEditorOverlay_.reset();
        resized();
    };

    addAndMakeVisible(*layoutEditorOverlay_);
    layoutEditorOverlay_->setBounds(getLocalBounds());
}

void DashboardScreen::toggleConfidenceOverlay(bool enabled)
{
    confidenceOverlayEnabled_ = enabled;
    for (auto* p : zone3Panels_)
        if (auto* card = dynamic_cast<PanelCard*>(p)) card->setConfidenceOverlayEnabled(confidenceOverlayEnabled_);
    writePreferenceAsync("dashboard_confidence_overlay", confidenceOverlayEnabled_ ? "1" : "0");
}

void DashboardScreen::setupTileContextMenus()
{
    struct TileMeta {
        MetricTileComponent* tile;
        const char* name;
        const char* blurb;
    };
    const TileMeta metas[] = {
        {&tileIntLufs_, "Integrated LUFS",
         "Overall perceived loudness across the whole track (K-weighted). Streaming platforms target around -14 LUFS."},
        {&tileTruePeak_, "True Peak",
         "The highest inter-sample peak level. Above -1 dBTP risks clipping when the file is transcoded to a lossy "
         "codec."},
        {&tileDynamicRange_, "Dynamic Range",
         "EBU-style macro-dynamics: how much the track's loud and quiet passages differ. Very low values indicate "
         "heavy limiting."},
        {&tilePhase_, "Phase",
         "Stereo phase/correlation health - negative values risk cancellation when the mix is folded to mono."},
        {&tileClipping_, "Clipping", "Whether inter-sample or digital clipping was detected anywhere in the file."},
    };

    for (const auto& m : metas) {
        m.tile->onExplain = [this, name = juce::String(m.name), blurb = juce::String(m.blurb)] {
            controller.showExplainer(name, "Metric", blurb);
        };
        m.tile->onAddToReadinessWeighting = [this] { openWeightEditor(); };
    }

    // Only Integrated LUFS has per-session historical data available
    // (SessionManager::AnalysisSummary doesn't track true peak/DR/phase/
    // clipping/readiness per session) - the other tiles leave this unset so
    // their menu item is honestly greyed out instead of faking a comparison.
    tileIntLufs_.onCompareToLastSession = [this] {
        if (!controller.hasAnalysis()) return;
        // DSK-20: the history read runs off the message thread.
        auto sm = controller.sessions().sessionManagerPtr();
        if (sm == nullptr) return;
        juce::Component::SafePointer<DashboardScreen> safe(this);
        controller.runInBackground([sm, safe, &work = controller] {
            auto res = sm->listRecentAnalysisSummaries(2);
            const bool loadFailed = res.is_err();
            auto summaries = res.is_ok() ? res.value() : std::vector<SessionManager::AnalysisSummary>{};
            postIfCurrent(safe, work, [loadFailed, summaries](DashboardScreen& panel) {
                if (!panel.controller.hasAnalysis()) return;
                panel.showCompareToLastSession(summaries, loadFailed);
            });
        });
    };
}

void DashboardScreen::showCompareToLastSession(const std::vector<SessionManager::AnalysisSummary>& summaries,
                                               bool loadFailed)
{
    {
        if (summaries.size() < 2) {
            // Distinguish a genuine "nothing to compare" from a failed DB read
            // (audit CQ-05) - the empty vector alone is ambiguous.
            controller.showExplainer(TRANS("Integrated LUFS"), TRANS("Compare to Last Session"),
                                     loadFailed
                                         ? TRANS("Couldn't read past sessions from the database - the comparison is "
                                                 "unavailable right now, not necessarily empty.")
                                         : TRANS("No previous session with saved analysis to compare against."));
            return;
        }
        const float lastLufs = summaries[1].lufs_integrated;
        const float curLufs = controller.currentAnalysis().loudness.lufs_integrated;
        std::vector<MetricDiffTable::Row> rows;
        const double delta = curLufs - lastLufs;
        MetricDiffTable::Row r{
            TRANS("Integrated LUFS"), juce::String(lastLufs, 1) + " LUFS", juce::String(curLufs, 1) + " LUFS",
            (delta >= 0 ? "+" : "") + juce::String(delta, 1) + " dB", khensu::KhensuTheme::textPrimary};
        r.hasNumeric = true;
        r.numA = lastLufs;
        r.numB = curLufs;
        r.rangeMin = -30.0;
        r.rangeMax = 0.0;
        rows.push_back(std::move(r));
        controller.shell().showMetricDiff(TRANS("Integrated LUFS"), std::move(rows), TRANS("Last Session"),
                                          TRANS("Current"));
    }
}

juce::Component* DashboardScreen::panelById(const std::string& id) const
{
    if (auto* g = groupById(canonicalId(id))) return g;
    for (size_t i = 0; i < std::min(zone3PanelIds_.size(), zone3Panels_.size()); ++i)
        if (zone3PanelIds_[i] == id) return zone3Panels_[i];
    return nullptr;
}

std::vector<std::pair<juce::String, juce::Component*>> DashboardScreen::groupCardsForDiagnostics()
{
    activeZone3Category_ = "All";
    updateViewButtons();
    layoutZone3();
    std::vector<std::pair<juce::String, juce::Component*>> out;
    for (auto& g : cardGroups_)
        out.push_back({juce::String(g->id()), g.get()});
    return out;
}

CardGroup* DashboardScreen::groupById(const std::string& id) const
{
    for (const auto& g : cardGroups_)
        if (g->id() == id) return g.get();
    return nullptr;
}

std::string DashboardScreen::canonicalId(const std::string& id) const
{
    const auto it = groupOfMember_.find(id);
    return it != groupOfMember_.end() ? it->second->id() : id;
}

std::vector<std::string> DashboardScreen::canonicalIds(const std::vector<std::string>& ids) const
{
    std::vector<std::string> out;
    for (const auto& id : ids) {
        const auto unit = canonicalId(id);
        if (std::find(out.begin(), out.end(), unit) == out.end()) out.push_back(unit);
    }
    return out;
}

void DashboardScreen::buildCardGroups()
{
    struct Spec {
        const char* id;
        const char* title;
        std::vector<std::pair<const char*, const char*>> members; ///< card id, tab label
    };
    // CON-3 stereo and phase, CON-4 tone, CON-2 loudness (the Dashboard part),
    // CON-8 provenance and source (the Dashboard tile), CON-6 stems.
    static const Spec kSpecs[] = {
        {"stereo_mono",
         NEEDS_TRANS("Stereo & mono"),
         {{"phase", NEEDS_TRANS("Phase")},
          {"mono_compat", NEEDS_TRANS("Mono")},
          {"sub_bass_phase", NEEDS_TRANS("Sub-bass")},
          {"phase_heatmap", NEEDS_TRANS("Phase map")},
          {"pan_balance", NEEDS_TRANS("Pan")},
          {"stem_phase", NEEDS_TRANS("Stems")}}},
        {"tone",
         NEEDS_TRANS("Tone"),
         {{"eq_curve", NEEDS_TRANS("EQ curve")},
          {"tonal_balance", NEEDS_TRANS("Balance")},
          {"spectrogram", NEEDS_TRANS("Spectrogram")},
          {"mid_side_spec", NEEDS_TRANS("Mid/Side")},
          {"ref_spec_delta", NEEDS_TRANS("vs Reference")}}},
        {"loudness_delivery",
         NEEDS_TRANS("Loudness & delivery"),
         {{"loudness_arc", NEEDS_TRANS("Arc")},
          {"loudness_curve", NEEDS_TRANS("History")},
          {"streaming_norm", NEEDS_TRANS("Streaming")}}},
        {"provenance_source",
         NEEDS_TRANS("Provenance & source"),
         {{"source_triage", NEEDS_TRANS("Triage")},
          {"artifact", NEEDS_TRANS("Artifacts")},
          {"signal_integrity", NEEDS_TRANS("Integrity")},
          {"source_forensics", NEEDS_TRANS("Forensics")},
          {"ai_artifacts", NEEDS_TRANS("AI evidence")}}},
        {"stems",
         NEEDS_TRANS("Stems"),
         {{"taxonomy_energy", NEEDS_TRANS("Energy")},
          {"taxonomy_masking", NEEDS_TRANS("Masking")},
          {"stem_energy_tl", NEEDS_TRANS("Timeline")}}},
    };
    auto cardFor = [this](const std::string& id) -> juce::Component* {
        for (size_t i = 0; i < std::min(zone3PanelIds_.size(), zone3Panels_.size()); ++i)
            if (zone3PanelIds_[i] == id) return zone3Panels_[i];
        return nullptr;
    };
    for (const auto& spec : kSpecs) {
        auto group = std::make_unique<CardGroup>(spec.id, juce::translate(spec.title));
        for (const auto& [memberId, label] : spec.members)
            if (auto* card = cardFor(memberId)) {
                group->addMember(memberId, juce::translate(label), *card);
                groupOfMember_[memberId] = group.get();
            }
        grid.addAndMakeVisible(*group);
        cardGroups_.push_back(std::move(group));
    }
    zone3UnitIds_ = canonicalIds(zone3PanelIds_);
}

juce::String DashboardScreen::panelLabel(const std::string& id) const
{
    static const std::map<std::string, const char*> kLabels = {{"song_info", "Song Info"},
                                                               {"vocal_info", "Vocal Info"},
                                                               {"phase", "Phase"},
                                                               {"artifact", "Artifacts"},
                                                               {"translation", "Translation Risk"},
                                                               {"hooks", "Hooks"},
                                                               {"memorability", "Memorability"},
                                                               {"structural", "Structural Flow"},
                                                               {"heaviness", "Heaviness"},
                                                               {"mix_notes", "Mix Notes"},
                                                               {"reference", "Reference Compare"},
                                                               {"chords", "Chords"},
                                                               {"loudness_arc", "Loudness Arc"},
                                                               {"eq_curve", "EQ Curve"},
                                                               {"spatial_audio", "Spatial Audio / Atmos Readiness"},
                                                               {"drum_pattern", "Drum Groove"},
                                                               {"loudness_curve", "Loudness History"},
                                                               {"tonal_balance", "Tonal Balance"},
                                                               {"source_triage", "Source Triage"},
                                                               {"signal_integrity", "Signal Integrity"},
                                                               {"arrangement", "Arrangement Elements"},
                                                               {"depth_ladder", "Depth Ladder"},
                                                               {"pan_balance", "Pan Balance"},
                                                               {"section_readiness", "Section Readiness"},
                                                               {"taxonomy_energy", "Stem Energy Balance"},
                                                               {"taxonomy_masking", "Masking & Collision"},
                                                               {"ai_artifacts", "AI Artifacts"},
                                                               {"sub_bass_phase", "Sub-Bass Phase"},
                                                               {"groove_timing", "Groove Timing"},
                                                               {"harmony_timeline", "Harmony Timeline"},
                                                               {"reverb_tail", "Reverb Tail"},
                                                               {"stem_phase", "Stem Phase"},
                                                               {"streaming_norm", "Streaming Loudness"},
                                                               {"source_forensics", "Source Forensics"},
                                                               {"tuning_ref", "Tuning Reference"},
                                                               {"mono_compat", "Mono Compatibility"},
                                                               {"mid_side_spec", "Mid/Side Spectrogram"},
                                                               {"phase_heatmap", "Phase Heatmap"},
                                                               {"stem_energy_tl", "Stem Energy Timeline"},
                                                               {"ref_spec_delta", "Reference Spectral Delta"},
                                                               {"recreate_sound", "Recreate Sound"},
                                                               {"genre_dist", "Genre Distribution"},
                                                               {"genre_fit", "Genre Fit"},
                                                               {"ref_bands", "Reference by Band"}};
    if (auto* g = groupById(id)) return g->title();
    auto it = kLabels.find(id);
    return it != kLabels.end() ? juce::String(it->second) : juce::String(id);
}

juce::String DashboardScreen::categoryForPanel(const std::string& id) const { return dashboard_category::forPanel(id); }

std::map<juce::String, WorkspaceLayout> DashboardScreen::builtInLayoutPresets() const
{
    using V = std::vector<std::string>;
    std::map<juce::String, WorkspaceLayout> presets;

    // User Profiles
    presets["Engineer"] = WorkspaceLayout::makeBuiltIn(
        V{"phase", "artifact", "translation", "mix_notes", "reference", "eq_curve", "spectrogram", "loudness_arc",
          "song_info", "vocal_info", "hooks", "memorability", "structural", "heaviness", "chords"},
        {}, "engineer");
    presets["Producer"] = WorkspaceLayout::makeBuiltIn(
        V{"hooks", "memorability", "structural", "heaviness", "chords", "song_info", "vocal_info", "mix_notes",
          "translation", "phase", "artifact", "reference", "eq_curve", "spectrogram", "loudness_arc"},
        {}, "engineer");
    presets["Content Creator"] = WorkspaceLayout::makeBuiltIn(
        V{"song_info", "vocal_info", "hooks", "memorability", "mix_notes", "translation", "chords", "structural",
          "heaviness", "phase", "artifact", "reference", "eq_curve", "spectrogram", "loudness_arc"},
        V{"phase", "artifact", "reference", "eq_curve", "spectrogram"}, "client");

    // Workspace/Layout Modes
    presets["Analysis-Heavy"] = WorkspaceLayout::makeBuiltIn(
        V{"phase", "artifact", "translation", "reference", "eq_curve", "spectrogram", "loudness_arc", "mix_notes",
          "song_info", "vocal_info", "structural", "hooks", "memorability", "heaviness", "chords"},
        {}, "engineer");
    presets["Creative-Heavy"] = WorkspaceLayout::makeBuiltIn(
        V{"hooks", "memorability", "structural", "chords", "heaviness", "song_info", "vocal_info", "mix_notes",
          "translation", "phase", "artifact", "reference", "eq_curve", "spectrogram", "loudness_arc"},
        {}, "engineer");
    presets["Mastering-Focused"] = WorkspaceLayout::makeBuiltIn(
        V{"mix_notes", "loudness_arc", "translation", "phase", "artifact", "reference", "eq_curve", "spectrogram",
          "song_info", "vocal_info", "hooks", "memorability", "structural", "heaviness", "chords"},
        V{"hooks", "memorability", "structural", "chords"}, "engineer");

    return presets;
}

bool DashboardScreen::findDropTarget(juce::Point<int> pos, std::string& outTargetId, bool& outBefore) const
{
    auto isActive = [this](const std::string& id) { return !(zone3Visibility_.count(id) && !zone3Visibility_.at(id)); };

    // Prefer the panel the pointer is directly over; left half of the card
    // inserts before it, right half inserts after (matches the 2-column
    // grid's reading order).
    for (const auto& id : zone3Order_) {
        if (!isActive(id)) continue;
        auto* p = panelById(id);
        if (p == nullptr || !p->isVisible()) continue;
        if (p->getBounds().contains(pos)) {
            outTargetId = id;
            outBefore = pos.x < p->getBounds().getCentreX();
            return true;
        }
    }
    // Not directly over a card (e.g. in the gap below the last row) - fall
    // back to the first active panel below the pointer.
    for (const auto& id : zone3Order_) {
        if (!isActive(id)) continue;
        auto* p = panelById(id);
        if (p == nullptr || !p->isVisible()) continue;
        if (p->getBounds().getY() > pos.y) {
            outTargetId = id;
            outBefore = true;
            return true;
        }
    }
    // Below everything - drop after the last active panel.
    for (auto it = zone3Order_.rbegin(); it != zone3Order_.rend(); ++it) {
        if (!isActive(*it)) continue;
        outTargetId = *it;
        outBefore = false;
        return true;
    }
    return false;
}

void DashboardScreen::reorderZone3Panel(const std::string& draggedId, const std::string& targetId, bool before)
{
    auto it = std::find(zone3Order_.begin(), zone3Order_.end(), draggedId);
    if (it == zone3Order_.end()) return;
    const auto previous = currentLayout(); // UXR-9
    zone3Order_.erase(it);

    auto targetIt = std::find(zone3Order_.begin(), zone3Order_.end(), targetId);
    if (targetIt == zone3Order_.end()) {
        zone3Order_.push_back(draggedId);
    } else {
        if (!before) ++targetIt;
        zone3Order_.insert(targetIt, draggedId);
    }

    if (zone3Order_ == previous.panelOrder) return; // dropped where it was
    writePreferenceAsync("dashboard_layout_active", currentLayout().toJson().toStdString());

    layoutZone3();
    resized();
    offerCardUndo(TRANS("Card moved:") + " " + panelLabel(draggedId), previous);
}

void DashboardScreen::applyWorkspaceLayout(const WorkspaceLayout& layout, bool persist)
{
    // A saved layout or preset may name cards that are now tabs of a group
    // (CON-2..8): they stand for their group.
    std::vector<std::string> newOrder = canonicalIds(layout.panelOrder);
    for (const auto& id : zone3UnitIds_)
        if (std::find(newOrder.begin(), newOrder.end(), id) == newOrder.end()) newOrder.push_back(id);
    newOrder.erase(std::remove_if(newOrder.begin(), newOrder.end(),
                                  [this](const std::string& id) {
                                      return std::find(zone3UnitIds_.begin(), zone3UnitIds_.end(), id) ==
                                             zone3UnitIds_.end();
                                  }),
                   newOrder.end());

    zone3Order_ = std::move(newOrder);
    zone3Visibility_.clear();
    for (const auto& [id, visible] : layout.panelVisibility)
        if (visible) zone3Visibility_[canonicalId(id)] = true; // a group shows when any member was shown
    for (const auto& id : zone3Order_)
        if (zone3Visibility_.count(id) == 0)
            zone3Visibility_[id] = layout.panelVisibility.count(id)
                                       ? layout.panelVisibility.at(id)
                                       // a card the layout does not name shows (one added since);
                                       // a group none of whose members showed stays hidden
                                       : (groupById(id) == nullptr || layout.panelVisibility.empty());

    controller.shell().setReportMode(layout.reportMode == "client" ? ReportMode::ClientSummary
                                                                   : ReportMode::EngineerDetail);

    // Persist as the "active" layout so it survives a restart - previously
    // only named/saved presets persisted; the working arrangement reset to
    // the hardcoded default order every launch.
    if (persist) writePreferenceAsync("dashboard_layout_active", layout.toJson().toStdString());

    layoutZone3();
    resized();
}

void DashboardScreen::updateCompletenessBadge()
{
    int applicable = 0, analyzed = 0;
    for (auto* p : zone3Panels_) {
        if (auto* card = dynamic_cast<PanelCard*>(p)) {
            if (card->getAnalysisState() == PanelAnalysisState::NotApplicable) continue;
            ++applicable;
            if (card->getAnalysisState() == PanelAnalysisState::Analyzed) ++analyzed;
        }
    }
    const int pct = applicable > 0 ? (analyzed * 100 / applicable) : 100;
    // UI-10: the completeness chip is engineer detail.
    completenessBadge_.setText(juce::String(pct) + "% " + TRANS("complete"), juce::dontSendNotification);
    completenessBadge_.setColour(juce::Label::textColourId,
                                 // UX-5: progress, not severity - neutral until done.
                                 pct >= 100 ? KhensuTheme::accentTeal : KhensuTheme::textSecondary);
    completenessBadge_.setVisible(controller.hasActiveSession() && engineerDetail());
}

juce::String DashboardScreen::getSpinnerText(const juce::String& base) const
{
    static const char* const dots[] = {".", "..", "...", ".."};
    return base + " " + dots[spinnerTick_ % 4];
}

void DashboardScreen::applyReferenceMatchEq() { reference_.applyMatchEq(); }

// ---- ENH-7: views and finding -> card ---------------------------------------------

namespace {
/// The category views behind "More views", with their shown labels.
struct MoreView {
    const char* name;  ///< the dashboard_category::kTabs name (data)
    const char* label; ///< what the menu shows
};
const MoreView kMoreViews[] = {
    {"Loudness", NEEDS_TRANS("Loudness")},
    {"Spectrum", NEEDS_TRANS("Spectrum")},
    {"Spatial", NEEDS_TRANS("Spatial")},
    {"Song & Structure", NEEDS_TRANS("Song & structure")},
    {"Song insights", NEEDS_TRANS("Song insights")},
    {"Stems", NEEDS_TRANS("Stems")},
    {"Quality", NEEDS_TRANS("Quality")},
    {"Advanced", NEEDS_TRANS("Advanced")},
};
} // namespace

void DashboardScreen::updateViewButtons()
{
    const bool essentials = activeZone3Category_ == dashboard_category::kTabs[0];
    const bool all = activeZone3Category_ == dashboard_category::kTabs[1];
    essentialsViewButton_.setToggleState(essentials, juce::dontSendNotification);
    allViewButton_.setToggleState(all, juce::dontSendNotification);
    moreViewsButton_.setToggleState(!essentials && !all, juce::dontSendNotification);
    juce::String more = TRANS("More views") + "...";
    for (const auto& v : kMoreViews)
        if (activeZone3Category_ == v.name) more = juce::translate(v.label) + "...";
    moreViewsButton_.setButtonText(more);
}

void DashboardScreen::setView(const juce::String& category, bool persist)
{
    activeZone3Category_ = category;
    updateViewButtons();
    layoutZone3();
    if (persist) {
        writePreferenceAsync(kViewPrefKey, category.toStdString());
        // Keep the view row where it is and show the filtered cards under it
        // - don't yank the page up to the verdict. Clamped to the content.
        const int maxY = juce::jmax(0, grid.getHeight() - viewport.getMaximumVisibleHeight());
        if (viewport.getViewPositionY() > essentialsViewButton_.getY())
            viewport.setViewPosition(0,
                                     juce::jmin(juce::jmax(0, essentialsViewButton_.getY() - KhensuTheme::sp2), maxY));
    }
    grid.repaint();
}

void DashboardScreen::showMoreViewsMenu()
{
    juce::PopupMenu menu;
    int id = 1;
    for (const auto& v : kMoreViews)
        menu.addItem(id++, juce::translate(v.label), true, activeZone3Category_ == v.name);
    juce::Component::SafePointer<DashboardScreen> self(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&moreViewsButton_), [self](int result) {
        if (self == nullptr || result < 1 || result > static_cast<int>(std::size(kMoreViews))) {
            if (self != nullptr) self->updateViewButtons(); // a dismissed menu leaves the toggle as it was
            return;
        }
        self->setView(kMoreViews[result - 1].name, true);
    });
}

bool DashboardScreen::revealCardForFinding(const std::string& findingKeyOrCode)
{
    const auto cardId = finding_card::forFinding(findingKeyOrCode);
    return !cardId.empty() && revealCard(cardId);
}

std::vector<DashboardScreen::SearchableCard> DashboardScreen::searchableCards() const
{
    std::vector<SearchableCard> out;
    for (const auto& [id, label] : {std::pair<const char*, const char*>{"loudness", NEEDS_TRANS("Loudness")},
                                    {"dynamics", NEEDS_TRANS("Dynamics")},
                                    {"spectral", NEEDS_TRANS("Spectral balance")},
                                    {"stereo", NEEDS_TRANS("Stereo")}})
        out.push_back({id, juce::translate(label), {}});
    for (const auto& id : zone3PanelIds_) {
        SearchableCard card{id, panelLabel(id), categoryForPanel(id)};
        if (const auto it = groupOfMember_.find(id); it != groupOfMember_.end())
            card.keywords << " " << it->second->title(); // a tab: findable by its group too
        out.push_back(std::move(card));
    }
    return out;
}

bool DashboardScreen::revealCard(const std::string& cardId)
{
    if (!controller.hasActiveSession() || cardId.empty()) return false;

    juce::Component* target = nullptr;
    if (finding_card::isCorePanel(cardId)) {
        // The core measurements are always on screen.
        target = cardId == "loudness"   ? static_cast<juce::Component*>(&loudness_)
                 : cardId == "dynamics" ? static_cast<juce::Component*>(&dynamics_)
                 : cardId == "spectral" ? static_cast<juce::Component*>(&spectral_)
                                        : static_cast<juce::Component*>(&stereo_);
    } else {
        if (panelById(cardId) == nullptr) return false;
        const auto unit = canonicalId(cardId);
        if (auto* group = groupById(unit)) group->selectMember(cardId);
        // A card the layout hides shows for now; the saved layout is unchanged.
        if (auto it = zone3Visibility_.find(unit); it != zone3Visibility_.end() && !it->second) it->second = true;
        if (dock_ != nullptr && dock_->isPoppedOut(unit)) {
            // It lives in its own window: bring that to the front.
            if (auto* card = panelById(unit))
                if (auto* window = card->getTopLevelComponent()) window->toFront(true);
            return true;
        }
        const auto view = finding_card::viewForReveal(activeZone3Category_, unit, essentialIds_, showAdvancedCards_);
        if (view != activeZone3Category_) setView(view, false); // widened for this reveal; the remembered view stays
        target = panelById(unit);
    }
    if (target == nullptr) return false;

    if (showTimeline_) { // the grid, not the heatmap
        showTimeline_ = false;
        timelineToggleButton_.setToggleState(false, juce::dontSendNotification);
        resized();
    }
    layoutZone3();
    auto scrollTo = [this, target] {
        const int maxY = juce::jmax(0, grid.getHeight() - viewport.getMaximumVisibleHeight());
        viewport.setViewPosition(0, juce::jlimit(0, maxY, target->getY() - KhensuTheme::sp3));
        grid.flash(target);
    };
    scrollTo();
    // Called from another screen, the Dashboard may only now get its size:
    // scroll again once it is laid out.
    juce::Component::SafePointer<DashboardScreen> self(this);
    juce::Component::SafePointer<juce::Component> safeTarget(target);
    juce::MessageManager::callAsync([self, safeTarget] {
        if (self == nullptr || safeTarget == nullptr || !safeTarget->isVisible()) return;
        const int maxY = juce::jmax(0, self->grid.getHeight() - self->viewport.getMaximumVisibleHeight());
        self->viewport.setViewPosition(0, juce::jlimit(0, maxY, safeTarget->getY() - KhensuTheme::sp3));
    });
    return true;
}

// ---- UXR-9: undo a card change -----------------------------------------------------

WorkspaceLayout DashboardScreen::currentLayout() const
{
    WorkspaceLayout layout;
    layout.panelOrder = zone3Order_;
    layout.panelVisibility = zone3Visibility_;
    layout.reportMode = controller.shell().getReportMode() == ReportMode::EngineerDetail ? "engineer" : "client";
    return layout;
}

void DashboardScreen::offerCardUndo(const juce::String& message, const WorkspaceLayout& before)
{
    juce::Component::SafePointer<DashboardScreen> self(this);
    UndoToast::show(*this, message, [self, before] {
        if (self != nullptr) self->applyWorkspaceLayout(before);
    });
}

void DashboardScreen::undoLastCardChange()
{
    if (auto* toast = UndoToast::find(*this)) toast->triggerUndo();
}

} // namespace khensu
