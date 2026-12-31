// tests/shared-core/test_matched_eq.cpp
// MH-1: the matched EQ design (IirDesign.h eqBand) keeps the analogue bell /
// shelf shape up to Nyquist where the RBJ cookbook biquad squashes it.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <khensu/dsp/IirDesign.h>

#include <cmath>
#include <complex>
#include <vector>

using namespace khensu::dsp;
using Catch::Matchers::WithinAbs;

namespace {

/// |H(jw)| in dB of the cookbook's analogue prototype, written from the
/// cookbook (not from IirDesign).
double analogDb(EqShape shape, double f0, double q, double gainDb, double hz)
{
    const double A = std::pow(10.0, gainDb / 40.0), sa = std::sqrt(A);
    const std::complex<double> s(0.0, hz / f0);
    std::complex<double> n, d;
    if (shape == EqShape::Peak) {
        n = s * s + s * (A / q) + 1.0;
        d = s * s + s / (A * q) + 1.0;
    } else if (shape == EqShape::LowShelf) {
        n = A * (s * s + (sa / q) * s + A);
        d = A * s * s + (sa / q) * s + 1.0;
    } else {
        n = A * (A * s * s + (sa / q) * s + 1.0);
        d = s * s + (sa / q) * s + A;
    }
    return 20.0 * std::log10(std::abs(n / d));
}

double digitalDb(const BiquadCoefficients& c, double hz, double fs)
{
    return 20.0 * std::log10(magnitudeAt(c, hz, fs));
}

bool stable(const BiquadCoefficients& c)
{
    // Both roots of z^2 + a1 z + a2 inside the unit circle (Jury).
    return std::abs(c.a2) < 1.0 && std::abs(c.a1) < 1.0 + c.a2;
}

} // namespace

TEST_CASE("MH-1: a +12 dB bell at 15 kHz keeps its top end at 44.1 kHz", "[dsp][eq][mh1]")
{
    const double fs = 44100.0;
    const auto matched = eqBand(EqShape::Peak, EqDesign::Matched, fs, 15000.0, 1.41, 12.0);
    const auto vintage = eqBand(EqShape::Peak, EqDesign::Vintage, fs, 15000.0, 1.41, 12.0);
    for (double hz : {14000.0, 16000.0, 18000.0, 20000.0}) {
        const double target = analogDb(EqShape::Peak, 15000.0, 1.41, 12.0, hz);
        CHECK(std::abs(digitalDb(matched, hz, fs) - target) < 1.0);
    }
    // The cookbook's cramping the teardown measured: 18 kHz far below the analogue.
    CHECK(digitalDb(vintage, 18000.0, fs) < analogDb(EqShape::Peak, 15000.0, 1.41, 12.0, 18000.0) - 5.0);
    // The peak itself is exact.
    CHECK_THAT(digitalDb(matched, 15000.0, fs), WithinAbs(12.0, 1.0e-6));
}

TEST_CASE("MH-1: the matched design meets the analogue at DC, the corner and Nyquist", "[dsp][eq][mh1]")
{
    for (double fs : {44100.0, 48000.0, 96000.0})
        for (auto shape : {EqShape::Peak, EqShape::LowShelf, EqShape::HighShelf})
            for (double f0 : {60.0, 1000.0, 8000.0, 16000.0})
                for (double g : {-12.0, -3.0, 3.0, 12.0}) {
                    const auto c = eqBand(shape, EqDesign::Matched, fs, f0, 0.7071, g);
                    CHECK_THAT(digitalDb(c, 0.0, fs), WithinAbs(analogDb(shape, f0, 0.7071, g, 1.0e-9), 1.0e-6));
                    CHECK_THAT(digitalDb(c, f0, fs), WithinAbs(analogDb(shape, f0, 0.7071, g, f0), 1.0e-6));
                    CHECK_THAT(digitalDb(c, fs * 0.5, fs), WithinAbs(analogDb(shape, f0, 0.7071, g, fs * 0.5), 1.0e-6));
                }
}

TEST_CASE("MH-1: every matched band is stable and within 4 dB of the analogue", "[dsp][eq][mh1]")
{
    double worstMatched = 0.0, worstVintage = 0.0;
    for (double fs : {44100.0, 48000.0, 96000.0})
        for (auto shape : {EqShape::Peak, EqShape::LowShelf, EqShape::HighShelf})
            for (double f0 = 20.0; f0 <= fs * 0.45; f0 *= 1.25)
                for (double q : {0.1, 0.3, 0.7071, 1.0, 2.0, 5.0, 18.0}) {
                    if (shape != EqShape::Peak && q > 2.0) continue;
                    for (double g : {-24.0, -12.0, -1.0, 1.0, 12.0, 24.0}) {
                        const auto m = eqBand(shape, EqDesign::Matched, fs, f0, q, g);
                        const auto v = eqBand(shape, EqDesign::Vintage, fs, f0, q, g);
                        REQUIRE(stable(m));
                        for (double hz = 20.0; hz < std::min(20000.0, fs * 0.4995); hz *= 1.05) {
                            const double a = analogDb(shape, f0, q, g, hz);
                            worstMatched = std::max(worstMatched, std::abs(digitalDb(m, hz, fs) - a));
                            worstVintage = std::max(worstVintage, std::abs(digitalDb(v, hz, fs) - a));
                        }
                    }
                }
    CHECK(worstMatched < 4.0);
    CHECK(worstVintage > 2.0 * worstMatched);
}

TEST_CASE("MH-1: gain 0 is the exact identity in both designs; cuts mirror boosts", "[dsp][eq][mh1]")
{
    for (auto design : {EqDesign::Matched, EqDesign::Vintage}) {
        const auto c = eqBand(EqShape::Peak, design, 48000.0, 12000.0, 2.0, 0.0);
        CHECK(c.b0 == 1.0);
        CHECK(c.b1 == 0.0);
        CHECK(c.b2 == 0.0);
        CHECK(c.a1 == 0.0);
        CHECK(c.a2 == 0.0);
    }
    for (auto shape : {EqShape::Peak, EqShape::LowShelf, EqShape::HighShelf}) {
        const auto boost = eqBand(shape, EqDesign::Matched, 44100.0, 12000.0, 0.7071, 9.0);
        const auto cut = eqBand(shape, EqDesign::Matched, 44100.0, 12000.0, 0.7071, -9.0);
        for (double hz : {100.0, 5000.0, 12000.0, 19000.0})
            CHECK_THAT(digitalDb(boost, hz, 44100.0) + digitalDb(cut, hz, 44100.0), WithinAbs(0.0, 1.0e-9));
    }
}

TEST_CASE("MH-1: the vintage design is the cookbook biquad the renderer always ran", "[dsp][eq][mh1]")
{
    const auto a = eqBand(EqShape::HighShelf, EqDesign::Vintage, 44100.0, 9000.0, 0.7071, 4.0);
    const auto b = highShelf(44100.0, 9000.0, 0.7071, 4.0);
    CHECK(a.b0 == b.b0);
    CHECK(a.b1 == b.b1);
    CHECK(a.b2 == b.b2);
    CHECK(a.a1 == b.a1);
    CHECK(a.a2 == b.a2);
}

TEST_CASE("Audit M-1: vintage EQ stays stable above Nyquist and for non-positive Q", "[dsp][eq][mh1]")
{
    for (double fs : {16000.0, 22050.0, 32000.0, 44100.0}) {
        for (auto shape : {EqShape::Peak, EqShape::LowShelf, EqShape::HighShelf}) {
            for (double f0 : {10000.0, 15000.0, 20000.0, 40000.0}) {
                for (double q : {0.0, -1.0, 1.0e-5, 0.7071, 2.0}) {
                    for (double g : {-24.0, 6.0, 24.0}) {
                        const auto c = eqBand(shape, EqDesign::Vintage, fs, f0, q, g);
                        REQUIRE(std::isfinite(c.b0));
                        REQUIRE(std::isfinite(c.b1));
                        REQUIRE(std::isfinite(c.b2));
                        REQUIRE(std::isfinite(c.a1));
                        REQUIRE(std::isfinite(c.a2));
                        REQUIRE(stable(c));
                    }
                }
            }
        }
    }
    const auto badSr = peakFilter(0.0, 1000.0, 1.0, 6.0);
    CHECK(badSr.b0 == 1.0);
    CHECK(badSr.a1 == 0.0);
    CHECK(badSr.a2 == 0.0);
}
