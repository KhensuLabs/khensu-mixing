// tests/ui/ReverbTailTempoTest.cpp
// The reverb tail in musical time: RT60 in beats / bars at the song's tempo,
// so "1.2 s" reads as "about 2.4 beats at 120 BPM".
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include "ui/shared/AnalysisFeatureText.h"

namespace ft = khensu::feature_text;
using Catch::Approx;

TEST_CASE("RT60 converts to beats at the tempo", "[feature-text][reverb]")
{
    CHECK(*ft::rt60Beats(1.0, 120.0) == Approx(2.0));
    CHECK(*ft::rt60Beats(0.5, 90.0) == Approx(0.75));
    CHECK_FALSE(ft::rt60Beats(std::nullopt, 120.0).has_value());
    CHECK_FALSE(ft::rt60Beats(1.0, 0.0).has_value());
    CHECK_FALSE(ft::rt60Beats(1.0, -10.0).has_value());
    CHECK_FALSE(ft::rt60Beats(0.0, 120.0).has_value());
}

TEST_CASE("RT60 in musical time: beats under a bar, bars from a bar up", "[feature-text][reverb]")
{
    CHECK(ft::rt60MusicalText(0.6, 120.0) == "about 1.2 beats at 120 BPM");
    CHECK(ft::rt60MusicalText(0.5, 120.0) == "about 1.0 beat at 120 BPM");
    CHECK(ft::rt60MusicalText(2.0, 120.0) == "about 1.0 bar at 120 BPM");
    CHECK(ft::rt60MusicalText(3.0, 120.0) == "about 1.5 bars at 120 BPM");
    // 3/4: a bar is three beats.
    CHECK(ft::rt60MusicalText(1.5, 120.0, 3) == "about 1.0 bar at 120 BPM");
    CHECK(ft::rt60MusicalText(1.0, 0.0).isEmpty());
    CHECK(ft::rt60MusicalText(std::nullopt, 120.0).isEmpty());
}

TEST_CASE("Space character adds the tail's musical length when the tempo is known", "[feature-text][reverb]")
{
    CHECK(ft::spaceCharacter(1.0) == "hall / plate"); // no tempo: unchanged
    CHECK(ft::spaceCharacter(1.0, 120.0) == "hall / plate - about 2.0 beats at 120 BPM");
    CHECK(ft::spaceCharacter(2.0, 120.0) == "long hall / ambient - about 1.0 bar at 120 BPM");
    CHECK(ft::spaceCharacter(std::nullopt, 120.0).isEmpty());
}
