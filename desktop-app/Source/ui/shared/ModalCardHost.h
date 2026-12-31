// desktop-app/Source/ui/shared/ModalCardHost.h
#pragma once
#include <JuceHeader.h>

namespace khensu {

/// Shared base for centered-card modal overlays (dim backdrop + rounded
/// card + ESC/click-outside dismiss). Consolidates the boilerplate that
/// used to be hand-duplicated across ExplainerOverlay, ChainReasoningOverlay,
/// MetricDiffOverlay, WeightProfileOverlay, DashboardLayoutPanel, and
/// TargetOverrideEditor. Derived classes own their card component(s), add
/// them as children, and size them in their own resized() override; they
/// report the card's bounds via cardBounds() and their dismiss action via
/// dismiss(). Appearance knobs (backdropAlpha_, cardColour_, etc.) are
/// protected so a derived class can tweak them in its constructor before
/// the first paint().
///
/// Modal hygiene: the host is a keyboard-focus container, so Tab cycles
/// inside the dialog instead of escaping to the screen behind it; keys the
/// dialog doesn't use stop here instead of reaching the app's shortcuts
/// (B, F, Space, N, Ctrl+K...); it hands focus back to whatever had it
/// when the dialog opened; and it reports itself to assistive tech as a
/// dialog. anyModalShowing() lets the shell check the same thing for keys
/// that never passed through the dialog.
class ModalCardHost : public juce::Component {
  public:
    ~ModalCardHost() override;

    void paint(juce::Graphics& g) final;
    void mouseDown(const juce::MouseEvent& event) final;
    bool keyPressed(const juce::KeyPress& key) final;
    void parentHierarchyChanged() override;
    void visibilityChanged() override;
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

    /// True while any ModalCardHost dialog is showing. Message thread only.
    static bool anyModalShowing();

    /// Dismisses every dialog that is showing, as Esc would (the screenshot
    /// harness closes what it opened, AUD-CI-002). Message thread only.
    static void dismissAll();

    /// Whether a key that reached the dialog unused stops there: everything
    /// but Tab / Shift+Tab, which the peer needs for focus traversal (kept
    /// inside the dialog by the focus container). Pure, for the tests.
    static bool swallowsUnhandledKey(const juce::KeyPress& key) noexcept;

  protected:
    virtual juce::Rectangle<int> cardBounds() const = 0;
    virtual void dismiss() = 0;

    /// Call at the end of the derived constructor, after card children are
    /// added, to match the original per-class construction order.
    void grabModalFocus();

    /// DEPRECATED: the modal backdrop now uses the theme-adaptive
    /// KhensuTheme::scrim token (not this per-instance black alpha), so all
    /// modals dim consistently. Retained for source compatibility only.
    float backdropAlpha_ = 0.6f;
    bool drawCardBackground_ = true;
    juce::Colour cardColour_; // set to KhensuTheme::bgSurface by default in the .cpp
    juce::Colour borderColour_{0xff333333};
    float borderThickness_ = 1.0f;
    float cornerRadius_ = 8.0f;

    ModalCardHost();

  private:
    void takePendingFocus();
    void restorePreviousFocus();
    juce::Component::SafePointer<juce::Component> previousFocus_;
    bool focusPending_ = false;
};

} // namespace khensu
