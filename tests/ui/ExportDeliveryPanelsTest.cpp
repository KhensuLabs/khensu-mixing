#include <catch2/catch_test_macros.hpp>
#include "support/FakeAppController.h"
#include "../../desktop-app/Source/ui/ExportDelivery/BatchRenderPanel.h"
#include "../../desktop-app/Source/ui/ExportDelivery/PlatformMastersPanel.h"
#include "../../desktop-app/Source/ui/ExportDelivery/DeliveryQaPanel.h"
#include "../../desktop-app/Source/ui/ExportDelivery/ReportPanel.h"

TEST_CASE("Export-delivery panels construct against the narrow controller seam", "[exportdelivery][integration]")
{
    khensu::test::FakeAppController controller;

    SECTION("batch render exposes its missing-input guard")
    {
        khensu::BatchRenderPanel panel(controller);
        panel.run();
        CHECK(panel.statusTextForTesting().containsIgnoreCase("folder"));
    }

    SECTION("platform masters exposes its missing-session guard")
    {
        khensu::PlatformMastersPanel panel(controller);
        panel.run();
        CHECK(panel.statusTextForTesting().containsIgnoreCase("session"));
    }

    SECTION("delivery QA runs no background work without an active session")
    {
        khensu::DeliveryQaPanel panel(controller);
        panel.run("Codec audit", [] { return juce::String("unexpected"); });
        CHECK(panel.resultTextForTesting() == "No active session.");
        CHECK(controller.runInBackgroundCallCount == 0);
    }

    SECTION("report and delivery QA panels keep all visible controls inside bounds at 900 px window sizes")
    {
        khensu::ReportPanel report(controller);
        report.setBounds(0, 0, 420, 320);
        for (int i = 0; i < report.getNumChildComponents(); ++i) {
            auto* child = report.getChildComponent(i);
            if (!child->isVisible()) continue;
            auto r = child->getBounds();
            CHECK(r.getWidth() > 0);
            CHECK(r.getHeight() > 0);
            CHECK(r.getBottom() <= report.getHeight());
        }

        khensu::DeliveryQaPanel qa(controller);
        qa.setBounds(0, 0, 420, 620);
        for (int i = 0; i < qa.getNumChildComponents(); ++i) {
            auto* child = qa.getChildComponent(i);
            if (!child->isVisible()) continue;
            auto r = child->getBounds();
            CHECK(r.getWidth() > 0);
            CHECK(r.getHeight() > 0);
            CHECK(r.getBottom() <= qa.getHeight());
            if (auto* btn = dynamic_cast<juce::TextButton*>(child)) {
                if (btn->getButtonText() != "?") CHECK(r.getWidth() >= 95);
            }
        }
    }
}
