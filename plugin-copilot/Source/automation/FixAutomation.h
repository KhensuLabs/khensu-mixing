#pragma once

#include <JuceHeader.h>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace khensu::automation {

/// A parameter curve in host time, in PLAIN parameter units.
struct Lane {
    std::string paramId;
    std::vector<std::pair<double, float>> points; ///< (time sec, value), sorted by time

    /// Linear between points, held before the first and after the last;
    /// right-continuous at a step (two points at one time).
    float valueAt(double timeSec) const noexcept;
};

/// A fix as automation: one lane per Copilot parameter it moves.
struct FixCurve {
    std::vector<Lane> lanes;
    std::vector<std::string> unmappedKeys; ///< suggested parameters the Copilot has no control for
    std::string label;

    bool empty() const noexcept { return lanes.empty(); }
    double startSec() const noexcept;
    double endSec() const noexcept;
};

/// Maps a recommendation's suggested_parameters onto the Copilot's own
/// parameters (same table as the editor's auto-apply and the service's
/// /automation/export) and ramps them: the current value until
/// startSec - rampSec, the target over [startSec, endSec], back to the
/// current value by endSec + rampSec. Gain keys are relative moves of
/// out_gain_db; the stage switch of every touched stage is turned on - as a
/// step (on at startSec - rampSec, back at endSec + rampSec), never a ramp
/// (LOW-20).
FixCurve curveFromFix(const std::map<std::string, float>& suggestedParameters, double startSec, double endSec,
                      double rampSec, const std::function<float(const std::string&)>& currentValue);

/// Where the writer sends its gestures. The processor implements it with
/// beginChangeGesture / setValueNotifyingHost / endChangeGesture.
class IGestureSink {
  public:
    virtual ~IGestureSink() = default;
    virtual bool beginGesture(const std::string& paramId) = 0;
    virtual void setValue(const std::string& paramId, float plainValue) = 0;
    virtual void endGesture(const std::string& paramId) = 0;
};

/// Carries the writer's gestures from the audio thread to the message thread
/// (AUD-PLUG-001). A VST3 host drops beginEdit/endEdit from any other thread,
/// so a Touch or Latch pass would never start or never release. Each lane has
/// one slot holding its newest value and a counter that is odd while its
/// gesture is open; deliver() brings the host to that state. Nothing queues,
/// so nothing overflows when the message thread is busy: the values in
/// between are skipped, a begin or an end never is.
class GestureMailbox final : public IGestureSink {
  public:
    /// Message thread, while the audio thread cannot call the sink methods
    /// (the caller holds its lock) and after deliver() closed the last curve.
    void prepare(const FixCurve& curve);

    // Audio thread: no allocation, no lock.
    bool beginGesture(const std::string& paramId) override;
    void setValue(const std::string& paramId, float plainValue) override;
    void endGesture(const std::string& paramId) override;

    /// Message thread. True while a gesture is open in the host.
    bool deliver(IGestureSink& host);

  private:
    struct Slot {
        std::atomic<unsigned> edge{0}; ///< +1 on begin and on end: odd = open
        std::atomic<float> value{0.0f};
        /// Audio thread only: begun, but not published until it has a value.
        bool beginning = false;
        // Message thread only.
        unsigned seen = 0;
        float sent = 0.0f;
        bool sentAny = false;
    };
    Slot* find(const std::string& paramId) const noexcept;

    std::vector<std::string> ids_;
    std::unique_ptr<Slot[]> slots_;
};

/// Plays a FixCurve onto the plugin's parameters while the host plays
/// through its time span, inside change gestures, so a host whose automation
/// is in write / touch / latch mode records it (CE-DAW-4). Pure logic: the
/// caller drives tick() from each audio block with the host position.
class FixAutomationWriter {
  public:
    enum class State { Idle, Armed, Writing, Finished };

    /// Arms a new curve (ends any gesture of the previous one first).
    void arm(FixCurve curve, IGestureSink& sink);
    /// Ends any open gesture and returns to Idle.
    void cancel(IGestureSink& sink);
    /// Called once per valid host audio block. A backward timeline jump closes
    /// the current gestures and re-arms the curve for a loop or seek.
    void tick(double hostTimeSec, bool isPlaying, IGestureSink& sink);

    State state() const noexcept { return state_.load(std::memory_order_acquire); }
    const FixCurve& curve() const noexcept { return curve_; }
    /// 0..1 through the curve's span during Writing.
    double progress() const noexcept { return progress_.load(std::memory_order_relaxed); }
    /// Value changes sent to the sink since arm().
    int valuesWritten() const noexcept { return valuesWritten_; }

    /// Values closer than this are not re-sent.
    static constexpr float kEpsilon = 1.0e-4f;

  private:
    void endAll(IGestureSink& sink);
    void writeAt(double timeSec, IGestureSink& sink);

    FixCurve curve_;
    std::atomic<State> state_{State::Idle};
    std::vector<bool> open_;
    std::vector<float> lastSent_;
    std::atomic<double> progress_{0.0};
    int valuesWritten_ = 0;
    double lastHostTimeSec_ = 0.0;
    bool haveLastHostTime_ = false;
};

} // namespace khensu::automation
