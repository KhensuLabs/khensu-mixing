// desktop-app/Source/ui/shared/ModalCardHost.cpp
#include "ModalCardHost.h"
#include "KhensuLookAndFeel.h"
#include <algorithm>
#include <vector>

namespace khensu {

namespace {
// Live dialogs (message thread only); anyModalShowing() walks them.
std::vector<ModalCardHost*>& liveHosts()
{
    static std::vector<ModalCardHost*> hosts;
    return hosts;
}
} // namespace

ModalCardHost::ModalCardHost() : cardColour_(KhensuTheme::bgSurface)
{
    liveHosts().push_back(this);
    // Tab / Shift+Tab stay inside the dialog (focus trap).
    setFocusContainerType(juce::Component::FocusContainerType::keyboardFocusContainer);
    setTitle(TRANS("Dialog"));
}

ModalCardHost::~ModalCardHost()
{
    auto& hosts = liveHosts();
    hosts.erase(std::remove(hosts.begin(), hosts.end(), this), hosts.end());
    restorePreviousFocus();
}

bool ModalCardHost::anyModalShowing()
{
    for (auto* host : liveHosts())
        if (host != nullptr && host->isShowing()) return true;
    return false;
}

void ModalCardHost::dismissAll()
{
    // dismiss() usually removes the host: work from safe copies.
    std::vector<juce::Component::SafePointer<ModalCardHost>> showing;
    for (auto* host : liveHosts())
        if (host != nullptr && host->isShowing()) showing.emplace_back(host);
    for (auto& host : showing)
        if (auto* h = host.getComponent()) h->dismiss();
}

bool ModalCardHost::swallowsUnhandledKey(const juce::KeyPress& key) noexcept
{
    // Tab must fall through: JUCE's peer only moves focus for a Tab nobody
    // consumed (and the focus container keeps that traversal inside).
    return key.getKeyCode() != juce::KeyPress::tabKey;
}

std::unique_ptr<juce::AccessibilityHandler> ModalCardHost::createAccessibilityHandler()
{
    return std::make_unique<juce::AccessibilityHandler>(*this, juce::AccessibilityRole::dialogWindow);
}

void ModalCardHost::restorePreviousFocus()
{
    if (auto* prev = previousFocus_.getComponent()) {
        previousFocus_ = nullptr;
        if (prev->isShowing() && prev->getWantsKeyboardFocus()) prev->grabKeyboardFocus();
    }
}

void ModalCardHost::grabModalFocus()
{
    // Remember who had focus, to hand it back when the dialog closes.
    auto* focused = juce::Component::getCurrentlyFocusedComponent();
    if (focused != nullptr && focused != this && !isParentOf(focused)) previousFocus_ = focused;
    setWantsKeyboardFocus(true);
    // Every overlay calls this from its constructor, before it is added to a
    // parent - grabKeyboardFocus() then silently did nothing (a jassert in
    // Debug), so ESC and Tab did not reach the modal until the user clicked
    // it. Take focus now if already on screen, otherwise once it is shown.
    focusPending_ = true;
    takePendingFocus();
}

void ModalCardHost::takePendingFocus()
{
    if (!focusPending_ || !isShowing()) return;
    focusPending_ = false;
    grabKeyboardFocus();
}

void ModalCardHost::parentHierarchyChanged() { takePendingFocus(); }

void ModalCardHost::visibilityChanged()
{
    if (!isVisible())
        restorePreviousFocus();
    else
        takePendingFocus();
}

void ModalCardHost::paint(juce::Graphics& g)
{
    // Modal backdrop scrim routed through the theme token.
    g.fillAll(KhensuTheme::scrim);
    if (!drawCardBackground_) return;

    const auto cb = cardBounds();
    // LG-12: layered ambient + contact shadow for true floating glass depth.
    juce::DropShadow(KhensuTheme::shadowColour.withMultipliedAlpha(1.1f), 32, {0, 12}).drawForRectangle(g, cb);
    juce::DropShadow(KhensuTheme::shadowColour.withMultipliedAlpha(0.85f), 10, {0, 3}).drawForRectangle(g, cb);

    // Route modal card through Liquid Glass Raised surface + live smoke refraction.
    auto* root = getTopLevelComponent();
    if (root != nullptr && root != this) {
        KhensuLookAndFeel::drawGlassPanel(g, cb, GlassPanelVariant::Raised,
                                          KhensuLookAndFeel::glassBackdrop(root->getLocalBounds(), GlassPanelVariant::Raised),
                                          root->getLocalArea(this, cb));
    } else {
        KhensuLookAndFeel::drawGlassPanel(g, cb, GlassPanelVariant::Raised);
    }
}

void ModalCardHost::mouseDown(const juce::MouseEvent& event)
{
    if (!cardBounds().contains(event.getPosition())) dismiss();
}

bool ModalCardHost::keyPressed(const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey) {
        dismiss();
        return true;
    }
    // Keys the dialog's controls didn't use stop here, so B / F / Space / N
    // and the other app shortcuts don't act on the screen behind it.
    return swallowsUnhandledKey(key);
}

} // namespace khensu
