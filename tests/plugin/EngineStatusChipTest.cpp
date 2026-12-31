// tests/plugin/EngineStatusChipTest.cpp
// AUD-UX-006: the editor's one line about the desktop app.
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/EngineStatusChip.h"

using khensu::engine_status::chipFor;
using khensu::ipc::ServiceHealthStatus;

TEST_CASE("The status chip says what works without the desktop app and opens it only when it can", "[plugin][status]")
{
    const auto connected = chipFor(ServiceHealthStatus::Connected, true);
    CHECK(connected.text == "Connected to Khensu Mixing");
    CHECK_FALSE(connected.opensApp);
    CHECK_FALSE(connected.warn);

    const auto alone = chipFor(ServiceHealthStatus::NeverConnected, true);
    CHECK(alone.text.startsWith("Standalone"));
    CHECK(alone.opensApp);
    CHECK_FALSE(alone.warn); // a normal way to use the plug-in, not a fault
    CHECK(alone.tooltip.contains("work without it"));
    CHECK(alone.tooltip.contains("Click to open"));

    const auto lost = chipFor(ServiceHealthStatus::Lost, true);
    CHECK(lost.text.startsWith("Disconnected"));
    CHECK(lost.opensApp);
    CHECK(lost.warn);

    // Nothing to open: no click is promised.
    for (const auto status : {ServiceHealthStatus::NeverConnected, ServiceHealthStatus::Lost}) {
        const auto chip = chipFor(status, false);
        CHECK_FALSE(chip.opensApp);
        CHECK_FALSE(chip.text.contains("open"));
        CHECK_FALSE(chip.tooltip.contains("Click"));
    }
}
