// tests/ui/RenderTreeAccessibilityTest.cpp
// STU-14: the render tree's rows are painted, so each has a focusable proxy a
// keyboard and a screen reader reach - one per version, named with what the
// row shows (current, A / B), and Enter / the press action restores it.
#include <catch2/catch_test_macros.hpp>
#include "support/FakeAppController.h"
#include "ui/MixMasterEngine/RenderTreePanel.h"
#include <JuceHeader.h>

using namespace khensu;

namespace {
struct TreeController final : test::FakeAppController {
    std::vector<RenderHistory::TreeNode> tree{{"C:/mix_fix1.wav", -1}, {"C:/mix_fix2.wav", 0}, {"C:/mix_alt.wav", -1}};
    int current = 1;
    std::vector<int> restored;
    const std::vector<RenderHistory::TreeNode>& renderTree() const noexcept override { return tree; }
    int currentRenderTreeNode() const noexcept override { return current; }
    void restoreRenderTreeNode(int nodeIndex) override { restored.push_back(nodeIndex); }
};
} // namespace

TEST_CASE("Render tree rows are reachable by keyboard and screen reader (STU-14)", "[stu14][a11y]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    TreeController controller;
    RenderTreePanel panel(controller);
    panel.setSize(640, 400);

    REQUIRE(panel.rowProxyCountForTesting() == 3);
    for (int i = 0; i < 3; ++i) {
        auto* row = panel.rowProxyForTesting(i);
        REQUIRE(row != nullptr);
        CHECK(row->getWantsKeyboardFocus());
        CHECK(row->getHeight() > 0);
        CHECK(row->getTitle().contains("R" + juce::String(i + 1)));
        auto* tip = dynamic_cast<juce::TooltipClient*>(row);
        REQUIRE(tip != nullptr);
        CHECK(tip->getTooltip().isNotEmpty());
    }
    // The spoken name says which version is current.
    CHECK(panel.rowProxyForTesting(1)->getTitle().contains("current version"));
    CHECK_FALSE(panel.rowProxyForTesting(0)->getTitle().contains("current version"));
    // Rows are stacked in order, without overlap.
    CHECK(panel.rowProxyForTesting(1)->getY() >= panel.rowProxyForTesting(0)->getBottom());

    // Enter restores the row's version; so does the screen reader's press.
    CHECK(panel.rowProxyForTesting(2)->keyPressed(juce::KeyPress(juce::KeyPress::returnKey)));
    // (getAccessibilityHandler() needs a window; the handler itself is what a
    // screen reader is given.)
    const auto handler = panel.rowProxyForTesting(0)->createAccessibilityHandler();
    REQUIRE(handler != nullptr);
    CHECK(handler->getRole() == juce::AccessibilityRole::listItem);
    CHECK(handler->getActions().invoke(juce::AccessibilityActionType::press));
    CHECK(controller.restored == std::vector<int>{2, 0});
    CHECK(handler->getActions().contains(juce::AccessibilityActionType::showMenu));

    // A version removed from the tree takes its proxy with it.
    controller.tree.pop_back();
    panel.resized();
    CHECK(panel.rowProxyCountForTesting() == 2);
}
