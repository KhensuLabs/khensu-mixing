// desktop-app/Source/ui/Dashboard/ReadinessBreakdownBar.cpp
#include "ReadinessBreakdownBar.h"
#include "../shared/KhensuTheme.h"
#include <khensu/ui/StudioStyle.h>

namespace khensu {

void ReadinessBreakdownBar::mouseMove(const juce::MouseEvent& e)
{
    if (!hasData_ || terms_.empty()) return;
    float total = 0.0f;
    for (const auto& t : terms_)
        total += std::max(0.0f, t.points);
    if (total <= 0.0f) {
        hoveredIndex_ = -1;
        repaint();
        return;
    }

    const float x = static_cast<float>(e.position.x);
    float cursorX = 0.0f;
    int idx = -1;
    for (int i = 0; i < static_cast<int>(terms_.size()); ++i) {
        const float w =
            (std::max(0.0f, terms_[static_cast<size_t>(i)].points) / total) * static_cast<float>(getWidth());
        if (x >= cursorX && x < cursorX + w) {
            idx = i;
            break;
        }
        cursorX += w;
    }
    if (idx != hoveredIndex_) {
        hoveredIndex_ = idx;
        repaint();
    }
}

void ReadinessBreakdownBar::paint(juce::Graphics& g)
{
    auto full = getLocalBounds();
    auto labelArea = full.removeFromBottom(14);
    auto b = full.toFloat();
    const float pillR = juce::jmin(5.0f, b.getHeight() * 0.5f);
    ui::studio::drawOledWell(g, b, pillR);

    if (!hasData_ || terms_.empty()) {
        return;
    }

    float total = 0.0f;
    for (const auto& t : terms_)
        total += std::max(0.0f, t.points);

    auto track = b.reduced(1.5f);
    const float segR = juce::jmin(4.0f, track.getHeight() * 0.5f);

    if (total <= 0.01f) {
        // No penalties at all - draw a luminous "clean" bar.
        juce::ColourGradient cleanGrad(KhensuTheme::accentTeal.withAlpha(0.75f), track.getX(), track.getY(),
                                       KhensuTheme::accentTeal.withAlpha(0.35f), track.getX(), track.getBottom(), false);
        g.setGradientFill(cleanGrad);
        g.fillRoundedRectangle(track, segR);
        return;
    }

    // Colour ramp by which term it is - not by magnitude, so the same term
    // is always recognisable at a glance across sessions. Built per paint()
    // so live theme switches pick up the active palette immediately.
    const juce::Colour kColours[] = {
        KhensuTheme::accentRed,  KhensuTheme::accentAmber, KhensuTheme::accentBlue,
        KhensuTheme::accentTeal, KhensuTheme::categoricalIndigo(), KhensuTheme::categoricalOrange(),
    };

    float x = track.getX();
    const float y = track.getY();
    const float h = track.getHeight();
    constexpr float kGap = 2.0f;

    for (int i = 0; i < static_cast<int>(terms_.size()); ++i) {
        const float pts = std::max(0.0f, terms_[static_cast<size_t>(i)].points);
        const float w = (pts / total) * track.getWidth();
        if (w > 1.5f) {
            const float drawW = juce::jmax(2.0f, w - kGap);
            const auto seg = juce::Rectangle<float>(x, y, drawW, h);
            const juce::Colour col = kColours[static_cast<size_t>(i) % 6];
            const bool hot = (i == hoveredIndex_);
            if (hot) {
                g.setColour(col.withAlpha(0.30f));
                g.fillRoundedRectangle(seg.expanded(1.0f), segR + 1.0f);
            }
            juce::ColourGradient segGrad(col.brighter(hot ? 0.18f : 0.05f).withAlpha(hot ? 1.0f : 0.78f), seg.getX(),
                                         seg.getY(), col.darker(0.15f).withAlpha(hot ? 0.92f : 0.60f), seg.getX(),
                                         seg.getBottom(), false);
            g.setGradientFill(segGrad);
            g.fillRoundedRectangle(seg, segR);
        }
        x += w;
    }

    if (hoveredIndex_ >= 0 && hoveredIndex_ < static_cast<int>(terms_.size())) {
        const auto& t = terms_[static_cast<size_t>(hoveredIndex_)];
        g.setColour(KhensuTheme::textPrimary);
        g.setFont(KhensuTheme::bodyFont(type::caption));
        g.drawText(juce::String(t.name) + ": -" + juce::String(t.points, 1) + " pts", labelArea,
                   juce::Justification::centredLeft, true);
    } else {
        g.setColour(KhensuTheme::textTertiary);
        g.setFont(KhensuTheme::bodyFont(type::caption));
        g.drawText("Hover to see what's dragging the score down", labelArea, juce::Justification::centredLeft, true);
    }
}

void ReadinessBreakdownBar::mouseDown(const juce::MouseEvent& e)
{
    if (!hasData_ || terms_.empty()) return;
    float total = 0.0f;
    for (const auto& t : terms_)
        total += std::max(0.0f, t.points);
    if (total <= 0.001f) return;

    const float x = static_cast<float>(e.position.x);
    float cursorX = 0.0f;
    int idx = -1;
    for (int i = 0; i < static_cast<int>(terms_.size()); ++i) {
        const float w =
            (std::max(0.0f, terms_[static_cast<size_t>(i)].points) / total) * static_cast<float>(getWidth());
        if (x >= cursorX && x < cursorX + w) {
            idx = i;
            break;
        }
        cursorX += w;
    }

    if (idx >= 0 && idx < static_cast<int>(terms_.size())) {
        if (onSegmentClicked) {
            onSegmentClicked(terms_[static_cast<size_t>(idx)].name);
        }
    }
}

} // namespace khensu
