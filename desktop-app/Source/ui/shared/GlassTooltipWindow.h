// desktop-app/Source/ui/shared/GlassTooltipWindow.h
// LG-15: the app's tooltip window, drawn as a glass panel that refracts the
// live smoke backdrop like the cards do. It lives inside the main window (a
// child of the AppController), so it knows where it sits over the backdrop;
// a desktop-level tooltip window would not, and gets the stand-alone frosted
// plate (KhensuLookAndFeel::drawTooltip) instead.
#pragma once
#include <JuceHeader.h>
#include "KhensuLookAndFeel.h"

namespace khensu {

class GlassTooltipWindow final : public juce::TooltipWindow {
  public:
    explicit GlassTooltipWindow(juce::Component* parent, int delayMs = 700) : juce::TooltipWindow(parent, delayMs)
    {
        // Rounded glass corners show what is behind them, so the window is
        // not opaque (TooltipWindow's constructor made it opaque).
        setOpaque(false);
    }

    void paint(juce::Graphics& g) override
    {
        auto* root = getTopLevelComponent();
        if (root == nullptr || root == this || isOnDesktop()) {
            getLookAndFeel().drawTooltip(g, lastTip_, getWidth(), getHeight()); // no backdrop: the frosted plate
            return;
        }
        const auto bounds = getLocalBounds();
        KhensuLookAndFeel::drawGlassPanel(
            g, bounds, GlassPanelVariant::Raised,
            KhensuLookAndFeel::glassBackdrop(root->getLocalBounds(), GlassPanelVariant::Raised),
            root->getLocalArea(this, bounds));
        KhensuLookAndFeel::drawTooltipText(g, getTipText(), getWidth(), getHeight());
    }

    /// TooltipWindow keeps the text it shows private; it is always the last
    /// tip this returned (the timer asks for the component under the mouse).
    juce::String getTipFor(juce::Component& c) override
    {
        lastTip_ = juce::TooltipWindow::getTipFor(c);
        return lastTip_;
    }

  private:
    const juce::String& getTipText() const noexcept { return lastTip_; }
    juce::String lastTip_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GlassTooltipWindow)
};

} // namespace khensu
