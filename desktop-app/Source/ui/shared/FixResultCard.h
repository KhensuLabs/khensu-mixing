// desktop-app/Source/ui/shared/FixResultCard.h
// AUD-UX-002: the result of one fix, inside its row in the issue queue -
// before / after / target, side effects, the processing, the file, and the
// actions on it: Hear A/B (the card's one primary), Hear the change, the
// difference charts, Show file, Undo, and Stronger / Gentler when the fix
// helped without clearing the finding. Says what FixCardModel.h decided;
// the owner acts.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include <functional>
#include <vector>
#include "ButtonRole.h"
#include "FixCardModel.h"
#include "KhensuTheme.h"

namespace khensu {

class FixResultCard final : public juce::Component {
  public:
    static constexpr int kDifferenceH = 170;

    std::function<void()> onHearAb, onHearChange, onToggleDifference, onShowFile, onUndo, onStronger, onGentler,
        onCheckAgain;

    FixResultCard()
    {
        const auto add = [this](juce::TextButton& b, const juce::String& tip,
                                std::function<void()> FixResultCard::* action) {
            b.setTooltip(tip);
            b.onClick = [this, action] {
                if (this->*action) (this->*action)();
            };
            addChildComponent(b);
        };
        add(hearAb_,
            TRANS("Play the current version (B) against the original (A), loudness-matched; each click flips "
                  "sides at the same position (B)"),
            &FixResultCard::onHearAb);
        add(hearChange_,
            TRANS("Loop the parts of the track the last version changed, loudness-matched (B switches A/B)"),
            &FixResultCard::onHearChange);
        add(difference_,
            TRANS("What the current version changed against the original, measured: tone and loudness over time"),
            &FixResultCard::onToggleDifference);
        add(showFile_, TRANS("Show the fixed file in its folder"), &FixResultCard::onShowFile);
        add(undo_, {}, &FixResultCard::onUndo);
        add(stronger_, TRANS("Render half the move again on top of this version"), &FixResultCard::onStronger);
        add(gentler_, TRANS("Step back to the version before the fix and render half of it"),
            &FixResultCard::onGentler);
        add(checkAgain_, TRANS("Re-analyze the current version and compare it with the original"),
            &FixResultCard::onCheckAgain);
        button_role::markPrimary(hearAb_);
        setTitle(TRANS("Fix result"));
    }

    struct Actions {
        bool ab = false; ///< there is an A/B to play
        bool canUndo = false;
        bool busy = false; ///< a fix is rendering
        bool differenceShown = false;
        juce::String abLabel;
    };

    void setModel(fix_card::Model m, const Actions& a)
    {
        model_ = std::move(m);
        const bool checked =
            model_.verdict != fix_card::Verdict::Checking && model_.verdict != fix_card::Verdict::NotChecked;
        const bool improved = model_.verdict == fix_card::Verdict::Improved;
        hearAb_.setVisible(a.ab);
        hearAb_.setButtonText(a.abLabel);
        hearChange_.setVisible(checked && model_.verdict != fix_card::Verdict::NoChange);
        difference_.setVisible(checked);
        difference_.setButtonText(a.differenceShown ? TRANS("Hide curves") : TRANS("Show curves"));
        stronger_.setVisible(improved && model_.isCurrent);
        gentler_.setVisible(improved && model_.isCurrent && a.canUndo);
        stronger_.setEnabled(!a.busy);
        gentler_.setEnabled(!a.busy);
        checkAgain_.setVisible(model_.verdict == fix_card::Verdict::NotChecked);
        showFile_.setVisible(model_.path.isNotEmpty());
        undo_.setVisible(true);
        undo_.setEnabled(model_.isCurrent && a.canUndo && !a.busy);
        undo_.setTooltip(model_.isCurrent
                             ? TRANS("Take this fix out: the version before it is current again, and the issue reopens")
                             : TRANS("A later version is built on this fix. Undo that one first, or pick a "
                                     "version in Mix / Master > Versions."));
        differenceShown_ = a.differenceShown;
        setDescription(fix_card::headline(model_) + ". " + model_.note);
        resized();
        repaint();
    }
    const fix_card::Model& model() const noexcept { return model_; }

    /// The measured-difference charts, owned by the panel (one for all cards);
    /// null takes them out.
    void hostDifference(juce::Component* view)
    {
        hosted_ = view;
        if (view != nullptr) addAndMakeVisible(view);
        resized();
    }
    juce::TextButton& undoButtonForTesting() noexcept { return undo_; }
    juce::TextButton& abButtonForTesting() noexcept { return hearAb_; }

    int preferredHeight(int width) const
    {
        int h = 2 * kPad + kHeadH;
        if (hasNumbers()) h += kNumbersH;
        h += noteLines(width) * kLineH;
        h += factLines() * kLineH;
        h += KhensuTheme::sp2 + rowsOfButtons(width) * (KhensuTheme::buttonHSmall + kGap) - kGap;
        if (differenceShown_) h += KhensuTheme::sp2 + kDifferenceH;
        return h;
    }

    void paint(juce::Graphics& g) override
    {
        const auto frame = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(KhensuTheme::bgBase.withAlpha(0.55f));
        g.fillRoundedRectangle(frame, KhensuTheme::radiusInset);
        g.setColour(KhensuTheme::borderSubtle);
        g.drawRoundedRectangle(frame, KhensuTheme::radiusInset, 1.0f);

        auto b = getLocalBounds().reduced(kPad);
        auto head = b.removeFromTop(kHeadH);
        // Green = it worked. Anything else stays neutral: severity colours
        // mean severity, and the row above already carries the finding's.
        const bool fixed = model_.verdict == fix_card::Verdict::Fixed;
        g.setColour(fixed ? KhensuTheme::accentGreen : KhensuTheme::textSecondary);
        g.fillEllipse(head.removeFromLeft(14).withSizeKeepingCentre(8, 8).toFloat());
        g.setColour(KhensuTheme::textPrimary);
        g.setFont(KhensuTheme::bodyFont(type::body).boldened());
        g.drawFittedText(model_.state, head, juce::Justification::centredLeft, 1);

        if (hasNumbers()) {
            auto numbers = b.removeFromTop(kNumbersH);
            const int cells = model_.target.isEmpty() ? 2 : 3;
            const int w = juce::jmin(190, numbers.getWidth() / cells);
            cell(g, numbers.removeFromLeft(w), model_.measure + " " + TRANS("before"), model_.before,
                 KhensuTheme::textSecondary);
            cell(g, numbers.removeFromLeft(w), TRANS("After"), model_.after, KhensuTheme::textPrimary);
            if (cells == 3)
                cell(g, numbers.removeFromLeft(w), TRANS("Target"), model_.target, KhensuTheme::textSecondary);
        }
        if (model_.note.isNotEmpty()) {
            const int lines = noteLines(getWidth());
            g.setColour(KhensuTheme::textPrimary);
            g.setFont(KhensuTheme::bodyFont(type::body));
            g.drawFittedText(model_.note, b.removeFromTop(lines * kLineH), juce::Justification::centredLeft, lines,
                             1.0f);
        }
        if (model_.sideEffects.isNotEmpty())
            fact(g, b.removeFromTop(kLineH), TRANS("Side effects"), model_.sideEffects);
        if (model_.what.isNotEmpty()) fact(g, b.removeFromTop(kLineH), TRANS("Processing"), model_.what);
        if (model_.path.isNotEmpty()) {
            const juce::File f(model_.path);
            fact(g, b.removeFromTop(kLineH), TRANS("File"),
                 f.getParentDirectory().getFileName() + juce::File::getSeparatorString() + f.getFileName());
        }
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced(kPad);
        if (differenceShown_ && hosted_ != nullptr) {
            hosted_->setBounds(b.removeFromBottom(kDifferenceH));
            b.removeFromBottom(KhensuTheme::sp2);
        }
        const int rows = rowsOfButtons(getWidth());
        auto area = b.removeFromBottom(rows * (KhensuTheme::buttonHSmall + kGap) - kGap);
        flow(area.getWidth(), [&](juce::TextButton& button, int x, int row, int w) {
            button.setBounds(area.getX() + x, area.getY() + row * (KhensuTheme::buttonHSmall + kGap), w,
                             KhensuTheme::buttonHSmall);
        });
    }

  private:
    static constexpr int kPad = 12;
    static constexpr int kHeadH = 22;
    static constexpr int kNumbersH = 42;
    static constexpr int kLineH = 18;
    static constexpr int kGap = 6;

    bool hasNumbers() const { return model_.measure.isNotEmpty(); }
    int factLines() const
    {
        return (model_.sideEffects.isNotEmpty() ? 1 : 0) + (model_.what.isNotEmpty() ? 1 : 0) +
               (model_.path.isNotEmpty() ? 1 : 0);
    }
    int noteLines(int width) const
    {
        if (model_.note.isEmpty()) return 0;
        const int w = juce::jmax(1, width - 2 * kPad);
        const float text = juce::GlyphArrangement::getStringWidth(KhensuTheme::bodyFont(type::body), model_.note);
        // 0.92: words break before the edge.
        return juce::jlimit(1, 3, static_cast<int>(std::ceil(text / (0.92f * static_cast<float>(w)))));
    }
    static int widthOf(const juce::TextButton& b)
    {
        return juce::GlyphArrangement::getStringWidthInt(KhensuTheme::bodyFont(type::body), b.getButtonText()) + 28;
    }
    /// Places the visible buttons left to right, wrapping; returns the rows.
    int flow(int width, const std::function<void(juce::TextButton&, int x, int row, int w)>& place) const
    {
        auto& self = const_cast<FixResultCard&>(*this);
        int x = 0, row = 0;
        for (auto* b : {&self.hearAb_, &self.hearChange_, &self.stronger_, &self.gentler_, &self.checkAgain_,
                        &self.difference_, &self.showFile_, &self.undo_}) {
            if (!b->isVisible()) continue;
            const int w = widthOf(*b);
            if (x > 0 && x + w > width) {
                x = 0;
                ++row;
            }
            if (place) place(*b, x, row, juce::jmin(w, width));
            x += w + kGap;
        }
        return row + 1;
    }
    int rowsOfButtons(int width) const { return flow(juce::jmax(1, width - 2 * kPad), nullptr); }

    static void cell(juce::Graphics& g, juce::Rectangle<int> area, const juce::String& label, const juce::String& value,
                     juce::Colour valueColour)
    {
        g.setColour(KhensuTheme::textTertiary);
        g.setFont(KhensuTheme::labelFont(type::caption));
        g.drawFittedText(label, area.removeFromTop(16), juce::Justification::centredLeft, 1);
        g.setColour(valueColour);
        g.setFont(KhensuTheme::numericFont(KhensuTheme::kFontBody));
        g.drawFittedText(value, area.removeFromTop(20), juce::Justification::centredLeft, 1);
    }
    static void fact(juce::Graphics& g, juce::Rectangle<int> line, const juce::String& label, const juce::String& text)
    {
        g.setFont(KhensuTheme::labelFont(type::caption));
        g.setColour(KhensuTheme::textTertiary);
        g.drawText(label, line.removeFromLeft(84), juce::Justification::centredLeft, true);
        g.setColour(KhensuTheme::textSecondary);
        g.drawFittedText(text, line, juce::Justification::centredLeft, 1);
    }

    fix_card::Model model_;
    bool differenceShown_ = false;
    juce::Component* hosted_ = nullptr; // the panel's, only while this card shows it
    juce::TextButton hearAb_{TRANS("Hear A/B")};
    juce::TextButton hearChange_{TRANS("Hear the change")};
    juce::TextButton difference_{TRANS("Show curves")};
    juce::TextButton showFile_{TRANS("Show file")};
    juce::TextButton undo_{TRANS("Undo")};
    juce::TextButton stronger_{TRANS("Stronger")};
    juce::TextButton gentler_{TRANS("Gentler")};
    juce::TextButton checkAgain_{TRANS("Check again")};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FixResultCard)
};

} // namespace khensu
