// desktop-app/Source/ui/VocalWorkspace/DereverbPanel.h
// Remove Reverb: takes the room or reverb out of the current vocal with the
// service's dereverb model (POST /dereverb/start job). The result becomes the
// current vocal, so later vocal edits stack on it (WF-4).
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include "../shared/KhensuTheme.h" // ThemeListener
#include "../shared/PanelCard.h"
#include <atomic>
#include <memory>
#include <string>

namespace khensu {

class IAppController;

class DereverbPanel final : public PanelCard {
  public:
    explicit DereverbPanel(IAppController& c, const juce::String& baseUrl = {});
    ~DereverbPanel() override;

    void resized() override;
    void resetForSession() override;

    /// What the finished job found, in words (DereverbResult).
    static juce::String resultText(const juce::var& result);

  private:
    void start();
    void cancel();
    void poll(const juce::String& jobId, const juce::String& sessionId, const juce::String& input);
    void finish(const juce::String& text);
    std::string bridgeUrl() const;

    juce::Slider amountSlider_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::TextButton runButton_{TRANS("Remove Reverb")};
    juce::TextButton cancelButton_{TRANS("Cancel")};
    juce::Label statusLabel_;

    juce::String baseUrl_;
    juce::String currentJobId_;
    /// Set when the run is cancelled, superseded or the panel goes away; the
    /// poller then cancels the job on the service.
    std::shared_ptr<std::atomic<bool>> stop_;

    void applyThemeColours();

    // Declared last - see ThemeListener's note on member ordering.
    ThemeListener themeListener_{[this] {
        applyThemeColours();
        repaint();
    }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DereverbPanel)
};

} // namespace khensu
