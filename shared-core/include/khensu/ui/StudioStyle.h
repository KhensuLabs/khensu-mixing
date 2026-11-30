#pragma once
// UI-5: the studio-grade design tokens shared by the plugin and the desktop
// widgets in khensu/ui (meters, KhensuKnob). Near-monochrome surfaces, ONE
// accent (Palette::accentTeal) and the severity colours only for severity.
// Type scale: 28 display/metric, 17 title, 13 body, 11 label - and every
// number in tabular figures (numberFont) so readouts do not jitter.
// THREAD_CONTEXT(UIThread)

#include <juce_graphics/juce_graphics.h>
#include <khensu/ui/KhensuPalette.h>

namespace khensu::ui::studio {

inline constexpr float kDisplaySize = type::display; ///< measured values, the largest text
inline constexpr float kTitleSize = type::title;
inline constexpr float kBodySize = type::body;
inline constexpr float kLabelSize = type::caption;

inline constexpr int kPad = 12;    ///< outer padding of a card / strip
inline constexpr int kGap = 8;     ///< gap between controls
inline constexpr float kRadius = 6.0f;

/// Palette::uiFont with OpenType tabular figures ("tnum"), for every number.
inline juce::Font numberFont(float size, int style = juce::Font::plain)
{
    auto font = Palette::uiFont(size, style);
    font.setFeatureSetting({juce::FontFeatureTag{"tnum"}, juce::FontFeatureSetting::featureEnabled});
    return font;
}

/// Small upper-case labels ("INTEGRATED", "dBTP").
inline juce::Font labelFont(float size = kLabelSize) { return Palette::uiFont(size, juce::Font::plain); }

// Derived surface tones. Functions, not statics: Palette's colours live in
// another translation unit (static initialisation order).
inline juce::Colour surface() { return Palette::bgPanel; }
inline juce::Colour surfaceRaised() { return Palette::bgPanel.brighter(0.12f); }
inline juce::Colour track() { return Palette::bgPanel.brighter(0.35f); }
inline juce::Colour hairline() { return Palette::textPrimary.withAlpha(0.10f); }
inline juce::Colour neutralFill() { return Palette::textPrimary.withAlpha(0.55f); }

/// Recessed OLED display well for charts, spectra, meters and transfer curves:
/// true-black (#050709) in Dark, pure black in HighContrast, cool recessed
/// alabaster in Light so luminous traces pop cleanly in every theme.
inline juce::Colour oledWell()
{
    switch (Palette::currentTheme()) {
    case Palette::Theme::HighContrast: return juce::Colour(0xff000000); // theme-exempt(per-theme OLED display well)
    case Palette::Theme::Light:        return juce::Colour(0xffe9edf2); // theme-exempt(per-theme OLED display well)
    case Palette::Theme::Dark:         break;
    }
    return juce::Colour(0xff050709); // theme-exempt(per-theme OLED display well)
}

/// Paints a recessed OLED display well with subtle top inner shadow and bottom
/// specular rim so data plots read as precision instrument screens.
inline void drawOledWell(juce::Graphics& g, juce::Rectangle<float> r, float radius = 6.0f)
{
    if (r.isEmpty()) return;
    const bool light = Palette::currentTheme() == Palette::Theme::Light;
    const bool hc = Palette::currentTheme() == Palette::Theme::HighContrast;
    const float rad = juce::jmin(radius, juce::jmin(r.getWidth(), r.getHeight()) * 0.25f);

    g.setColour(oledWell());
    g.fillRoundedRectangle(r, rad);

    // Soft recessed inner top shadow (gives physical screen depth).
    const float shadowH = juce::jmin(14.0f, r.getHeight() * 0.22f);
    juce::ColourGradient topShadow(juce::Colours::black.withAlpha(light ? 0.08f : 0.45f), r.getCentreX(), r.getY(), // theme-exempt(recessed shadow)
                                   juce::Colours::transparentBlack, r.getCentreX(), r.getY() + shadowH, false);
    g.setGradientFill(topShadow);
    g.fillRoundedRectangle(r.withHeight(shadowH), rad);

    // Subtle bezel border: darker top-left recess, faint specular bottom-right lip.
    const auto rimTop = light ? juce::Colours::black.withAlpha(0.14f) // theme-exempt(recessed bezel shadow)
                              : (hc ? juce::Colours::white.withAlpha(0.35f) : juce::Colours::black.withAlpha(0.75f)); // theme-exempt(recessed bezel)
    const auto rimBot = light ? juce::Colours::white.withAlpha(0.85f) // theme-exempt(specular bezel lip)
                              : (hc ? juce::Colours::white.withAlpha(0.45f) : juce::Colours::white.withAlpha(0.11f)); // theme-exempt(specular bezel lip)
    juce::ColourGradient bezel(rimTop, r.getTopLeft(), rimBot, r.getBottomRight(), false);
    g.setGradientFill(bezel);
    g.drawRoundedRectangle(r.reduced(0.5f), rad, 1.0f);
}

/// A dB-like value as text with `decimals` places, "-inf" below `floor`.
inline juce::String formatDb(float value, int decimals = 1, float floor = -99.0f)
{
    if (!(value > floor)) return juce::CharPointer_UTF8("-\xe2\x88\x9e"); // utf8-exempt(minus infinity glyph)
    return juce::String(value, decimals);
}

} // namespace khensu::ui::studio
