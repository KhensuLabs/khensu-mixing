// desktop-app/Source/ui/Dashboard/KhensuVerdictCard.h
// The Dashboard's headline (kimi audit P1, OVH-1): the first thing a user
// reads after analysis. ONE number - Readiness, the scorecard's overall score,
// whose categories the Mix Craft card breaks down - with its band, the
// severe / moderate / minor / strength counts of the same findings the score
// was built from, and the one thing to fix ("Start here"), whose button fixes
// exactly that issue (VerdictModel.h).
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include "../shared/KhensuTheme.h"
#include "../shared/KhensuLookAndFeel.h"
#include "../shared/ButtonRole.h"
#include "../shared/ValueAnimator.h"
#include "VerdictModel.h"
#include <khensu/recommendations/MixScorecard.h>

namespace khensu {

class KhensuVerdictCard final : public juce::Component {
  public:
    static constexpr int kHeight = 112;

    KhensuVerdictCard()
    {
        applyThemeColours();
        fixButton_.onClick = [this] {
            if (start_.fixable) {
                if (onFixClicked) onFixClicked();
            } else if (onReviewClicked) {
                onReviewClicked();
            }
        };
        button_role::markPrimary(fixButton_); // UX-4
        addChildComponent(fixButton_);
    }

    /// The button fixes the issue "Start here" names (the issue queue's top
    /// fixable issue).
    std::function<void()> onFixClicked;
    /// No issue has a one-click fix: the button opens the issue list instead.
    std::function<void()> onReviewClicked;
    /// ENH-7: the "Start here" finding was clicked (its recommendation id) -
    /// the Dashboard shows that finding's card.
    std::function<void(const std::string& recId)> onStartHereClicked;

    /// Where "Start here" is drawn (the click target); empty when none.
    juce::Rectangle<int> startHereArea() const noexcept { return startHereArea_; }

    void mouseMove(const juce::MouseEvent& e) override
    {
        const bool over = startHereArea_.contains(e.getPosition()) && start_.recId.size() > 0 && onStartHereClicked;
        setMouseCursor(over ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
        if (over != hoverStart_) {
            hoverStart_ = over;
            repaint(startHereArea_);
        }
    }
    void mouseExit(const juce::MouseEvent&) override
    {
        if (!hoverStart_) return;
        hoverStart_ = false;
        repaint(startHereArea_);
    }
    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mouseWasDraggedSinceMouseDown() || !startHereArea_.contains(e.getPosition())) return;
        if (hasData_ && !start_.recId.empty() && onStartHereClicked) onStartHereClicked(start_.recId);
    }

    /// `scopeNote`: what the counts cover when the issue queue already
    /// describes a fixed version (RUN-8), else empty.
    void setData(const MixScorecard& scorecard, const verdict::Counts& counts, const verdict::StartHere& start,
                 const juce::String& scopeNote = {})
    {
        scopeNote_ = scopeNote;
        score_.setTarget(scorecard.overall_score, hasData_); // UI-7: a new score moves from the old one
        tierLabel_ = juce::String(scorecard.tier_label);
        tierText_ = juce::String(scorecard.tier_audience);
        counts_ = counts;
        start_ = start;
        categoryScores_.clear();
        for (const auto& cat : scorecard.categories)
            if (cat.available) categoryScores_.push_back(juce::jlimit(0.0f, 100.0f, cat.score));
        hasData_ = true;
        fixButton_.setButtonText(start_.fixable ? TRANS("Fix this") : TRANS("Review issues"));
        fixButton_.setVisible(start_.text.isNotEmpty());
        resized();
        repaint();
    }

    void setEmpty()
    {
        hasData_ = false;
        score_.reset();
        categoryScores_.clear();
        fixButton_.setVisible(false);
        repaint();
    }

    /// The headline as a screen reader / test reads it.
    juce::String headlineText() const
    {
        if (!hasData_) return {};
        return TRANS("Readiness") + " " + juce::String(juce::roundToInt(score_.target())) + " - " + tierLabel_;
    }
    const verdict::StartHere& startHere() const noexcept { return start_; }
    const verdict::Counts& counts() const noexcept { return counts_; }

    void paint(juce::Graphics& g) override
    {
        const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;
        auto* root = getTopLevelComponent();
        if (root != nullptr && root != this) {
            KhensuLookAndFeel::drawGlassPanel(
                g, getLocalBounds(), GlassPanelVariant::Raised,
                KhensuLookAndFeel::glassBackdrop(root->getLocalBounds(), GlassPanelVariant::Raised),
                root->getLocalArea(this, getLocalBounds()));
        } else {
            KhensuLookAndFeel::drawGlassPanel(g, getLocalBounds(), GlassPanelVariant::Raised);
        }

        auto inner = getLocalBounds().reduced(KhensuTheme::panelPadding, KhensuTheme::sp3);
        if (!hasData_) {
            g.setColour(KhensuTheme::textTertiary);
            g.setFont(KhensuTheme::bodyFont());
            g.drawText(TRANS("Load a track to see its readiness."), inner, juce::Justification::centredLeft, false);
            return;
        }

        // Left: Animated Segmented Readiness Ring + tier badge.
        auto scoreCol = inner.removeFromLeft(224);
        const float ringSize = juce::jmin(78.0f, static_cast<float>(scoreCol.getHeight()));
        const auto ringBox = scoreCol.removeFromLeft(juce::roundToInt(ringSize) + 4)
                                 .toFloat()
                                 .withSizeKeepingCentre(ringSize, ringSize);
        const auto centre = ringBox.getCentre();
        const float radius = ringSize * 0.5f - 4.0f;
        const float stroke = 5.0f;
        const float scoreVal = juce::jlimit(0.0f, 100.0f, score_.value());
        const auto gradeCol = verdict::colourFor(score_.target());

        // Soft ambient radial halo behind the readiness ring tinted by tier colour.
        if (!light) {
            const float haloR = ringSize * 0.85f;
            juce::ColourGradient halo(gradeCol.withAlpha(0.14f), centre.x, centre.y,
                                      gradeCol.withAlpha(0.0f), centre.x + haloR, centre.y, true);
            g.setGradientFill(halo);
            g.fillEllipse(centre.x - haloR, centre.y - haloR, haloR * 2.0f, haloR * 2.0f);
        }

        // Recessed OLED dial well inside the ring.
        g.setColour(light ? KhensuTheme::bgVoid : KhensuTheme::bgVoid.darker(0.35f));
        g.fillEllipse(ringBox.reduced(1.0f));
        g.setColour(KhensuTheme::borderSubtle);
        g.drawEllipse(ringBox.reduced(1.0f), 1.0f);

        // Segmented category arcs (or single readiness arc if categories are empty).
        const float startA = -juce::MathConstants<float>::pi * 0.78f;
        const float sweepA = juce::MathConstants<float>::pi * 1.56f;
        const size_t nSeg = categoryScores_.empty() ? 1 : categoryScores_.size();
        const float gapA = nSeg > 1 ? 0.08f : 0.0f;
        const float segA = (sweepA - gapA * static_cast<float>(nSeg - 1)) / static_cast<float>(nSeg);
        for (size_t i = 0; i < nSeg; ++i) {
            const float a0 = startA + static_cast<float>(i) * (segA + gapA);
            const float a1 = a0 + segA;
            juce::Path bgArc;
            bgArc.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, a0, a1, true);
            g.setColour(KhensuTheme::borderSubtle.withMultipliedAlpha(1.6f));
            g.strokePath(bgArc, juce::PathStrokeType(stroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

            const float catScore = categoryScores_.empty() ? scoreVal : categoryScores_[i];
            const float frac = juce::jlimit(0.0f, 1.0f, catScore / 100.0f);
            if (frac > 0.01f) {
                const auto segCol = categoryScores_.empty() ? gradeCol : verdict::colourFor(catScore);
                juce::Path fgArc;
                fgArc.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, a0, a0 + segA * frac, true);
                if (!light) {
                    g.setColour(segCol.withAlpha(0.26f));
                    g.strokePath(fgArc, juce::PathStrokeType(stroke + 3.5f, juce::PathStrokeType::curved,
                                                             juce::PathStrokeType::rounded));
                }
                g.setColour(segCol);
                g.strokePath(fgArc, juce::PathStrokeType(stroke, juce::PathStrokeType::curved,
                                                         juce::PathStrokeType::rounded));
            }
        }

        // Centered Readiness number inside the ring.
        const juce::String value = juce::String(juce::roundToInt(scoreVal));
        g.setFont(KhensuTheme::numericFont(type::headline, juce::Font::bold));
        g.setColour(KhensuTheme::textPrimary);
        g.drawText(value, ringBox.withTrimmedBottom(8.0f), juce::Justification::centred, false);
        g.setFont(KhensuTheme::numericFont(KhensuTheme::kFontLabel));
        g.setColour(KhensuTheme::textTertiary);
        g.drawText("/100", ringBox.withTrimmedTop(ringSize * 0.56f), juce::Justification::centredTop, false);

        // Tier label + Readiness caption beside the ring.
        scoreCol.removeFromLeft(KhensuTheme::sp3);
        auto meta = scoreCol.withSizeKeepingCentre(scoreCol.getWidth(), 48);
        g.setFont(KhensuTheme::labelFont(KhensuTheme::kFontLabel));
        g.setColour(KhensuTheme::textTertiary);
        g.drawText(TRANS("Readiness"), meta.removeFromTop(16), juce::Justification::centredLeft, false);

        auto pillRow = meta.removeFromTop(24);
        const auto pillFont = KhensuTheme::bodyFont().boldened();
        const int pillW = juce::jmin(pillRow.getWidth(),
                                     juce::GlyphArrangement::getStringWidthInt(pillFont, tierLabel_) + 26);
        const auto pillRect = pillRow.removeFromLeft(pillW).toFloat().withSizeKeepingCentre((float)pillW, 22.0f);
        g.setColour(gradeCol.withAlpha(light ? 0.14f : 0.16f));
        g.fillRoundedRectangle(pillRect, 11.0f);
        g.setColour(gradeCol.withAlpha(0.45f));
        g.drawRoundedRectangle(pillRect.reduced(0.5f), 11.0f, 1.0f);
        g.setColour(gradeCol);
        g.fillEllipse(juce::Rectangle<float>(6.0f, 6.0f).withCentre({pillRect.getX() + 10.0f, pillRect.getCentreY()}));
        g.setFont(pillFont);
        g.setColour(KhensuTheme::textPrimary);
        g.drawText(tierLabel_, pillRect.withTrimmedLeft(18.0f).withTrimmedRight(6.0f),
                   juce::Justification::centredLeft, true);

        inner.removeFromLeft(KhensuTheme::sp4);
        // Hairline between the score ring and the verdict detail.
        g.setColour(KhensuTheme::borderSubtle);
        g.drawVerticalLine(inner.getX() - KhensuTheme::sp2, (float)inner.getY() + 4.0f, (float)inner.getBottom() - 4.0f);

        if (fixButton_.isVisible()) inner.removeFromRight(kButtonW + KhensuTheme::sp4);

        // Right of the rule: the band's meaning, pill-styled counts, then the one thing to fix.
        g.setFont(KhensuTheme::labelFont(KhensuTheme::kFontLabel));
        g.setColour(KhensuTheme::textSecondary);
        g.drawText(tierText_, inner.removeFromTop(16), juce::Justification::centredLeft, true);

        inner.removeFromTop(3);
        auto countsRow = inner.removeFromTop(22);
        auto drawCount = [&](int n, const juce::String& label, juce::Colour c) {
            if (n <= 0) return;
            const juce::String t = juce::String(n) + " " + label;
            const auto f = KhensuTheme::numericFont(KhensuTheme::kFontLabel);
            const int chipW = juce::GlyphArrangement::getStringWidthInt(f, t) + 22;
            const auto chip = countsRow.removeFromLeft(chipW).toFloat().withSizeKeepingCentre((float)chipW, 20.0f);
            g.setColour(c.withAlpha(light ? 0.10f : 0.13f));
            g.fillRoundedRectangle(chip, 10.0f);
            g.setColour(c.withAlpha(0.32f));
            g.drawRoundedRectangle(chip.reduced(0.5f), 10.0f, 0.8f);
            g.setColour(c);
            g.fillEllipse(juce::Rectangle<float>(5.5f, 5.5f).withCentre({chip.getX() + 9.0f, chip.getCentreY()}));
            g.setFont(f);
            g.setColour(KhensuTheme::textPrimary);
            g.drawText(t, chip.withTrimmedLeft(16.0f).withTrimmedRight(6.0f), juce::Justification::centredLeft, false);
            countsRow.removeFromLeft(KhensuTheme::sp2);
        };
        drawCount(counts_.severe, TRANS("severe"), KhensuTheme::accentRed);
        drawCount(counts_.moderate, TRANS("moderate"), KhensuTheme::accentAmber);
        drawCount(counts_.minor, TRANS("minor"), KhensuTheme::accentBlue);
        drawCount(counts_.strengths, TRANS("strengths"), KhensuTheme::accentGreen);
        if (counts_.issues() + counts_.strengths == 0) {
            g.setFont(KhensuTheme::labelFont(KhensuTheme::kFontLabel));
            g.setColour(KhensuTheme::textSecondary);
            g.drawText(TRANS("No issues flagged."), countsRow, juce::Justification::centredLeft, false);
        } else if (scopeNote_.isNotEmpty()) {
            g.setFont(KhensuTheme::labelFont(KhensuTheme::kFontLabel));
            g.setColour(KhensuTheme::textTertiary);
            g.drawText(scopeNote_, countsRow, juce::Justification::centredLeft, true);
        }

        inner.removeFromTop(KhensuTheme::sp1);
        auto startRow = inner.removeFromTop(36);
        startHereArea_ = {};
        if (start_.text.isNotEmpty()) {
            startHereArea_ = startRow;
            g.setFont(KhensuTheme::labelFont(KhensuTheme::kFontLabel));
            g.setColour(KhensuTheme::textTertiary);
            juce::String caption =
                start_.onCurrentVersion ? TRANS("Start here - on the current version") : TRANS("Start here");
            if (onStartHereClicked) caption << " - " << TRANS("click to see its card");
            g.drawText(caption, startRow.removeFromTop(14), juce::Justification::centredLeft, false);
            g.setFont(KhensuTheme::bodyFont());
            g.setColour(hoverStart_ ? KhensuTheme::accentTeal : KhensuTheme::textPrimary);
            g.drawFittedText(start_.text, startRow, juce::Justification::centredLeft, 1, 0.9f);
            if (hoverStart_) {
                const int textW = juce::jmin(startRow.getWidth(),
                                             juce::GlyphArrangement::getStringWidthInt(KhensuTheme::bodyFont(), start_.text));
                g.fillRect(startRow.getX(), startRow.getCentreY() + 9, textW, 1);
            }
        } else {
            g.setFont(KhensuTheme::bodyFont());
            g.setColour(KhensuTheme::textSecondary);
            g.drawText(TRANS("Nothing open - this mix is in good shape."), startRow,
                       juce::Justification::centredLeft, true);
        }
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(KhensuTheme::panelPadding, 0);
        fixButton_.setBounds(r.removeFromRight(kButtonW).withSizeKeepingCentre(kButtonW, KhensuTheme::buttonHLarge));
    }

  private:
    static constexpr int kButtonW = 148;

    juce::TextButton fixButton_{TRANS("Fix this")};
    verdict::Counts counts_;
    verdict::StartHere start_;
    juce::String tierLabel_, tierText_, scopeNote_;
    std::vector<float> categoryScores_;
    bool hasData_ = false;
    juce::Rectangle<int> startHereArea_; ///< ENH-7: set by paint()
    bool hoverStart_ = false;

    /// Every cached palette colour on this card, in one place (UI-01). The
    /// primary role (UX-4) draws the fill; nothing else is cached.
    void applyThemeColours() {}

    // After the members its repaints read.
    ValueAnimator score_{[this] { repaint(); }};

    // Declared last - see ThemeListener's note on member ordering.
    ThemeListener themeListener_{[this] {
        applyThemeColours();
        repaint();
    }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(KhensuVerdictCard)
};

} // namespace khensu
