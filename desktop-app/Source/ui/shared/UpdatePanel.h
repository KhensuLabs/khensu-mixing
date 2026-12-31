// desktop-app/Source/ui/shared/UpdatePanel.h
// The update notice: a drop-down box under the top strip that names the new
// release and its version, lists what changed since the running version in
// bullets grouped by kind of work, and offers Skip / Later / Install now.
// Installing first downloads: the buttons give way to a glass progress bar
// with the bytes, the connection's speed and the time left; when the installer
// is downloaded and checked it offers "Install and restart".
//
// A view only: it holds no bridge and starts nothing itself. The owner
// (AppController_Notices.cpp) runs the download and tells it what to show.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include "ButtonRole.h"
#include "KhensuTheme.h"
#include "../../UpdateNotice.h"

namespace khensu {

class UpdatePanel final : public juce::Component, private juce::Timer {
  public:
    enum class Stage { Offer, Downloading, Ready, Failed };

    static constexpr int kWidth = 520;
    static constexpr int kMinHeight = 220;
    static constexpr int kMaxHeight = 620;

    UpdatePanel();

    /// A newer release and what its main button does.
    void showUpdate(const ipc::HttpServiceBridge::UpdateCheckResult& update, update_notice::Offer offer);
    /// The download is running: bytes so far and in all (0 = size unknown),
    /// and its speed (0 = not known yet).
    void setDownloading(juce::int64 done, juce::int64 total, double bytesPerSecond = 0.0);
    /// The installer is downloaded and matches its published SHA-256.
    void setReady();
    /// The download failed, or the installer cannot start, and why.
    void setFailed(const juce::String& reason);
    /// Ready, but something must happen first (a DAW has the plug-in open).
    void setWaiting(const juce::String& why);

    Stage stage() const noexcept { return stage_; }
    const juce::String& version() const noexcept { return version_; }
    /// The height this panel wants for its text, within [kMinHeight, maxHeight].
    int preferredHeight(int maxHeight) const;

    std::function<void()> onSkip;     ///< never show this version again
    std::function<void()> onLater;    ///< close; ask again next time
    std::function<void()> onDownload; ///< start (or retry) the download
    std::function<void()> onCancel;   ///< stop the running download
    std::function<void()> onRestart;  ///< run the installer and reopen the app
    std::function<void()> onOpenPage; ///< the release page in the browser

    // Read by tests and the accessibility tree.
    juce::String statusText() const { return status_.getText(); }
    juce::String primaryText() const { return primary_.isVisible() ? primary_.getButtonText() : juce::String(); }
    double progress() const noexcept { return progress_; }
    const std::vector<update_notice::ChangeLine>& lines() const noexcept { return lines_; }
    void clickPrimary() { primary_.triggerClick(); }
    juce::TextButton& skipButton() noexcept { return skip_; }
    juce::TextButton& laterButton() noexcept { return later_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override { updateAnimation(); }

  private:
    void timerCallback() override;
    /// Runs the bar's movement only while a download is on show and the user
    /// has not asked for reduced motion.
    void updateAnimation();
    void paintProgress(juce::Graphics& g, juce::Rectangle<float> bar) const;

    /// The scrolling "what changed" list.
    class ChangeList final : public juce::Component {
      public:
        void setLines(const std::vector<update_notice::ChangeLine>* lines);
        /// Lays the text out for `width` and returns its height.
        int layoutFor(int width);
        void paint(juce::Graphics& g) override;

      private:
        struct Row {
            juce::TextLayout layout;
            int y = 0;
            int indent = 0;
            bool bullet = false;
        };
        juce::AttributedString textFor(const update_notice::ChangeLine& line) const;
        const std::vector<update_notice::ChangeLine>* lines_ = nullptr;
        std::vector<Row> rows_;
    };

    void applyStage();
    void runPrimary();
    juce::Rectangle<int> progressBounds() const;

    Stage stage_ = Stage::Offer;
    update_notice::Offer offer_ = update_notice::Offer::Nothing;
    juce::String version_;
    juce::String headline_;
    juce::String versionLine_;
    std::vector<update_notice::ChangeLine> lines_;
    double progress_ = -1.0;     ///< 0..1 while downloading; -1 = size unknown
    double shownProgress_ = 0.0; ///< what the bar draws: eases towards progress_
    float sheen_ = 0.0f;         ///< 0..1, where the moving highlight is
    bool waiting_ = false;

    juce::Viewport viewport_;
    ChangeList list_;
    juce::Label status_;
    juce::TextButton skip_{TRANS("Skip this version")};
    juce::TextButton later_{TRANS("Later")};
    juce::TextButton secondary_;
    juce::TextButton primary_;
    juce::TextButton close_{"x"}; // i18n-exempt(close glyph)
    // The list's text layouts and the status colour hold theme colours: build
    // them again when the theme changes. Last member, so it goes first.
    ThemeListener themeListener_{[this] {
        applyStage();
        repaint();
    }};
};

} // namespace khensu
