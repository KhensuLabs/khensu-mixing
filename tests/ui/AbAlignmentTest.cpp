// tests/ui/AbAlignmentTest.cpp
// ALIGN-1: the A/B pair is shifted only for the same material and a real offset.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "session/AbAlignment.h"

#include <limits>

using namespace khensu;
using Catch::Matchers::WithinAbs;

TEST_CASE("ab_alignment: same material, a real offset is applied in seconds", "[ab][align]")
{
    CHECK_THAT(ab_alignment::offsetSeconds(true, 441.0, 44100.0), WithinAbs(0.01, 1e-12));
    CHECK_THAT(ab_alignment::offsetSeconds(true, -480.0, 48000.0), WithinAbs(-0.01, 1e-12));
}

TEST_CASE("ab_alignment: other material, sub-sample or bad answers leave the pair locked", "[ab][align]")
{
    CHECK(ab_alignment::offsetSeconds(false, 441.0, 44100.0) == 0.0);
    CHECK(ab_alignment::offsetSeconds(true, 0.4, 44100.0) == 0.0);
    CHECK(ab_alignment::offsetSeconds(true, 441.0, 0.0) == 0.0);
    CHECK(ab_alignment::offsetSeconds(true, std::numeric_limits<double>::quiet_NaN(), 44100.0) == 0.0);
    // Beyond the search window the answer cannot be right.
    CHECK(ab_alignment::offsetSeconds(true, 44100.0 * 3.0, 44100.0) == 0.0);
}
