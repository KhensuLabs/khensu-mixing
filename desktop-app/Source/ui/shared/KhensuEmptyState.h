// desktop-app/Source/ui/shared/KhensuEmptyState.h
// Shared empty-state view for panels that have no data yet (no session, no
// analysis, or analyzer returned nothing usable). Renders a subtle recessed
// OLED schematic preview, icon badge, headline, and optional action button.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include "KhensuTheme.h"
#include <khensu/ui/StudioStyle.h>
#include <cmath>

namespace khensu {

class KhensuEmptyState final : public juce::Component {
  public:
    KhensuEmptyState()
    {
        applyThemeColours();
        // Hidden until setAction(): addAndMakeVisible() here used to re-show it,
        // leaving a blank, unnamed button on every action-less empty state.
        addChildComponent(actionButton_);
    }

    void setMessage(const juce::String& headline, const juce::String& body)
    {
        headline_ = headline;
        body_ = body;
        // A screen reader reads the empty state like the label it replaces (UXR-6).
        setTitle(headline);
        setDescription(body);
        repaint();
    }

    void setAction(const juce::String& label, std::function<void()> onClick)
    {
        actionButton_.setButtonText(label);
        actionButton_.setTitle(label);
        actionButton_.onClick = [cb = std::move(onClick)] {
            if (cb) cb();
        };
        actionButton_.setVisible(true);
        resized();
        repaint();
    }

    void clearAction()
    {
        actionButton_.setVisible(false);
        actionButton_.onClick = nullptr;
        resized();
        repaint();
    }

    /// Shared empty-state visual, reusable without a Component instance so
    /// panels can render a consistent empty state inline (PanelCard::drawEmptyState).
    /// `reserveActionRow` leaves room at the bottom for an action button.
    static void paintInto(juce::Graphics& g, juce::Rectangle<int> bounds, const juce::String& headline,
                          const juce::String& body, bool reserveActionRow = false)
    {
        const auto bf = bounds.toFloat();
        ui::studio::drawOledWell(g, bf, 8.0f);

        // Subtle studio schematic grid + acoustic waveform silhouette so empty
        // canvases read as ready optical instruments rather than dead voids.
        if (bf.getWidth() >= 120.0f && bf.getHeight() >= 76.0f) {
            const auto well = bf.reduced(8.0f);
            g.setColour(KhensuTheme::textPrimary.withAlpha(0.035f));
            for (int i = 1; i < 4; ++i) {
                const float y = well.getY() + well.getHeight() * (static_cast<float>(i) / 4.0f);
                g.drawHorizontalLine(juce::roundToInt(y), well.getX(), well.getRight());
            }
            for (int i = 1; i < 6; ++i) {
                const float x = well.getX() + well.getWidth() * (static_cast<float>(i) / 6.0f);
                g.drawVerticalLine(juce::roundToInt(x), well.getY(), well.getBottom());
            }
            juce::Path ghostWave;
            const float cy = well.getCentreY();
            const float amp = juce::jmin(26.0f, well.getHeight() * 0.22f);
            constexpr int pts = 48;
            for (int i = 0; i <= pts; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(pts);
                const float env = std::sin(t * juce::MathConstants<float>::pi);
                const float y = cy - std::sin(t * 14.0f) * env * amp;
                const float x = well.getX() + t * well.getWidth();
                if (i == 0) ghostWave.startNewSubPath(x, y);
                else ghostWave.lineTo(x, y);
            }
            g.setColour(KhensuTheme::accentTeal.withAlpha(0.08f));
            g.strokePath(ghostWave, juce::PathStrokeType(1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }

        auto inner = bounds.reduced(20);
        if (reserveActionRow) inner.removeFromBottom(40);
        // UXR-6: a short host (a chart strip, a sidebar chart) keeps the text
        // and drops the glyph row, instead of losing the text to the padding.
        if (inner.getHeight() < 60) {
            inner = bounds.reduced(8, 4);
            const int textH = body.isEmpty() ? 20 : 36; // headline row (+ one body line)
            inner.removeFromTop(juce::jmax(0, (inner.getHeight() - textH) / 2));
        } else {
            auto iconRow = inner.removeFromTop(juce::jmax(34, inner.getHeight() / 2 - 4));
            const auto badge = iconRow.toFloat().withSizeKeepingCentre(32.0f, 32.0f);
            g.setColour(KhensuTheme::accentTeal.withAlpha(0.10f));
            g.fillEllipse(badge);
            g.setColour(KhensuTheme::accentTeal.withAlpha(0.32f));
            g.drawEllipse(badge.reduced(0.5f), 1.0f);
            const float cx = badge.getCentreX(), cy = badge.getCentreY();
            g.setColour(KhensuTheme::accentTeal.withAlpha(0.78f));
            g.fillRoundedRectangle(cx - 7.0f, cy - 3.0f, 3.0f, 9.0f, 1.5f);
            g.fillRoundedRectangle(cx - 1.5f, cy - 7.0f, 3.0f, 13.0f, 1.5f);
            g.fillRoundedRectangle(cx + 4.0f, cy - 4.5f, 3.0f, 10.5f, 1.5f);
        }

        g.setFont(KhensuTheme::labelFont(type::secondary).boldened());
        g.setColour(KhensuTheme::textPrimary);
        // Ellipsize: headlines are caller-supplied and a long one was silently
        // clipped mid-word in a narrow panel (kimi audit P1 #18).
        g.drawText(headline, inner.removeFromTop(20), juce::Justification::centred, true);

        g.setFont(KhensuTheme::bodyFont(type::caption));
        g.setColour(KhensuTheme::textSecondary);
        // Wraps (up to 3 lines) so a sentence-long body is not cut to one line (UXR-6).
        g.drawFittedText(body, inner, juce::Justification::centredTop, 3, 1.0f);
    }

    void paint(juce::Graphics& g) override
    {
        paintInto(g, getLocalBounds(), headline_, body_, actionButton_.isVisible());
    }

    void resized() override
    {
        if (actionButton_.isVisible()) {
            actionButton_.setBounds(getLocalBounds().removeFromBottom(36).withSizeKeepingCentre(120, 28));
        }
    }

  private:
    void applyThemeColours()
    {
        actionButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::accentTeal.withAlpha(0.18f));
        actionButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    }

    juce::String headline_ = "No data";
    juce::String body_ = "Analysis results will appear here.";
    juce::TextButton actionButton_;

    // Cached colours - re-applied on theme change (kimi audit P1 #18/#19).
    ThemeListener themeListener_{[this] {
        applyThemeColours();
        repaint();
    }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(KhensuEmptyState)
};

} // namespace khensu
