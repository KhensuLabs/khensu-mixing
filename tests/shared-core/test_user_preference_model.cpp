#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <khensu/targets/UserPreferenceModel.h>
#include <khensu/feedback/FeedbackManager.h>
#include <khensu/targets/GenreEntry.h>

using namespace khensu;

TEST_CASE("UserPreferenceModel load save adapt and learn", "[preference]")
{
    FeedbackManager fm(":memory:");
    UserPreferenceModel model;

    // Default offsets are 0.0f
    REQUIRE(model.getLufsOffset() == 0.0f);
    REQUIRE(model.getLraOffset() == 0.0f);
    REQUIRE(model.getStereoWidthOffset() == 0.0f);
    REQUIRE(model.getLowEndWeightOffset() == 0.0f);

    // Adapt should not modify targets when offsets are 0
    GenreEntry genre;
    genre.lufs_target = -14.0f;
    genre.lufs_range_min = -16.0f;
    genre.lufs_range_max = -11.0f;
    genre.lra_range_min = 5.0f;
    genre.lra_range_max = 10.0f;
    genre.stereo_width_min = 0.4f;
    genre.stereo_width_max = 0.8f;
    genre.low_end_weight = 0.5f;

    model.adapt(genre);
    REQUIRE(genre.lufs_target == -14.0f);
    REQUIRE(genre.lra_range_min == 5.0f);
    REQUIRE(genre.stereo_width_min == 0.4f);
    REQUIRE(genre.low_end_weight == 0.5f);

    // Test learning from action
    // rejected lufs_too_loud -> user wants it louder -> positive LUFS offset
    bool changed = model.learnFromAction("lufs_too_loud_123", false);
    REQUIRE(changed);
    REQUIRE(model.getLufsOffset() > 0.0f);

    // Save and load from database
    model.saveToDatabase(fm);

    UserPreferenceModel loadedModel;
    loadedModel.loadFromDatabase(fm);
    REQUIRE(loadedModel.getLufsOffset() == model.getLufsOffset());

    // Adapt with the positive offset
    GenreEntry genre2;
    genre2.lufs_target = -14.0f;
    loadedModel.adapt(genre2);
    REQUIRE(genre2.lufs_target > -14.0f); // target should be pushed louder (closer to 0)
}

TEST_CASE("UserPreferenceModel: the loudness rule is symmetric (AUD-FALSE-001)", "[prefs]")
{
    UserPreferenceModel model;
    // Dismissing "too loud" and then keeping the quieter version cancel.
    REQUIRE(model.learnFromAction("lufs_too_loud_a", false));
    CHECK(model.getLufsOffset() == Catch::Approx(0.2f));
    REQUIRE(model.learnFromAction("lufs_too_loud_a", true));
    CHECK(model.getLufsOffset() == Catch::Approx(0.0f).margin(1e-6));
    // And the quiet side moves by the same step.
    REQUIRE(model.learnFromAction("lufs_too_quiet_b", false));
    CHECK(model.getLufsOffset() == Catch::Approx(-0.2f));
    REQUIRE(model.learnFromAction("lufs_too_quiet_b", true));
    CHECK(model.getLufsOffset() == Catch::Approx(0.0f).margin(1e-6));
}

TEST_CASE("UserPreferenceModel::adapt records the genre's own window and the learned shift", "[prefs]")
{
    UserPreferenceModel model;
    model.setLufsOffset(1.5f);
    GenreEntry genre;
    genre.lufs_range_min = -16.0f;
    genre.lufs_range_max = -11.0f;
    model.adapt(genre);
    CHECK(genre.lufs_range_min == Catch::Approx(-14.5f));
    CHECK(genre.genre_lufs_range_min == Catch::Approx(-16.0f));
    CHECK(genre.genre_lufs_range_max == Catch::Approx(-11.0f));
    CHECK(genre.learned_lufs_offset == Catch::Approx(1.5f));
}
