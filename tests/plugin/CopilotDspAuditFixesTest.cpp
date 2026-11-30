// tests/plugin/CopilotDspAuditFixesTest.cpp
// Opus release-readiness audit, DSP and crash-handler findings:
//   LOW-03  EQ band type / channel mode / design switches crossfade
//   LOW-04  the A/B / bypass dry line moves its delay by a crossfade
//   LOW-05  MonitorSolo's crossovers stay under Nyquist at 8 kHz
//   LOW-06  a grown dry-compensation line keeps its history
//   MED-11 / LOW-24  crash filter chaining and dbghelp from System32
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/CopilotCorrectiveDsp.h"
#include "../../plugin-copilot/Source/CopilotOutputStage.h"
#include "../../plugin-copilot/Source/GrowableDelayLine.h"
#include "../../plugin-copilot/Source/PluginCrashHandler.h"
#include <khensu/dsp/MonitorSolo.h>

#include <atomic>
#include <cmath>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr double kTwoPi = 6.28318530717958647692;

float sineAt(double hz, double rate, long long n, float amp)
{
    return amp * static_cast<float>(std::sin(kTwoPi * hz * static_cast<double>(n) / rate));
}

} // namespace

// ---- LOW-06 -----------------------------------------------------------------

TEST_CASE("A grown dry-compensation line carries its history (LOW-06)", "[plugin][audit][low06]")
{
    constexpr int kBlock = 64;
    constexpr int kDelay = 50;
    khensu::copilot::GrowableDelayLine line;
    line.prepare(48000.0, kBlock, 2, 100);

    // A ramp in, delayed by kDelay: out[n] = n - kDelay once the line is full.
    long long n = 0;
    std::vector<float> left(kBlock), right(kBlock);
    int mismatches = 0;
    const auto runBlock = [&] {
        for (int i = 0; i < kBlock; ++i) {
            left[static_cast<size_t>(i)] = static_cast<float>(n + i);
            right[static_cast<size_t>(i)] = -static_cast<float>(n + i);
        }
        line.adoptPending();
        line.process(0, left.data(), kBlock, kDelay);
        line.process(1, right.data(), kBlock, kDelay);
        for (int i = 0; i < kBlock; ++i) {
            const long long expected = n + i - kDelay;
            if (expected < 0) continue;
            if (left[static_cast<size_t>(i)] != static_cast<float>(expected)) ++mismatches;
            if (right[static_cast<size_t>(i)] != -static_cast<float>(expected)) ++mismatches;
        }
        n += kBlock;
    };
    for (int b = 0; b < 10; ++b)
        runBlock();
    REQUIRE(mismatches == 0);

    // Grow past the reserved line while audio runs; the audio thread adopts
    // the new line at the next block. It used to start silent: kDelay zeros.
    const int capacity = line.reserve(5000);
    CHECK(capacity >= 5000);
    for (int b = 0; b < 10; ++b)
        runBlock();
    CHECK(line.activeCapacity() == capacity);
    CHECK(mismatches == 0);
    line.reapRetired();

    // And a second growth, from a line that has wrapped.
    for (int b = 0; b < 400; ++b)
        runBlock(); // past the 17000-sample ring: it wraps
    line.reserve(capacity + 10);
    for (int b = 0; b < 10; ++b)
        runBlock();
    CHECK(mismatches == 0);
    line.reapRetired();
}

TEST_CASE("The dry line's delay is exact and clamped to its capacity (LOW-06)", "[plugin][audit][low06]")
{
    khensu::copilot::GrowableDelayLine line;
    line.prepare(48000.0, 16, 1, 8);
    std::vector<float> x(16, 0.0f);
    x[0] = 1.0f;
    line.process(0, x.data(), 16, 0);
    CHECK(x[0] == 1.0f); // zero delay passes the sample through
    std::vector<float> y(32, 0.0f);
    y[0] = 1.0f;
    line.reset();
    line.process(0, y.data(), 32, 100); // asks for more than the capacity
    int at = -1;
    for (int i = 0; i < 32; ++i)
        if (y[static_cast<size_t>(i)] == 1.0f) at = i;
    CHECK(at == 8);
}

// ---- LOW-04 -----------------------------------------------------------------

TEST_CASE("A/B Original does not click when the dry line's delay moves (LOW-04)", "[plugin][audit][low04]")
{
    constexpr double kRate = 48000.0;
    constexpr int kBlock = 256;
    khensu::CopilotOutputStage stage;
    stage.prepareToPlay(kRate, kBlock, 2);

    juce::AudioBuffer<float> buf(2, kBlock);
    long long n = 0;
    float prev = 0.0f, maxStep = 0.0f;
    for (int b = 0; b < 120; ++b) {
        for (int i = 0; i < kBlock; ++i)
            for (int c = 0; c < 2; ++c)
                buf.setSample(c, i, sineAt(220.0, kRate, n + i, 0.5f));
        n += kBlock;
        // What the oversampling switch (or a hosted plugin) does: the
        // latency the dry side must match moves in one step.
        const int hosted = b < 40 ? 0 : (b < 80 ? 37 : 5);
        stage.captureDry(buf, 1);
        stage.process(buf, false, false, 0.0f, /*Original*/ 1, hosted, hosted);
        for (int i = 0; i < kBlock; ++i) {
            if (b > 4) maxStep = juce::jmax(maxStep, std::abs(buf.getSample(0, i) - prev));
            prev = buf.getSample(0, i);
        }
    }
    // The sine moves at most 0.5 * 2 pi * 220 / 48000 ~ 0.0144 per sample; a
    // jump of the read pointer by 37 samples stepped by up to ~0.5.
    INFO("max sample step " << maxStep);
    CHECK(maxStep < 0.03f);
}

// ---- LOW-03 -----------------------------------------------------------------

namespace {

/// Band 4's parameters (bound through Parameters::Band) plus eq_vintage;
/// everything else unbound (the plugin defaults: off).
struct BandRig {
    std::atomic<float> on{1.0f}, freq{200.0f}, gainDb{6.0f}, q{1.0f}, type{0.0f}, kind{0.0f}, mode{0.0f};
    std::atomic<float> vintage{0.0f};
    khensu::CopilotCorrectiveDsp dsp;

    void prepare(double rate, int block)
    {
        khensu::CopilotCorrectiveDsp::Parameters p;
        auto& b = p.bands[3];
        b.on = &on;
        b.freq = &freq;
        b.gainDb = &gainDb;
        b.q = &q;
        b.type = &type;
        b.kind = &kind;
        b.mode = &mode;
        p.eqVintage = &vintage;
        dsp.bindParameters(p);
        dsp.prepareToPlay(rate, block, 2);
    }
};

} // namespace

TEST_CASE("Switching an EQ band's type, channels or design crossfades (LOW-03)", "[plugin][audit][low03]")
{
    constexpr double kRate = 48000.0;
    constexpr int kBlock = 256;
    BandRig rig;
    rig.prepare(kRate, kBlock);

    juce::AudioBuffer<float> buf(2, kBlock);
    long long n = 0;
    float prev = 0.0f, maxStep = 0.0f;
    bool finite = true;
    for (int b = 0; b < 200; ++b) {
        if (b == 20) rig.mode = 1.0f;    // stereo -> mid (state was wiped mid-signal)
        if (b == 40) rig.mode = 2.0f;    // mid -> side (the boost vanishes on a mono signal)
        if (b == 60) rig.mode = 0.0f;    // and back to stereo
        if (b == 80) rig.vintage = 1.0f; // eq_vintage: an instant re-design
        if (b == 100) rig.type = 1.0f;   // bell -> low shelf
        if (b == 120) rig.kind = 2.0f;   // shape -> high-pass
        if (b == 140) rig.kind = 0.0f;   // back to the shape
        if (b == 160) rig.vintage = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            for (int c = 0; c < 2; ++c)
                buf.setSample(c, i, sineAt(150.0, kRate, n + i, 0.25f));
        n += kBlock;
        rig.dsp.process(buf, false, kBlock);
        for (int i = 0; i < kBlock; ++i) {
            const float v = buf.getSample(0, i);
            finite = finite && std::isfinite(v);
            if (b > 4) maxStep = juce::jmax(maxStep, std::abs(v - prev));
            prev = v;
        }
    }
    CHECK(finite);
    // A +6 dB, 150 Hz sine moves at most ~0.5 * 2 pi * 150 / 48000 ~ 0.01 per
    // sample; the crossfades add a few thousandths.
    INFO("max sample step " << maxStep);
    CHECK(maxStep < 0.03f);
}

TEST_CASE("A band's new type still takes effect after the crossfade (LOW-03)", "[plugin][audit][low03]")
{
    constexpr double kRate = 48000.0;
    constexpr int kBlock = 256;
    BandRig rig;
    rig.freq = 1000.0f;
    rig.prepare(kRate, kBlock);
    rig.kind = 2.0f; // high-pass at 1 kHz: a 100 Hz sine all but vanishes
    juce::AudioBuffer<float> buf(2, kBlock);
    long long n = 0;
    double outSq = 0.0;
    int counted = 0;
    for (int b = 0; b < 60; ++b) {
        for (int i = 0; i < kBlock; ++i)
            for (int c = 0; c < 2; ++c)
                buf.setSample(c, i, sineAt(100.0, kRate, n + i, 0.25f));
        n += kBlock;
        rig.dsp.process(buf, false, kBlock);
        if (b < 30) continue;
        for (int i = 0; i < kBlock; ++i) {
            outSq += static_cast<double>(buf.getSample(0, i)) * buf.getSample(0, i);
            ++counted;
        }
    }
    const double rms = std::sqrt(outSq / juce::jmax(1, counted));
    CHECK(rms < 0.25 / std::sqrt(2.0) * 0.1); // more than 20 dB down
}

// ---- LOW-05 -----------------------------------------------------------------

TEST_CASE("Monitor solo at 8 kHz keeps its crossovers under Nyquist (LOW-05)", "[plugin][audit][low05]")
{
    using khensu::dsp::MonitorSolo;
    for (double rate : {8000.0, 11025.0, 48000.0}) {
        INFO("rate " << rate);
        MonitorSolo solo;
        solo.prepare(rate, 128); // used to assert in Debug at 8 kHz
        juce::AudioBuffer<float> buf(2, 128);
        long long n = 0;
        bool finite = true;
        for (int mode = 0; mode < MonitorSolo::kNumModes; ++mode) {
            solo.setMode(static_cast<MonitorSolo::Mode>(mode));
            for (int b = 0; b < 40; ++b) {
                for (int i = 0; i < 128; ++i) {
                    buf.setSample(0, i, sineAt(3500.0 * rate / 48000.0, rate, n + i, 0.5f));
                    buf.setSample(1, i, sineAt(90.0, rate, n + i, 0.5f));
                }
                n += 128;
                solo.process(buf, false);
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < 128; ++i)
                        finite = finite && std::isfinite(buf.getSample(c, i)) && std::abs(buf.getSample(c, i)) < 4.0f;
            }
        }
        CHECK(finite);
    }
}

// ---- MED-11 / LOW-24 --------------------------------------------------------

#if JUCE_WINDOWS
namespace {
LONG WINAPI otherFilter(EXCEPTION_POINTERS*) noexcept { return EXCEPTION_CONTINUE_SEARCH; }
} // namespace

TEST_CASE("Crash filter: a filter installed after ours is left in place (MED-11)", "[plugin][audit][med11][crash]")
{
    const auto original = ::SetUnhandledExceptionFilter(nullptr);
    ::SetUnhandledExceptionFilter(original);

    khensu::plugincrash::acquire("test");
    const auto previous = ::SetUnhandledExceptionFilter(&otherFilter); // the host chains after us
    const bool oursWasInstalled = previous != original;
    CHECK(oursWasInstalled);
    khensu::plugincrash::release();
    // Ours is not the top filter any more, so release() leaves the host's in
    // place (it may still call ours - which is why acquire() pins the module).
    const auto top = ::SetUnhandledExceptionFilter(original);
    const bool hostsFilterLeftInPlace = top == &otherFilter;
    CHECK(hostsFilterLeftInPlace);
}

TEST_CASE("Crash records load dbghelp from System32 only (LOW-24)", "[plugin][audit][low24][crash]")
{
    juce::TemporaryFile temp;
    const auto dir = temp.getFile();
    const auto dump = khensu::plugincrash::writeTestRecord(dir);
    CHECK(dump.existsAsFile());
    dir.deleteRecursively();

    HMODULE dbghelp = ::GetModuleHandleW(L"dbghelp.dll");
    REQUIRE(dbghelp != nullptr);
    wchar_t loaded[MAX_PATH * 2] = {};
    ::GetModuleFileNameW(dbghelp, loaded, MAX_PATH * 2);
    wchar_t systemDir[MAX_PATH * 2] = {};
    ::GetSystemDirectoryW(systemDir, MAX_PATH * 2);
    const auto loadedDir = juce::File(juce::String(loaded)).getParentDirectory();
    CHECK(loadedDir == juce::File(juce::String(systemDir)));
}
#endif
