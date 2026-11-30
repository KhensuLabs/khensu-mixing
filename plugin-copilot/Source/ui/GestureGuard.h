// plugin-copilot/Source/ui/GestureGuard.h
// LOW-07: a host gesture must never outlive the control that opened it. A
// juce::SliderParameterAttachment begins the parameter's gesture when a drag
// (or a wheel burst) starts and ends it when the drag ends - but nothing ends
// it if the editor is destroyed mid-drag (the host closes the window, switches
// project, hides the track): the attachment just stops listening. The host
// then keeps the parameter "touched" (Touch/Latch keep writing automation)
// and ParamUndoHistory's gesture depth stays above zero, so no later undo
// step is ever recorded.
//
// A SliderGestureGuard watches one slider's drags for one parameter and, when
// it goes away while a drag is open, ends that gesture. Declare it AFTER the
// slider's attachment (so it is destroyed first) and reset it before the
// attachment when rebinding.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>

namespace khensu {

class SliderGestureGuard final : private juce::Slider::Listener {
  public:
    SliderGestureGuard(juce::Slider& slider, juce::AudioProcessorParameter& parameter)
        : slider_(slider), parameter_(parameter)
    {
        // A drag already running (rebinding mid-drag) is not ours to end.
        slider_.addListener(this);
    }

    ~SliderGestureGuard() override
    {
        slider_.removeListener(this);
        endOpenGesture();
    }

    /// True between a drag's start and its end.
    bool isGestureOpen() const noexcept { return open_; }

    /// Ends the gesture now if a drag left it open (the owner is going away).
    void endOpenGesture()
    {
        if (!open_) return;
        open_ = false;
        parameter_.endChangeGesture();
    }

  private:
    void sliderValueChanged(juce::Slider*) override {}
    void sliderDragStarted(juce::Slider*) override { open_ = true; }
    void sliderDragEnded(juce::Slider*) override { open_ = false; }

    juce::Slider& slider_;
    juce::AudioProcessorParameter& parameter_;
    bool open_ = false;

    JUCE_DECLARE_NON_COPYABLE(SliderGestureGuard)
};

} // namespace khensu
