#include <khensu/ui/KhensuKnob.h>
#include <khensu/ui/KhensuPalette.h>
#include <khensu/ui/StudioStyle.h>

#include <cmath>

namespace khensu::ui {

namespace {
constexpr float kLabelRow = 14.0f;
constexpr float kValueRow = 16.0f;

const KhensuKnob* asKnob(const juce::Slider& s) { return dynamic_cast<const KhensuKnob*>(&s); }

/// `value` with `decimals` places, trailing zeros dropped down to `keep`.
juce::String trimmed(double value, int decimals, int keep)
{
    auto text = juce::String(value, decimals);
    if (!text.containsChar('.')) return text;
    const int dot = text.indexOfChar('.');
    while (text.length() > dot + 1 + keep && text.endsWithChar('0')) text = text.dropLastCharacters(1);
    if (text.endsWithChar('.')) text = text.dropLastCharacters(1);
    return text;
}

/// Avoids "-0.0": anything that rounds to zero at `decimals` places is 0.
double noNegativeZero(double value, int decimals)
{
    return std::abs(value) < 0.5 * std::pow(10.0, -decimals) ? 0.0 : value;
}
} // namespace

juce::String KhensuKnob::formatValue(double v, Unit unit)
{
    if (!std::isfinite(v)) return "-";
    switch (unit) {
    case Unit::Hz:
        if (std::abs(v) >= 10000.0) return trimmed(v / 1000.0, 1, 0) + " kHz";
        if (std::abs(v) >= 1000.0) return trimmed(v / 1000.0, 2, 0) + " kHz";
        if (std::abs(v) >= 100.0) return juce::String(juce::roundToInt(v)) + " Hz";
        return trimmed(v, 1, 0) + " Hz";
    case Unit::Db: {
        const double d = noNegativeZero(v, 1);
        return (d > 0.0 ? "+" : "") + juce::String(d, 1) + " dB";
    }
    case Unit::Ms:
        if (std::abs(v) >= 1000.0) return juce::String(v / 1000.0, 2) + " s";
        if (std::abs(v) >= 10.0) return juce::String(juce::roundToInt(v)) + " ms";
        return juce::String(noNegativeZero(v, 1), 1) + " ms";
    case Unit::Ratio: return juce::String(v, 1) + ":1";
    case Unit::Percent: return juce::String(juce::roundToInt(v * 100.0)) + " %";
    case Unit::Q: return juce::String(v, 2);
    case Unit::None:
    default: {
        const double a = std::abs(v);
        return trimmed(noNegativeZero(v, 2), a >= 100.0 ? 0 : (a >= 10.0 ? 1 : 2), 0);
    }
    }
}

double KhensuKnob::parseValue(const juce::String& rawText, Unit unit, double fallback)
{
    const auto text = rawText.trim().toLowerCase();
    // The number at the start ("-3.5", "+2", ".5").
    const auto numberPart = text.initialSectionContainingOnly("+-0123456789.,").replaceCharacter(',', '.');
    if (numberPart.isEmpty() || !numberPart.containsAnyOf("0123456789")) return fallback;
    double value = numberPart.getDoubleValue();
    const auto rest = text.substring(numberPart.length()).trim();
    switch (unit) {
    case Unit::Hz:
        if (rest.startsWithChar('k')) value *= 1000.0; // "1.2k", "1.2 kHz"
        break;
    case Unit::Ms:
        if (rest == "s" || rest.startsWith("sec")) value *= 1000.0; // "1.5 s"
        break;
    case Unit::Percent: value /= 100.0; break; // typed as 0..100 %
    case Unit::Db:
    case Unit::Ratio:
    case Unit::Q:
    case Unit::None:
    default: break;
    }
    return std::isfinite(value) ? value : fallback;
}

juce::String KhensuKnob::usageHint()
{
    return TRANS("Drag (Shift for fine) or scroll to change; double-click or Enter to type a value; "
                 "Alt/Option-click to reset.");
}

KhensuKnob::Layout KhensuKnob::layoutFor(juce::Rectangle<float> area, bool hasLabel)
{
    // Value under the dial, the label under that - when there is room.
    // The dial keeps at least kMinDial px; the label goes first when short.
    constexpr float kMinDial = 24.0f;
    Layout layout;
    const float h = area.getHeight();
    if (h >= kMinDial + kValueRow) {
        if (hasLabel && h >= kMinDial + 6.0f + kValueRow + kLabelRow) layout.label = area.removeFromBottom(kLabelRow);
        layout.value = area.removeFromBottom(kValueRow);
    }
    layout.dial = area;
    return layout;
}

//==============================================================================
KhensuKnobLookAndFeel::KhensuKnobLookAndFeel() { applyPalette(); }

void KhensuKnobLookAndFeel::applyPalette()
{
    setColour(juce::Slider::thumbColourId, Palette::textPrimary);
    setColour(juce::Slider::rotarySliderFillColourId, Palette::accentTeal);
    setColour(juce::Slider::rotarySliderOutlineColourId, studio::track());
    setColour(juce::Slider::trackColourId, Palette::accentTeal);
    setColour(juce::Slider::backgroundColourId, studio::track());
    setColour(juce::BubbleComponent::backgroundColourId, studio::surfaceRaised());
    setColour(juce::BubbleComponent::outlineColourId, studio::hairline());
    setColour(juce::TooltipWindow::textColourId, Palette::textPrimary);
}

void KhensuKnobLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float sliderPos,
                                             float startAngle, float endAngle, juce::Slider& slider)
{
    const auto* knob = asKnob(slider);
    const juce::String label = knob != nullptr ? knob->getLabel() : juce::String();
    const auto rows =
        KhensuKnob::layoutFor(juce::Rectangle<int>(x, y, width, height).toFloat(), label.isNotEmpty());
    auto area = rows.dial;
    const auto valueRow = rows.value;
    const auto labelRow = rows.label;

    // With a readout, the dial sits right above it (spare height goes on
    // top) and stays a sensible size, so dial / value / name read as one.
    const float maxDial = valueRow.isEmpty() ? 1.0e6f : 84.0f;
    const float diameter = juce::jmin(juce::jmin(area.getWidth(), area.getHeight()) - 4.0f, maxDial);
    if (!valueRow.isEmpty()) area = area.removeFromBottom(diameter + 4.0f);
    if (diameter < 8.0f) return;
    const auto dial = area.withSizeKeepingCentre(diameter, diameter);
    const auto centre = dial.getCentre();
    const float radius = diameter * 0.5f;
    const float arcThickness = juce::jlimit(2.2f, 4.5f, radius * 0.12f);
    const float tickMargin = radius >= 20.0f ? 3.5f : 0.0f;
    const float arcRadius = radius - tickMargin - arcThickness * 0.5f;
    const float angle = startAngle + sliderPos * (endAngle - startAngle);
    const bool enabled = slider.isEnabled();
    const bool hovered = slider.isMouseOverOrDragging();
    const bool light = Palette::currentTheme() == Palette::Theme::Light;
    const bool bipolar = knob != nullptr && knob->isBipolar();

    // Calibrated perimeter tick marks (11 ticks around the sweep).
    if (radius >= 20.0f) {
        constexpr int kTicks = 11;
        const float rInner = arcRadius + arcThickness * 0.5f + 1.2f;
        for (int i = 0; i < kTicks; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kTicks - 1);
            const float a = startAngle + t * (endAngle - startAngle);
            const bool major = (i == 0 || i == kTicks - 1 || (bipolar && i == kTicks / 2));
            const float len = major ? 3.2f : 1.8f;
            const auto p0 = centre.getPointOnCircumference(rInner, a);
            const auto p1 = centre.getPointOnCircumference(rInner + len, a);
            g.setColour(Palette::textPrimary.withAlpha(major ? 0.34f : 0.16f));
            g.drawLine({p0, p1}, major ? 1.2f : 0.9f);
        }
    }

    // Recessed dark track channel + hairline base arc.
    juce::Path track;
    track.addCentredArc(centre.x, centre.y, arcRadius, arcRadius, 0.0f, startAngle, endAngle, true);
    g.setColour(studio::oledWell().withAlpha(light ? 0.9f : 0.85f));
    g.strokePath(track, juce::PathStrokeType(arcThickness + 2.0f, juce::PathStrokeType::curved,
                                             juce::PathStrokeType::rounded));
    g.setColour(studio::track().withAlpha(0.75f));
    g.strokePath(track, juce::PathStrokeType(arcThickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // T3-C: the recommended range, a translucent band wider than the track
    // (under the value arc, so the current setting stays readable over it).
    if (knob != nullptr && knob->hasRecommendedRange()) {
        const auto rec = knob->getRecommendedRange();
        const auto proportion = [&slider](double v) {
            return static_cast<float>(juce::jlimit(0.0, 1.0, slider.valueToProportionOfLength(
                                                                 juce::jlimit(slider.getMinimum(), slider.getMaximum(), v))));
        };
        const float a0 = startAngle + proportion(rec.getStart()) * (endAngle - startAngle);
        const float a1 = startAngle + proportion(rec.getEnd()) * (endAngle - startAngle);
        juce::Path band;
        if (a1 - a0 > 0.001f)
            band.addCentredArc(centre.x, centre.y, arcRadius, arcRadius, 0.0f, a0, a1, true);
        else // a range narrower than a hairline still shows, as a tick
            band.addCentredArc(centre.x, centre.y, arcRadius, arcRadius, 0.0f, a0 - 0.02f, a0 + 0.02f, true);
        g.setColour(Palette::statusGood.withAlpha(enabled ? 0.45f : 0.2f));
        g.strokePath(band, juce::PathStrokeType(arcThickness + 4.0f, juce::PathStrokeType::curved,
                                                juce::PathStrokeType::butt));
    }

    // Luminous two-pass value arc (soft outer bloom + crisp core).
    const float from = bipolar ? (startAngle + endAngle) * 0.5f : startAngle;
    if (std::abs(angle - from) > 0.001f) {
        juce::Path value;
        value.addCentredArc(centre.x, centre.y, arcRadius, arcRadius, 0.0f, juce::jmin(from, angle),
                            juce::jmax(from, angle), true);
        const auto arcCol = enabled ? Palette::accentTeal : Palette::textMuted;
        if (enabled && !light) {
            g.setColour(arcCol.withAlpha(hovered ? 0.34f : 0.22f));
            g.strokePath(value, juce::PathStrokeType(arcThickness + 4.0f, juce::PathStrokeType::curved,
                                                     juce::PathStrokeType::rounded));
        }
        g.setColour(hovered && enabled ? arcCol.brighter(0.14f) : arcCol);
        g.strokePath(value,
                     juce::PathStrokeType(arcThickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // Machined studio cap: contact shadow, dark anodized bevel, inner lathe ring, luminous pointer.
    const float bodyRadius = arcRadius - arcThickness - 2.0f;
    if (bodyRadius > 3.0f) {
        const auto body = juce::Rectangle<float>(bodyRadius * 2.0f, bodyRadius * 2.0f).withCentre(centre);
        // Contact shadow beneath cap
        g.setColour(juce::Colours::black.withAlpha(light ? 0.16f : 0.58f)); // theme-exempt(contact shadow)
        g.fillEllipse(body.translated(0.0f, 1.5f).expanded(0.5f));

        // Brushed radial cap bevel
        const auto capHi = light ? studio::surfaceRaised().brighter(0.18f)
                                 : studio::surfaceRaised().brighter(hovered ? 0.24f : 0.15f);
        const auto capLo = light ? studio::surface().darker(0.08f) : studio::oledWell().brighter(0.06f);
        juce::ColourGradient capGrad(capHi, centre.x - bodyRadius * 0.35f, centre.y - bodyRadius * 0.45f,
                                     capLo, centre.x + bodyRadius * 0.5f, centre.y + bodyRadius * 0.7f, true);
        g.setGradientFill(capGrad);
        g.fillEllipse(body);

        // Specular rim around cap
        juce::ColourGradient rimGrad(juce::Colours::white.withAlpha(light ? 0.8f : (hovered ? 0.36f : 0.22f)), // theme-exempt(specular rim)
                                     body.getTopLeft(), juce::Colours::black.withAlpha(0.35f), // theme-exempt(rim shadow)
                                     body.getBottomRight(), false);
        g.setGradientFill(rimGrad);
        g.drawEllipse(body.reduced(0.5f), 1.0f);

        // Subtle inner machined ring
        if (bodyRadius >= 9.0f) {
            g.setColour(Palette::textPrimary.withAlpha(light ? 0.08f : 0.06f));
            g.drawEllipse(body.reduced(bodyRadius * 0.28f), 0.75f);
        }

        // Crisp luminous pointer notch + glowing tip pip
        const auto tip = centre.getPointOnCircumference(bodyRadius * 0.84f, angle);
        const auto base = centre.getPointOnCircumference(bodyRadius * 0.28f, angle);
        const float ptrW = juce::jmax(1.6f, radius * 0.065f);
        if (enabled && !light) {
            g.setColour(Palette::accentTeal.withAlpha(hovered ? 0.45f : 0.25f));
            g.drawLine({base, tip}, ptrW + 2.5f);
        }
        g.setColour(enabled ? (hovered ? Palette::textPrimary.brighter(0.25f) : Palette::textPrimary) : Palette::textMuted);
        g.drawLine({base, tip}, ptrW);
    }
    if (slider.hasKeyboardFocus(false)) {
        g.setColour(Palette::accentTeal.withAlpha(0.6f));
        g.drawEllipse(dial.expanded(1.0f), 1.0f);
    }

    // Plain tabular text, no box; hidden while the inline editor is up.
    if (!valueRow.isEmpty() && (knob == nullptr || !knob->isValueEditorShowing())) {
        g.setColour(enabled ? Palette::textPrimary : Palette::textMuted);
        g.setFont(studio::numberFont(studio::kBodySize));
        g.drawText(slider.getTextFromValue(slider.getValue()), valueRow, juce::Justification::centred, false);
    }
    if (!labelRow.isEmpty()) {
        g.setColour(Palette::textMuted);
        g.setFont(studio::labelFont());
        g.drawText(label, labelRow, juce::Justification::centred, true);
    }
}

void KhensuKnobLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height, float sliderPos,
                                             float minSliderPos, float maxSliderPos,
                                             juce::Slider::SliderStyle style, juce::Slider& slider)
{
    if (style != juce::Slider::LinearHorizontal && style != juce::Slider::LinearVertical
        && style != juce::Slider::LinearBar && style != juce::Slider::LinearBarVertical) {
        LookAndFeel_V4::drawLinearSlider(g, x, y, width, height, sliderPos, minSliderPos, maxSliderPos, style, slider);
        return;
    }
    const bool vertical = style == juce::Slider::LinearVertical || style == juce::Slider::LinearBarVertical;
    auto area = juce::Rectangle<int>(x, y, width, height).toFloat();
    const auto* knob = asKnob(slider);
    const bool bipolar = knob != nullptr && knob->isBipolar();
    const bool enabled = slider.isEnabled();
    const bool light = Palette::currentTheme() == Palette::Theme::Light;
    const float thickness = 4.0f;
    const auto trackRect = vertical ? area.withSizeKeepingCentre(thickness, area.getHeight())
                                    : area.withSizeKeepingCentre(area.getWidth(), thickness);

    // Subtle calibrated scale ticks alongside the fader channel.
    constexpr int kTicks = 9;
    for (int i = 0; i < kTicks; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kTicks - 1);
        const bool center = bipolar && i == kTicks / 2;
        const float tickLen = center ? 4.5f : 2.5f;
        g.setColour(Palette::textPrimary.withAlpha(center ? 0.35f : 0.14f));
        if (vertical) {
            const float ty = trackRect.getY() + t * trackRect.getHeight();
            g.drawHorizontalLine(juce::roundToInt(ty), trackRect.getRight() + 2.0f, trackRect.getRight() + 2.0f + tickLen);
        } else {
            const float tx = trackRect.getX() + t * trackRect.getWidth();
            g.drawVerticalLine(juce::roundToInt(tx), trackRect.getBottom() + 2.0f, trackRect.getBottom() + 2.0f + tickLen);
        }
    }

    // Recessed OLED fader channel.
    g.setColour(studio::oledWell());
    g.fillRoundedRectangle(trackRect.expanded(0.5f), thickness * 0.5f + 0.5f);
    g.setColour(studio::track().withAlpha(0.55f));
    g.drawRoundedRectangle(trackRect, thickness * 0.5f, 0.75f);

    const float zeroPos = bipolar ? (vertical ? trackRect.getCentreY() : trackRect.getCentreX())
                                  : (vertical ? trackRect.getBottom() : trackRect.getX());
    const auto fillCol = enabled ? Palette::accentTeal : Palette::textMuted;
    const auto activeRect = vertical
        ? juce::Rectangle<float>(trackRect.getX(), juce::jmin(zeroPos, sliderPos), thickness, std::abs(zeroPos - sliderPos))
        : juce::Rectangle<float>(juce::jmin(zeroPos, sliderPos), trackRect.getY(), std::abs(sliderPos - zeroPos), thickness);
    if (!activeRect.isEmpty()) {
        if (enabled && !light) {
            g.setColour(fillCol.withAlpha(0.24f));
            g.fillRoundedRectangle(activeRect.expanded(1.5f), thickness * 0.5f + 1.5f);
        }
        g.setColour(fillCol);
        g.fillRoundedRectangle(activeRect, thickness * 0.5f);
    }

    // Machined studio fader cap with drop shadow and luminous grip line.
    const float thumbLong = 15.0f, thumbShort = 8.0f;
    const auto thumb = vertical ? juce::Rectangle<float>(thumbLong, thumbShort).withCentre({trackRect.getCentreX(), sliderPos})
                                : juce::Rectangle<float>(thumbShort, thumbLong).withCentre({sliderPos, trackRect.getCentreY()});
    g.setColour(juce::Colours::black.withAlpha(light ? 0.18f : 0.55f)); // theme-exempt(fader cap shadow)
    g.fillRoundedRectangle(thumb.translated(0.0f, 1.5f), 2.5f);
    juce::ColourGradient capGrad(studio::surfaceRaised().brighter(0.22f), thumb.getTopLeft(),
                                 studio::surface(), thumb.getBottomRight(), false);
    g.setGradientFill(capGrad);
    g.fillRoundedRectangle(thumb, 2.5f);
    g.setColour(juce::Colours::white.withAlpha(light ? 0.7f : 0.32f)); // theme-exempt(specular rim)
    g.drawRoundedRectangle(thumb.reduced(0.5f), 2.0f, 1.0f);
    g.setColour(fillCol);
    if (vertical)
        g.fillRect(thumb.withSizeKeepingCentre(thumbLong * 0.65f, 1.5f));
    else
        g.fillRect(thumb.withSizeKeepingCentre(1.5f, thumbLong * 0.65f));
    if (slider.hasKeyboardFocus(false)) {
        g.setColour(Palette::accentTeal.withAlpha(0.6f));
        g.drawRoundedRectangle(thumb.expanded(2.0f), 3.0f, 1.0f);
    }
}

juce::Font KhensuKnobLookAndFeel::getSliderPopupFont(juce::Slider&)
{
    return studio::numberFont(studio::kBodySize);
}

int KhensuKnobLookAndFeel::getSliderPopupPlacement(juce::Slider&)
{
    return juce::BubbleComponent::above | juce::BubbleComponent::below;
}

void KhensuKnobLookAndFeel::drawBubble(juce::Graphics& g, juce::BubbleComponent&, const juce::Point<float>&,
                                       const juce::Rectangle<float>& body)
{
    g.setColour(studio::surfaceRaised());
    g.fillRoundedRectangle(body, 4.0f);
    g.setColour(studio::hairline());
    g.drawRoundedRectangle(body.reduced(0.5f), 4.0f, 1.0f);
}

juce::Label* KhensuKnobLookAndFeel::createSliderTextBox(juce::Slider& slider)
{
    auto* label = LookAndFeel_V4::createSliderTextBox(slider);
    label->setFont(studio::numberFont(studio::kBodySize));
    label->setColour(juce::Label::textColourId, Palette::textPrimary);
    label->setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    label->setColour(juce::Label::outlineColourId, juce::Colours::transparentBlack);
    return label;
}

//==============================================================================
KhensuKnob::KhensuKnob(const juce::String& label, Style style)
    : juce::Slider(style == Style::Rotary             ? juce::Slider::RotaryHorizontalVerticalDrag
                   : style == Style::LinearHorizontal ? juce::Slider::LinearHorizontal
                                                      : juce::Slider::LinearVertical,
                   juce::Slider::NoTextBox)
{
    setLookAndFeel(&lookAndFeel_.get());
    setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    setScrollWheelEnabled(true);
    setWantsKeyboardFocus(true);
    setLabel(label);
    setTooltip(usageHint());
}

KhensuKnob::~KhensuKnob()
{
    endWheelGesture();
    valueEditor_.reset();
    setLookAndFeel(nullptr); // the shared look-and-feel may go with the last knob
}

void KhensuKnob::setLabel(const juce::String& label)
{
    label_ = label;
    if (getTitle().isEmpty() && label.isNotEmpty()) setTitle(label);
    repaint();
}

void KhensuKnob::setDefaultValue(double value)
{
    // Alt/Option-click returns here (JUCE's single-click modifier); a
    // double-click opens the value editor instead (mouseDoubleClick).
    setDoubleClickReturnValue(true, value, juce::ModifierKeys::altModifier);
}

void KhensuKnob::setUnit(Unit unit)
{
    unit_ = unit;
    textFromValueFunction = [unit](double v) { return formatValue(v, unit); };
    valueFromTextFunction = [this, unit](const juce::String& text) { return parseValue(text, unit, getValue()); };
    updateText();
    repaint();
}

void KhensuKnob::setBipolar(bool bipolar)
{
    bipolar_ = bipolar;
    repaint();
}

void KhensuKnob::setRecommendedRange(double lo, double hi)
{
    if (!std::isfinite(lo) || !std::isfinite(hi)) {
        clearRecommendedRange();
        return;
    }
    const auto range = juce::Range<double>(juce::jmin(lo, hi), juce::jmax(lo, hi));
    if (hasRecommended_ && range == recommended_) return;
    recommended_ = range;
    hasRecommended_ = true;
    repaint();
}

void KhensuKnob::clearRecommendedRange()
{
    if (!hasRecommended_) return;
    hasRecommended_ = false;
    repaint();
}

void KhensuKnob::updatePopupMode()
{
    // The value is drawn under the dial when it fits; only a knob too small
    // for that (or a linear slider) gets the popup bubble. The popup lives
    // inside the top-level component (a plugin window must not open desktop
    // windows of its own).
    auto* top = getTopLevelComponent();
    const bool drawsValue = isRotary() && !layoutFor(getLocalBounds().toFloat(), label_.isNotEmpty()).value.isEmpty();
    setPopupDisplayEnabled(!drawsValue, !drawsValue, top != this ? top : nullptr, 1500);
}

void KhensuKnob::parentHierarchyChanged()
{
    juce::Slider::parentHierarchyChanged();
    updatePopupMode();
}

void KhensuKnob::resized()
{
    juce::Slider::resized();
    updatePopupMode();
    if (isValueEditorShowing()) valueEditor_->setBounds(valueEditorBounds());
}

juce::Rectangle<int> KhensuKnob::valueEditorBounds() const
{
    const auto local = getLocalBounds();
    const auto rows = layoutFor(local.toFloat(), label_.isNotEmpty());
    const int w = juce::jmax(56, local.getWidth());
    if (isRotary() && !rows.value.isEmpty())
        return rows.value.toNearestInt().withSizeKeepingCentre(
            w, juce::jmax(18, juce::roundToInt(rows.value.getHeight())));
    return local.withSizeKeepingCentre(w, 20);
}

void KhensuKnob::applyValueEditorColours()
{
    if (valueEditor_ == nullptr) return;
    auto& ed = *valueEditor_;
    ed.setColour(juce::TextEditor::backgroundColourId, studio::surfaceRaised());
    ed.setColour(juce::TextEditor::textColourId, Palette::textPrimary);
    ed.setColour(juce::TextEditor::highlightColourId, Palette::accentTeal.withAlpha(0.35f));
    ed.setColour(juce::TextEditor::outlineColourId, Palette::accentTeal.withAlpha(0.7f));
    ed.setColour(juce::TextEditor::focusedOutlineColourId, Palette::accentTeal);
    ed.setColour(juce::CaretComponent::caretColourId, Palette::textPrimary);
}

void KhensuKnob::showValueEditor()
{
    if (!isEnabled()) return;
    endWheelGesture();
    if (valueEditor_ == nullptr) {
        valueEditor_ = std::make_unique<juce::TextEditor>("value");
        auto& ed = *valueEditor_;
        ed.setFont(studio::numberFont(studio::kBodySize));
        ed.setJustification(juce::Justification::centred);
        ed.setSelectAllWhenFocused(true);
        ed.setIndents(2, 1);
        ed.onReturnKey = [this] { hideValueEditor(true); };
        ed.onEscapeKey = [this] { hideValueEditor(false); };
        ed.onFocusLost = [this] { hideValueEditor(true); };
        addChildComponent(ed);
    }
    applyValueEditorColours(); // the current palette, every time it opens (STU-6)
    auto& ed = *valueEditor_;
    ed.setTitle((getTitle().isNotEmpty() ? getTitle() : label_) + " " + TRANS("value"));
    ed.setBounds(valueEditorBounds());
    ed.setText(getTextFromValue(getValue()), juce::dontSendNotification);
    ed.setVisible(true);
    // Only a knob on screen can take the focus (JUCE asserts otherwise - an
    // off-screen knob, as in the tests, still opens and takes typed values).
    if (ed.isShowing()) ed.grabKeyboardFocus();
    ed.selectAll();
    repaint();
}

void KhensuKnob::hideValueEditor(bool commit)
{
    if (!isValueEditorShowing()) return;
    const auto text = valueEditor_->getText();
    // Hidden, never deleted, here: this runs inside the editor's own callbacks.
    valueEditor_->setVisible(false);
    if (commit && text.trim().isNotEmpty()) {
        const double typed = getValueFromText(text);
        if (std::isfinite(typed)) {
            const juce::Slider::ScopedDragNotification gesture(*this); // one host gesture
            setValue(typed, juce::sendNotificationSync);
        }
    }
    repaint();
}

void KhensuKnob::mouseDown(const juce::MouseEvent& e)
{
    endWheelGesture();
    if (isValueEditorShowing()) hideValueEditor(true);
    lastDragPos_ = e.position;
    dragProportion_ = valueToProportionOfLength(getValue());
    // Alt/Option-click resets (JUCE does it, as one gesture); no drag follows.
    resetClick_ = e.mods.withoutMouseButtons() == juce::ModifierKeys(juce::ModifierKeys::altModifier);
    // Rotary knobs always drag relatively; linear sliders keep JUCE's
    // absolute click-to-position unless Shift asks for fine control.
    customDrag_ = !resetClick_ && (isRotary() || e.mods.isShiftDown());
    juce::Slider::mouseDown(e); // starts the host gesture, shows the popup
}

void KhensuKnob::mouseUp(const juce::MouseEvent& e)
{
    resetClick_ = false;
    juce::Slider::mouseUp(e);
}

void KhensuKnob::mouseDoubleClick(const juce::MouseEvent&)
{
    showValueEditor();
}

bool KhensuKnob::keyPressed(const juce::KeyPress& key)
{
    if (key.getKeyCode() == juce::KeyPress::returnKey
        && key.getModifiers().withoutMouseButtons() == juce::ModifierKeys()) {
        showValueEditor();
        return true;
    }
    return juce::Slider::keyPressed(key);
}

void KhensuKnob::applyDragDelta(float dx, float dy, bool fine)
{
    const bool vertical = getSliderStyle() == juce::Slider::LinearVertical;
    const double pixels = (isRotary() ? dragPixels_ : static_cast<double>(vertical ? getHeight() : getWidth()))
                          * (fine ? fineFactor_ : 1.0);
    const double delta = isRotary() ? static_cast<double>(dx - dy) : static_cast<double>(vertical ? -dy : dx);
    dragProportion_ = juce::jlimit(0.0, 1.0, dragProportion_ + delta / juce::jmax(1.0, pixels));
    setValue(proportionOfLengthToValue(dragProportion_), juce::sendNotificationSync);
}

void KhensuKnob::mouseDrag(const juce::MouseEvent& e)
{
    if (!isEnabled() || resetClick_) return;
    if (!customDrag_ && e.mods.isShiftDown()) {
        // Shift pressed during an absolute linear drag: continue relatively.
        customDrag_ = true;
        lastDragPos_ = e.position;
        dragProportion_ = valueToProportionOfLength(getValue());
    }
    if (!customDrag_) {
        juce::Slider::mouseDrag(e);
        return;
    }
    applyDragDelta(e.position.x - lastDragPos_.x, e.position.y - lastDragPos_.y, e.mods.isShiftDown());
    lastDragPos_ = e.position;
}

void KhensuKnob::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (!isEnabled() || !isScrollWheelEnabled()) {
        juce::Slider::mouseWheelMove(e, wheel);
        return;
    }
    const float delta = std::abs(wheel.deltaX) > std::abs(wheel.deltaY) ? -wheel.deltaX : wheel.deltaY;
    if (std::abs(delta) < 1.0e-4f) return;
    const double step = (wheel.isReversed ? -1.0 : 1.0) * (delta > 0.0f ? 1.0 : -1.0)
                        * (e.mods.isShiftDown() ? 0.005 : 0.04);
    applyWheelStep(step);
}

void KhensuKnob::applyWheelStep(double proportionStep)
{
    const double proportion = juce::jlimit(0.0, 1.0, valueToProportionOfLength(getValue()) + proportionStep);
    // Keep the host gesture open across a wheel burst. High-resolution mice
    // send many small wheel events; treating each event as an edit floods the
    // DAW automation lane and undo history with adjacent gesture pairs.
    if (wheelGesture_ == nullptr)
        wheelGesture_ = std::make_unique<juce::Slider::ScopedDragNotification>(*this);
    startTimer(kWheelIdleMs);
    setValue(proportionOfLengthToValue(proportion), juce::sendNotificationSync);
}

void KhensuKnob::endWheelGesture()
{
    stopTimer();
    wheelGesture_.reset();
}

void KhensuKnob::timerCallback()
{
    stopTimer();
    wheelGesture_.reset();
}

double KhensuKnob::simulateDragForTest(float dx, float dy, bool fine)
{
    dragProportion_ = valueToProportionOfLength(getValue());
    applyDragDelta(dx, dy, fine);
    return getValue();
}

} // namespace khensu::ui
