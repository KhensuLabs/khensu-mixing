// The saturation curve library (khensu/dsp/SaturationCurves.h): the curves'
// antiderivatives, the native TapeSaturation stage's harmonics per curve and
// its level-compensated drive, and the live RealtimeSaturation against both
// (harmonics, level, soft clip, and ADAA aliasing no worse than the classic
// curve's was). The service's copy is pinned by local-services/tests/
// test_saturation_curves.py and the render parity fixture.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <khensu/dsp/ChainProcessor.h>
#include <khensu/dsp/RealtimeStages.h>
#include <khensu/dsp/SaturationCurves.h>

#include <algorithm>
#include <map>
#include <cmath>
#include <string>
#include <vector>

namespace kd = khensu::dsp;
namespace ks = khensu::dsp::saturation;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
constexpr int kLen = 48000;

std::vector<double> sine(double levelDb, double hz, int n = kLen)
{
    std::vector<double> x(static_cast<size_t>(n));
    const double a = std::pow(10.0, levelDb / 20.0);
    for (int i = 0; i < n; ++i) x[static_cast<size_t>(i)] = a * std::sin(2.0 * kPi * hz * i / kRate);
    return x;
}

/// Amplitude of `hz` over [from, from + len) (Hann-windowed DFT bin).
double tone(const std::vector<double>& y, int from, int len, double hz)
{
    double re = 0.0, im = 0.0, wsum = 0.0;
    for (int i = 0; i < len; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * i / len);
        const double ph = 2.0 * kPi * hz * (from + i) / kRate;
        re += w * y[static_cast<size_t>(from + i)] * std::cos(ph);
        im += w * y[static_cast<size_t>(from + i)] * std::sin(ph);
        wsum += w;
    }
    return 2.0 * std::sqrt(re * re + im * im) / wsum;
}

double db(double a) { return 20.0 * std::log10(std::max(a, 1e-30)); }

struct Harm {
    double h1Db, h2, h3; ///< H1 level, H2 / H3 relative to H1 (dB)
};

Harm harmonics(const std::vector<double>& y, double hz = 1000.0)
{
    const int from = kLen / 4, len = kLen / 2; // whole cycles, past the DC blocker's settle
    const double h1 = tone(y, from, len, hz);
    return {db(h1), db(tone(y, from, len, 2 * hz) / h1), db(tone(y, from, len, 3 * hz) / h1)};
}

std::vector<double> renderOffline(const std::map<std::string, float>& params, const std::vector<double>& x)
{
    std::string error;
    auto stage = kd::makeChainStage({"TapeSaturation", params}, kRate, 1, error);
    REQUIRE(stage != nullptr);
    std::vector<double> out;
    kd::PlanarBlock b;
    for (size_t at = 0; at < x.size(); at += 4096) {
        b.ch.assign(1, std::vector<double>(x.begin() + static_cast<std::ptrdiff_t>(at),
                                           x.begin() + static_cast<std::ptrdiff_t>(std::min(x.size(), at + 4096))));
        stage->push(b);
        out.insert(out.end(), b.ch[0].begin(), b.ch[0].end());
    }
    kd::PlanarBlock tail;
    stage->finish(tail);
    out.insert(out.end(), tail.ch[0].begin(), tail.ch[0].end());
    REQUIRE(out.size() == x.size());
    return out;
}

std::vector<double> renderLive(const kd::RealtimeSaturation::Settings& s, const std::vector<double>& x)
{
    kd::RealtimeSaturation sat;
    sat.prepare(kRate);
    std::vector<float> buf(x.size());
    for (size_t i = 0; i < x.size(); ++i) buf[i] = static_cast<float>(x[i]);
    for (size_t at = 0; at < buf.size(); at += 32) {
        float* ch[1] = {buf.data() + at};
        sat.process(ch, 1, static_cast<int>(std::min<size_t>(32, buf.size() - at)), s);
    }
    return {buf.begin(), buf.end()};
}

kd::RealtimeSaturation::Settings liveSettings(int curve, float driveDb = 6.0f, bool autoGain = true,
                                              bool softClip = false)
{
    kd::RealtimeSaturation::Settings s;
    s.driveDb = driveDb;
    s.warmth = 0.5f;
    s.curve = curve;
    s.autoGain = autoGain;
    s.softClip = softClip;
    return s;
}

} // namespace

TEST_CASE("Saturation curves: the antiderivatives differentiate to the curves", "[dsp][saturation]")
{
    for (int c = 0; c < ks::kNumCurves; ++c)
        for (double w : {0.0, 0.5, 1.0})
            for (double u = -12.0; u <= 12.0; u += 0.37) {
                const double h = 1e-5;
                const double d = (ks::shapeIntegral(c, w, u + h) - ks::shapeIntegral(c, w, u - h)) / (2 * h);
                INFO("curve " << c << " warmth " << w << " u " << u);
                CHECK_THAT(d, Catch::Matchers::WithinAbs(ks::shape(c, w, u), 1e-6));
                // slope at 0, bounded, monotonic
                CHECK(std::abs(ks::shape(c, w, u)) < 10.0);
                CHECK(ks::shape(c, w, u + 0.01) >= ks::shape(c, w, u));
            }
    for (int c = 0; c < ks::kNumCurves; ++c) {
        const double h = 1e-6;
        CHECK_THAT((ks::shape(c, 0.5, h) - ks::shape(c, 0.5, -h)) / (2 * h),
                   Catch::Matchers::WithinAbs(ks::slopeAtZero(c, 0.5), 1e-6));
    }
    for (double s = -4.0; s <= 4.0; s += 0.013) {
        const double h = 1e-5;
        const double d = (ks::softClipExcessIntegral(s + h) - ks::softClipExcessIntegral(s - h)) / (2 * h);
        CHECK_THAT(d, Catch::Matchers::WithinAbs(ks::softClipExcess(s), 1e-6));
        CHECK(std::abs(ks::softClip(s)) < 1.0);
        if (std::abs(s) <= ks::kSoftClipKnee) CHECK(ks::softClip(s) == s);
    }
}

TEST_CASE("Saturation curves: the native stage's harmonics per curve", "[dsp][saturation][render]")
{
    const auto at = [](int curve, double level) {
        return harmonics(renderOffline({{"drive_db", 6.0f}, {"curve", static_cast<float>(curve)}}, sine(level, 1000.0)));
    };
    for (double level : {-18.0, -6.0}) {
        INFO("level " << level);
        const auto pure = at(1, level);
        CHECK(pure.h2 > -40.0);
        CHECK(pure.h3 < pure.h2 - 30.0);
        const auto dom = at(2, level);
        CHECK(dom.h2 > dom.h3 + 10.0);
        const auto odd = at(4, level);
        CHECK(odd.h2 < -100.0);
        CHECK(odd.h3 > -60.0);
    }
    const auto bal = at(3, -6.0);
    CHECK(std::abs(bal.h2 - bal.h3) < 10.0);
    const auto domLo = at(2, -18.0), domHi = at(2, -6.0);
    CHECK((domHi.h2 - domHi.h3) < (domLo.h2 - domLo.h3) - 6.0);
}

TEST_CASE("Saturation curves: auto gain keeps the native small-signal gain unity", "[dsp][saturation][render]")
{
    const int curve = GENERATE(0, 1, 2, 3, 4);
    for (float drive : {0.0f, 6.0f, 12.0f, 18.0f}) {
        INFO("curve " << curve << " drive " << drive);
        const auto h = harmonics(renderOffline({{"drive_db", drive}, {"curve", static_cast<float>(curve)}},
                                               sine(-50.0, 1000.0)));
        CHECK_THAT(h.h1Db, Catch::Matchers::WithinAbs(-50.0, 0.1));
    }
    // auto_gain 0: the old level rise.
    const auto raw = harmonics(renderOffline({{"drive_db", 12.0f}, {"warmth", 0.0f}, {"auto_gain", 0.0f}},
                                             sine(-50.0, 1000.0)));
    CHECK_THAT(raw.h1Db, Catch::Matchers::WithinAbs(-38.0, 0.2));
}

TEST_CASE("Saturation curves: the live stage matches the render per curve", "[dsp][saturation][realtime]")
{
    const int curve = GENERATE(0, 1, 2, 3, 4);
    for (double level : {-18.0, -6.0}) {
        INFO("curve " << curve << " level " << level);
        const auto x = sine(level, 1000.0);
        const auto off = harmonics(renderOffline({{"drive_db", 6.0f}, {"curve", static_cast<float>(curve)}}, x));
        const auto live = harmonics(renderLive(liveSettings(curve), x));
        CHECK(std::abs(live.h1Db - off.h1Db) < 0.1);
        if (off.h2 > -70.0) CHECK(std::abs(live.h2 - off.h2) < 1.0);
        if (off.h3 > -70.0) CHECK(std::abs(live.h3 - off.h3) < 1.0);
        if (curve == 4) CHECK(live.h2 < -90.0);
        if (curve == 1) CHECK(live.h3 < live.h2 - 30.0);
    }
    // Unity small-signal gain at every drive.
    for (float drive : {0.0f, 6.0f, 12.0f, 18.0f})
        CHECK_THAT(harmonics(renderLive(liveSettings(curve, drive), sine(-50.0, 1000.0))).h1Db,
                   Catch::Matchers::WithinAbs(-50.0, 0.1));
}

TEST_CASE("Saturation curves: soft clip holds the live and native output under full scale",
          "[dsp][saturation][realtime]")
{
    const auto x = sine(0.0, 200.0);
    const auto live = renderLive(liveSettings(1, 0.0f, true, true), x);
    const auto off = renderOffline({{"drive_db", 0.0f}, {"curve", 1.0f}, {"soft_clip", 1.0f}}, x);
    const auto livePlain = renderLive(liveSettings(1, 0.0f, true, false), x);
    double peakLive = 0.0, peakOff = 0.0, peakPlain = 0.0;
    for (int i = kLen / 4; i < kLen; ++i) {
        peakLive = std::max(peakLive, std::abs(live[static_cast<size_t>(i)]));
        peakOff = std::max(peakOff, std::abs(off[static_cast<size_t>(i)]));
        peakPlain = std::max(peakPlain, std::abs(livePlain[static_cast<size_t>(i)]));
    }
    CHECK(peakPlain > 1.05);  // the pure-2nd curve alone runs past full scale here
    CHECK(peakLive < 1.08);   // (the DC blocker re-centres the clipped wave a little)
    CHECK(peakOff < 1.08);
    // Quiet signals pass the clip untouched.
    const auto q = sine(-24.0, 1000.0);
    const auto a = renderLive(liveSettings(2, 6.0f, true, true), q);
    const auto b = renderLive(liveSettings(2, 6.0f, true, false), q);
    for (size_t i = 0; i < a.size(); ++i) REQUIRE(a[i] == b[i]);
    // The clipped harmonics agree between live and render.
    const auto hl = harmonics(live, 200.0), ho = harmonics(off, 200.0);
    CHECK(std::abs(hl.h2 - ho.h2) < 1.0);
    CHECK(std::abs(hl.h3 - ho.h3) < 1.5);
}

namespace {

/// The live stage before the curve library (classic curve, no auto gain).
std::vector<double> oldLiveClassic(const std::vector<double>& x, double driveDb, double warmth)
{
    const auto lc = [](double u) {
        const double a = std::abs(u);
        return a + std::log1p(std::exp(-2.0 * a)) - 0.69314718055994530942;
    };
    const double b = 0.25, d = std::pow(10.0, driveDb / 20.0);
    const auto f = [&](double u) { return (1 - warmth) * std::tanh(u) + warmth * (std::tanh(u + b) - std::tanh(b)); };
    const auto F = [&](double u) { return (1 - warmth) * lc(u) + warmth * (lc(u + b) - std::tanh(b) * u); };
    const double pole = std::exp(-2.0 * kPi * 5.0 / kRate);
    std::vector<double> y(x.size());
    double u1 = 0, in1 = 0, out1 = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        const double u = d * static_cast<double>(static_cast<float>(x[i]));
        const double du = u - u1;
        const double s = std::abs(du) > 1e-6 ? (F(u) - F(u1)) / du : f(0.5 * (u + u1));
        u1 = u;
        const double dc = s - in1 + pole * out1;
        in1 = s;
        out1 = dc;
        y[i] = static_cast<double>(static_cast<float>(dc));
    }
    return y;
}

/// Energy away from the harmonics of `hz` relative to the fundamental (dB):
/// with no oversampling that is aliasing.
double aliasDb(const std::vector<double>& y, double hz)
{
    const int from = kLen / 4, len = kLen / 2; // 2 Hz bins
    const double h1 = tone(y, from, len, hz);
    double alias = 0.0;
    for (double f = 100.0; f < kRate / 2 - 100.0; f += 50.0) {
        const double k = f / hz;
        if (std::abs(k - std::round(k)) * hz < 120.0) continue; // a harmonic's bins
        const double a = tone(y, from, len, f);
        alias += a * a;
    }
    return db(std::sqrt(alias) / h1);
}

/// The same curve evaluated sample by sample, no anti-aliasing (the
/// reference ADAA has to beat).
std::vector<double> naiveLive(const std::vector<double>& x, int curve, double driveDb, bool softClip)
{
    const double d = std::pow(10.0, driveDb / 20.0), warmth = 0.5;
    const double makeup = ks::makeupGain(curve, warmth, d, true);
    const double pole = std::exp(-2.0 * kPi * 5.0 / kRate);
    std::vector<double> y(x.size());
    double in1 = 0, out1 = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        double s = makeup * ks::shape(curve, warmth, d * x[i]);
        if (softClip) s = ks::softClip(s);
        const double dc = s - in1 + pole * out1;
        in1 = s;
        out1 = dc;
        y[i] = dc;
    }
    return y;
}

} // namespace

TEST_CASE("Saturation curves: live ADAA aliasing is no worse than before", "[dsp][saturation][realtime]")
{
    const auto x = sine(-6.0, 7100.0);
    // The classic curve without auto gain is the old stage, sample for sample.
    const auto old = oldLiveClassic(x, 12.0, 0.5);
    const auto now = renderLive(liveSettings(0, 12.0f, false), x);
    for (size_t i = 0; i < x.size(); ++i) REQUIRE_THAT(now[i], Catch::Matchers::WithinAbs(old[i], 1e-6));
    // Every curve (and the soft clip on top) aliases less than the same curve
    // without ADAA, by at least the margin the classic curve always had.
    const double oldMargin = aliasDb(naiveLive(x, 0, 12.0, false), 7100.0) - aliasDb(old, 7100.0);
    INFO("classic: ADAA " << oldMargin << " dB under the plain curve");
    CHECK(oldMargin > 3.0);
    for (int curve = 1; curve < ks::kNumCurves; ++curve) {
        const double a = aliasDb(renderLive(liveSettings(curve, 12.0f), x), 7100.0);
        const double naive = aliasDb(naiveLive(x, curve, 12.0, false), 7100.0);
        INFO("curve " << curve << ": ADAA " << a << " dB, plain " << naive << " dB");
        CHECK(naive - a >= std::min(oldMargin, 6.0) - 1.0);
    }
    const auto hot = sine(0.0, 7100.0);
    const double clipped = aliasDb(renderLive(liveSettings(1, 12.0f, true, true), hot), 7100.0);
    const double clippedNaive = aliasDb(naiveLive(hot, 1, 12.0, true), 7100.0);
    INFO("soft clip: ADAA " << clipped << " dB, plain " << clippedNaive << " dB");
    CHECK(clippedNaive - clipped >= std::min(oldMargin, 6.0) - 1.0);
}
