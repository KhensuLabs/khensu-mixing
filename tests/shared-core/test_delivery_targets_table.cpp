// DT-1: the delivery / platform table is generated from
// resources/targets/delivery_targets.json (scripts/gen_delivery_targets.py).
// These pin a few published rows so a JSON edit that breaks them fails here
// as well as in the service's tests.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <khensu/targets/DeliveryTargetsTable.h>
#include <khensu/targets/PlatformTargets.h>

#include <cstring>
#include <string>

using namespace khensu;

namespace {

const delivery::DeliveryTargetRow* findRow(const char* id)
{
    for (const auto& row : delivery::kDeliveryTargets)
        if (std::strcmp(row.id, id) == 0) return &row;
    return nullptr;
}

} // namespace

TEST_CASE("DT-1: generated delivery table carries the published rows", "[delivery][targets]")
{
    REQUIRE(delivery::kDeliveryTargetCount >= 13);

    const auto* r128 = findRow("ebu_r128");
    REQUIRE(r128 != nullptr);
    CHECK(r128->lufsIntegrated == Catch::Approx(-23.0f));
    REQUIRE(r128->integratedToleranceLu.has_value());
    CHECK(*r128->integratedToleranceLu == Catch::Approx(0.5f));
    CHECK(r128->truePeakDbtp == Catch::Approx(-1.0f));
    REQUIRE(r128->shortTermMaxLufs.has_value());
    CHECK(*r128->shortTermMaxLufs == Catch::Approx(-18.0f));
    CHECK_FALSE(r128->hasPlayback);

    const auto* a85 = findRow("atsc_a85");
    REQUIRE(a85 != nullptr);
    CHECK(a85->lufsIntegrated == Catch::Approx(-24.0f));
    CHECK(a85->truePeakDbtp == Catch::Approx(-2.0f));

    const auto* mono = findRow("podcast_mono");
    REQUIRE(mono != nullptr);
    CHECK(std::string(mono->measurement) == "mono");
    CHECK(mono->lufsIntegrated == Catch::Approx(-19.0f));

    const auto* amazon = findRow("amazon_music");
    REQUIRE(amazon != nullptr);
    CHECK(amazon->truePeakDbtp == Catch::Approx(-2.0f));
    CHECK(amazon->hasPlayback);
    CHECK(amazon->peakCapped);

    // Advisory values only where the JSON names a source.
    const auto* club = findRow("club");
    REQUIRE(club != nullptr);
    REQUIRE(club->plrMinDb.has_value());
    CHECK(*club->plrMinDb == Catch::Approx(5.0f));
    const auto* spotify = findRow("spotify");
    REQUIRE(spotify != nullptr);
    CHECK_FALSE(spotify->plrMinDb.has_value());
    CHECK_FALSE(spotify->lowEndCorrelationFloor.has_value());

    CHECK(delivery::kHysteresisSeconds == Catch::Approx(30.0f));
}

TEST_CASE("DT-1: platform preview list is the table's playback rows, in order", "[delivery][targets]")
{
    const auto& platforms = getPlatformLoudnessTargets();
    std::size_t playbackRows = 0;
    for (const auto& row : delivery::kDeliveryTargets)
        if (row.hasPlayback) ++playbackRows;
    REQUIRE(platforms.size() == playbackRows);
    REQUIRE_FALSE(platforms.empty());
    CHECK(platforms.front().name == "Spotify"); // GainStagingPanel previews platforms[0]
    CHECK(platforms.front().lufs == Catch::Approx(-14.0f));
    CHECK(platforms.front().turnsUp);

    bool sawYouTube = false;
    for (const auto& p : platforms)
        if (p.name == "YouTube") {
            sawYouTube = true;
            CHECK_FALSE(p.turnsUp);
        }
    CHECK(sawYouTube);
}
