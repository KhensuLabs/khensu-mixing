// tests/ui/FixCardTest.cpp
// AUD-UX-002: the result card of a fix - what it says (FixCardModel.h) and
// that the issue queue shows it with its actions.
#include <catch2/catch_test_macros.hpp>
#include <JuceHeader.h>
#include "session/RecommendationChain.h"
#include "support/FakeAppController.h"
#include "ui/shared/FixCardModel.h"
#include "ui/shared/FixResultCard.h"
#include "ui/shared/IssueQueuePanel.h"
#include <khensu/recommendations/RecommendationEvidence.h>

using khensu::AnalysisResult;
using khensu::IIssues;
using khensu::Recommendation;
namespace fc = khensu::fix_card;
namespace fv = khensu::fix_verification;

namespace {
Recommendation finding(const std::string& code, float severity)
{
    Recommendation r;
    r.id = code + "_f1";
    r.what = code;
    r.severity = severity;
    return r;
}

AnalysisResult measured(float lufs, float truePeak, std::vector<Recommendation> recs)
{
    AnalysisResult r;
    r.file_id = "f1";
    r.loudness.lufs_integrated = lufs;
    r.loudness.true_peak_dbtp = truePeak;
    r.loudness.lra = 6.0f;
    r.dynamics.crest_factor_db = 14.3f;
    khensu::GenreEntry genre;
    genre.true_peak_max = -1.0f;
    genre.lufs_range_min = -12.0f;
    genre.lufs_range_max = -8.0f;
    khensu::attachEvidence(recs, r, genre);
    r.recommendations = std::move(recs);
    return r;
}

IIssues::Issue fixedIssue(const std::string& code, float severity)
{
    IIssues::Issue i;
    i.recId = code + "_f1";
    i.code = code;
    i.rec = finding(code, severity);
    i.renderable = true;
    i.fix = IIssues::Issue::Fix{"D:/Khensu Mixing/song/v1.wav", "Limiter at -1.0 dB", 1.0f, true, false, 1};
    return i;
}
} // namespace

TEST_CASE("A fixed finding's card shows before, after, target and what else moved (AUD-UX-002)", "[fixcard]")
{
    const auto before = measured(-14.4f, -0.6f, {finding("true_peak_over", 70.0f)});
    auto after = measured(-14.9f, -1.04f, {});
    const auto check = fv::compare(before, after, "D:/Khensu Mixing/song/v1.wav");
    REQUIRE(check.find("true_peak_over")->measured.has_value());
    CHECK(check.find("true_peak_over")->measured->after == -1.04f); // measured, though the finding is gone

    const auto m = fc::build(fixedIssue("true_peak_over", 70.0f), &check);
    CHECK(m.verdict == fc::Verdict::Fixed);
    CHECK(m.measure == "True peak");
    CHECK(m.before == "-0.6 dBTP");
    CHECK(m.after == "-1.0 dBTP");
    CHECK(m.target == "at most -1.0 dBTP");
    CHECK(m.sideEffects == "Loudness -14.4 -> -14.9 LUFS"); // its own measure and the still ones are left out
    CHECK(fc::headline(m) == "Fixed: True peak -0.6 -> -1.0 dBTP");
    CHECK_FALSE(fc::stillRaised(m.verdict));

    // Nothing else moved: it says that, rather than nothing.
    after.loudness.lufs_integrated = -14.42f;
    const auto still = fv::compare(before, after);
    CHECK(fc::build(fixedIssue("true_peak_over", 70.0f), &still).sideEffects.startsWith("nothing else moved"));

    // A finding the fix brought in is a side effect.
    after.recommendations = {finding("over_compressed", 50.0f)};
    const auto raised = fv::compare(before, after);
    CHECK(fc::build(fixedIssue("true_peak_over", 70.0f), &raised).sideEffects.endsWith("It also raised: over_compressed"));
}

TEST_CASE("A fix that changed nothing says so and why (AUD-UX-002)", "[fixcard]")
{
    const auto before = measured(-14.4f, -1.0f, {finding("lufs_too_quiet", 60.0f)});
    const auto after = measured(-14.42f, -1.0f, {finding("lufs_too_quiet", 60.0f)});
    const auto check = fv::compare(before, after);
    auto m = fc::build(fixedIssue("lufs_too_quiet", 60.0f), &check);
    CHECK(m.verdict == fc::Verdict::NoChange);
    CHECK(m.state == "No change");
    CHECK(fc::stillRaised(m.verdict));
    CHECK(m.target == "at least -12.0 LUFS");
    CHECK(m.note.contains("is still -14.4 LUFS"));
    CHECK(m.note.contains("already at the ceiling (-1.0 dBTP)"));

    // Better but still raised, and worse: both open, both say how much.
    const auto better = fv::compare(before, measured(-12.6f, -1.0f, {finding("lufs_too_quiet", 25.0f)}));
    m = fc::build(fixedIssue("lufs_too_quiet", 60.0f), &better);
    CHECK(m.verdict == fc::Verdict::Improved);
    CHECK(m.note.contains("60 -> 25"));
    CHECK(fc::stillRaised(m.verdict));
    const auto worse = fv::compare(before, measured(-16.0f, -1.0f, {finding("lufs_too_quiet", 80.0f)}));
    CHECK(fc::build(fixedIssue("lufs_too_quiet", 60.0f), &worse).verdict == fc::Verdict::Worse);

    // While the check runs, and when there is none.
    auto issue = fixedIssue("lufs_too_quiet", 60.0f);
    CHECK(fc::build(issue, nullptr).verdict == fc::Verdict::NotChecked);
    issue.fix->checking = true;
    CHECK(fc::build(issue, nullptr).verdict == fc::Verdict::Checking);
    issue.fix->amount = 0.6f;
    CHECK(fc::build(issue, nullptr).what.endsWith("at 60% of the suggested move"));
}

TEST_CASE("The fix card prints values as a person reads them (AUD-UX-002)", "[fixcard]")
{
    CHECK(fc::formatted(-0.04f, "True peak", "dBTP") == "0.0 dBTP"); // never "-0.0"
    CHECK(fc::formatted(2412.6f, "Spectral centroid", "Hz") == "2413 Hz");
    CHECK(fc::formatted(0.347f, "Stereo width", "") == "0.35");
    CHECK(fc::formatted(12.0f, "Clipped frames", "") == "12");
    khensu::ipc::HttpServiceBridge::EffectSpec shelf, limiter;
    shelf.effect = "LowShelfFilter";
    shelf.parameters = {{"cutoff_frequency_hz", 120.0f}, {"gain_db", 2.0f}, {"q", 0.7f}};
    limiter.effect = "Limiter";
    limiter.parameters = {{"threshold_db", -1.0f}};
    CHECK(khensu::describeChain({shelf, limiter}) == "Low shelf 120 Hz +2.0 dB, Limiter at -1.0 dB");
}

namespace {
struct OneFix final : khensu::test::FakeAppController {
    IIssues::Issue issue = fixedIssue("true_peak_over", 70.0f);
    std::optional<fv::Result> check;
    juce::String current = "D:/Khensu Mixing/song/v1.wav";
    int undone = 0;

    std::vector<IIssues::Issue> list() const override
    {
        IIssues::Issue other;
        other.recId = "r-loud";
        other.code = "loudness_low";
        other.rec = finding("loudness_low", 90.0f);
        return {other, issue};
    }
    const fv::Result* currentVerification() const noexcept override { return check ? &*check : nullptr; }
    juce::String currentRenderPath() const override { return current; }
    bool canUndoRender() const noexcept override { return true; }
    void undoRender() override { ++undone; }
};
} // namespace

TEST_CASE("The issue queue opens the result of the fix that was just made (AUD-UX-002)", "[fixcard][con1]")
{
    juce::ScopedJuceInitialiser_GUI init;
    OneFix controller;
    const auto before = measured(-14.4f, -0.6f, {finding("true_peak_over", 70.0f)});
    controller.check = fv::compare(before, measured(-14.4f, -1.0f, {}), controller.current.toStdString());
    khensu::IssueQueuePanel panel(controller);
    panel.setMonitoringSource([] { return std::string(); });
    panel.setSize(1100, 900);
    panel.refresh();

    // Its row is selected, though a more severe issue is open.
    CHECK(panel.selectedKey() == "true_peak_over_f1");
    const auto* result = panel.resultForTesting("true_peak_over_f1");
    REQUIRE(result != nullptr);
    CHECK(result->after == "-1.0 dBTP");
    CHECK(panel.resultForTesting("r-loud") == nullptr);
    // The card carries the actions: no second primary beside it.
    CHECK(khensu::IssueQueuePanel::primaryLabel(controller.issue, 1.0f, false).isEmpty());

    // The user looks at another issue: the same version does not pull them back.
    panel.select("r-loud", false);
    panel.refresh();
    CHECK(panel.selectedKey() == "r-loud");
}

TEST_CASE("The fix card's actions follow the result and wrap inside it (AUD-UX-002)", "[fixcard]")
{
    juce::ScopedJuceInitialiser_GUI init;
    khensu::FixResultCard card;
    const auto before = measured(-14.4f, -1.0f, {finding("lufs_too_quiet", 60.0f)});
    const auto better = fv::compare(before, measured(-12.6f, -1.0f, {finding("lufs_too_quiet", 25.0f)}));
    khensu::FixResultCard::Actions a;
    a.ab = true;
    a.canUndo = true;
    a.abLabel = "Hear A/B";
    auto model = fc::build(fixedIssue("lufs_too_quiet", 60.0f), &better);
    card.setModel(model, a);
    for (const int width : {1000, 520, 320}) {
        card.setSize(width, card.preferredHeight(width));
        int primaries = 0;
        for (auto* child : card.getChildren()) {
            if (!child->isVisible()) continue;
            CHECK(card.getLocalBounds().contains(child->getBounds()));
            if (auto* b = dynamic_cast<juce::Button*>(child)) primaries += khensu::button_role::isPrimary(*b) ? 1 : 0;
            for (auto* other : card.getChildren())
                if (other != child && other->isVisible()) CHECK_FALSE(child->getBounds().intersects(other->getBounds()));
        }
        CHECK(primaries == 1);
    }
    CHECK(card.undoButtonForTesting().isEnabled());

    // A later version is built on it: undoing this one alone is not offered.
    model.isCurrent = false;
    card.setModel(model, a);
    CHECK_FALSE(card.undoButtonForTesting().isEnabled());
    CHECK(card.undoButtonForTesting().getTooltip().contains("later version"));
}
