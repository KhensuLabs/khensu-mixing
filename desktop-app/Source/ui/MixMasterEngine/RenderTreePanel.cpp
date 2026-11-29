// desktop-app/Source/ui/MixMasterEngine/RenderTreePanel.cpp
#include "RenderTreePanel.h"
#include "AbPins.h"
#include "../shared/FixDifferenceView.h"
#include "../shared/PanelRunState.h"
#include "../shared/TimelineCache.h"
#include "../../IAppController.h"
#include "../shared/KhensuTheme.h"
#include "../shared/RevisionReportView.h"
#include "../shared/ServiceErrorHint.h"
#include "../shared/SessionEpoch.h"
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/ipc/generated/ApiSchema.h>

namespace apif = khensu::api::fields;

namespace khensu {

namespace {
constexpr int kInfoLineH = 28; // a small button's height: Reset A/B sits on it (STU-8)
} // namespace

// ---------------------------------------------------------------------------
// STU-14: an invisible, focusable stand-in for one painted row. It takes no
// mouse input (the panel's mouseDown still handles clicks and the pins); it
// gives the keyboard and a screen reader something to land on.
// ---------------------------------------------------------------------------

class RenderTreePanel::RowProxy final : public juce::Component, public juce::SettableTooltipClient {
  public:
    explicit RowProxy(RenderTreePanel& owner) : owner_(owner)
    {
        setWantsKeyboardFocus(true);
        setInterceptsMouseClicks(false, false);
    }

    int row = -1;

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (key == juce::KeyPress::returnKey || key == juce::KeyPress::spaceKey) {
            owner_.activateRow(row);
            return true;
        }
        if (key == juce::KeyPress::upKey || key == juce::KeyPress::downKey) {
            owner_.moveRowFocus(row, key == juce::KeyPress::upKey ? -1 : 1);
            return true;
        }
        if (key == juce::KeyPress(juce::KeyPress::F10Key, juce::ModifierKeys::shiftModifier, 0)) {
            owner_.showRowMenu(row);
            return true;
        }
        return false;
    }

    void focusGained(FocusChangeType) override { repaint(); }
    void focusLost(FocusChangeType) override { repaint(); }

    void paint(juce::Graphics& g) override
    {
        if (!hasKeyboardFocus(false)) return;
        g.setColour(KhensuTheme::focusRing);
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1.5f), 5.0f, 1.5f);
    }

    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override
    {
        auto actions = juce::AccessibilityActions()
                           .addAction(juce::AccessibilityActionType::press, [this] { owner_.activateRow(row); })
                           .addAction(juce::AccessibilityActionType::showMenu, [this] { owner_.showRowMenu(row); });
        return std::make_unique<juce::AccessibilityHandler>(*this, juce::AccessibilityRole::listItem,
                                                            std::move(actions));
    }

  private:
    RenderTreePanel& owner_;
};

RenderTreePanel::RenderTreePanel(IAppController& c) : PanelCard(c, "Render Tree")
{
    setExplainer(TRANS("Render Tree"),
                 TRANS("Every render you apply becomes a node here, hung off the render it was built on. Undo a "
                       "step and apply a different move and the old path isn't thrown away - it forks into a "
                       "branch you can still return to. Click any node to jump playback (and the A/B \"B\" side) "
                       "back to it.\n\nRight-click a node to name or tag it (a restore point), branch from it "
                       "(new renders are then recorded on that branch), compare it with the current version, or "
                       "export its branch as a .khensu bundle. Versions saved in an earlier run are listed under "
                       "Saved versions; click one to make it the current audition version again.\n\nThe A and B "
                       "buttons on a row (or Pin as A / Pin as B in its menu) play that version as a side of the "
                       "loudness-matched A/B, so any two versions can be compared. Pinning changes only what plays: "
                       "the current version and its fix check stay as they are. Reset A/B goes back to the "
                       "original against the current version."));
    setTitle(TRANS("Render tree"));
    setDescription(TRANS("Render history with names, tags and branches. Right-click a node for actions."));

    // STU-8: back to the default comparison after pinning versions.
    resetAbButton_.setButtonText(TRANS("Reset A/B"));
    resetAbButton_.setTooltip(TRANS("Compare the original (A) with the current version (B) again."));
    resetAbButton_.onClick = [this] { resetAb(); };
    addChildComponent(resetAbButton_);

    renderTreeListener_ = listen(controller_.renders(), this, &IRenders::addRenderTreeListener,
                                 &IRenders::removeRenderTreeListener, [this]() {
                                     syncVersions();
                                     updateResetButton();
                                     syncRowProxies();
                                     repaint();
                                 });
    abAppliedListener_ = listen(controller_.playback(), this, &IPlayback::addAbRenderAppliedListener,
                                &IPlayback::removeAbRenderAppliedListener, [this]() {
                                    updateResetButton();
                                    syncRowProxies();
                                    repaint();
                                });
}

RenderTreePanel::~RenderTreePanel()
{
    if (dialog_ != nullptr) dialog_->exitModalState(0);
}

juce::String RenderTreePanel::sessionId() const
{
    const auto* s = controller_.getActiveSession();
    return s != nullptr ? juce::String(s->id) : juce::String();
}

void RenderTreePanel::requestDiff(const juce::String& path)
{
    if (path.isEmpty() || diffByPath_.count(path) != 0 || diffPending_.count(path) != 0) return;
    const auto original = controller_.activeSourcePath();
    if (original.isEmpty() || original == path) return;
    diffPending_.insert(path);
    fetchQuietly(
        *this, controller_,
        [original, path] {
            const auto a = timeline_cache::measure(original);
            const auto b = timeline_cache::measure(path);
            return a != nullptr && b != nullptr ? fix_difference::compute(*a, *b).spectrumDb : std::vector<double>{};
        },
        [path](RenderTreePanel& self, std::vector<double> diff) {
            self.diffByPath_[path] = std::move(diff);
            self.repaint();
        },
        [path](RenderTreePanel& self) { self.diffPending_.erase(path); }, true);
}

void RenderTreePanel::paintDiff(juce::Graphics& g, juce::Rectangle<float> r, const std::vector<double>& diffDb) const
{
    g.setColour(KhensuTheme::bgVoid.withAlpha(0.45f));
    g.fillRoundedRectangle(r, 2.0f);
    if (diffDb.size() < 2) return;
    double range = 3.0;
    for (const double d : diffDb)
        range = std::max(range, std::abs(d));
    const float mid = r.getCentreY(), half = r.getHeight() * 0.5f - 1.0f;
    const float w = r.getWidth() / static_cast<float>(diffDb.size());
    for (size_t i = 0; i < diffDb.size(); ++i) {
        const float v = static_cast<float>(diffDb[i] / range);
        g.setColour(KhensuTheme::vizDiverging(v));
        const float x = r.getX() + w * static_cast<float>(i);
        g.fillRect(juce::Rectangle<float>(x, std::min(mid, mid - v * half), std::max(1.0f, w), std::abs(v) * half + 0.5f));
    }
    g.setColour(KhensuTheme::vizAxis);
    g.drawHorizontalLine(juce::roundToInt(mid), r.getX(), r.getRight());
}

void RenderTreePanel::mouseMove(const juce::MouseEvent& e)
{
    // VIZ-U3: the sparkline under the pointer, read out.
    const auto& tree = controller_.renders().renderTree();
    for (const auto& nl : layout_) {
        if (nl.index < 0) continue;
        for (const bool sideA : {true, false}) // STU-8
            if (pinBounds(nl, sideA).expanded(2.0f).contains(e.position)) {
                setTooltip(sideA ? TRANS("Play this version as A in the loudness-matched A/B")
                                 : TRANS("Play this version as B in the loudness-matched A/B"));
                return;
            }
        const auto spark = juce::Rectangle<float>(static_cast<float>(getWidth() - 132), nl.dot.getCentreY() - 9.0f, 120.0f, 18.0f);
        if (!spark.contains(e.position)) continue;
        const auto it = diffByPath_.find(tree[(size_t)nl.index].path);
        if (it == diffByPath_.end() || it->second.empty()) break;
        const auto& d = it->second;
        const auto hi = std::max_element(d.begin(), d.end()), lo = std::min_element(d.begin(), d.end());
        setTooltip(TRANS("Against the original: most added") + " " + juce::String(*hi, 1) + " dB, " + TRANS("most removed") +
                   " " + juce::String(*lo, 1) + " dB " + TRANS("(red added, blue removed, 30 Hz - 16 kHz)"));
        return;
    }
    setTooltip({});
}

void RenderTreePanel::resetForSession()
{
    diffByPath_.clear();
    diffPending_.clear();
    versionsByPath_.clear();
    branches_.clear();
    activeBranch_.clear();
    syncedSessionId_.clear();
    status_.clear();
    // The pins themselves are playback state, cleared with the session
    // (PlaybackService::resetForSession).
    resetAbButton_.setVisible(false);
    syncRowProxies();
    repaint();
}

// ---------------------------------------------------------------------------
// STU-8: pin any two versions as A and B
// ---------------------------------------------------------------------------

namespace {
ab_pins::State pinState(IAppController& c)
{
    return ab_pins::resolve(c.renders().renderTree(), c.playback().abReferencePath(), c.playback().abProcessedPath(),
                            c.renders().currentRenderPath());
}
} // namespace

void RenderTreePanel::pinAs(bool sideA, int treeIndex)
{
    const auto& tree = controller_.renders().renderTree();
    if (treeIndex < 0 || treeIndex >= static_cast<int>(tree.size())) return;
    const juce::String path = tree[static_cast<size_t>(treeIndex)].path;
    if (!juce::File(path).existsAsFile()) {
        setStatus(TRANS("That version's file is missing."));
        return;
    }
    auto& playback = controller_.playback();
    if (sideA)
        playback.setAbReferencePath(path);
    else
        playback.setAbProcessedPath(path); // loudness-matched to A, measured if new
    const auto name = "R" + juce::String(treeIndex + 1);
    setStatus(sideA ? TRANS("A is now") + " " + name : TRANS("B is now") + " " + name);
    updateResetButton();
}

void RenderTreePanel::resetAb()
{
    const auto reset = ab_pins::resetTo(controller_.renders().currentRenderPath());
    auto& playback = controller_.playback();
    playback.setAbReferencePath(reset.aPath);
    if (playback.abProcessedPath() != reset.bPath) playback.setAbProcessedPath(reset.bPath);
    setStatus(TRANS("A/B: original against the current version."));
    updateResetButton();
}

void RenderTreePanel::updateResetButton()
{
    const bool show = controller_.getActiveSession() != nullptr && !pinState(controller_).isDefault;
    if (resetAbButton_.isVisible() != show) {
        resetAbButton_.setVisible(show);
        resized();
    }
}

juce::String RenderTreePanel::abSummary() const
{
    const auto s = pinState(controller_);
    if (!s.hasB) return {};
    const auto side = [](int node, const juce::String& path) {
        return node >= 0 ? "R" + juce::String(node + 1) : juce::File(path).getFileNameWithoutExtension();
    };
    const juce::String a = s.aIsOriginal ? TRANS("original")
                                         : side(s.aNode, controller_.playback().abReferencePath());
    return TRANS("A/B:") + " " + a + " " + TRANS("vs") + " " + side(s.bNode, controller_.playback().abProcessedPath());
}

juce::Rectangle<float> RenderTreePanel::pinBounds(const NodeLayout& nl, bool sideA) const
{
    // Left of the difference sparkline (or the right edge on a narrow card).
    const float right = getWidth() > 360 ? static_cast<float>(getWidth() - 140) : static_cast<float>(getWidth() - 8);
    const float x = right - (sideA ? 2.0f : 1.0f) * (kPinW + 4.0f);
    return {x, nl.dot.getCentreY() - kPinH * 0.5f, kPinW, kPinH};
}

void RenderTreePanel::resized()
{
    PanelCard::resized();
    auto info = bodyArea();
    info.removeFromTop(28);
    auto line = info.removeFromTop(kInfoLineH);
    resetAbButton_.setBounds(line.removeFromRight(110).reduced(4, 0));
    syncRowProxies();
}

void RenderTreePanel::setStatus(const juce::String& s)
{
    status_ = s;
    repaint();
}

juce::String RenderTreePanel::headerText() const
{
    juce::String t = TRANS("Branch: ") + (activeBranch_.isEmpty() ? TRANS("main") : activeBranch_);
    if (const auto ab = abSummary(); ab.isNotEmpty()) t << "   " << ab; // STU-8
    if (status_.isNotEmpty()) t << "   " << status_;
    return t;
}

// ---------------------------------------------------------------------------
// sync with the service
// ---------------------------------------------------------------------------

void RenderTreePanel::syncVersions()
{
    const auto sid = sessionId();
    if (sid.isEmpty()) return;
    if (syncInFlight_) {
        syncAgain_ = true; // the tree changed again while a sync was running
        return;
    }
    syncInFlight_ = true;
    syncAgain_ = false;
    syncedSessionId_ = sid;

    juce::Array<juce::var> nodes;
    const auto& tree = controller_.renders().renderTree();
    for (const auto& n : tree) {
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty(apif::RenderNodeIn::path, n.path);
        o->setProperty(apif::RenderNodeIn::parent_path,
                       n.parent >= 0 && n.parent < (int)tree.size() ? tree[(size_t)n.parent].path : juce::String());
        nodes.add(juce::var(o.get()));
    }
    const auto branch = activeBranch_;
    juce::Component::SafePointer<RenderTreePanel> self(this);
    controller_.runInBackground([self, &work = controller_, sid, nodes, branch] {
        auto result = ipc::HttpServiceBridge{}.syncRenderVersions(sid, juce::var(nodes), branch);
        postIfCurrent(self, work, [sid, result](RenderTreePanel& panel) {
            if (sid != panel.sessionId()) return;
            if (result.is_err())
                panel.setStatus(TRANS("Versions not saved: ") + serviceErrorLine(result.error()));
            else
                panel.applyVersions(result.value());
            if (panel.syncAgain_) panel.syncVersions();
        }, [](RenderTreePanel& panel) { panel.syncInFlight_ = false; }); // reset busy state first
    });
}

void RenderTreePanel::applyVersions(const juce::var& response)
{
    versionsByPath_.clear();
    if (auto* arr = response[apif::RenderVersionList::versions].getArray()) {
        for (const auto& v : *arr) {
            VersionInfo info;
            info.id = v[apif::RenderVersion::id].toString();
            info.label = v[apif::RenderVersion::label].toString();
            info.branch = v[apif::RenderVersion::branch].toString();
            info.parentId = v[apif::RenderVersion::parent_id].toString();
            if (auto* tags = v[apif::RenderVersion::tags].getArray())
                for (const auto& t : *tags)
                    info.tags.add(t.toString());
            versionsByPath_[v[apif::RenderVersion::path].toString()] = info;
        }
    }
    branches_.clear();
    if (auto* arr = response[apif::RenderVersionList::branches].getArray())
        for (const auto& b : *arr)
            branches_.add(b[apif::RenderBranch::name].toString());
    syncRowProxies();
    repaint();
}

// ---------------------------------------------------------------------------
// layout + paint
// ---------------------------------------------------------------------------

void RenderTreePanel::rebuildLayout()
{
    layout_.clear();
    savedHeaderY_ = -1;
    const auto& tree = controller_.renders().renderTree();

    auto area = bodyArea();
    area.removeFromTop(28); // header/explainer strip drawn by PanelCard
    area.removeFromTop(kInfoLineH);
    const int indent = 16;
    const float dotR = 4.0f;
    int y = area.getY() + 4;

    for (int i = 0; i < (int)tree.size(); ++i) {
        int depth = 0;
        for (int p = tree[(size_t)i].parent; p >= 0; p = tree[(size_t)p].parent)
            if (++depth > 64) break; // guard against a malformed cycle

        const float cx = (float)(area.getX() + 8 + depth * indent);
        const float cy = (float)(y + rowH_ / 2);
        layout_.push_back({i, depth, {cx - dotR, cy - dotR, dotR * 2, dotR * 2}, {}});
        y += rowH_;
    }

    // Versions saved in an earlier run (not in the in-memory tree) whose file
    // still exists - one click restores them.
    bool header = false;
    for (const auto& [path, info] : versionsByPath_) {
        bool live = false;
        for (const auto& n : tree)
            live = live || n.path == path;
        if (live || !juce::File(path).existsAsFile()) continue;
        if (!header) {
            header = true;
            y += 4;
            savedHeaderY_ = y;
            y += 18;
        }
        const float cx = (float)(area.getX() + 8);
        const float cy = (float)(y + rowH_ / 2);
        layout_.push_back({-1, 0, {cx - dotR, cy - dotR, dotR * 2, dotR * 2}, path});
        y += rowH_;
    }
}

void RenderTreePanel::paint(juce::Graphics& g)
{
    PanelCard::paint(g);

    const auto sid = sessionId();
    if (sid.isNotEmpty() && sid != syncedSessionId_ && !syncInFlight_) {
        // First paint for this session: record the tree and load names, tags,
        // branches and earlier-run versions. Deferred so paint() stays pure.
        if (syncedSessionId_.isNotEmpty()) {
            versionsByPath_.clear();
            branches_.clear();
            activeBranch_.clear();
        }
        syncedSessionId_ = sid;
        juce::Component::SafePointer<RenderTreePanel> self(this);
        juce::MessageManager::callAsync([self] {
            if (self != nullptr) self->syncVersions();
        });
    }

    rebuildLayout();

    auto info = bodyArea();
    info.removeFromTop(28);
    g.setFont(KhensuTheme::labelFont(type::caption));
    g.setColour(activeBranch_.isEmpty() ? KhensuTheme::textTertiary : KhensuTheme::accentTeal);
    auto infoLine = info.removeFromTop(kInfoLineH).reduced(8, 0);
    if (resetAbButton_.isVisible()) infoLine.removeFromRight(resetAbButton_.getWidth() + 8);
    g.drawText(headerText(), infoLine, juce::Justification::centredLeft, true);

    const auto& tree = controller_.renders().renderTree();
    if (layout_.empty()) {
        drawEmptyState(g, TRANS("No renders yet"), TRANS("Apply a chain to start the render tree."),
                       30 + kInfoLineH);
        return;
    }

    const int current = controller_.renders().currentRenderTreeNode();
    const auto pins = pinState(controller_); // STU-8

    // Connectors first (parent dot -> child dot), so dots draw on top.
    g.setColour(KhensuTheme::borderActive);
    for (const auto& nl : layout_) {
        if (nl.index < 0) continue;
        const int parent = tree[(size_t)nl.index].parent;
        if (parent < 0) continue;
        const auto& pl = layout_[(size_t)parent]; // parent laid out earlier (lower index)
        const auto pc = pl.dot.getCentre();
        const auto cc = nl.dot.getCentre();
        juce::Path path;
        path.startNewSubPath(pc.x, pc.y);
        path.lineTo(pc.x, cc.y);
        path.lineTo(cc.x, cc.y);
        g.strokePath(path, juce::PathStrokeType(1.0f));
    }

    if (savedHeaderY_ >= 0) {
        g.setFont(KhensuTheme::labelFont(type::caption));
        g.setColour(KhensuTheme::textTertiary);
        g.drawText(TRANS("Saved versions (earlier runs) - click to restore"), bodyArea().getX() + 8, savedHeaderY_,
                   getWidth() - 16, 16, juce::Justification::centredLeft, true);
    }

    for (const auto& nl : layout_) {
        const bool isCurrent = nl.index >= 0 && nl.index == current;
        const juce::String path = nl.index >= 0 ? tree[(size_t)nl.index].path : nl.savedPath;
        g.setColour(isCurrent ? KhensuTheme::accentTeal : KhensuTheme::textSecondary);
        if (isCurrent)
            g.fillEllipse(nl.dot.expanded(1.5f));
        else if (nl.index < 0)
            g.drawEllipse(nl.dot, 1.0f);
        else
            g.fillEllipse(nl.dot);

        juce::String name = nl.index >= 0 ? "R" + juce::String(nl.index + 1) + "  " : juce::String();
        name << juce::File(path).getFileNameWithoutExtension();
        juce::String extra;
        if (const auto it = versionsByPath_.find(path); it != versionsByPath_.end()) {
            const auto& v = it->second;
            if (v.label.isNotEmpty()) name = (nl.index >= 0 ? "R" + juce::String(nl.index + 1) + "  " : juce::String()) +
                                             v.label;
            if (v.branch.isNotEmpty()) extra << "  [" << v.branch << "]";
            if (!v.tags.isEmpty()) extra << "  #" << v.tags.joinIntoString(" #");
        }
        const int textX = (int)nl.dot.getRight() + 8;
        const int textY = (int)nl.dot.getCentreY() - 8;
        g.setFont(KhensuTheme::labelFont(type::caption));
        g.setColour(isCurrent ? KhensuTheme::textPrimary : KhensuTheme::textSecondary);
        // Text stops before the A / B pins (STU-8) on a tree row.
        const int textRight = nl.index >= 0 ? static_cast<int>(pinBounds(nl, true).getX()) - 4 : getWidth() - 8;
        const int nameW = juce::jmax(0, juce::jmin(textRight - textX,
                                     juce::GlyphArrangement::getStringWidthInt(KhensuTheme::labelFont(type::caption), name) + 4));
        g.drawText(name, textX, textY, nameW, 16, juce::Justification::centredLeft, true);
        if (extra.isNotEmpty() && textRight - textX - nameW > 0) {
            g.setColour(KhensuTheme::accentBlue);
            g.drawText(extra, textX + nameW, textY, textRight - textX - nameW, 16,
                       juce::Justification::centredLeft, true);
        }
        // VIZ-N4: what this version changed against the original.
        if (nl.index >= 0 && getWidth() > 360) {
            const auto spark = juce::Rectangle<float>(static_cast<float>(getWidth() - 132), nl.dot.getCentreY() - 9.0f, 120.0f, 18.0f);
            if (const auto it = diffByPath_.find(path); it != diffByPath_.end())
                paintDiff(g, spark, it->second);
            else {
                g.setColour(KhensuTheme::bgVoid.withAlpha(0.3f));
                g.fillRoundedRectangle(spark, 2.0f);
                juce::Component::SafePointer<RenderTreePanel> self(this);
                juce::MessageManager::callAsync([self, path] { // paint() stays pure
                    if (self != nullptr) self->requestDiff(path);
                });
            }
        }
        // STU-8: "A" / "B" - filled on the version that plays as that side.
        if (nl.index >= 0) {
            for (const bool sideA : {true, false}) {
                const auto r = pinBounds(nl, sideA);
                const bool on = nl.index == (sideA ? pins.aNode : pins.bNode);
                g.setColour(on ? KhensuTheme::accentTeal : KhensuTheme::borderSubtle);
                if (on)
                    g.fillRoundedRectangle(r, 4.0f);
                else
                    g.drawRoundedRectangle(r.reduced(0.5f), 4.0f, 1.0f);
                g.setColour(on ? KhensuTheme::bgVoid : KhensuTheme::textTertiary);
                g.setFont(KhensuTheme::labelFont(type::caption));
                g.drawText(sideA ? "A" : "B", r, juce::Justification::centred, false);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// interaction
// ---------------------------------------------------------------------------

void RenderTreePanel::mouseDown(const juce::MouseEvent& e)
{
    for (const auto& nl : layout_) {
        juce::Rectangle<float> row(0.0f, nl.dot.getY() - 3.0f, (float)getWidth(), (float)rowH_);
        if (!row.contains(e.position)) continue;
        if (nl.index < 0) {
            restoreSaved(nl.savedPath);
            return;
        }
        for (const bool sideA : {true, false}) // STU-8: the row's A / B pins
            if (!e.mods.isPopupMenu() && pinBounds(nl, sideA).expanded(2.0f).contains(e.position)) {
                pinAs(sideA, nl.index);
                return;
            }
        if (e.mods.isPopupMenu()) {
            showNodeMenu(nl.index, controller_.renders().renderTree()[(size_t)nl.index].path);
            return;
        }
        controller_.renders().restoreRenderTreeNode(nl.index);
        return;
    }
    PanelCard::mouseDown(e);
}

// ---------------------------------------------------------------------------
// STU-14: keyboard and screen-reader access
// ---------------------------------------------------------------------------

juce::String RenderTreePanel::rowSpokenName(const NodeLayout& nl) const
{
    const auto& tree = controller_.renders().renderTree();
    const juce::String path = nl.index >= 0 ? tree[(size_t)nl.index].path : nl.savedPath;
    juce::String name = juce::File(path).getFileNameWithoutExtension();
    juce::String extra;
    if (const auto it = versionsByPath_.find(path); it != versionsByPath_.end()) {
        if (it->second.label.isNotEmpty()) name = it->second.label;
        if (it->second.branch.isNotEmpty()) extra << ", " << TRANS("branch") << " " << it->second.branch;
        if (!it->second.tags.isEmpty()) extra << ", " << TRANS("tags") << " " << it->second.tags.joinIntoString(", ");
    }
    if (nl.index < 0) return TRANS("Saved version") + " " + name + extra + ". " + TRANS("Press Enter to restore it.");
    juce::String t = TRANS("Version") + " R" + juce::String(nl.index + 1) + " " + name;
    if (nl.index == controller_.renders().currentRenderTreeNode()) t << ", " << TRANS("current version");
    const auto pins = pinState(controller_);
    if (nl.index == pins.aNode) t << ", " << TRANS("plays as A");
    if (nl.index == pins.bNode) t << ", " << TRANS("plays as B");
    return t + extra;
}

void RenderTreePanel::syncRowProxies()
{
    rebuildLayout();
    // Reused by position, so the focused row keeps its focus across a rebuild.
    while (rowProxies_.size() > layout_.size()) {
        removeChildComponent(rowProxies_.back().get());
        rowProxies_.pop_back();
    }
    while (rowProxies_.size() < layout_.size()) {
        rowProxies_.push_back(std::make_unique<RowProxy>(*this));
        addAndMakeVisible(*rowProxies_.back());
    }
    for (size_t i = 0; i < layout_.size(); ++i) {
        auto& proxy = *rowProxies_[i];
        const auto& nl = layout_[i];
        proxy.row = static_cast<int>(i);
        proxy.setBounds(0, juce::roundToInt(nl.dot.getY() - 3.0f), getWidth(), rowH_);
        const auto spoken = rowSpokenName(nl);
        if (proxy.getTitle() != spoken) {
            proxy.setTitle(spoken);
            if (auto* h = proxy.getAccessibilityHandler())
                h->notifyAccessibilityEvent(juce::AccessibilityEvent::titleChanged);
        }
        proxy.setTooltip(nl.index >= 0 ? TRANS("Enter restores this version; Shift+F10 opens its menu (name, "
                                               "branch, compare, pin as A or B).")
                                       : TRANS("Enter restores this saved version."));
    }
}

juce::Component* RenderTreePanel::rowProxyForTesting(int row) const noexcept
{
    return row >= 0 && row < static_cast<int>(rowProxies_.size()) ? rowProxies_[(size_t)row].get() : nullptr;
}

void RenderTreePanel::activateRow(int row)
{
    if (row < 0 || row >= static_cast<int>(layout_.size())) return;
    const auto nl = layout_[(size_t)row];
    if (nl.index < 0)
        restoreSaved(nl.savedPath);
    else
        controller_.renders().restoreRenderTreeNode(nl.index);
}

void RenderTreePanel::moveRowFocus(int row, int delta)
{
    const int next = row + delta;
    if (next >= 0 && next < static_cast<int>(rowProxies_.size())) rowProxies_[(size_t)next]->grabKeyboardFocus();
}

void RenderTreePanel::showRowMenu(int row)
{
    if (row < 0 || row >= static_cast<int>(layout_.size())) return;
    const auto nl = layout_[(size_t)row];
    if (nl.index < 0) return; // a saved version has one action: restore
    showNodeMenu(nl.index, controller_.renders().renderTree()[(size_t)nl.index].path,
                 rowProxies_[(size_t)row].get());
}

void RenderTreePanel::restoreSaved(const juce::String& path)
{
    const auto sid = sessionId();
    if (sid.isEmpty() || !juce::File(path).existsAsFile()) {
        setStatus(TRANS("That version's file is missing."));
        return;
    }
    controller_.registerAppliedRender(path, sid);
    setStatus(TRANS("Restored ") + juce::File(path).getFileName());
}

void RenderTreePanel::showNodeMenu(int treeIndex, const juce::String& path, juce::Component* keyboardTarget)
{
    VersionInfo v;
    if (const auto it = versionsByPath_.find(path); it != versionsByPath_.end()) v = it->second;
    const bool known = v.id.isNotEmpty();

    juce::PopupMenu m;
    m.addItem(1, TRANS("Restore (make current)"));
    m.addItem(2, TRANS("Name / tag..."), known);
    m.addItem(3, TRANS("Branch from here..."), known);
    if (activeBranch_.isNotEmpty()) m.addItem(4, TRANS("Switch to main line"));
    m.addSeparator();
    m.addItem(5, TRANS("Compare with current..."));
    m.addItem(6, TRANS("Export branch as bundle..."), known);
    // STU-8: compare any two versions, loudness-matched. Playback only.
    m.addSeparator();
    const auto pins = pinState(controller_);
    m.addItem(7, TRANS("Pin as A"), true, pins.aNode == treeIndex);
    m.addItem(8, TRANS("Pin as B"), true, pins.bNode == treeIndex);
    m.addItem(9, TRANS("Reset A/B (original vs current)"), !pins.isDefault);
    if (!known) m.addSectionHeader(TRANS("Saving this version... try again in a moment"));

    juce::Component::SafePointer<RenderTreePanel> self(this);
    // From the keyboard (STU-14) the menu opens at the focused row.
    const auto options = keyboardTarget != nullptr
                             ? juce::PopupMenu::Options().withTargetComponent(keyboardTarget)
                             : juce::PopupMenu::Options().withTargetComponent(this).withMousePosition();
    m.showMenuAsync(options,
                    [self, treeIndex, path, v](int r) {
                        if (self == nullptr || r == 0) return;
                        switch (r) {
                            case 1: self->controller_.renders().restoreRenderTreeNode(treeIndex); break;
                            case 2: self->promptLabel(v); break;
                            case 3: self->promptBranch(treeIndex, v); break;
                            case 4:
                                self->activeBranch_.clear();
                                self->setStatus(TRANS("New renders go to the main line."));
                                break;
                            case 5: self->compareWithCurrent(path); break;
                            case 6: self->exportBranch(v.branch); break;
                            case 7: self->pinAs(true, treeIndex); break;
                            case 8: self->pinAs(false, treeIndex); break;
                            case 9: self->resetAb(); break;
                            default: break;
                        }
                    });
}

void RenderTreePanel::promptLabel(const VersionInfo& v)
{
    dialog_ = std::make_unique<juce::AlertWindow>(TRANS("Name / tag version"),
                                                  TRANS("A name makes this version a restore point. Tags are "
                                                        "comma-separated (for example: client, radio edit)."),
                                                  juce::MessageBoxIconType::NoIcon, this);
    dialog_->addTextEditor("label", v.label, TRANS("Name"));
    dialog_->addTextEditor("tags", v.tags.joinIntoString(", "), TRANS("Tags"));
    dialog_->addButton(TRANS("Save"), 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog_->addButton(TRANS("Cancel"), 0, juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<RenderTreePanel> self(this);
    const auto id = v.id;
    dialog_->enterModalState(true, juce::ModalCallbackFunction::create([self, id](int r) {
        if (self == nullptr || self->dialog_ == nullptr) return;
        const auto label = self->dialog_->getTextEditorContents("label").trim();
        juce::StringArray tags;
        tags.addTokens(self->dialog_->getTextEditorContents("tags"), ",", "");
        tags.trim();
        tags.removeEmptyStrings();
        self->dialog_.reset();
        if (r != 1) return;
        juce::Array<juce::var> tagVars;
        for (const auto& t : tags)
            tagVars.add(t);
        juce::DynamicObject::Ptr body = new juce::DynamicObject();
        body->setProperty(apif::VersionUpdateRequest::label, label);
        body->setProperty(apif::VersionUpdateRequest::tags, juce::var(tagVars));
        const juce::var bodyVar(body.get());
        self->controller_.runInBackground([self, &work = self->controller_, id, bodyVar] {
            auto result = ipc::HttpServiceBridge{}.updateRenderVersion(id, bodyVar);
            postIfCurrent(self, work, [result](RenderTreePanel& panel) {
                if (result.is_err()) {
                    panel.setStatus(TRANS("Not saved: ") + serviceErrorLine(result.error()));
                    return;
                }
                panel.setStatus(TRANS("Version saved."));
                panel.syncVersions();
            });
        });
    }));
}

void RenderTreePanel::promptBranch(int treeIndex, const VersionInfo& v)
{
    dialog_ = std::make_unique<juce::AlertWindow>(
        TRANS("Branch from here"),
        TRANS("Name the new branch. This version becomes current and new renders are recorded on the branch."),
        juce::MessageBoxIconType::NoIcon, this);
    dialog_->addTextEditor("name", {}, TRANS("Branch name"));
    dialog_->addButton(TRANS("Create"), 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog_->addButton(TRANS("Cancel"), 0, juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<RenderTreePanel> self(this);
    const auto baseId = v.id;
    dialog_->enterModalState(true, juce::ModalCallbackFunction::create([self, treeIndex, baseId](int r) {
        if (self == nullptr || self->dialog_ == nullptr) return;
        const auto name = self->dialog_->getTextEditorContents("name").trim();
        self->dialog_.reset();
        if (r != 1 || name.isEmpty()) return;
        const auto sid = self->sessionId();
        self->controller_.runInBackground([self, &work = self->controller_, sid, name, baseId, treeIndex] {
            auto result = ipc::HttpServiceBridge{}.createRenderBranch(sid, name, baseId);
            postIfCurrent(self, work, [name, treeIndex, result](RenderTreePanel& panel) {
                if (result.is_err()) {
                    panel.setStatus(TRANS("Branch not created: ") + serviceErrorLine(result.error()));
                    return;
                }
                panel.activeBranch_ = name;
                panel.setStatus(TRANS("New renders go to branch ") + name + ".");
                panel.controller_.renders().restoreRenderTreeNode(treeIndex);
                panel.syncVersions();
            });
        });
    }));
}

void RenderTreePanel::compareWithCurrent(const juce::String& path)
{
    juce::String a = path, b = controller_.currentAuditionPath();
    juce::String aLabel = juce::File(path).getFileName(), bLabel;
    if (b.isEmpty() || b == path) {
        // This node IS the current version: compare it with the original.
        a = controller_.activeSourcePath();
        aLabel = TRANS("Original");
        b = path;
        bLabel = juce::File(path).getFileName();
    } else {
        bLabel = TRANS("Current: ") + juce::File(b).getFileName();
    }
    if (a.isEmpty() || !juce::File(a).existsAsFile() || !juce::File(b).existsAsFile()) {
        setStatus(TRANS("Nothing to compare: a version's file is missing."));
        return;
    }
    RevisionReportView::show(controller_, a, b, aLabel, bLabel, this);
}

void RenderTreePanel::exportBranch(const juce::String& branch)
{
    const auto* s = controller_.getActiveSession();
    if (s == nullptr) return;
    const auto base = juce::File::createLegalFileName(juce::String(s->name).isNotEmpty() ? juce::String(s->name)
                                                                                         : juce::String("session")) +
                      (branch.isEmpty() ? juce::String("_main") : "_" + juce::File::createLegalFileName(branch));
    chooser_ = std::make_unique<juce::FileChooser>(
        TRANS("Export branch as bundle"),
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile(base + ".khensu"),
        "*.khensu");
    juce::Component::SafePointer<RenderTreePanel> self(this);
    const auto sid = juce::String(s->id), sname = juce::String(s->name), source = controller_.activeSourcePath();
    chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                              juce::FileBrowserComponent::warnAboutOverwriting,
                          [self, sid, sname, source, branch](const juce::FileChooser& fc) {
                              if (self == nullptr) return;
                              auto file = fc.getResult();
                              if (file == juce::File()) return;
                              if (!file.hasFileExtension(".khensu")) file = file.withFileExtension(".khensu");
                              juce::DynamicObject::Ptr body = new juce::DynamicObject();
                              body->setProperty(apif::BundleExportRequest::session_id, sid);
                              body->setProperty(apif::BundleExportRequest::output_path, file.getFullPathName());
                              body->setProperty(apif::BundleExportRequest::session_name, sname);
                              body->setProperty(apif::BundleExportRequest::branch, branch);
                              body->setProperty(apif::BundleExportRequest::include_audio, true);
                              juce::Array<juce::var> sources;
                              if (source.isNotEmpty()) sources.add(source);
                              body->setProperty(apif::BundleExportRequest::source_paths, juce::var(sources));
                              const juce::var bodyVar(body.get());
                              self->setStatus(TRANS("Exporting bundle..."));
                              self->controller_.runLongInBackground([self, &work = self->controller_, bodyVar] {
                                  auto result = ipc::HttpServiceBridge{}.postCollab("/bundle/export", bodyVar);
                                  postIfCurrent(self, work, [result](RenderTreePanel& panel) {
                                      if (result.is_err()) {
                                          panel.setStatus(TRANS("Export failed: ") +
                                                          serviceErrorLine(result.error()));
                                          return;
                                      }
                                      panel.setStatus(
                                          TRANS("Exported ") +
                                          juce::File(result.value()[apif::BundleExportResponse::output_path]
                                                         .toString())
                                              .getFileName());
                                  }, [](RenderTreePanel& panel) { panel.setStatus({}); }); // reset busy state first
                              });
                          });
}

} // namespace khensu
