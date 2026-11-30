// tests/ui/PitchNoteGridUnrenderedTest.cpp
// Detect Notes asks before it discards corrections not yet rendered: the
// pitch grid model knows which corrections the last render applied.
#include <catch2/catch_test_macros.hpp>
#include "ui/VocalWorkspace/PitchNoteGridModel.h"

using namespace khensu;

namespace {
juce::var pitchResponse()
{
    return juce::JSON::parse(juce::String(R"({"duration_sec": 3.0, "hop_sec": 0.5,
        "f0_midi": [57.3, 57.2, null, 64.6, 64.5, null],
        "notes": [
          {"id": 0, "start_sec": 0.0, "end_sec": 1.0, "midi": 57.25, "target_midi": 57},
          {"id": 1, "start_sec": 1.5, "end_sec": 2.5, "midi": 64.6, "target_midi": 65}
        ]})"));
}
} // namespace

TEST_CASE("Pitch grid tracks corrections not yet rendered", "[vocal-edit][pitch]")
{
    PitchNoteGridModel m;
    REQUIRE(m.loadFromResponse(pitchResponse()));
    CHECK_FALSE(m.hasUnrenderedEdits()); // a fresh detection has nothing to lose

    REQUIRE(m.nudgeNote(0, 1));
    CHECK(m.hasUnrenderedEdits());

    // The render applied what was there when it started.
    m.markRendered(m.corrections());
    CHECK_FALSE(m.hasUnrenderedEdits());

    // An edit made after (or while) rendering is unrendered again.
    REQUIRE(m.nudgeNote(1, -1));
    CHECK(m.hasUnrenderedEdits());

    // Moving everything back to the detected pitch leaves nothing to lose.
    REQUIRE(m.resetNote(0));
    REQUIRE(m.resetNote(1));
    CHECK_FALSE(m.hasUnrenderedEdits());

    // A new detection forgets what was rendered.
    REQUIRE(m.nudgeNote(0, 1));
    m.markRendered(m.corrections());
    REQUIRE(m.loadFromResponse(pitchResponse()));
    CHECK_FALSE(m.hasUnrenderedEdits());
    REQUIRE(m.nudgeNote(0, 1));
    CHECK(m.hasUnrenderedEdits());
}
