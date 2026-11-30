// tests/ui/BandSoloChainTest.cpp
// A band solo must play the band it names: every stage of its chain has to
// keep the cutoff it was given after the native chain clamps its parameters
// (a LowpassFilter at 60 Hz would silently become 500 Hz).
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "ui/shared/BandSoloChain.h"
#include <khensu/dsp/ChainProcessor.h>

namespace {
struct Zone {
    float lo, hi;
};
constexpr Zone kZones[] = {{20.0f, 60.0f},     {60.0f, 200.0f},    {200.0f, 500.0f},
                           {500.0f, 2000.0f},  {2000.0f, 6000.0f}, {6000.0f, 20000.0f}};
} // namespace

TEST_CASE("Band solo: every stage keeps its cutoff after the native clamp", "[bandsolo]")
{
    for (const auto& z : kZones) {
        const auto chain = khensu::band_solo::chainFor(z.lo, z.hi);
        REQUIRE(!chain.empty());
        for (const auto& e : chain) {
            khensu::dsp::ChainStageSpec spec;
            spec.effect = e.effect.toStdString();
            for (const auto& [k, v] : e.parameters)
                spec.parameters[k.toStdString()] = v;
            std::string error;
            const auto resolved = khensu::dsp::resolveChainStageParams(spec, 48000.0, error);
            INFO(spec.effect << " for " << z.lo << "-" << z.hi << " Hz: " << error);
            REQUIRE(resolved.has_value());
            CHECK_THAT(resolved->at("cutoff_frequency_hz"),
                       Catch::Matchers::WithinAbs(e.parameters.at("cutoff_frequency_hz"), 0.01));
        }
    }
}

TEST_CASE("Band solo: the spectrum's ends stay open", "[bandsolo]")
{
    const auto sub = khensu::band_solo::chainFor(20.0f, 60.0f);
    for (const auto& e : sub) CHECK(e.effect != "HighpassFilter"); // nothing below 20 Hz to cut
    const auto air = khensu::band_solo::chainFor(6000.0f, 20000.0f);
    for (const auto& e : air) CHECK(e.effect != "LowpassFilter");
    CHECK(khensu::band_solo::chainFor(20.0f, 20000.0f).empty());
}
