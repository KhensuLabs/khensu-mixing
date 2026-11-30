#pragma once
#include <JuceHeader.h>
#include "GestureGuard.h"
#include "PluginKnob.h"
#include "PluginLookAndFeel.h"
#include <khensu/ui/KhensuKnob.h>
#include <khensu/ui/ModuleViz.h>
#include <array>
#include <cstdint>

namespace khensu {

class KhensuCopilotProcessor;

// "Chain" tab: exposes every built-in DSP-chain parameter (HPF/LPF, 3 EQ
// bands, single and multiband compressor with crossovers, de-esser, output
// gain, chain mix, limiter) as KhensuKnobs / toggle buttons, each with a
// small dot that lights up while KhensuCopilotProcessor::isAiSet() is true
// for that parameter. UX2-6a: every knob draws its value under the dial as
// plain text with its unit ("1.2 kHz", "-18.0 dB") and its name under that;
// double-click or Enter types a value, Alt/Option-click resets. All knobs
// share one cell size, so dials, values and names line up across the grid.
// No bypass control here - PluginEditor's header bypassButton_ covers global
// bypass (ParamIDs::bypass).
//
// STU-10: Page::More is the same grid for the state-v5 stages - EQ bands
// 4-6, the selected band's filter kind / channels / dynamics (a band
// selector rebinds those controls to bands 1-6), the transient shaper,
// saturation, bass mono and width; state v6 adds the saturation's character
// row (soft clip, curve, oversampling, auto gain).
class DspControlGridPanel final : public juce::Component, private juce::Timer {
  public:
    enum class Page { Core, More };

    explicit DspControlGridPanel(KhensuCopilotProcessor& proc, Page page = Page::Core);
    ~DspControlGridPanel() override;

    void paint(juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

    int getNumKnobsForTest() const noexcept { return static_cast<int>(knobs_.size()); }
    int getNumTogglesForTest() const noexcept { return static_cast<int>(stageToggles_.size()); }
    int getNumShapeSelectorsForTest() const noexcept { return static_cast<int>(shapes_.size()); }
    /// The knob for `paramId` (tests), or nullptr.
    ui::KhensuKnob* knobForTest(const juce::String& paramId) const;
    /// Page::More: the band (1..6) the kind / channels / dynamics controls
    /// are bound to.
    int selectedBand() const noexcept { return selectedBand_; }
    void selectBand(int number);

    /// MED-14 (tests): the poll's current interval in ms (0 = stopped), and
    /// one tick of it.
    int timerIntervalForTest() const noexcept { return getTimerInterval(); }
    void tickForTest() { timerCallback(); }
    /// LOW-07 (tests): true while a knob drag or wheel burst holds a gesture.
    bool anyGestureOpenForTest() const noexcept;

    static constexpr int kShownHz = 30; ///< VIZ-6b: the live reduction meters

  private:
    void timerCallback() override; // 30 Hz while showing - meters, AI-set dots

    struct KnobRow {
        juce::String paramId;
        std::unique_ptr<PluginKnob> knob;
        std::unique_ptr<juce::SliderParameterAttachment> attachment;
        /// LOW-07: ends a drag's gesture if the panel goes away mid-drag.
        /// After the attachment, so it is destroyed first.
        std::unique_ptr<SliderGestureGuard> guard;
    };
    struct ToggleRow {
        juce::String paramId;
        std::unique_ptr<juce::ToggleButton> button;
        std::unique_ptr<juce::ButtonParameterAttachment> attachment;
    };

    void addKnob(const char* paramId, const juce::String& labelText);
    void bindKnob(KnobRow& row, const char* paramId);
    void addToggle(const char* paramId, const juce::String& labelText, std::vector<ToggleRow>& into);
    void bindToggle(ToggleRow& row, const char* paramId);
    /// OVH-8: an EQ band's shape (bell / low shelf / high shelf); STU-10: a
    /// band's filter kind or channels (any choice parameter).
    void addShape(const char* paramId);
    struct ShapeRow {
        std::unique_ptr<juce::ComboBox> box;
        std::unique_ptr<juce::ComboBoxParameterAttachment> attachment;
    };
    void bindShape(ShapeRow& row, const char* paramId);
    std::vector<ShapeRow> shapes_;

    void buildCore();
    void buildMore();

    /// One grid row: an optional switch in the left column (with an optional
    /// selector under it, or a selector in its place), then selectors and
    /// knobs in equal cells.
    struct RowSpec {
        int knobs = 0;
        bool toggle = false;
        bool shapeUnderToggle = false; ///< the next shape goes under the switch
        bool headSelector = false;     ///< the band selector instead of a switch (Page::More)
        int cellShapes = 0;            ///< shapes laid out in knob cells before the knobs
        bool autoGainCell = false;     ///< the saturation's auto gain switch after them (Page::More)
    };
    std::vector<RowSpec> rows_;

    KhensuCopilotProcessor& processor_;
    const Page page_;
    PluginLookAndFeel lookAndFeel_;

    std::vector<KnobRow> knobs_;
    std::vector<ToggleRow> stageToggles_; // hpf, lpf, eq 1-3, comp, multiband, de-esser, limiter
    std::vector<bool> lastAiFlags_;
    std::vector<bool> aiFlagsScratch_; ///< MED-14: reused each tick, no per-tick allocation
    /// Page::More: which band the selected-band controls follow.
    juce::ComboBox bandSelector_;
    ToggleRow eqVintage_; ///< MH-1: the bands' design (Page::More only)
    ToggleRow satAutoGain_; ///< state v6: the saturation's auto gain (Page::More only)
    int selectedBand_ = 1;
    size_t firstBandKnob_ = 0, bandToggle_ = 0, firstBandShape_ = 0;
    /// Row rectangles from the last layout, for the separators.
    std::vector<juce::Rectangle<int>> rowBounds_;
    /// VIZ-6b: each row's module drawing (right of its knobs; empty = no room).
    std::vector<juce::Rectangle<int>> vizBounds_;
    void paintViz(juce::Graphics& g, int row, juce::Rectangle<float> r);
    float param(const char* id) const;
    /// Live reduction histories (newest last), filled by the timer.
    static constexpr size_t kHistory = 90;
    std::vector<float> limiterHistory_, deessHistory_;

    /// The suggested limiter stereo link (dsp::suggestedStereoLink) from the
    /// track's average L/R correlation, shown as a hint in the limiter row -
    /// never applied to lim_link. Page::Core only.
    void updateLinkSuggestion();
    static constexpr int kLimiterRow = 9;              ///< rows_ index of the limiter (Page::Core)
    static constexpr double kLinkAverageSeconds = 20.0; ///< correlation average time constant
    static constexpr double kLinkMinSignalSeconds = 3.0; ///< playing time before a suggestion
    static constexpr float kLinkSignalFloorLufs = -60.0f; ///< below this short-term level nothing counts
    size_t limLinkKnob_ = static_cast<size_t>(-1);
    double correlationAverage_ = 0.0;
    long long correlationTicks_ = 0;
    juce::String linkHint_;
    juce::Rectangle<int> linkHintBounds_;

    /// T3-C: the Out Gain knob's recommended range - the gain that would land
    /// the session's loudness window from the live short-term loudness
    /// (outputGainRangeForTarget), averaged while something plays. Drawn on
    /// the knob and named in its tooltip; never applied. Page::Core only.
    void updateGainRange();
    static constexpr double kGainAverageSeconds = 10.0;   ///< loudness average time constant
    static constexpr double kGainMinSignalSeconds = 3.0;  ///< playing time before a range
    size_t outGainKnob_ = static_cast<size_t>(-1);
    double preGainLufsAverage_ = 0.0; ///< short-term loudness less the out gain, averaged
    double gainPlayingSeconds_ = 0.0;
    double lastGainTick_ = 0.0;
    juce::String gainRangeText_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DspControlGridPanel)
};

} // namespace khensu
