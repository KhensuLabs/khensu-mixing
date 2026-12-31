// tests/ui/AutopilotPanelTest.cpp
// The autopilot level chosen in Settings, and what each level does from the
// Copilot's Autopilot view: suggest, hand over to the verified auto-mix, or
// plan / confirm a change to the FL Studio mixer.
#include <catch2/catch_test_macros.hpp>
#include <JuceHeader.h>
#include "ui/Copilot/AutopilotPanel.h"
#include "settings/OnlineSettings.h"
#include "support/FakeAppController.h"
#include "support/FakeApplyChainServer.h"

using namespace khensu;
using khensu::test::FakeAppController;
using khensu::test::FakeApplyChainServer;

namespace {
constexpr const char* kRun = "POST /daw/autopilot/run";

bool pumpUntil(const std::function<bool()>& done, int timeoutMs = 10000)
{
    const auto deadline = juce::Time::currentTimeMillis() + timeoutMs;
    while (!done()) {
        if (juce::Time::currentTimeMillis() > deadline) return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    }
    return true;
}

/// A session whose current version is a render, not the file it opened with.
struct Controller final : FakeAppController {
    using FakeAppController::FakeAppController;
    juce::String renderInputPath() const override { return "C:/mix_fixed.wav"; }
};

struct Fixture {
    explicit Fixture(int level)
    {
        REQUIRE(dir.createDirectory());
        saveLevel(level);
        Session s;
        s.id = "sess1";
        AudioFileRef f;
        f.path = "C:/mix.wav";
        s.files.push_back(f);
        controller.session = s;
        panel = std::make_unique<AutopilotPanel>(controller, [this] { ++autoMixRuns; },
                                                 server.baseUrl().toStdString(), dir);
        panel->setBounds(0, 0, 700, 500);
    }
    ~Fixture()
    {
        panel.reset();
        dir.deleteRecursively();
    }
    void saveLevel(int level)
    {
        OnlineSettings settings = OnlineSettings::load(dir);
        settings.autopilotLevel = level;
        REQUIRE(settings.save(dir));
    }
    juce::var sent() const { return juce::JSON::parse(server.lastBody(kRun)); }

    juce::ScopedJuceInitialiser_GUI juceInit;
    juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("khensu_autopilot_" + juce::Uuid().toString());
    FakeApplyChainServer server;
    Controller controller{server.baseUrl()};
    int autoMixRuns = 0;
    std::unique_ptr<AutopilotPanel> panel;
};

const char* const kPlan = R"J({"ok": true, "result": {
    "autopilot_level": 4, "autopilot_level_name": "Full DAW clean-up", "confirmation_required": true,
    "plan_id": "p1", "applied_steps": [], "dropped_steps": [], "stopped_reason": "", "job_id": "",
    "plan": {"dry_run": true,
        "track_updates": [{"track": 1, "current_name": "KICK_01", "group": "Drums", "set_name": "Kick"}],
        "routing_suggestions": [{"bus": "Drum Bus", "bus_track": 8, "source_tracks": [1, 2], "action": "x"}],
        "gain_staging": {"trim_db": -5.5, "tracks": [1, 2], "measured_peak_dbfs": -0.5, "target_peak_dbfs": -6.0},
        "notes": ["Lead has its own routing, so it stays off the Vocal Bus."],
        "writes": [{"kind": "mixer_set", "track": 1, "name": "Kick", "colour": 14239050},
                   {"kind": "mixer_route", "src": 1, "dst": 8, "on": true},
                   {"kind": "mixer_route", "src": 1, "dst": 0, "on": false},
                   {"kind": "mixer_set", "track": 1, "volume_db": -5.5},
                   {"kind": "plugin_set", "track": 2, "slot": 0, "param": "Threshold", "display": "-12 dB"}]}}})J";
} // namespace

TEST_CASE("The Autopilot view runs at the level saved in Settings", "[autopilot]")
{
    Fixture f(1);
    CHECK(f.panel->level() == 1);
    f.saveLevel(3);
    f.panel->refreshLevel(); // what showing the view does
    CHECK(f.panel->level() == 3);
}

TEST_CASE("Autopilot level 1 lists what it would fix and changes nothing", "[autopilot]")
{
    Fixture f(1);
    f.server.setResponse(kRun, {200, R"J({"ok": true, "result": {"autopilot_level": 1, "confirmation_required": false,
        "plan_id": "", "applied_steps": [], "dropped_steps": [], "stopped_reason": "",
        "plan": {"proposed_steps": [{"id": "agent:mud_rel_db", "title": "Low-mid build-up (mud)",
                 "reason": "Low mids are 13.0 dB.", "suggested_parameters": {"eq_gain_db": -2.0}}]}}})J"});
    f.panel->run();
    REQUIRE(pumpUntil([&] { return f.panel->logText().isNotEmpty(); }));
    CHECK(f.panel->logText().contains("1. Low-mid build-up (mud)"));
    CHECK(f.panel->logText().contains("Low mids are 13.0 dB."));
    CHECK_FALSE(f.panel->canApply());
    CHECK(static_cast<int>(f.sent()["level"]) == 1);
    CHECK(f.sent()["file_path"].toString() == "C:/mix_fixed.wav");
    CHECK(f.sent()["session_id"].toString() == "sess1");
}

TEST_CASE("Autopilot level 2 runs the verified auto-mix", "[autopilot]")
{
    Fixture f(2);
    f.panel->run();
    CHECK(f.autoMixRuns == 1);
    CHECK(f.server.requestCount(kRun) == 0);
}

TEST_CASE("Autopilot level 4 shows the plan, and applies that plan only when confirmed", "[autopilot]")
{
    Fixture f(4);
    f.server.setResponse(kRun, {200, kPlan});
    f.panel->run();
    REQUIRE(pumpUntil([&] { return f.panel->canApply(); }));
    CHECK_FALSE(static_cast<bool>(f.sent()["confirmed"]));
    const auto plan = f.panel->logText();
    CHECK(plan.contains("Track 1 (KICK_01): name Kick, color #D9454A"));
    CHECK(plan.contains("Track 1 (KICK_01): send to track 8"));
    CHECK(plan.contains("Track 1 (KICK_01): stop sending to the Master"));
    CHECK(plan.contains("Track 1 (KICK_01): volume -5.5 dB"));
    CHECK(plan.contains("Track 2, slot 1: Threshold to -12 dB"));
    CHECK(plan.contains("-5.5 dB on 2 track(s)"));
    CHECK(plan.contains("Lead has its own routing"));

    f.server.setResponse(kRun, {200, R"J({"ok": true, "result": {"autopilot_level": 4, "confirmation_required": false,
        "plan_id": "", "plan": {"dry_run": false},
        "applied_steps": [{"op": {"kind": "mixer_set", "track": 1, "name": "Kick"}, "result": {}}],
        "dropped_steps": [{"op": {"kind": "mixer_route", "src": 1, "dst": 8, "on": true}, "reason": "FL refused"}],
        "stopped_reason": "FL refused"}})J"});
    f.panel->apply();
    REQUIRE(pumpUntil([&] { return f.panel->logText().contains("FL refused"); }));
    CHECK(static_cast<bool>(f.sent()["confirmed"]));
    CHECK(f.sent()["plan_id"].toString() == "p1");
    CHECK(f.panel->statusText().contains("1 of 2"));
    CHECK_FALSE(f.panel->canApply()); // a plan is used once
}

TEST_CASE("A plan cannot be applied after it failed or the level changed", "[autopilot]")
{
    Fixture f(4);
    f.server.setResponse(kRun, {200, kPlan});
    f.panel->run();
    REQUIRE(pumpUntil([&] { return f.panel->canApply(); }));

    SECTION("the mixer changed since")
    {
        f.server.setResponse(kRun, {409, R"J({"detail": "The FL Studio mixer changed since this plan was made."})J"});
        f.panel->apply();
        REQUIRE(pumpUntil([&] { return f.panel->hasError(); }));
        CHECK_FALSE(f.panel->canApply());
    }
    SECTION("another level was chosen in Settings")
    {
        f.saveLevel(1);
        f.panel->refreshLevel();
        CHECK_FALSE(f.panel->canApply());
    }
}

TEST_CASE("A closed FL Studio is not reported as a missing dependency", "[autopilot]")
{
    ipc::BridgeError e;
    e.kind = ipc::BridgeError::Kind::HttpError;
    e.http_status = 503;
    e.message = "FL Studio did not answer. Is the Khensu Bridge script enabled?";
    const auto hint = classifyServiceError(e);
    CHECK_FALSE(hint.message.contains("optional dependency"));
    CHECK(hint.remedy.contains("Khensu Bridge"));
}

TEST_CASE("Autopilot says what is missing instead of asking the service", "[autopilot]")
{
    Fixture f(1);
    f.controller.session.reset();
    f.panel->run();
    CHECK(f.panel->statusText().contains("No active session"));
    CHECK(f.server.requestCount(kRun) == 0);
}
