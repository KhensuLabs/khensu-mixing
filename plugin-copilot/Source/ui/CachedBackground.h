// plugin-copilot/Source/ui/CachedBackground.h
// LOW-12: a static background (gradients, the glass panel) drawn once into an
// image and blitted on every repaint. The meters repaint at display rate, and
// each of their repaints used to re-rasterise the gradients of every
// non-opaque parent under them (the editor's wash, the meter strip's glass)
// on the host's UI thread. The image is drawn at the context's physical pixel
// scale, so it stays sharp on a scaled display; it is redrawn when the size
// or scale changes, or after invalidate() (call it on a palette change).
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include <cmath>

namespace khensu {

class CachedBackground {
  public:
    /// Draws the cached background of `size` into `g` at the origin, first
    /// redrawing it with `paintBackground(Graphics&)` when it is stale.
    template <typename PaintFn> void draw(juce::Graphics& g, juce::Point<int> size, PaintFn&& paintBackground)
    {
        if (size.x <= 0 || size.y <= 0) return;
        const float scale = juce::jlimit(0.25f, 8.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
        if (image_.isNull() || size != size_ || std::abs(scale - scale_) > 1.0e-3f) {
            size_ = size;
            scale_ = scale;
            image_ = juce::Image(juce::Image::ARGB, juce::jmax(1, juce::roundToInt(static_cast<float>(size.x) * scale)),
                                 juce::jmax(1, juce::roundToInt(static_cast<float>(size.y) * scale)), true);
            juce::Graphics ig(image_);
            ig.addTransform(juce::AffineTransform::scale(scale));
            paintBackground(ig);
            ++redraws_;
        }
        g.drawImageTransformed(image_, juce::AffineTransform::scale(1.0f / scale_));
    }

    /// The next draw() repaints the image (palette change).
    void invalidate() noexcept { image_ = {}; }
    /// How many times the image was drawn (tests).
    int redrawCount() const noexcept { return redraws_; }

  private:
    juce::Image image_;
    juce::Point<int> size_;
    float scale_ = 1.0f;
    int redraws_ = 0;
};

} // namespace khensu
