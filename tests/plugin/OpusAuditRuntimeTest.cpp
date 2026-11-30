// tests/plugin/OpusAuditRuntimeTest.cpp
// Opus audit fixes to the processor's run-time behaviour:
// MED-01 (no message posted from the audio thread), LOW-21 (program changes
// off the message thread), MED-02 (non-finite input contained before the
// hosted chain), MED-15 (host bypass is transparent), LOW-02 (the chain
// starts clean after a bypass), LOW-01 (tail), MED-16 (captures sent without
// the editor), HIGH-03 (bounded unload, no force-kill), MED-04 (reference
// re-decoded after an off-thread prepare), MED-17 / LOW-20 / LOW-04 (offline
// renders), and the bool-lane steps of the fix automation (LOW-20).
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/PluginProcessor.h"
#include "../../plugin-copilot/Source/automation/FixAutomation.h"
#include "../../plugin-copilot/Source/monitor/MonitorSolo.h"
#include "../../plugin-copilot/Source/reference/ReferenceTrack.h"
#include "AllocationGuard.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using khensu::KhensuCopilotProcessor;
using khensu::Recommendation;
using khensu::automation::FixAutomationWriter;
using P = khensu::KhensuCopilotProcessor::ParamIDs;

namespace {
constexpr double kSr = 48000.0;
constexpr int kBlock = 512;
constexpr double kPi = 3.14159265358979323846;

float plain(KhensuCopilotProcessor& proc, const char* id) { return proc.getParamPlain(id); }

void setPlain(KhensuCopilotProcessor& proc, const char* id, float value)
{
    auto* p = proc.getAPVTS().getParameter(id);
    p->setValueNotifyingHost(p->convertTo0to1(value));
}

void pump(int ms = 50) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

template <typename Pred> bool pumpUntil(Pred done, int timeoutMs)
{
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
    while (!done()) {
        if (juce::Time::getMillisecondCounter() > deadline) return false;
        pump(10);
    }
    return true;
}

struct Fixture {
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    Fixture()
    {
        proc.setPlayConfigDetails(2, 2, kSr, kBlock);
        proc.prepareToPlay(kSr, kBlock);
    }
};

/// A sine at `hz` x `amp`, continuous across calls through `phase` (samples).
void fillSine(juce::AudioBuffer<float>& b, double hz, float amp, juce::int64& phase)
{
    for (int i = 0; i < b.getNumSamples(); ++i) {
        const auto v = static_cast<float>(amp * std::sin(2.0 * kPi * hz * static_cast<double>(phase + i) / kSr));
        for (int c = 0; c < b.getNumChannels(); ++c) b.setSample(c, i, v);
    }
    phase += b.getNumSamples();
}

double rmsDb(const std::vector<float>& x, size_t from, size_t to)
{
    double sum = 0.0;
    for (size_t i = from; i < to && i < x.size(); ++i) sum += static_cast<double>(x[i]) * x[i];
    const double n = static_cast<double>(std::max<size_t>(1, juce::jmin(to, x.size()) - from));
    return 10.0 * std::log10(juce::jmax(1.0e-20, sum / n));
}

struct TestPlayHead final : juce::AudioPlayHead {
    double t = 0.0;
    bool playing = true;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setTimeInSeconds(t);
        info.setIsPlaying(playing);
        return info;
    }
};

Recommendation eqFix()
{
    Recommendation rec;
    rec.id = "harsh-3k";
    rec.what = "Harsh upper mids around 3 kHz";
    rec.suggested_action = "Cut 3 kHz by 6 dB";
    rec.severity = 60.0f;
    rec.safe_to_auto_apply = true;
    rec.suggested_parameters = {{"eq_freq_hz", 3000.0f}, {"eq_gain_db", -6.0f}, {"eq_q", 1.4f}};
    return rec;
}

std::map<std::string, float> dspSnapshot(KhensuCopilotProcessor& proc)
{
    std::map<std::string, float> values;
    for (const char* id : KhensuCopilotProcessor::kDspParamIds) values[id] = plain(proc, id);
    return values;
}

/// A stateful hosted plugin: a one-pole low-pass whose state stays NaN once
/// it saw a NaN - like a real IIR or reverb.
class OnePoleInstance final : public juce::AudioPluginInstance {
  public:
    OnePoleInstance()
        : AudioPluginInstance(BusesProperties()
                                  .withInput("In", juce::AudioChannelSet::stereo(), true)
                                  .withOutput("Out", juce::AudioChannelSet::stereo(), true))
    {
    }
    void fillInPluginDescription(juce::PluginDescription& d) const override
    {
        d.name = "OnePole";
        d.pluginFormatName = "Internal";
        d.uniqueId = 0x4f50;
    }
    const juce::String getName() const override { return "OnePole"; }
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override
    {
        const auto in = layouts.getMainInputChannelSet();
        return in == layouts.getMainOutputChannelSet()
               && (in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo());
    }
    void prepareToPlay(double, int) override { state_ = {0.0f, 0.0f}; }
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        for (int c = 0; c < juce::jmin(2, buffer.getNumChannels()); ++c) {
            float* d = buffer.getWritePointer(c);
            auto& s = state_[static_cast<size_t>(c)];
            for (int i = 0; i < buffer.getNumSamples(); ++i) {
                s = 0.5f * d[i] + 0.5f * s;
                d[i] = s;
            }
        }
    }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

  private:
    std::array<float, 2> state_{};
};

struct OffThreadListener final : juce::AudioProcessorParameter::Listener {
    std::thread::id messageThread = std::this_thread::get_id();
    std::atomic<int> offThreadCalls{0};
    void parameterValueChanged(int, float) override
    {
        if (std::this_thread::get_id() != messageThread) offThreadCalls.fetch_add(1);
    }
    void parameterGestureChanged(int, bool) override {}
};
} // namespace

// ---- MED-01 -------------------------------------------------------------------------

TEST_CASE("Parameter changes on the audio thread post no message and still reach the message thread (MED-01)",
          "[plugin][opus][med01][cq03]")
{
    Fixture f;
    auto& apvts = f.proc.getAPVTS();
    f.proc.setParamFromAI(P::outGainDb, -2.0f);
    REQUIRE(f.proc.isAiSet(P::outGainDb));
    REQUIRE(f.proc.applyLiveFix(eqFix()).applied);
    pump();
    const auto fixed = dspSnapshot(f.proc);
    const int baseLatency = f.proc.getLatencySamples();

    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    juce::int64 phase = 0;
    // The calls an audio-thread host automation makes: the live fix's
    // Amount, the oversampling (a latency change) and an AI-set parameter.
    const auto automate = [&](float amount, float os, float gain) {
        apvts.getParameter(P::fixAmount)->setValueNotifyingHost(amount);
        auto* osParam = apvts.getParameter(P::satOversampling);
        osParam->setValueNotifyingHost(osParam->convertTo0to1(os));
        auto* gainParam = apvts.getParameter(P::outGainDb);
        gainParam->setValueNotifyingHost(gainParam->convertTo0to1(gain));
        fillSine(buffer, 1000.0, 0.1f, phase);
        f.proc.processBlock(buffer, midi);
    };
    // Warm-up on another thread, unguarded (first-use growth of JUCE's
    // listener-iteration bookkeeping is not what this test is about).
    std::thread warm([&] { automate(0.9f, 0.0f, -1.0f); });
    warm.join();
    pump();
    REQUIRE(f.proc.applyLiveFix(eqFix()).applied);
    f.proc.setParamFromAI(P::outGainDb, -2.0f);
    pump();

    khensu::test::resetViolations();
    std::thread audio([&] {
        const khensu::test::ScopedAllocationGuard guard;
        automate(0.5f, 2.0f, -3.0f);
        automate(0.5f, 2.0f, -3.0f);
    });
    audio.join();
    CHECK(khensu::test::violationCount() == 0);
    khensu::test::resetViolations();

    CHECK_FALSE(f.proc.isAiSet(P::outGainDb)); // cleared at once (atomics)
    // The deferred work happens on the message thread within a poll period.
    REQUIRE(pumpUntil([&] { return f.proc.getLatencySamples() > baseLatency; }, 2000));
    const auto after = dspSnapshot(f.proc);
    CHECK(after.at(P::eqGainDb) != Catch::Approx(fixed.at(P::eqGainDb)).margin(0.05f)); // re-applied at 50 %
}

// ---- LOW-21 -------------------------------------------------------------------------

TEST_CASE("A program change off the message thread is applied on the message thread (LOW-21)",
          "[plugin][opus][low21][presets]")
{
    Fixture f;
    KhensuCopilotProcessor reference;
    int podcast = -1;
    for (int i = 0; i < f.proc.getNumPrograms(); ++i)
        if (f.proc.getProgramName(i) == "Podcast voice") podcast = i;
    REQUIRE(podcast > 0);
    reference.setCurrentProgram(podcast);

    OffThreadListener listener;
    for (auto* p : f.proc.getParameters()) p->addListener(&listener);
    std::thread host([&] { f.proc.setCurrentProgram(podcast); });
    host.join();
    CHECK(f.proc.getCurrentProgram() == podcast); // reported at once
    CHECK(listener.offThreadCalls.load() == 0);   // no listener ran on the host's thread
    pump(150);
    for (auto* p : f.proc.getParameters()) p->removeListener(&listener);
    CHECK(listener.offThreadCalls.load() == 0);
    for (const char* id : KhensuCopilotProcessor::kDspParamIds) {
        INFO(id);
        CHECK(plain(f.proc, id) == Catch::Approx(plain(reference, id)).margin(1e-4));
    }
    CHECK(f.proc.getCurrentPresetName() == "Podcast voice");
}

// ---- MED-02 -------------------------------------------------------------------------

TEST_CASE("A NaN input block never reaches a stateful hosted plugin (MED-02)", "[plugin][opus][med02][realtime]")
{
    Fixture f;
    REQUIRE(f.proc.addPluginInstanceToChain(std::make_unique<OnePoleInstance>(), "OnePole"));
    pump();
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    juce::int64 phase = 0;
    for (int b = 0; b < 4; ++b) {
        fillSine(buffer, 200.0, 0.3f, phase);
        f.proc.processBlock(buffer, midi);
    }
    fillSine(buffer, 200.0, 0.3f, phase);
    buffer.setSample(0, 100, std::numeric_limits<float>::quiet_NaN());
    buffer.setSample(1, 7, std::numeric_limits<float>::infinity());
    f.proc.processBlock(buffer, midi);
    CHECK(f.proc.getNonFiniteInputBlocks() == 1);

    float peakLate = 0.0f;
    bool finite = true;
    for (int b = 0; b < 100; ++b) {
        fillSine(buffer, 200.0, 0.3f, phase);
        f.proc.processBlock(buffer, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < kBlock; ++i) {
                finite = finite && std::isfinite(buffer.getSample(c, i));
                if (b >= 90) peakLate = juce::jmax(peakLate, std::abs(buffer.getSample(c, i)));
            }
    }
    CHECK(finite);
    CHECK(peakLate > 0.1f); // was permanent silence: the hosted state stayed NaN
    CHECK(f.proc.getNonFiniteChainBlocks() == 0);
    f.proc.clearHostedPluginChain();
}

// ---- MED-15 -------------------------------------------------------------------------

TEST_CASE("Host bypass is transparent with the reference and a solo on (MED-15)", "[plugin][opus][med15][bypass]")
{
    Fixture f;
    juce::AudioBuffer<float> refAudio(2, static_cast<int>(kSr * 4));
    juce::int64 refPhase = 0;
    for (int start = 0; start < refAudio.getNumSamples(); start += kBlock) {
        juce::AudioBuffer<float> view(refAudio.getArrayOfWritePointers(), 2, start,
                                      juce::jmin(kBlock, refAudio.getNumSamples() - start));
        fillSine(view, 3000.0, 0.5f, refPhase);
    }
    auto ref = khensu::copilot::reference::analyseReference(std::move(refAudio), kSr, "ref.wav");
    REQUIRE(ref != nullptr);
    f.proc.setReferenceForTesting(ref);
    f.proc.setReferenceListening(true);
    f.proc.setMonitorSolo(khensu::copilot::MonitorSolo::Mode::Mid);

    const int latency = f.proc.getLatencySamples();
    std::vector<float> in, out;
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    juce::int64 phase = 0;
    for (int b = 0; b < static_cast<int>(kSr / kBlock); ++b) { // 1 s
        fillSine(buffer, 1000.0, 0.1f, phase);
        for (int i = 0; i < kBlock; ++i) in.push_back(buffer.getSample(0, i));
        f.proc.processBlockBypassed(buffer, midi);
        for (int i = 0; i < kBlock; ++i) out.push_back(buffer.getSample(0, i));
    }
    // After the 15 ms bypass fade: exactly the input, delayed by the latency.
    float maxDiff = 0.0f;
    for (size_t n = in.size() / 2; n < out.size(); ++n)
        maxDiff = juce::jmax(maxDiff, std::abs(out[n] - in[n - static_cast<size_t>(latency)]));
    CHECK(maxDiff < 1.0e-5f);
}

// ---- LOW-02 -------------------------------------------------------------------------

TEST_CASE("Leaving bypass starts the compressor clean (LOW-02)", "[plugin][opus][low02][bypass]")
{
    Fixture f;
    setPlain(f.proc, P::compOn, 1.0f);
    setPlain(f.proc, P::compThreshDb, -30.0f);
    setPlain(f.proc, P::compRatio, 20.0f);
    setPlain(f.proc, P::compAttackMs, 1.0f);
    setPlain(f.proc, P::compReleaseMs, 1000.0f);
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    juce::int64 phase = 0;
    const auto run = [&](float amp, double seconds, std::vector<float>* out) {
        for (int b = 0; b < static_cast<int>(seconds * kSr / kBlock); ++b) {
            fillSine(buffer, 1000.0, amp, phase);
            f.proc.processBlock(buffer, midi);
            if (out != nullptr)
                for (int i = 0; i < kBlock; ++i) out->push_back(buffer.getSample(0, i));
        }
    };
    run(0.9f, 2.0, nullptr); // deep gain reduction
    setPlain(f.proc, P::bypass, 1.0f);
    run(0.9f, 1.0, nullptr);
    setPlain(f.proc, P::bypass, 0.0f);
    std::vector<float> out;
    run(0.01f, 4.0, &out); // below the threshold: no gain reduction once settled
    const auto at = [](double sec) { return static_cast<size_t>(sec * kSr); };
    const double early = rmsDb(out, at(0.03), at(0.23));
    const double settled = rmsDb(out, at(3.5), at(3.7));
    CHECK(early == Catch::Approx(settled).margin(0.5)); // a ~27 dB dip before the fix
}

// ---- LOW-01 -------------------------------------------------------------------------

TEST_CASE("The tail covers the plugin's own latency and the compressor's release (LOW-01)",
          "[plugin][opus][low01][latency]")
{
    Fixture f;
    const double latencySec = f.proc.getLatencySamples() / kSr;
    const double base = f.proc.getTailLengthSeconds();
    CHECK(base >= latencySec);
    CHECK(base < latencySec + 0.2);
    setPlain(f.proc, P::compOn, 1.0f);
    setPlain(f.proc, P::compReleaseMs, 500.0f);
    CHECK(f.proc.getTailLengthSeconds() == Catch::Approx(base + 0.5).margin(0.01));
}

// ---- MED-16 -------------------------------------------------------------------------

TEST_CASE("A finished capture is sent without the editor (MED-16)", "[plugin][opus][med16][capture]")
{
    Fixture f;
    struct Seen {
        std::mutex lock;
        std::atomic<bool> called{false};
        juce::int64 samples = 0;
        int channels = 0;
        juce::String label;
    };
    auto seen = std::make_shared<Seen>();
    f.proc.setCaptureWriterForTesting([seen](const juce::AudioBuffer<float>& audio, juce::int64 samples, double,
                                             double, const juce::String&, const juce::String& label) {
        {
            const std::lock_guard<std::mutex> l(seen->lock);
            seen->samples = samples;
            seen->channels = audio.getNumChannels();
            seen->label = label;
        }
        seen->called.store(true);
        return juce::Result::ok();
    });
    f.proc.setCaptureLabel("4 bars");
    REQUIRE(f.proc.capture().arm(2048, 2, kSr));
    TestPlayHead playHead;
    f.proc.setPlayHead(&playHead);
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    juce::int64 phase = 0;
    for (int b = 0; b < 8; ++b) {
        fillSine(buffer, 440.0, 0.2f, phase);
        f.proc.processBlock(buffer, midi);
        playHead.t += kBlock / kSr;
    }
    REQUIRE(f.proc.capture().state() == khensu::copilot::CaptureRecorder::State::Done);
    const int serial = f.proc.getCaptureStatusSerial();
    // No editor exists: the processor's own timer writes it.
    REQUIRE(pumpUntil([&] { return seen->called.load(); }, 3000));
    {
        const std::lock_guard<std::mutex> l(seen->lock);
        CHECK(seen->samples == 2048);
        CHECK(seen->channels == 2);
        CHECK(seen->label == "4 bars");
    }
    CHECK(f.proc.getCaptureStatusSerial() != serial);
    REQUIRE(pumpUntil([&] { return f.proc.getCaptureStatus() == "Sent to Khensu Mixing"; }, 2000));
    CHECK(f.proc.capture().state() == khensu::copilot::CaptureRecorder::State::Idle);
    f.proc.setPlayHead(nullptr);
}

// ---- HIGH-03 ------------------------------------------------------------------------

TEST_CASE("Unload returns within its budget and leaves a stubborn job running, not killed (HIGH-03)",
          "[plugin][opus][high03][h3]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor::setUnloadBudgetMsForTesting(300);
    const struct BudgetReset {
        ~BudgetReset() { KhensuCopilotProcessor::setUnloadBudgetMsForTesting(0); }
    } budgetReset;
    auto started = std::make_shared<std::atomic<bool>>(false);
    auto finished = std::make_shared<std::atomic<bool>>(false);
    auto proc = std::make_unique<KhensuCopilotProcessor>();
    proc->runInBackground([started, finished] {
        started->store(true);
        // Ignores shouldExit(): a stuck SQLite or WinINet call.
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        finished->store(true);
    });
    const auto t0 = std::chrono::steady_clock::now();
    while (!started->load() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2))
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    REQUIRE(started->load());

    const auto unload = std::chrono::steady_clock::now();
    proc.reset();
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - unload).count();
    CHECK(ms < 2000);              // was 8 s + ~ThreadPool's 5 s wait
    CHECK_FALSE(finished->load()); // returned before the job ended...
    const auto waitStart = std::chrono::steady_clock::now();
    while (!finished->load() && std::chrono::steady_clock::now() - waitStart < std::chrono::seconds(6))
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(finished->load()); // ...and the job was left to finish, not killed
}

// ---- MED-04 -------------------------------------------------------------------------

TEST_CASE("The reference is decoded again after a sample-rate change prepared off the message thread (MED-04)",
          "[plugin][opus][med04][reference]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    const auto wav = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getNonexistentChildFile("khensu-opus-ref", ".wav");
    {
        juce::AudioBuffer<float> audio(2, 44100);
        for (int i = 0; i < audio.getNumSamples(); ++i)
            for (int c = 0; c < 2; ++c)
                audio.setSample(c, i, 0.3f * static_cast<float>(std::sin(2.0 * kPi * 440.0 * i / 44100.0)));
        std::unique_ptr<juce::OutputStream> stream = wav.createOutputStream();
        REQUIRE(stream != nullptr);
        juce::WavAudioFormat format;
        auto writer = format.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(44100.0).withNumChannels(2).withBitsPerSample(16));
        REQUIRE(writer != nullptr);
        REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    }

    {
        KhensuCopilotProcessor proc;
        proc.setPlayConfigDetails(2, 2, 44100.0, kBlock);
        proc.prepareToPlay(44100.0, kBlock);
        proc.loadReferenceAsync(wav);
        REQUIRE(pumpUntil([&] { return !proc.isReferenceLoading() && proc.getReference() != nullptr; }, 15000));
        CHECK(proc.getReference()->sampleRate == Catch::Approx(44100.0));

        std::thread host([&proc] { proc.prepareToPlay(48000.0, kBlock); });
        host.join();
        REQUIRE(pumpUntil(
            [&] {
                const auto ref = proc.getReference();
                return !proc.isReferenceLoading() && ref != nullptr && std::abs(ref->sampleRate - 48000.0) < 0.5;
            },
            15000));
        CHECK(proc.getReferencePath() == wav.getFullPathName());
    }
    wav.deleteFile();
}

// ---- MED-17 -------------------------------------------------------------------------

TEST_CASE("fix_amount moves do not rewrite parameters during an offline render (MED-17)",
          "[plugin][opus][med17][offline]")
{
    Fixture f;
    REQUIRE(f.proc.applyLiveFix(eqFix()).applied);
    pump();
    const auto full = dspSnapshot(f.proc);

    f.proc.setNonRealtime(true);
    setPlain(f.proc, P::fixAmount, 0.3f);
    pump(150);
    CHECK(dspSnapshot(f.proc) == full); // the bounce keeps the values it started with

    f.proc.setNonRealtime(false); // the render is over: the move is applied now
    REQUIRE(pumpUntil([&] { return dspSnapshot(f.proc) != full; }, 2000));
    CHECK(f.proc.hasLiveFix());
}

// ---- LOW-20 -------------------------------------------------------------------------

TEST_CASE("Fix automation does not write during an offline render (LOW-20)", "[plugin][opus][low20][offline]")
{
    Fixture f;
    struct GestureCounter final : juce::AudioProcessorParameter::Listener {
        int begins = 0;
        void parameterValueChanged(int, float) override {}
        void parameterGestureChanged(int, bool starting) override
        {
            if (starting) ++begins;
        }
    } counter;
    auto* gain = f.proc.getAPVTS().getParameter(P::eqGainDb);
    gain->addListener(&counter);

    khensu::timeline::TimedIssue issue;
    issue.startSec = 0.0;
    issue.endSec = 1.0;
    issue.title = "Boxy 300 Hz";
    issue.suggestedParameters = {{"eq_gain_db", -4.0f}};
    juce::String message;
    REQUIRE(f.proc.armFixAutomation(issue, message));

    TestPlayHead playHead;
    playHead.t = 0.5;
    f.proc.setPlayHead(&playHead);
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    buffer.clear();
    f.proc.setNonRealtime(true);
    f.proc.processBlock(buffer, midi);
    pump(200);
    CHECK(f.proc.getFixAutomationState() == FixAutomationWriter::State::Armed);
    CHECK(counter.begins == 0);

    f.proc.setNonRealtime(false);
    f.proc.processBlock(buffer, midi);
    pump(200);
    CHECK(f.proc.getFixAutomationState() == FixAutomationWriter::State::Writing);
    CHECK(counter.begins == 1);
    f.proc.cancelFixAutomation();
    gain->removeListener(&counter);
    f.proc.setPlayHead(nullptr);
}

TEST_CASE("Stage switches in fix automation are steps, not ramps (LOW-20)", "[plugin][opus][low20][cedaw4]")
{
    const auto zero = [](const std::string&) { return 0.0f; };
    const auto curve = khensu::automation::curveFromFix({{"eq_gain_db", -3.0f}}, 10.0, 14.0, 0.5, zero);
    const khensu::automation::Lane* onLane = nullptr;
    const khensu::automation::Lane* gainLane = nullptr;
    for (const auto& lane : curve.lanes) {
        if (lane.paramId == "eq_on") onLane = &lane;
        if (lane.paramId == "eq_gain_db") gainLane = &lane;
    }
    REQUIRE(onLane != nullptr);
    REQUIRE(gainLane != nullptr);
    CHECK(onLane->valueAt(9.0) == 0.0f);
    CHECK(onLane->valueAt(9.5) == 1.0f); // on for the whole ramp in, never 0.5
    CHECK(onLane->valueAt(9.75) == 1.0f);
    CHECK(onLane->valueAt(14.25) == 1.0f);
    CHECK(onLane->valueAt(14.5) == 0.0f); // off once the ramp out has ended
    for (const auto& [t, v] : onLane->points) {
        juce::ignoreUnused(t);
        CHECK((v == 0.0f || v == 1.0f));
    }
    CHECK(gainLane->valueAt(9.75) == Catch::Approx(-1.5f)); // continuous lanes still ramp
}

// ---- LOW-04 -------------------------------------------------------------------------

TEST_CASE("An oversampling change is held during an offline render (LOW-04)", "[plugin][opus][low04][offline]")
{
    Fixture f;
    const int base = f.proc.getLatencySamples();
    juce::AudioBuffer<float> buffer(2, kBlock);
    juce::MidiBuffer midi;
    juce::int64 phase = 0;
    f.proc.setNonRealtime(true);
    setPlain(f.proc, P::satOversampling, 2.0f);
    for (int b = 0; b < 4; ++b) {
        fillSine(buffer, 1000.0, 0.2f, phase);
        f.proc.processBlock(buffer, midi);
    }
    pump(100);
    CHECK(f.proc.getLatencySamples() == base); // no latency change mid-render

    f.proc.setNonRealtime(false);
    fillSine(buffer, 1000.0, 0.2f, phase);
    f.proc.processBlock(buffer, midi);
    REQUIRE(pumpUntil([&] { return f.proc.getLatencySamples() > base; }, 2000));
}
