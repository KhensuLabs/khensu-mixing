#include "KhensuLookAndFeel.h"
#include "ButtonRole.h"
#include "KhensuTheme.h"
#include <khensu/ui/StudioStyle.h>
#include "LiquidSmokeBackdrop.h"
#include <cmath>
#include <vector>

namespace {

// One separable box-blur pass (horizontal or vertical) on ARGB images,
// through BitmapData: the premultiplied channels are averaged directly (the
// correct blur where alpha varies; identical to the old per-Colour average
// for the opaque backgrounds this runs on). A plain double-buffer, since each
// pass must read its UNMODIFIED neighbours, not partially-blurred ones.
// getPixelAt()/setPixelAt() used to do this; on a native (Direct2D) image
// each call maps the bitmap, which made a whole-window backdrop cost ~150 ms
// at 4K.
juce::Image boxBlurPass(const juce::Image& src, bool horizontal, int radius)
{
    const int w = src.getWidth(), h = src.getHeight();
    juce::Image dst(juce::Image::ARGB, w, h, false, juce::SoftwareImageType());
    const juce::Image::BitmapData in(src, juce::Image::BitmapData::readOnly);
    juce::Image::BitmapData out(dst, juce::Image::BitmapData::writeOnly);
    const int count = 2 * radius + 1;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int acc[4] = {0, 0, 0, 0};
            for (int d = -radius; d <= radius; ++d) {
                const int sx = horizontal ? juce::jlimit(0, w - 1, x + d) : x;
                const int sy = horizontal ? y : juce::jlimit(0, h - 1, y + d);
                const juce::uint8* px = in.getPixelPointer(sx, sy);
                for (int c = 0; c < 4; ++c) acc[c] += px[c];
            }
            juce::uint8* q = out.getPixelPointer(x, y);
            for (int c = 0; c < 4; ++c) q[c] = static_cast<juce::uint8>(acc[c] / count);
        }
    }
    return dst;
}

} // namespace

namespace khensu {

KhensuLookAndFeel::KhensuLookAndFeel()
{
    applyThemeColours();
}

KhensuLookAndFeel::~KhensuLookAndFeel() = default;

void KhensuLookAndFeel::applyThemeColours()
{
    setColour(juce::ResizableWindow::backgroundColourId, KhensuTheme::bgVoid);
    setColour(juce::Label::textColourId, KhensuTheme::textPrimary);
    setColour(juce::TextButton::buttonColourId, KhensuTheme::bgSurface);
    setColour(juce::TextButton::buttonOnColourId, KhensuTheme::accentTealDim);
    setColour(juce::TextButton::textColourOffId, KhensuTheme::textSecondary);
    setColour(juce::TextButton::textColourOnId, KhensuTheme::accentTeal);
    setColour(juce::ComboBox::backgroundColourId, KhensuTheme::bgRaised);
    setColour(juce::ComboBox::textColourId, KhensuTheme::textPrimary);
    setColour(juce::ComboBox::outlineColourId, KhensuTheme::borderSubtle);
    setColour(juce::ComboBox::arrowColourId, KhensuTheme::textTertiary);
    setColour(juce::Slider::thumbColourId, KhensuTheme::accentTeal);
    setColour(juce::Slider::trackColourId, KhensuTheme::bgRaised);
    setColour(juce::Slider::backgroundColourId, KhensuTheme::bgSurface);
    setColour(juce::Slider::rotarySliderFillColourId, KhensuTheme::accentTeal);
    setColour(juce::Slider::rotarySliderOutlineColourId, KhensuTheme::borderSubtle);
    // Value boxes beside sliders: JUCE's default was white text, invisible
    // on the Light theme's surfaces (the Issues screen's Fix amount).
    setColour(juce::Slider::textBoxTextColourId, KhensuTheme::textPrimary);
    setColour(juce::Slider::textBoxBackgroundColourId, KhensuTheme::bgRaised);
    setColour(juce::Slider::textBoxOutlineColourId, KhensuTheme::borderSubtle);
    setColour(juce::Slider::textBoxHighlightColourId, KhensuTheme::accentTealDim);
}

juce::Font KhensuLookAndFeel::getLabelFont(juce::Label& label)
{
    // A label that set one of the theme's fonts (bundled Space Grotesk or
    // JetBrains Mono) is drawn in it. This override used to return 13 px
    // plain for every label, so each label.setFont() in the app - section
    // headings, small notes, mono readouts - was silently ignored (found with
    // UX-15). Any other font (JUCE's default, never set) keeps the 13 px UI
    // font: the default face can render UTF-8 as mojibake.
    const auto font = label.getFont();
    static const juce::String uiFace = khensu::KhensuTheme::uiFont(khensu::type::body).getTypefaceName();
    static const juce::String monoFace = khensu::KhensuTheme::monoFont(khensu::type::body).getTypefaceName();
    const auto face = font.getTypefaceName();
    static const juce::String numericFace = khensu::KhensuTheme::numericFont(khensu::type::body).getTypefaceName(); // UI-4
    if (face == uiFace || face == monoFace || face == numericFace)
        return font.withHeight(std::max(font.getHeight(), khensu::KhensuTheme::kMinTextPx));
    return khensu::KhensuTheme::uiFont(khensu::type::body, juce::Font::plain);
}

juce::Font KhensuLookAndFeel::getTextButtonFont(juce::TextButton& /*button*/, int buttonHeight)
{
    // UX-4: a 12 px floor - min(14, h * 0.44) gave a 20 px button 8.8 px text.
    // Capped at 80% of the height so a button a layout squeezed below ~15 px
    // (a layout bug of its own) shrinks its label instead of spilling it.
    const float h = (float)buttonHeight;
    return khensu::KhensuTheme::uiFont(juce::jmin(juce::jlimit(12.0f, 14.0f, h * 0.5f), h * 0.8f), juce::Font::bold);
}

void KhensuLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& button,
                                             const juce::Colour& backgroundColour, bool shouldDrawButtonAsHighlighted,
                                             bool shouldDrawButtonAsDown)
{
    auto bounds = button.getLocalBounds().toFloat().reduced(1.0f);
    // LG-8: softer liquid-glass geometry (clamped for small icon buttons).
    const float cornerSize = juce::jmin(KhensuTheme::radiusButton, bounds.getHeight() * 0.35f);

    const bool enabled = button.isEnabled();
    const bool primary = button_role::isPrimary(button);
    const bool toggled = button.getToggleState();
    const bool strong = primary || toggled;
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;

    // LG-13: soft teal ambient glow underneath enabled primary buttons.
    if (primary && enabled && !shouldDrawButtonAsDown) {
        const float glowAlpha = shouldDrawButtonAsHighlighted ? 0.30f : 0.20f;
        auto glowRect = bounds.translated(0.0f, 2.0f).expanded(1.5f, 1.0f);
        g.setColour(KhensuTheme::accentTeal.withAlpha(glowAlpha));
        g.fillRoundedRectangle(glowRect, cornerSize + 1.5f);
    }

    juce::Colour baseColour = primary ? KhensuTheme::accentTeal.withAlpha(0.95f)
                                      : backgroundColour.withAlpha(strong ? 0.62f : 0.26f);

    if (!enabled)
        baseColour = baseColour.withMultipliedSaturation(0.25f).withMultipliedAlpha(0.45f);
    else if (shouldDrawButtonAsDown)
        baseColour = baseColour.darker(0.24f).withAlpha(primary ? 0.92f : 0.80f);
    else if (shouldDrawButtonAsHighlighted)
        baseColour = baseColour.brighter(0.10f).withAlpha(primary ? 0.98f : 0.72f);

    if (primary && enabled) {
        // LG-13: vertical teal luminance gradient for flagship primary CTA.
        juce::ColourGradient grad(baseColour.brighter(0.14f), bounds.getCentreX(), bounds.getY(),
                                  baseColour.darker(0.12f), bounds.getCentreX(), bounds.getBottom(), false);
        g.setGradientFill(grad);
    } else {
        g.setColour(baseColour);
    }
    g.fillRoundedRectangle(bounds, cornerSize);

    // Soft glass top sheen on enabled buttons.
    if (enabled) {
        const auto sheenTop = primary ? juce::Colours::white.withAlpha(0.24f)
                                      : KhensuTheme::highlight.withMultipliedAlpha(light ? 1.0f : 1.8f);
        juce::ColourGradient sheen(sheenTop, bounds.getCentreX(), bounds.getY(), sheenTop.withAlpha(0.0f),
                                   bounds.getCentreX(), bounds.getY() + bounds.getHeight() * 0.52f, false);
        g.setGradientFill(sheen);
        g.fillRoundedRectangle(bounds, cornerSize);
    }

    // LG-9: interactive cursor-tracking specular sheen on hover.
    if (enabled && shouldDrawButtonAsHighlighted) {
        drawCursorSheen(g, bounds, cornerSize, button.getMouseXYRelative().toFloat(), primary ? 0.9f : 1.1f);
    }

    // LG-5: curved Fresnel specular border (bright top-left, subtle bounce bottom-right).
    const juce::Colour edgeBright =
        primary && enabled ? juce::Colours::white.withAlpha(0.42f)
        : (enabled && shouldDrawButtonAsHighlighted) ? KhensuTheme::borderActive.withMultipliedAlpha(1.8f)
                                                     : KhensuTheme::borderActive;
    const juce::Colour edgeQuiet =
        enabled ? KhensuTheme::borderSubtle : KhensuTheme::borderSubtle.withMultipliedAlpha(0.6f);
    juce::ColourGradient borderGrad(enabled ? edgeBright : edgeQuiet, bounds.getTopLeft(), edgeQuiet,
                                    bounds.getBottomRight(), false);
    if (enabled && toggled && !primary)
        borderGrad.addColour(0.5, KhensuTheme::accentTeal.withAlpha(0.45f));
    g.setGradientFill(borderGrad);
    g.drawRoundedRectangle(bounds, cornerSize, 1.0f);

    // Crisp top inner specular highlight on primary buttons (LG-13).
    if (primary && enabled && bounds.getWidth() > cornerSize * 2.5f) {
        g.setColour(juce::Colours::white.withAlpha(0.35f));
        g.drawHorizontalLine(juce::roundToInt(bounds.getY() + 1.0f), bounds.getX() + cornerSize,
                             bounds.getRight() - cornerSize);
    }

    // Keyboard-focus ring (accessibility).
    if (enabled && button.hasKeyboardFocus(false)) {
        g.setColour(KhensuTheme::focusRing.withAlpha(0.92f));
        g.drawRoundedRectangle(bounds.reduced(0.5f), cornerSize, 1.6f);
    }
}

void KhensuLookAndFeel::drawButtonText(juce::Graphics& g, juce::TextButton& button,
                                       bool /*shouldDrawButtonAsHighlighted*/, bool /*shouldDrawButtonAsDown*/)
{
    auto font = getTextButtonFont(button, button.getHeight());
    g.setFont(font);
    // Disabled text drops to the tertiary tone so the label matches the dimmed
    // background drawn above - previously it stayed at full strength, leaving a
    // crisp label on a faded plate (kimi audit P0 #3).
    juce::Colour text = button.findColour(button.isMouseButtonDown() ? juce::TextButton::textColourOnId
                                                                     : juce::TextButton::textColourOffId);
    if (button_role::isPrimary(button)) {
        // On a filled primary the accent text colour would vanish into the
        // fill: take whichever of the two text tokens contrasts more.
        const auto fill = KhensuTheme::accentTeal;
        const auto contrast = [&fill](juce::Colour c) {
            return std::abs(c.getPerceivedBrightness() - fill.getPerceivedBrightness());
        };
        text = contrast(KhensuTheme::bgBase) > contrast(KhensuTheme::textPrimary) ? KhensuTheme::bgBase
                                                                                  : KhensuTheme::textPrimary;
    }
    g.setColour(!button.isEnabled() ? KhensuTheme::textTertiary : text);

    auto yIndent = juce::jmin(4, button.getHeight() / 8);
    auto leftIndent = juce::jmin(8, button.getWidth() / 12);

    // Fitted: with the 12 px floor a long label in a narrow button narrows a
    // little before it ellipsizes.
    g.drawFittedText(button.getButtonText(), leftIndent, yIndent, button.getWidth() - (leftIndent * 2),
                     button.getHeight() - (yIndent * 2), juce::Justification::centred, 1, 0.85f);
}

void KhensuLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height, float sliderPos,
                                         float minSliderPos, float maxSliderPos, juce::Slider::SliderStyle style,
                                         juce::Slider& slider)
{
    if (style != juce::Slider::LinearHorizontal && style != juce::Slider::LinearVertical) {
        juce::LookAndFeel_V4::drawLinearSlider(g, x, y, width, height, sliderPos, minSliderPos, maxSliderPos, style,
                                               slider);
        return;
    }
    const bool horizontal = style == juce::Slider::LinearHorizontal;
    const auto bounds = juce::Rectangle<int>(x, y, width, height).toFloat();
    const float track = 5.0f;
    const auto centre = bounds.getCentre();
    const auto start = horizontal ? juce::Point<float>(bounds.getX(), centre.y) : juce::Point<float>(centre.x, bounds.getBottom());
    const auto end = horizontal ? juce::Point<float>(bounds.getRight(), centre.y) : juce::Point<float>(centre.x, bounds.getY());
    const auto value = horizontal ? juce::Point<float>(sliderPos, centre.y) : juce::Point<float>(centre.x, sliderPos);
    const float alpha = slider.isEnabled() ? 1.0f : 0.4f;
    const bool bipolar = slider.getMinimum() < 0.0 && slider.getMaximum() > 0.0;

    // Subtle calibrated fader scale ticks along the channel.
    if ((horizontal ? bounds.getWidth() : bounds.getHeight()) >= 60.0f) {
        constexpr int kTicks = 9;
        for (int i = 0; i < kTicks; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kTicks - 1);
            const bool isZero = bipolar && i == kTicks / 2;
            g.setColour(KhensuTheme::textPrimary.withAlpha((isZero ? 0.36f : 0.14f) * alpha));
            if (horizontal) {
                const float tx = bounds.getX() + t * bounds.getWidth();
                g.drawVerticalLine(juce::roundToInt(tx), centre.y + track * 0.5f + 2.5f,
                                   centre.y + track * 0.5f + (isZero ? 7.0f : 5.0f));
            } else {
                const float ty = bounds.getY() + t * bounds.getHeight();
                g.drawHorizontalLine(juce::roundToInt(ty), centre.x + track * 0.5f + 2.5f,
                                     centre.x + track * 0.5f + (isZero ? 7.0f : 5.0f));
            }
        }
    }

    // Recessed OLED fader channel.
    juce::Path back;
    back.startNewSubPath(start);
    back.lineTo(end);
    g.setColour(ui::studio::oledWell().withAlpha(0.85f * alpha)); // the theme's display well, light in Light
    g.strokePath(back, juce::PathStrokeType(track + 1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour(KhensuTheme::borderActive.withMultipliedAlpha(0.55f * alpha));
    g.strokePath(back, juce::PathStrokeType(track, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Luminous active fill (from zero for bipolar sliders, from start otherwise).
    const auto fillOrigin = bipolar
        ? (horizontal ? juce::Point<float>(bounds.getX() + static_cast<float>(slider.valueToProportionOfLength(0.0)) * bounds.getWidth(), centre.y)
                      : juce::Point<float>(centre.x, bounds.getBottom() - static_cast<float>(slider.valueToProportionOfLength(0.0)) * bounds.getHeight()))
        : start;
    juce::Path fill;
    fill.startNewSubPath(fillOrigin);
    fill.lineTo(value);
    g.setColour(KhensuTheme::accentTeal.withAlpha(0.24f * alpha));
    g.strokePath(fill, juce::PathStrokeType(track + 4.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour(KhensuTheme::accentTeal.withMultipliedAlpha(alpha));
    g.strokePath(fill, juce::PathStrokeType(track, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // LG-13: frosted glass thumb pill (long axis along the track) with a
    // soft contact shadow, a top specular sheen and a Fresnel rim.
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;
    const float cross = juce::jmin(14.0f, (horizontal ? bounds.getHeight() : bounds.getWidth()) - 2.0f);
    const float along = juce::jmax(cross, juce::jmin(24.0f, cross * 1.7f));
    const auto thumbRect = (horizontal ? juce::Rectangle<float>(along, cross) : juce::Rectangle<float>(cross, along))
                               .withCentre(value);
    const float pillR = cross * 0.5f;
    g.setColour(KhensuTheme::shadowColour.withMultipliedAlpha(0.65f * alpha));
    g.fillRoundedRectangle(thumbRect.translated(0.0f, 1.5f).expanded(0.5f), pillR + 0.5f);
    // Frosted body: translucent surface over a whisper of the accent.
    g.setColour(KhensuTheme::bgOverlay.withAlpha((light ? 0.92f : 0.80f) * alpha));
    g.fillRoundedRectangle(thumbRect, pillR);
    g.setColour(KhensuTheme::accentTeal.withAlpha(0.14f * alpha));
    g.fillRoundedRectangle(thumbRect, pillR);
    const auto spec = juce::Colours::white.withAlpha((light ? 0.70f : 0.30f) * alpha);
    juce::ColourGradient sheen(spec, thumbRect.getCentreX(), thumbRect.getY(), spec.withAlpha(0.0f),
                               thumbRect.getCentreX(), thumbRect.getCentreY() + 1.0f, false);
    g.setGradientFill(sheen);
    g.fillRoundedRectangle(thumbRect.reduced(0.5f), pillR);
    juce::ColourGradient rim(juce::Colours::white.withAlpha((light ? 0.9f : 0.55f) * alpha), thumbRect.getTopLeft(),
                             KhensuTheme::borderActive.withMultipliedAlpha(alpha), thumbRect.getBottomRight(), false);
    g.setGradientFill(rim);
    g.drawRoundedRectangle(thumbRect.reduced(0.5f), pillR - 0.5f, 1.0f);
    // A short centre grip line in the accent: where the value is.
    g.setColour(KhensuTheme::accentTeal.withAlpha(0.9f * alpha));
    if (horizontal)
        g.fillRoundedRectangle(juce::Rectangle<float>(1.5f, cross * 0.46f).withCentre(value), 0.75f);
    else
        g.fillRoundedRectangle(juce::Rectangle<float>(cross * 0.46f, 1.5f).withCentre(value), 0.75f);

    if (slider.hasKeyboardFocus(true)) {
        g.setColour(KhensuTheme::focusRing);
        g.drawRoundedRectangle(thumbRect.expanded(2.0f), pillR + 2.0f, 1.5f);
    }
}

void KhensuLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                                         float sliderPosProportional, float rotaryStartAngle, float rotaryEndAngle,
                                         juce::Slider& slider)
{
    auto fill = slider.findColour(juce::Slider::rotarySliderFillColourId);

    auto bounds = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(6.0f);
    auto radius = juce::jmin(bounds.getWidth(), bounds.getHeight()) * 0.5f;
    auto toX = bounds.getCentreX();
    auto toY = bounds.getCentreY();
    auto lineW = 3.5f;
    auto arcRadius = radius - lineW * 1.5f;

    // Recessed background track arc.
    juce::Path backgroundArc;
    backgroundArc.addCentredArc(toX, toY, arcRadius, arcRadius, 0.0f, rotaryStartAngle, rotaryEndAngle, true);
    g.setColour(KhensuTheme::bgVoid.withAlpha(0.45f));
    g.strokePath(backgroundArc,
                 juce::PathStrokeType(lineW + 2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour(KhensuTheme::bgRaised);
    g.strokePath(backgroundArc,
                 juce::PathStrokeType(lineW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    const auto valArcAngle = rotaryStartAngle + sliderPosProportional * (rotaryEndAngle - rotaryStartAngle);
    if (slider.isEnabled()) {
        // LG-13: two-pass glowing value arc (wide low-alpha halo + crisp core).
        juce::Path valueArc;
        valueArc.addCentredArc(toX, toY, arcRadius, arcRadius, 0.0f, rotaryStartAngle, valArcAngle, true);
        g.setColour(fill.withAlpha(0.24f));
        g.strokePath(valueArc,
                     juce::PathStrokeType(lineW + 4.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour(fill);
        g.strokePath(valueArc,
                     juce::PathStrokeType(lineW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // LG-13: beveled glass center cap with drop shadow and radial specular sheen.
    const float capRadius = radius * 0.48f;
    const auto capRect = juce::Rectangle<float>(toX - capRadius, toY - capRadius, capRadius * 2.0f, capRadius * 2.0f);
    g.setColour(KhensuTheme::shadowColour.withAlpha(0.5f));
    g.fillEllipse(capRect.translated(0.0f, 2.0f));

    juce::ColourGradient capGrad(KhensuTheme::bgOverlay.brighter(0.18f), toX - capRadius * 0.45f,
                                 toY - capRadius * 0.45f, KhensuTheme::bgVoid.brighter(0.03f), toX + capRadius,
                                 toY + capRadius, true);
    g.setGradientFill(capGrad);
    g.fillEllipse(capRect);

    juce::ColourGradient capBorder(KhensuTheme::borderActive.brighter(0.4f), capRect.getTopLeft(),
                                   KhensuTheme::borderSubtle, capRect.getBottomRight(), false);
    g.setGradientFill(capBorder);
    g.drawEllipse(capRect.reduced(0.5f), 1.0f);

    if (slider.isEnabled()) {
        // Luminous indicator pip + pointer needle.
        const float sinA = std::sin(valArcAngle);
        const float cosA = std::cos(valArcAngle);
        const float needleStart = capRadius * 0.45f;
        const float needleEnd = radius * 0.86f;
        juce::Path needle;
        needle.startNewSubPath(toX + needleStart * sinA, toY - needleStart * cosA);
        needle.lineTo(toX + needleEnd * sinA, toY - needleEnd * cosA);
        g.setColour(fill.withAlpha(0.32f));
        g.strokePath(needle, juce::PathStrokeType(4.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour(fill.brighter(0.25f));
        g.strokePath(needle, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        const float pipX = toX + (capRadius * 0.68f) * sinA;
        const float pipY = toY - (capRadius * 0.68f) * cosA;
        g.setColour(juce::Colours::white.withAlpha(0.9f));
        g.fillEllipse(pipX - 1.8f, pipY - 1.8f, 3.6f, 3.6f);
    }
}

void KhensuLookAndFeel::drawGlassmorphicBackground(juce::Graphics& g, juce::Rectangle<int> bounds,
                                                   const std::vector<float>& waveformPeaks, double playbackProgress)
{
    // Calm, near-black background (kimi audit P0: retire the glowing neon
    // teal/purple orbs - they read as generic AI-SaaS, not a pro audio tool).
    // A whisper of vertical gradient gives depth without colour; the palette's
    // own bgVoid drives it so themes stay consistent.
    const juce::Colour top = KhensuTheme::bgVoid;
    const juce::Colour bottom = KhensuTheme::bgVoid.brighter(0.015f);
    juce::ColourGradient bgGrad(top, 0.0f, 0.0f, bottom, 0.0f, (float)bounds.getHeight(), false);
    g.setGradientFill(bgGrad);
    g.fillAll();

    // Draw background downsampled playhead waveform backdrop if peaks exist
    if (!waveformPeaks.empty()) {
        juce::Path p;
        float w = (float)bounds.getWidth() - 200.0f;        // leave room for sidebar
        float startX = 170.0f;                              // start after sidebar
        float h = 120.0f;                                   // waveform height
        float centerY = (float)bounds.getBottom() - 100.0f; // position near bottom

        float step = w / (float)waveformPeaks.size();
        for (size_t i = 0; i < waveformPeaks.size(); ++i) {
            float x = startX + i * step;
            float val = waveformPeaks[i] * (h * 0.5f);
            if (i == 0)
                p.startNewSubPath(x, centerY - val);
            else
                p.lineTo(x, centerY - val);
        }
        for (int i = (int)waveformPeaks.size() - 1; i >= 0; --i) {
            float x = startX + i * step;
            float val = waveformPeaks[(size_t)i] * (h * 0.5f);
            p.lineTo(x, centerY + val);
        }
        p.closeSubPath();

        // Draw waveform path with low contrast ambient color
        g.setColour(KhensuTheme::accentTeal.withAlpha(0.04f));
        g.fillPath(p);
        g.setColour(KhensuTheme::accentTeal.withAlpha(0.06f));
        g.strokePath(p, juce::PathStrokeType(1.0f));

        // UI-7: no full-height playhead line here. It swept across every
        // card while playing - motion that explained nothing. The playback
        // position shows on the transport and the waveform only.
        juce::ignoreUnused(playbackProgress);
    }
}

namespace {

juce::Colour glassFill(GlassPanelVariant variant)
{
    return (variant == GlassPanelVariant::Raised) ? KhensuTheme::bgRaised.withAlpha(0.84f)
                                                  : KhensuTheme::bgSurface.withAlpha(0.56f);
}

/// Shared body of both drawGlassPanel() overloads; `drawBackdrop` paints the
/// blurred backdrop (clipped to the panel's rounded shape) or nothing.
template <typename DrawBackdrop>
void drawGlassPanelImpl(juce::Graphics& g, juce::Rectangle<int> bounds, GlassPanelVariant variant,
                        juce::Rectangle<int> tintedCover, DrawBackdrop&& drawBackdrop)
{
    auto b = bounds.toFloat().reduced(0.5f);
    // LG-8: softer liquid-glass geometry (clamped for small panels).
    const float radius = juce::jmin(KhensuTheme::radiusCard, juce::jmin(b.getWidth(), b.getHeight()) * 0.35f);
    const int inset = 1 + static_cast<int>(radius);
    tintedCover = tintedCover.getIntersection(bounds);
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;

    // ── Ambient + Contact Shadow ────────────────────────────────────
    {
        const float shadowScale = (variant == GlassPanelVariant::Raised) ? 1.35f : 0.95f;
        const float shadowOffset = (variant == GlassPanelVariant::Raised) ? 10.0f : 5.0f;
        auto shadow = b.translated(0.0f, shadowOffset).expanded(shadowOffset * 0.45f);
        juce::ColourGradient sg(KhensuTheme::shadowColour.withMultipliedAlpha(shadowScale), shadow.getCentreX(),
                                shadow.getY(), juce::Colours::transparentBlack, shadow.getCentreX(), shadow.getBottom(),
                                false);
        g.setGradientFill(sg);
        g.saveState();
        if (!tintedCover.isEmpty()) {
            g.excludeClipRegion(bounds.reduced(inset, 1).getIntersection(tintedCover));
            g.excludeClipRegion(bounds.reduced(1, inset).getIntersection(tintedCover));
        }
        g.fillRoundedRectangle(shadow, radius + 2.0f);
        g.restoreState();
    }

    // ── Fill + Live Refracted Backdrop + Micro-Grain ────────────────
    if (variant == GlassPanelVariant::Void) {
        g.setColour(KhensuTheme::bgBase);
        g.fillRoundedRectangle(b, radius);
    } else {
        drawBackdrop(b, radius);

        g.setColour(glassFill(variant));
        g.saveState();
        if (!tintedCover.isEmpty()) g.excludeClipRegion(tintedCover);
        g.fillRoundedRectangle(b, radius);
        g.restoreState();

        // LG-7: etched-crystal micro-grain (tileable 128x128 blue noise;
        // lighter on the Light theme).
        {
            const auto& grain = LiquidSmokeBackdrop::microGrainTexture(light);
            if (grain.isValid()) {
                g.saveState();
                juce::Path clip;
                clip.addRoundedRectangle(b, radius);
                g.reduceClipRegion(clip);
                g.setFillType(juce::FillType(grain, juce::AffineTransform()));
                g.fillRect(b);
                g.restoreState();
            }
        }

        // Soft curved liquid-glass top sheen catching ambient light.
        const auto sheenTop = light ? juce::Colours::white.withAlpha(0.40f)
                                    : juce::Colours::white.withAlpha(variant == GlassPanelVariant::Raised ? 0.08f : 0.055f);
        juce::ColourGradient sheen(sheenTop, b.getCentreX(), b.getY(), sheenTop.withAlpha(0.0f), b.getCentreX(),
                                   b.getY() + b.getHeight() * 0.42f, false);
        g.setGradientFill(sheen);
        g.saveState();
        g.reduceClipRegion(bounds.withHeight(static_cast<int>(std::ceil(b.getHeight() * 0.44f)) + 2));
        g.fillRoundedRectangle(b, radius);
        g.restoreState();

        // Subtle inner edge-lensing glow along the bottom-right rim (LG-6).
        if (!light) {
            juce::ColourGradient bounce(KhensuTheme::accentTeal.withAlpha(0.0f), b.getCentreX(),
                                        b.getBottom() - juce::jmin(28.0f, b.getHeight() * 0.3f),
                                        KhensuTheme::accentTeal.withAlpha(0.035f), b.getRight(), b.getBottom(), false);
            g.setGradientFill(bounce);
            g.fillRoundedRectangle(b, radius);
        }
    }

    // ── LG-5: Layered Curved Fresnel Specular Rim ───────────────────
    if (variant != GlassPanelVariant::Void) {
        // Outer 1 px dark separation hairline (gives physical glass thickness).
        if (!light) {
            g.setColour(KhensuTheme::shadowColour.withAlpha(0.45f));
            g.drawRoundedRectangle(b.expanded(0.5f), radius + 0.5f, 1.0f);
        }

        // Curved Fresnel rim: bright top-left specular (slightly teal-tinted),
        // falling to transparent mid-edge, rising softly at bottom-right bounce.
        const auto rimTopLeft =
            light ? juce::Colours::white.withAlpha(0.85f)
                  : juce::Colours::white.interpolatedWith(KhensuTheme::accentTeal, 0.16f)
                        .withAlpha(variant == GlassPanelVariant::Raised ? 0.28f : 0.21f);
        const auto rimMid = KhensuTheme::borderSubtle.withMultipliedAlpha(0.85f);
        const auto rimBounce =
            light ? KhensuTheme::borderSubtle
                  : KhensuTheme::accentTeal.interpolatedWith(juce::Colours::white, 0.35f).withAlpha(0.08f);

        juce::ColourGradient rim(rimTopLeft, b.getX(), b.getY(), rimBounce, b.getRight(), b.getBottom(), false);
        rim.addColour(0.45, rimMid);
        g.setGradientFill(rim);
        g.drawRoundedRectangle(b, radius, 1.0f);

        // Crisp inner top specular lip following the rounded top edge.
        if (b.getWidth() > radius * 2.5f && b.getHeight() > 16.0f) {
            const auto lip = light ? juce::Colours::white.withAlpha(0.65f) : juce::Colours::white.withAlpha(0.14f);
            juce::ColourGradient topLip(lip.withAlpha(0.0f), b.getX() + radius * 0.5f, b.getY() + 1.0f,
                                        lip.withAlpha(0.0f), b.getRight() - radius * 0.5f, b.getY() + 1.0f, false);
            topLip.addColour(0.28, lip);
            topLip.addColour(0.72, lip.withMultipliedAlpha(0.65f));
            g.setGradientFill(topLip);
            g.drawLine(b.getX() + radius * 0.7f, b.getY() + 1.0f, b.getRight() - radius * 0.7f, b.getY() + 1.0f, 1.0f);
        }
    }
}

void clipToPanel(juce::Graphics& g, juce::Rectangle<float> b, float radius)
{
    juce::Path clip;
    clip.addRoundedRectangle(b, radius);
    g.reduceClipRegion(clip);
}

/// LG-6: draws `img`'s `src` region (image pixels, fractional allowed)
/// stretched over `dest`, clipped to the panel shape `b`, as glass would
/// refract it: the body slightly magnified about its centre, then a thin rim
/// band re-sampled a little more magnified and shifted toward the light (top
/// left), so the backdrop visibly bends at the edge. Two image draws, no
/// extra buffers. The rim is drawn OVER the body at partial opacity, so a
/// rim sample that falls off the image edge only loses the rim, never leaves
/// a hole.
void drawRefracted(juce::Graphics& g, const juce::Image& img, juce::Rectangle<float> src,
                   juce::Rectangle<float> dest, juce::Rectangle<float> b, float radius, float bodyZoom = 1.04f)
{
    if (!img.isValid() || src.isEmpty() || dest.isEmpty() || b.isEmpty()) return;
    const auto mapping = [&](float zoom, juce::Point<float> shift) {
        const auto s = src.withSizeKeepingCentre(src.getWidth() / zoom, src.getHeight() / zoom);
        return juce::AffineTransform::translation(-s.getX(), -s.getY())
            .scaled(dest.getWidth() / s.getWidth(), dest.getHeight() / s.getHeight())
            .translated(dest.getX() + shift.x, dest.getY() + shift.y);
    };

    g.saveState();
    g.setImageResamplingQuality(juce::Graphics::mediumResamplingQuality);
    juce::Path body;
    body.addRoundedRectangle(b, radius);
    g.reduceClipRegion(body);
    g.setOpacity(1.0f);
    g.drawImageTransformed(img, mapping(bodyZoom, {}));
    g.restoreState();

    const float rimW = juce::jlimit(2.0f, 5.0f, juce::jmin(b.getWidth(), b.getHeight()) * 0.05f);
    if (b.getWidth() < rimW * 6.0f || b.getHeight() < rimW * 6.0f) return;
    juce::Path ring;
    ring.addRoundedRectangle(b, radius);
    ring.addRoundedRectangle(b.reduced(rimW), juce::jmax(0.0f, radius - rimW));
    ring.setUsingNonZeroWinding(false);
    g.saveState();
    g.setImageResamplingQuality(juce::Graphics::mediumResamplingQuality);
    g.reduceClipRegion(ring);
    g.setOpacity(0.7f);
    g.drawImageTransformed(img, mapping(bodyZoom * 1.06f, {rimW * 0.8f, rimW * 0.8f}));
    g.restoreState();
}

/// The app bounds a cached backdrop image was rendered for (stored on the
/// image itself by blurredAppBackdrop), else the last app bounds seen.
juce::Rectangle<int> backdropAppBoundsOf(const juce::Image& img);

/// Identifies everything drawAppBackground() reads, so a cached backdrop is
/// rebuilt when the theme (or any of its background tokens) changes.
juce::uint64 backdropPaletteKey()
{
    juce::uint64 key = static_cast<juce::uint64>(KhensuTheme::currentTheme());
    for (auto c : {KhensuTheme::bgBase, KhensuTheme::bgVoid, KhensuTheme::accentTeal, KhensuTheme::accentMagenta})
        key = key * 1000003u ^ c.getARGB();
    return key;
}

struct BackdropCacheEntry {
    juce::Rectangle<int> bounds;
    juce::uint64 palette = 0;
    juce::uint64 smokeGen = 0;
    juce::uint32 tint = 0;
    juce::Image image; // 160x90 native blurred+tinted image for fast GPU sampling
};
BackdropCacheEntry& backdropCacheSlot(int idx)
{
    static BackdropCacheEntry entries[4];
    return entries[idx & 3];
}
juce::Rectangle<int>& lastBackdropAppBounds()
{
    static juce::Rectangle<int> b;
    return b;
}

juce::Rectangle<int> backdropAppBoundsOf(const juce::Image& img)
{
    if (auto* props = img.getProperties()) {
        const auto w = static_cast<int>(props->getWithDefault("khensuAppW", 0));
        const auto h = static_cast<int>(props->getWithDefault("khensuAppH", 0));
        if (w > 0 && h > 0)
            return {static_cast<int>(props->getWithDefault("khensuAppX", 0)),
                    static_cast<int>(props->getWithDefault("khensuAppY", 0)), w, h};
    }
    return lastBackdropAppBounds();
}

} // namespace

void KhensuLookAndFeel::drawGlassPanel(juce::Graphics& g, juce::Rectangle<int> bounds, GlassPanelVariant variant,
                                       juce::Colour accentColour, const juce::Image& blurredBackdrop)
{
    juce::ignoreUnused(accentColour);
    drawGlassPanelImpl(g, bounds, variant, {}, [&](juce::Rectangle<float> b, float radius) {
        if (!blurredBackdrop.isValid()) return;
        drawRefracted(g, blurredBackdrop, blurredBackdrop.getBounds().toFloat(), b, b, radius);
    });
}

void KhensuLookAndFeel::drawGlassPanel(juce::Graphics& g, juce::Rectangle<int> bounds, GlassPanelVariant variant,
                                       const juce::Image& appBackdrop, juce::Rectangle<int> backdropSource)
{
    if (!appBackdrop.isValid() || backdropSource.isEmpty()) {
        drawGlassPanelImpl(g, bounds, variant, {}, [](juce::Rectangle<float>, float) {});
        return;
    }

    const auto appB = backdropAppBoundsOf(appBackdrop);
    const bool isLowResSmoke = (appBackdrop.getWidth() == LiquidSmokeBackdrop::kBufW &&
                                appBackdrop.getHeight() == LiquidSmokeBackdrop::kBufH && !appB.isEmpty());

    if (isLowResSmoke) {
        // LG-2 + LG-6: the panel's rect in the 160x90 blurred+tinted smoke
        // texture, refracted (magnified body + shifted rim, drawRefracted).
        const float sx = static_cast<float>(appBackdrop.getWidth()) / static_cast<float>(appB.getWidth());
        const float sy = static_cast<float>(appBackdrop.getHeight()) / static_cast<float>(appB.getHeight());
        const auto srcF = juce::Rectangle<float>(static_cast<float>(backdropSource.getX() - appB.getX()) * sx,
                                                 static_cast<float>(backdropSource.getY() - appB.getY()) * sy,
                                                 juce::jmax(0.5f, static_cast<float>(backdropSource.getWidth()) * sx),
                                                 juce::jmax(0.5f, static_cast<float>(backdropSource.getHeight()) * sy));

        drawGlassPanelImpl(g, bounds, variant, bounds, [&](juce::Rectangle<float> b, float radius) {
            drawRefracted(g, appBackdrop, srcF, bounds.toFloat(), b, radius);
        });
        return;
    }

    const auto src = backdropSource.getIntersection(appBackdrop.getBounds());
    const auto cover = src.translated(bounds.getX() - backdropSource.getX(), bounds.getY() - backdropSource.getY());
    drawGlassPanelImpl(g, bounds, variant, cover, [&](juce::Rectangle<float> b, float radius) {
        if (src.isEmpty()) return;
        g.saveState();
        clipToPanel(g, b, radius);
        g.drawImage(appBackdrop, cover.getX(), cover.getY(), src.getWidth(), src.getHeight(), src.getX(), src.getY(),
                    src.getWidth(), src.getHeight());
        g.restoreState();
    });
}

void KhensuLookAndFeel::drawCursorSheen(juce::Graphics& g, juce::Rectangle<float> bounds, float cornerRadius,
                                        juce::Point<float> cursorPos, float strength)
{
    if (bounds.isEmpty() || strength <= 0.0f) return;
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;
    const float r = juce::jlimit(48.0f, 160.0f, juce::jmax(bounds.getWidth(), bounds.getHeight()) * 0.42f);
    const auto tint = light ? KhensuTheme::accentTeal : juce::Colours::white.interpolatedWith(KhensuTheme::accentTeal, 0.25f);

    g.saveState();
    juce::Path clip;
    clip.addRoundedRectangle(bounds, cornerRadius);
    g.reduceClipRegion(clip);
    juce::ColourGradient glow(tint.withAlpha((light ? 0.08f : 0.065f) * strength), cursorPos.x, cursorPos.y,
                              tint.withAlpha(0.0f), cursorPos.x + r, cursorPos.y, true);
    g.setGradientFill(glow);
    g.fillRect(bounds);
    g.restoreState();

    // Localized rim brightening near the cursor.
    juce::ColourGradient rimGlow(tint.withAlpha((light ? 0.26f : 0.24f) * strength), cursorPos.x, cursorPos.y,
                                 tint.withAlpha(0.0f), cursorPos.x + r * 0.75f, cursorPos.y, true);
    g.setGradientFill(rimGlow);
    g.drawRoundedRectangle(bounds, cornerRadius, 1.0f);
}

void KhensuLookAndFeel::drawFrostedRail(juce::Graphics& g, juce::Rectangle<int> bounds, juce::Rectangle<int> appBounds,
                                        juce::Rectangle<int> regionInAppSpace, bool topEdgeHighlight,
                                        bool rightEdgeHighlight)
{
    if (bounds.isEmpty()) return;
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;

    if (!appBounds.isEmpty() && !regionInAppSpace.isEmpty()) {
        auto backdrop = blurredAppBackdrop(appBounds, KhensuTheme::bgBase.withAlpha(light ? 0.84f : 0.76f));
        if (backdrop.isValid()) {
            const float sx = static_cast<float>(backdrop.getWidth()) / static_cast<float>(appBounds.getWidth());
            const float sy = static_cast<float>(backdrop.getHeight()) / static_cast<float>(appBounds.getHeight());
            const auto srcF =
                juce::Rectangle<float>(static_cast<float>(regionInAppSpace.getX() - appBounds.getX()) * sx,
                                       static_cast<float>(regionInAppSpace.getY() - appBounds.getY()) * sy,
                                       juce::jmax(0.5f, static_cast<float>(regionInAppSpace.getWidth()) * sx),
                                       juce::jmax(0.5f, static_cast<float>(regionInAppSpace.getHeight()) * sy));
            // LG-6: a rail is a slab, not a lens - barely magnified, but its
            // edges bend the smoke like the cards' rims do.
            const auto r = bounds.toFloat();
            drawRefracted(g, backdrop, srcF, r, r, 0.0f, 1.015f);
        } else {
            g.fillAll(KhensuTheme::bgBase);
        }
    } else {
        g.fillAll(KhensuTheme::bgBase);
    }

    // Subtle etched micro-grain on the rails (LG-7).
    {
        const auto& grain = LiquidSmokeBackdrop::microGrainTexture(light);
        if (grain.isValid()) {
            g.setFillType(juce::FillType(grain, juce::AffineTransform()));
            g.fillRect(bounds);
        }
    }

    if (topEdgeHighlight) {
        const auto rim = light ? KhensuTheme::borderActive : juce::Colours::white.withAlpha(0.14f);
        juce::ColourGradient topGrad(rim.withMultipliedAlpha(0.4f), 0.0f, 0.0f, rim.withMultipliedAlpha(0.4f),
                                     static_cast<float>(bounds.getWidth()), 0.0f, false);
        topGrad.addColour(0.35, rim);
        topGrad.addColour(0.65, KhensuTheme::accentTeal.withAlpha(light ? 0.25f : 0.18f));
        g.setGradientFill(topGrad);
        g.fillRect(bounds.getX(), bounds.getY(), bounds.getWidth(), 1);
    }

    if (rightEdgeHighlight) {
        const auto rim = light ? KhensuTheme::borderSubtle : juce::Colours::white.withAlpha(0.10f);
        juce::ColourGradient rightGrad(rim, static_cast<float>(bounds.getRight() - 1), 0.0f,
                                       KhensuTheme::borderSubtle, static_cast<float>(bounds.getRight() - 1),
                                       static_cast<float>(bounds.getHeight()), false);
        g.setGradientFill(rightGrad);
        g.fillRect(bounds.getRight() - 1, bounds.getY(), 1, bounds.getHeight());
    }
}

juce::Image KhensuLookAndFeel::glassBackdrop(juce::Rectangle<int> appBounds, GlassPanelVariant variant)
{
    if (variant == GlassPanelVariant::Void) return {};
    return blurredAppBackdrop(appBounds, glassFill(variant));
}

juce::Image KhensuLookAndFeel::blurredAppBackdrop(juce::Rectangle<int> appBounds, juce::Colour tint)
{
    if (appBounds.isEmpty()) return {};
    lastBackdropAppBounds() = appBounds;

    static int nextSlot = 0;
    const auto palette = backdropPaletteKey();
    const auto smokeGen = LiquidSmokeBackdrop::instance().generation();
    for (int i = 0; i < 4; ++i) {
        const auto& e = backdropCacheSlot(i);
        if (e.image.isValid() && e.bounds == appBounds && e.palette == palette && e.smokeGen == smokeGen &&
            e.tint == tint.getARGB())
            return e.image;
    }

    // LG-2: take the live 160x90 smoke frame, apply 1 fast separable box blur +
    // glass tint, and upload as a tiny native texture for GPU bilinear refraction.
    auto small = boxBlurPass(LiquidSmokeBackdrop::instance().smokeSoftwareImage(), true, 2);
    small = boxBlurPass(small, false, 2);
    if (!tint.isTransparent()) {
        juce::Graphics g(small);
        g.fillAll(tint);
    }
    auto native = juce::NativeImageType().convert(small);
    if (auto* props = native.getProperties()) {
        // drawGlassPanel() maps panel rects through these (not a global).
        props->set("khensuAppX", appBounds.getX());
        props->set("khensuAppY", appBounds.getY());
        props->set("khensuAppW", appBounds.getWidth());
        props->set("khensuAppH", appBounds.getHeight());
    }
    backdropCacheSlot(nextSlot) = {appBounds, palette, smokeGen, tint.getARGB(), native};
    nextSlot = (nextSlot + 1) % 4;
    return native;
}

void KhensuLookAndFeel::drawAppBackground(juce::Graphics& g, juce::Rectangle<int> bounds)
{
    if (bounds.isEmpty()) return;
    // LG-1: hardware bilinear upscale of the live 160x90 liquid smoke field.
    const auto& smoke = LiquidSmokeBackdrop::instance().smokeImage();
    if (smoke.isValid()) {
        g.setImageResamplingQuality(juce::Graphics::mediumResamplingQuality); // bilinear (low is nearest-neighbour)
        g.drawImage(smoke, bounds.toFloat(), juce::RectanglePlacement::stretchToFit);
        return;
    }

    // Fallback wash if smoke image is unavailable.
    auto b = bounds.toFloat();
    juce::ColourGradient base(KhensuTheme::bgBase, b.getWidth() * 0.22f, -b.getHeight() * 0.10f, KhensuTheme::bgVoid,
                              b.getWidth() * 0.55f, b.getHeight() * 0.60f, true);
    g.setGradientFill(base);
    g.fillRect(b);
}

juce::Image KhensuLookAndFeel::renderBlurredBackdrop(juce::Rectangle<int> regionInAppSpace,
                                                     juce::Rectangle<int> appBounds)
{
    // The blur works on software pixels; hand callers a native image, which
    // is what they draw every paint.
    return juce::NativeImageType().convert(renderBlurredBackdropSoftware(regionInAppSpace, appBounds));
}

juce::Image KhensuLookAndFeel::renderBlurredBackdropSoftware(juce::Rectangle<int> regionInAppSpace,
                                                             juce::Rectangle<int> appBounds)
{
    if (regionInAppSpace.isEmpty() || appBounds.isEmpty()) return {};

    // Downsampling most of the way there is what actually buys the perf
    // headroom a per-panel, per-scroll-frame "manual blur" needs to be
    // viable; the box-blur pass below just smooths the residual block
    // structure left by stretching a very small image back to panel size.
    constexpr float kDownscale = 0.12f;
    const int smallW = juce::jmax(1, (int)std::lround(regionInAppSpace.getWidth() * kDownscale));
    const int smallH = juce::jmax(1, (int)std::lround(regionInAppSpace.getHeight() * kDownscale));

    juce::Image img(juce::Image::ARGB, smallW, smallH, true, juce::SoftwareImageType());
    {
        juce::Graphics g(img);
        // Maps an app-space point to this small image's pixel space:
        // dst = (appPoint - region.origin) * kDownscale. drawAppBackground()
        // itself is unaware of the crop - the transform does all the work,
        // so there's no duplicated background-drawing logic to keep in sync.
        g.addTransform(juce::AffineTransform(kDownscale, 0.0f, -kDownscale * (float)regionInAppSpace.getX(), 0.0f,
                                             kDownscale, -kDownscale * (float)regionInAppSpace.getY()));
        drawAppBackground(g, appBounds);
    }

    constexpr int kBoxRadius = 2;
    constexpr int kPasses = 2;
    for (int i = 0; i < kPasses; ++i) {
        img = boxBlurPass(img, true, kBoxRadius);
        img = boxBlurPass(img, false, kBoxRadius);
    }
    return img;
}

namespace {

juce::TextLayout tooltipLayout(const juce::String& text, juce::Colour colour)
{
    juce::AttributedString str;
    str.setWordWrap(juce::AttributedString::WordWrap::byWord);
    str.setJustification(juce::Justification::centred);
    str.append(text, KhensuTheme::uiFont(type::secondary), colour);
    juce::TextLayout layout;
    layout.createLayoutWithBalancedLineLengths(str, 360.0f);
    return layout;
}

} // namespace

juce::Rectangle<int> KhensuLookAndFeel::getTooltipBounds(const juce::String& tipText, juce::Point<int> screenPos,
                                                         juce::Rectangle<int> parentArea)
{
    const auto layout = tooltipLayout(tipText, KhensuTheme::textPrimary);
    const int w = static_cast<int>(std::ceil(layout.getWidth())) + 2 * KhensuTheme::sp3;
    const int h = static_cast<int>(std::ceil(layout.getHeight())) + 2 * KhensuTheme::sp2 - 2;
    return juce::Rectangle<int>(screenPos.x > parentArea.getCentreX() ? screenPos.x - (w + 12) : screenPos.x + 24,
                                screenPos.y > parentArea.getCentreY() ? screenPos.y - (h + 6) : screenPos.y + 6, w, h)
        .constrainedWithin(parentArea);
}

void KhensuLookAndFeel::drawTooltipText(juce::Graphics& g, const juce::String& text, int width, int height)
{
    tooltipLayout(text, KhensuTheme::textPrimary)
        .draw(g, juce::Rectangle<float>(static_cast<float>(width), static_cast<float>(height))
                     .reduced(static_cast<float>(KhensuTheme::sp3), static_cast<float>(KhensuTheme::sp2) - 1.0f));
}

void KhensuLookAndFeel::drawTooltip(juce::Graphics& g, const juce::String& text, int width, int height)
{
    // A tooltip window is opaque: paint every pixel. The frosted plate is
    // the Raised glass fill over the base, a top sheen, the micro-grain and
    // a Fresnel rim - glass without a backdrop to refract.
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;
    const auto b = juce::Rectangle<int>(width, height).toFloat();
    g.fillAll(KhensuTheme::bgBase);
    g.setColour(KhensuTheme::bgRaised.withAlpha(0.92f));
    g.fillRect(b);
    const auto& grain = LiquidSmokeBackdrop::microGrainTexture(light);
    if (grain.isValid()) {
        g.setFillType(juce::FillType(grain, juce::AffineTransform()));
        g.fillRect(b);
    }
    const auto sheenTop = juce::Colours::white.withAlpha(light ? 0.40f : 0.07f);
    juce::ColourGradient sheen(sheenTop, 0.0f, 0.0f, sheenTop.withAlpha(0.0f), 0.0f, b.getHeight() * 0.6f, false);
    g.setGradientFill(sheen);
    g.fillRect(b);
    juce::ColourGradient rim(juce::Colours::white.withAlpha(light ? 0.85f : 0.22f), b.getX(), b.getY(),
                             KhensuTheme::borderSubtle, b.getRight(), b.getBottom(), false);
    g.setGradientFill(rim);
    g.drawRect(b, 1.0f);
    drawTooltipText(g, text, width, height);
}

void KhensuLookAndFeel::draw3DHeatBar(juce::Graphics& g, juce::Rectangle<float> frontBounds, juce::Colour heatColour,
                                      float depth)
{
    // Fakes an extruded/isometric bar using three flat faces so 2D data reads
    // as a small 3D relief chart without pulling in an OpenGL pipeline:
    // a lit top face (depth foreshortened upward-right), a shaded right face,
    // then the front face on top with a vertical light->dark gradient.
    if (frontBounds.getWidth() <= 0.0f || frontBounds.getHeight() <= 0.0f) return;

    juce::Path top;
    top.startNewSubPath(frontBounds.getTopLeft());
    top.lineTo(frontBounds.getTopLeft().translated(depth, -depth));
    top.lineTo(frontBounds.getTopRight().translated(depth, -depth));
    top.lineTo(frontBounds.getTopRight());
    top.closeSubPath();
    g.setColour(heatColour.brighter(0.35f));
    g.fillPath(top);

    juce::Path side;
    side.startNewSubPath(frontBounds.getTopRight());
    side.lineTo(frontBounds.getTopRight().translated(depth, -depth));
    side.lineTo(frontBounds.getBottomRight().translated(depth, -depth));
    side.lineTo(frontBounds.getBottomRight());
    side.closeSubPath();
    g.setColour(heatColour.darker(0.45f));
    g.fillPath(side);

    juce::ColourGradient frontGrad(heatColour.brighter(0.1f), frontBounds.getX(), frontBounds.getY(),
                                   heatColour.darker(0.2f), frontBounds.getX(), frontBounds.getBottom(), false);
    g.setGradientFill(frontGrad);
    g.fillRect(frontBounds);
}

// ---------------------------------------------------------------------------
// Liquid Glass chrome for stock JUCE widgets
// ---------------------------------------------------------------------------

void KhensuLookAndFeel::drawComboBox(juce::Graphics& g, int width, int height, bool isButtonDown, int buttonX,
                                     int buttonY, int buttonW, int buttonH, juce::ComboBox& box)
{
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;
    const auto b = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height))
                       .reduced(0.5f);
    const float r = juce::jmin(8.0f, b.getHeight() * 0.38f);
    const bool hovered = box.isMouseOver(true);
    const bool focused = box.hasKeyboardFocus(true) || box.isPopupActive();

    // Recessed frosted well.
    juce::ColourGradient fill(KhensuTheme::bgSurface.brighter(hovered ? 0.06f : 0.02f).withAlpha(0.86f), b.getX(),
                              b.getY(), KhensuTheme::bgVoid.withAlpha(0.82f), b.getX(), b.getBottom(), false);
    g.setGradientFill(fill);
    g.fillRoundedRectangle(b, r);

    // Subtle top inner specular sheen.
    const auto sheenCol = juce::Colours::white.withAlpha(light ? 0.45f : (hovered ? 0.11f : 0.06f)); // theme-exempt(specular glint is white light in every theme)
    juce::ColourGradient sheen(sheenCol, b.getX(), b.getY(), sheenCol.withAlpha(0.0f), b.getX(),
                               b.getY() + b.getHeight() * 0.48f, false);
    g.setGradientFill(sheen);
    g.fillRoundedRectangle(b.reduced(1.0f), juce::jmax(1.0f, r - 1.0f));

    // Rim: teal focus/active glow or subtle Fresnel border.
    if (focused || isButtonDown) {
        g.setColour(KhensuTheme::accentTeal.withAlpha(0.22f));
        g.drawRoundedRectangle(b, r, 2.2f);
        g.setColour(KhensuTheme::accentTeal.withAlpha(0.82f));
        g.drawRoundedRectangle(b, r, 1.1f);
    } else {
        juce::ColourGradient rim(
            hovered ? KhensuTheme::accentTeal.withAlpha(0.45f)
                    : juce::Colours::white.withAlpha(light ? 0.70f : 0.16f), // theme-exempt(specular glint is white light in every theme)
            b.getTopLeft(), KhensuTheme::borderSubtle, b.getBottomRight(), false);
        g.setGradientFill(rim);
        g.drawRoundedRectangle(b, r, 1.0f);
    }

    // Crisp vector chevron on the right.
    const auto arrowZone = juce::Rectangle<float>(static_cast<float>(buttonX), static_cast<float>(buttonY),
                                                  static_cast<float>(buttonW), static_cast<float>(buttonH));
    const float cx = arrowZone.getCentreX();
    const float cy = arrowZone.getCentreY();
    juce::Path chevron;
    chevron.startNewSubPath(cx - 4.0f, cy - 1.8f);
    chevron.lineTo(cx, cy + 2.4f);
    chevron.lineTo(cx + 4.0f, cy - 1.8f);
    const float alpha = box.isEnabled() ? (hovered || focused ? 0.95f : 0.70f) : 0.32f;
    g.setColour((focused ? KhensuTheme::accentTeal : KhensuTheme::textSecondary).withAlpha(alpha));
    g.strokePath(chevron, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

juce::Font KhensuLookAndFeel::getComboBoxFont(juce::ComboBox& /*box*/)
{
    return KhensuTheme::uiFont(type::secondary);
}

void KhensuLookAndFeel::drawPopupMenuBackground(juce::Graphics& g, int width, int height)
{
    const bool light = KhensuTheme::currentTheme() == KhensuTheme::Theme::Light;
    const auto b = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));
    g.fillAll(KhensuTheme::bgVoid);
    g.setColour(KhensuTheme::bgRaised.withAlpha(0.95f));
    g.fillRect(b);

    const auto& grain = LiquidSmokeBackdrop::microGrainTexture(light);
    if (grain.isValid()) {
        g.setFillType(juce::FillType(grain, juce::AffineTransform()));
        g.fillRect(b);
    }

    const auto sheenTop = juce::Colours::white.withAlpha(light ? 0.35f : 0.06f); // theme-exempt(specular glint is white light in every theme)
    juce::ColourGradient sheen(sheenTop, 0.0f, 0.0f, sheenTop.withAlpha(0.0f), 0.0f, juce::jmin(64.0f, b.getHeight()),
                               false);
    g.setGradientFill(sheen);
    g.fillRect(b);

    juce::ColourGradient rim(
        juce::Colours::white.interpolatedWith(KhensuTheme::accentTeal, 0.25f).withAlpha(light ? 0.75f : 0.24f), // theme-exempt(specular glint is white light in every theme)
        b.getTopLeft(), KhensuTheme::borderSubtle, b.getBottomRight(), false);
    g.setGradientFill(rim);
    g.drawRect(b.reduced(0.5f), 1.0f);
}

void KhensuLookAndFeel::drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area, bool isSeparator,
                                          bool isActive, bool isHighlighted, bool isTicked, bool hasSubMenu,
                                          const juce::String& text, const juce::String& shortcutKeyText,
                                          const juce::Drawable* icon, const juce::Colour* textColourToUse)
{
    if (isSeparator) {
        auto r = area.reduced(10, 0);
        g.setColour(KhensuTheme::borderSubtle);
        g.fillRect(r.getX(), r.getCentreY(), r.getWidth(), 1);
        return;
    }

    auto r = area.reduced(4, 1);
    if (isHighlighted && isActive) {
        const auto pill = r.toFloat();
        const float pillR = juce::jmin(6.0f, pill.getHeight() * 0.35f);
        juce::ColourGradient hl(KhensuTheme::accentTeal.withAlpha(0.24f), pill.getX(), pill.getCentreY(),
                                KhensuTheme::accentTeal.withAlpha(0.10f), pill.getRight(), pill.getCentreY(), false);
        g.setGradientFill(hl);
        g.fillRoundedRectangle(pill, pillR);
        g.setColour(KhensuTheme::accentTeal.withAlpha(0.45f));
        g.drawRoundedRectangle(pill.reduced(0.5f), pillR, 1.0f);
    }

    auto content = r.reduced(8, 0);
    auto iconArea = content.removeFromLeft(18).toFloat();
    if (icon != nullptr) {
        icon->drawWithin(g, iconArea, juce::RectanglePlacement::centred | juce::RectanglePlacement::onlyReduceInSize,
                         isActive ? 1.0f : 0.4f);
    } else if (isTicked) {
        const float cx = iconArea.getCentreX();
        const float cy = iconArea.getCentreY();
        juce::Path tick;
        tick.startNewSubPath(cx - 4.0f, cy + 0.2f);
        tick.lineTo(cx - 1.2f, cy + 3.2f);
        tick.lineTo(cx + 4.5f, cy - 3.2f);
        g.setColour(KhensuTheme::accentTeal);
        g.strokePath(tick, juce::PathStrokeType(1.7f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    if (hasSubMenu) {
        auto arrowZone = content.removeFromRight(14).toFloat();
        const float cx = arrowZone.getCentreX();
        const float cy = arrowZone.getCentreY();
        juce::Path arrow;
        arrow.startNewSubPath(cx - 2.0f, cy - 3.5f);
        arrow.lineTo(cx + 2.2f, cy);
        arrow.lineTo(cx - 2.0f, cy + 3.5f);
        g.setColour(isHighlighted ? KhensuTheme::accentTeal : KhensuTheme::textSecondary);
        g.strokePath(arrow, juce::PathStrokeType(1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    if (shortcutKeyText.isNotEmpty()) {
        const auto scFont = KhensuTheme::monoFont(type::caption);
        const int scW = juce::GlyphArrangement::getStringWidthInt(scFont, shortcutKeyText) + 10;
        g.setFont(scFont);
        g.setColour(KhensuTheme::textTertiary);
        g.drawText(shortcutKeyText, content.removeFromRight(scW), juce::Justification::centredRight, false);
    }

    const juce::Colour baseColour = textColourToUse != nullptr ? *textColourToUse : KhensuTheme::textPrimary;
    g.setColour(isActive ? (isHighlighted ? KhensuTheme::textPrimary : baseColour) : KhensuTheme::textTertiary);
    g.setFont(getPopupMenuFont());
    g.drawFittedText(text, content, juce::Justification::centredLeft, 1);
}

juce::Font KhensuLookAndFeel::getPopupMenuFont()
{
    return KhensuTheme::uiFont(type::secondary);
}

void KhensuLookAndFeel::drawScrollbar(juce::Graphics& g, juce::ScrollBar& /*scrollbar*/, int x, int y, int width,
                                      int height, bool isScrollbarVertical, int thumbStartPosition, int thumbSize,
                                      bool isMouseOver, bool isMouseDown)
{
    if (thumbSize <= 0) return;
    juce::Rectangle<float> thumb;
    if (isScrollbarVertical) {
        const float w = (isMouseOver || isMouseDown) ? 6.0f : 4.5f;
        const float tx = static_cast<float>(x) + (static_cast<float>(width) - w) * 0.5f;
        thumb = juce::Rectangle<float>(tx, static_cast<float>(thumbStartPosition) + 2.0f, w,
                                       juce::jmax(16.0f, static_cast<float>(thumbSize) - 4.0f));
    } else {
        const float h = (isMouseOver || isMouseDown) ? 6.0f : 4.5f;
        const float ty = static_cast<float>(y) + (static_cast<float>(height) - h) * 0.5f;
        thumb = juce::Rectangle<float>(static_cast<float>(thumbStartPosition) + 2.0f, ty,
                                       juce::jmax(16.0f, static_cast<float>(thumbSize) - 4.0f), h);
    }
    const float r = juce::jmin(thumb.getWidth(), thumb.getHeight()) * 0.5f;
    const juce::Colour fill = isMouseDown ? KhensuTheme::accentTeal.withAlpha(0.75f)
                            : isMouseOver ? KhensuTheme::accentTeal.withAlpha(0.48f)
                                          : KhensuTheme::textTertiary.withAlpha(0.32f);
    g.setColour(fill);
    g.fillRoundedRectangle(thumb, r);
}

void KhensuLookAndFeel::drawToggleButton(juce::Graphics& g, juce::ToggleButton& button,
                                         bool shouldDrawButtonAsHighlighted, bool /*shouldDrawButtonAsDown*/)
{
    const bool on = button.getToggleState();
    const bool enabled = button.isEnabled();
    const float alpha = enabled ? 1.0f : 0.42f;
    const auto bounds = button.getLocalBounds().toFloat();

    // One of several: a radio dot, not a switch (AUD-UI-002).
    if (button.getRadioGroupId() != 0) {
        constexpr float d = 18.0f;
        const auto ring = juce::Rectangle<float>(bounds.getX() + 2.0f, bounds.getCentreY() - d * 0.5f, d, d);
        g.setColour(KhensuTheme::bgVoid.withAlpha(0.90f * alpha));
        g.fillEllipse(ring);
        g.setColour((on ? KhensuTheme::accentTeal
                        : shouldDrawButtonAsHighlighted ? KhensuTheme::borderActive : KhensuTheme::textTertiary)
                        .withAlpha(alpha));
        g.drawEllipse(ring.reduced(0.75f), 1.5f);
        if (on) g.fillEllipse(ring.reduced(5.0f));
        g.setFont(KhensuTheme::uiFont(type::secondary));
        g.setColour((on ? KhensuTheme::textPrimary : KhensuTheme::textSecondary).withAlpha(alpha));
        g.drawFittedText(button.getButtonText(), bounds.withTrimmedLeft(d + 10.0f).toNearestInt(),
                         juce::Justification::centredLeft, 2);
        return;
    }

    // Hardware-inspired illuminated LED pill switch (32 x 18).
    constexpr float trackW = 32.0f;
    constexpr float trackH = 18.0f;
    const auto track = juce::Rectangle<float>(bounds.getX() + 2.0f, bounds.getCentreY() - trackH * 0.5f, trackW, trackH);
    const float trackR = trackH * 0.5f;

    if (on) {
        g.setColour(KhensuTheme::accentTeal.withAlpha(0.24f * alpha));
        g.fillRoundedRectangle(track.expanded(1.5f), trackR + 1.5f);
        juce::ColourGradient onFill(KhensuTheme::accentTeal.withAlpha(0.88f * alpha), track.getX(), track.getY(),
                                    KhensuTheme::accentTeal.darker(0.22f).withAlpha(0.92f * alpha), track.getX(),
                                    track.getBottom(), false);
        g.setGradientFill(onFill);
        g.fillRoundedRectangle(track, trackR);
    } else {
        g.setColour(KhensuTheme::bgVoid.withAlpha(0.90f * alpha));
        g.fillRoundedRectangle(track, trackR);
        g.setColour((shouldDrawButtonAsHighlighted ? KhensuTheme::borderActive : KhensuTheme::borderSubtle)
                        .withAlpha(alpha));
        g.drawRoundedRectangle(track.reduced(0.5f), trackR, 1.0f);
    }

    // Frosted circular thumb pill.
    const float thumbD = trackH - 4.0f;
    const float thumbX = on ? (track.getRight() - thumbD - 2.0f) : (track.getX() + 2.0f);
    const auto thumb = juce::Rectangle<float>(thumbX, track.getY() + 2.0f, thumbD, thumbD);
    g.setColour((on ? KhensuTheme::textPrimary : KhensuTheme::textSecondary).withAlpha(alpha));
    g.fillEllipse(thumb);

    // Label to the right of the switch.
    auto textArea = bounds.withTrimmedLeft(trackW + 10.0f);
    g.setFont(KhensuTheme::uiFont(type::secondary));
    g.setColour((on ? KhensuTheme::textPrimary : KhensuTheme::textSecondary).withAlpha(alpha));
    g.drawFittedText(button.getButtonText(), textArea.toNearestInt(), juce::Justification::centredLeft, 2);
}

void KhensuLookAndFeel::fillTextEditorBackground(juce::Graphics& g, int width, int height,
                                                 juce::TextEditor& /*textEditor*/)
{
    const auto b = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height))
                       .reduced(0.5f);
    const float r = juce::jmin(8.0f, b.getHeight() * 0.30f);
    g.setColour(KhensuTheme::bgVoid.withAlpha(0.86f));
    g.fillRoundedRectangle(b, r);
}

void KhensuLookAndFeel::drawTextEditorOutline(juce::Graphics& g, int width, int height, juce::TextEditor& textEditor)
{
    if (!textEditor.isEnabled()) return;
    const auto b = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height))
                       .reduced(0.5f);
    const float r = juce::jmin(8.0f, b.getHeight() * 0.30f);
    if (textEditor.hasKeyboardFocus(true) && !textEditor.isReadOnly()) {
        g.setColour(KhensuTheme::accentTeal.withAlpha(0.24f));
        g.drawRoundedRectangle(b, r, 2.4f);
        g.setColour(KhensuTheme::accentTeal.withAlpha(0.85f));
        g.drawRoundedRectangle(b, r, 1.1f);
    } else {
        g.setColour(textEditor.isMouseOver(true) ? KhensuTheme::borderActive : KhensuTheme::borderSubtle);
        g.drawRoundedRectangle(b, r, 1.0f);
    }
}

} // namespace khensu
