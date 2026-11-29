// desktop-app/Source/ui/Dashboard/ReferenceBandsPanel.h
// Reference by band: the mix against the session's reference on one octave
// axis (POST /analyze/reference_compare) - tone (with the +-3 dB tolerance
// band), stereo width, punch (per-band peak-to-average) and mono safety (the
// mix's per-band L/R correlation, red below 0), plus one match percentage.
// Tone, width and dynamics read together show WHERE a mix departs from its
// reference, not only by how much overall.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include "AutoScanCompletion.h"
#include "../shared/KhensuTheme.h" // ThemeListener
#include "../shared/PanelCard.h"
#include "../shared/PanelRunState.h"
#include <vector>

namespace khensu {
class IAppController;

class ReferenceBandsPanel final : public PanelCard, public juce::SettableTooltipClient {
  public:
    struct Band {
        float loHz = 0, hiHz = 0;
        float toneDb = 0, widthDb = 0, punchDb = 0;
        float mixCorrelation = 1, refCorrelation = 1;
    };
    struct Data {
        float toleranceDb = 3.0f;
        float matchPercent = 0.0f;
        std::vector<Band> bands;
    };
    /// A /analyze/reference_compare response, read through the generated
    /// field names (tests drive this directly).
    static Data parse(const juce::var& response);
    /// One line: the match and which bands sit outside the tolerance,
    /// e.g. "Match 78% - 3 of 10 bands outside +-3 dB (hot at 5-10 kHz)".
    static juce::String summary(const Data& d);

    explicit ReferenceBandsPanel(IAppController& c);
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent&) override { setTooltip({}); }

    /// Dashboard auto-run (results gate): true if a scan started; `onDone`
    /// then fires once when it ends. No-op until a reference is loaded.
    bool autoRun(std::function<void()> onDone)
    {
        return autoScan_.request(std::move(onDone), [this] { runAnalysis(); }, [this] { return run_.isBusy(); });
    }

    void resetForSession() override
    {
        autoScan_.reset();
        data_ = {};
        run_.reset();
        resized();
        repaint();
    }

  private:
    void runAnalysis();
    AutoScanCompletion autoScan_;
    juce::TextButton compareButton_{TRANS("Compare")};
    PanelRunState run_{this, &compareButton_};
    Data data_;
    juce::Rectangle<float> plotArea_; ///< where the bands were drawn (hover)

    // Declared last - see ThemeListener's note on member ordering.
    ThemeListener themeListener_{[this] { repaint(); }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ReferenceBandsPanel)
};

} // namespace khensu
