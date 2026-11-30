// plugin-copilot/Source/ui/MeterSection.h
// UI-5: the persistent meter strip - the shared studio meters (loudness with
// integrated + reset, true peak per channel with max hold, correlation and
// the vectorscope) fed from the processor's lock-free telemetry once per
// display frame while the strip is showing.
#pragma once
#include <JuceHeader.h>
#include <khensu/ui/StudioMeters.h>
#include "CachedBackground.h"

namespace khensu {
class KhensuCopilotProcessor;

// THREAD_CONTEXT(UIThread)
class MeterSection final : public juce::Component {
  public:
    explicit MeterSection(KhensuCopilotProcessor& p);
    ~MeterSection() override;

    /// Compact: loudness + true peak + correlation, no vectorscope.
    void setCompact(bool compact);
    /// Loudness target band (LUFS, +/- LU); NaN hides it.
    void setLoudnessTarget(float lufs, float toleranceLu = 1.0f) { loudness_.setTarget(lufs, toleranceLu); }

    /// One frame of telemetry -> meters (the vblank callback; public for tests).
    void pullTelemetry();

    ui::LoudnessMeter& loudnessMeter() noexcept { return loudness_; }
    ui::TruePeakMeter& truePeakMeter() noexcept { return truePeak_; }
    ui::CorrelationMeter& correlationMeter() noexcept { return correlation_; }
    ui::Vectorscope& vectorscope() noexcept { return scope_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    /// A palette switch redraws the cached glass background.
    void lookAndFeelChanged() override;
    /// LOW-12 (tests): how many times the glass background was rasterised.
    int backgroundRedrawsForTest() const noexcept { return background_.redrawCount(); }

  private:
    KhensuCopilotProcessor& processor_;
    ui::LoudnessMeter loudness_;
    ui::TruePeakMeter truePeak_;
    ui::CorrelationMeter correlation_;
    ui::Vectorscope scope_;
    bool compact_ = false;
    /// LOW-12: the glass panel, drawn once per size / scale / palette - the
    /// meters repaint at display rate on top of it.
    CachedBackground background_;
    juce::VBlankAttachment vblank_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MeterSection)
};

} // namespace khensu
