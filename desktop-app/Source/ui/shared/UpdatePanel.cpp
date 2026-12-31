// desktop-app/Source/ui/shared/UpdatePanel.cpp
#include "UpdatePanel.h"
#include "KhensuLookAndFeel.h"
#include "ReducedMotion.h"

namespace khensu {
namespace {
constexpr int kPad = 16;
constexpr int kHeaderH = 52; // title + version line
constexpr int kStatusH = 34; // status text, two lines at most
constexpr int kProgressH = 16;
constexpr int kBulletIndent = 14;

juce::Font titleFont() { return KhensuTheme::uiFont(type::large, juce::Font::bold); }
} // namespace

// ---------------------------------------------------------------------------
// The "what changed" list
// ---------------------------------------------------------------------------
void UpdatePanel::ChangeList::setLines(const std::vector<update_notice::ChangeLine>* lines)
{
    lines_ = lines;
    rows_.clear();
}

juce::AttributedString UpdatePanel::ChangeList::textFor(const update_notice::ChangeLine& line) const
{
    using Kind = update_notice::ChangeLine::Kind;
    juce::AttributedString text;
    text.setWordWrap(juce::AttributedString::byWord);
    text.setJustification(juce::Justification::topLeft);
    switch (line.kind) {
    case Kind::Release:
        text.append(line.text, KhensuTheme::uiFont(type::body, juce::Font::bold), KhensuTheme::textPrimary);
        break;
    case Kind::Section:
        text.append(line.text, KhensuTheme::uiFont(type::caption, juce::Font::bold), KhensuTheme::textAccent);
        break;
    case Kind::Summary:
        text.append(line.text, KhensuTheme::bodyFont(type::body), KhensuTheme::textSecondary);
        break;
    case Kind::More:
        text.append(line.text, KhensuTheme::bodyFont(type::caption), KhensuTheme::textTertiary);
        break;
    case Kind::Bullet:
        if (line.lead.isNotEmpty())
            text.append(line.lead + ": ", KhensuTheme::uiFont(type::body, juce::Font::bold), KhensuTheme::textPrimary);
        text.append(line.text, KhensuTheme::bodyFont(type::body), KhensuTheme::textPrimary);
        break;
    }
    return text;
}

int UpdatePanel::ChangeList::layoutFor(int width)
{
    using Kind = update_notice::ChangeLine::Kind;
    rows_.clear();
    if (lines_ == nullptr || width <= kBulletIndent + 20) return 0;
    int y = 0;
    for (size_t i = 0; i < lines_->size(); ++i) {
        const auto& line = (*lines_)[i];
        // Space above a heading (not above the first line).
        if (i > 0 && (line.kind == Kind::Release || line.kind == Kind::Section))
            y += line.kind == Kind::Release ? 12 : 8;
        Row row;
        row.bullet = line.kind == Kind::Bullet;
        row.indent = row.bullet ? kBulletIndent : 0;
        row.layout.createLayout(textFor(line), static_cast<float>(width - row.indent));
        row.y = y;
        y += juce::roundToInt(std::ceil(row.layout.getHeight())) + (row.bullet ? 5 : 4);
        rows_.push_back(std::move(row));
    }
    return y;
}

void UpdatePanel::ChangeList::paint(juce::Graphics& g)
{
    // The theme is read here, at paint time: layouts are rebuilt on a theme
    // change by the owner's resized(), and the bullet dots follow at once.
    const auto clip = g.getClipBounds();
    for (const auto& row : rows_) {
        const auto h = juce::roundToInt(std::ceil(row.layout.getHeight()));
        if (row.y + h < clip.getY() || row.y > clip.getBottom()) continue;
        if (row.bullet) {
            g.setColour(KhensuTheme::textTertiary);
            g.fillEllipse(3.0f, static_cast<float>(row.y) + 7.0f, 4.0f, 4.0f);
        }
        row.layout.draw(g, juce::Rectangle<float>(static_cast<float>(row.indent), static_cast<float>(row.y),
                                                  static_cast<float>(getWidth() - row.indent), static_cast<float>(h)));
    }
}

// ---------------------------------------------------------------------------
// The panel
// ---------------------------------------------------------------------------
UpdatePanel::UpdatePanel()
{
    setTitle(TRANS("Update available"));
    setFocusContainerType(FocusContainerType::focusContainer);
    list_.setLines(&lines_);
    viewport_.setViewedComponent(&list_, false);
    viewport_.setScrollBarsShown(true, false);
    viewport_.setScrollBarThickness(8);
    viewport_.setTitle(TRANS("What changed"));
    addAndMakeVisible(viewport_);

    status_.setFont(KhensuTheme::bodyFont(type::caption));
    status_.setJustificationType(juce::Justification::centredLeft);
    status_.setMinimumHorizontalScale(1.0f);
    addAndMakeVisible(status_);

    skip_.setTooltip(TRANS("Do not offer this version again. A later release is offered as usual."));
    skip_.onClick = [this] {
        if (onSkip) onSkip();
    };
    later_.setTooltip(TRANS("Close this for now. It is offered again the next time Khensu starts."));
    later_.onClick = [this] {
        if (onLater) onLater();
    };
    secondary_.onClick = [this] {
        if (stage_ == Stage::Downloading) {
            if (onCancel) onCancel();
        } else if (onOpenPage) {
            onOpenPage();
        }
    };
    primary_.onClick = [this] { runPrimary(); };
    button_role::markPrimary(primary_, true);
    close_.setTitle(TRANS("Close the update notice"));
    close_.setTooltip(TRANS("Close - the update is offered again next time"));
    close_.onClick = [this] {
        if (onLater) onLater();
    };
    for (auto* b : {&skip_, &later_, &secondary_, &primary_, &close_})
        addAndMakeVisible(*b);
    applyStage();
    setSize(kWidth, kMinHeight);
}

void UpdatePanel::showUpdate(const ipc::HttpServiceBridge::UpdateCheckResult& update, update_notice::Offer offer)
{
    version_ = update.latestVersion;
    headline_ = update_notice::headline(update);
    versionLine_ = update_notice::versionLine(update);
    lines_ = update_notice::changeLines(update);
    offer_ = offer;
    waiting_ = false;
    progress_ = -1.0;
    setDescription(headline_ + ". " + versionLine_);
    if (update.installerReady() && offer == update_notice::Offer::DownloadAndInstall) {
        stage_ = Stage::Ready;
    } else if (update.downloadState == "downloading" && offer == update_notice::Offer::DownloadAndInstall) {
        stage_ = Stage::Downloading;
        progress_ = update_notice::progressFraction(update.downloadedBytes, update.downloadTotal);
        shownProgress_ = juce::jmax(0.0, progress_);
        status_.setText(TRANS("Downloading") + " " +
                            update_notice::progressText(update.downloadedBytes, update.downloadTotal),
                        juce::dontSendNotification);
    } else {
        stage_ = Stage::Offer;
    }
    if (stage_ == Stage::Offer) {
        juce::String line;
        if (offer == update_notice::Offer::DownloadAndInstall) {
            line = TRANS("Nothing is downloaded until you choose to.");
            if (update.downloadSize > 0)
                line = TRANS("The installer is") + " " + update_notice::megabytes(update.downloadSize) + ". " + line;
        } else if (offer == update_notice::Offer::OpenReleasePage) {
            line = update.downloadUrl.isNotEmpty() && !update.downloadVerifiable
                       ? TRANS("This release publishes no checksum for its installer, so Khensu will not download it "
                               "for you. Get it from the release page.")
                       : TRANS("This copy was not installed by the Khensu installer, so it does not update itself. "
                               "The release page has the installer.");
        }
        status_.setText(line, juce::dontSendNotification);
    }
    applyStage();
    resized();
    repaint();
}

void UpdatePanel::setDownloading(juce::int64 done, juce::int64 total, double bytesPerSecond)
{
    const bool started = stage_ != Stage::Downloading;
    stage_ = Stage::Downloading;
    waiting_ = false;
    progress_ = update_notice::progressFraction(done, total);
    if (started || ui::motion::reduced()) shownProgress_ = juce::jmax(0.0, progress_);
    auto text = TRANS("Downloading") + " " + update_notice::progressText(done, total);
    if (const auto speed = update_notice::speedText(bytesPerSecond); speed.isNotEmpty()) {
        text << "\n" << speed;
        if (const auto left = update_notice::timeLeftText(done, total, bytesPerSecond); left.isNotEmpty())
            text << " - " << left;
    }
    status_.setText(text, juce::dontSendNotification);
    if (started) applyStage(); // the buttons change once, not on every poll
    repaint();
}

void UpdatePanel::setReady()
{
    stage_ = Stage::Ready;
    waiting_ = false;
    progress_ = 1.0;
    status_.setText(TRANS("Downloaded and checked. Khensu Mixing closes, installs") + " " + version_ + " " +
                        TRANS("and opens again."),
                    juce::dontSendNotification);
    applyStage();
    repaint();
}

void UpdatePanel::setFailed(const juce::String& reason)
{
    stage_ = Stage::Failed;
    waiting_ = false;
    progress_ = -1.0;
    status_.setText(reason.isNotEmpty() ? reason : TRANS("The download did not finish."), juce::dontSendNotification);
    applyStage();
    repaint();
}

void UpdatePanel::setWaiting(const juce::String& why)
{
    stage_ = Stage::Ready;
    waiting_ = true;
    progress_ = 1.0;
    status_.setText(why, juce::dontSendNotification);
    applyStage();
    repaint();
}

void UpdatePanel::runPrimary()
{
    switch (stage_) {
    case Stage::Offer:
        if (offer_ == update_notice::Offer::DownloadAndInstall) {
            if (onDownload) onDownload();
        } else if (onOpenPage) {
            onOpenPage();
        }
        break;
    case Stage::Failed:
        if (onDownload) onDownload();
        break;
    case Stage::Ready:
        if (onRestart) onRestart();
        break;
    case Stage::Downloading:
        break;
    }
}

void UpdatePanel::applyStage()
{
    const bool canDownload = offer_ == update_notice::Offer::DownloadAndInstall;
    status_.setColour(juce::Label::textColourId, stage_ == Stage::Failed ? KhensuTheme::accentRed
                                                 : waiting_              ? KhensuTheme::accentAmber
                                                                         : KhensuTheme::textSecondary);
    switch (stage_) {
    case Stage::Offer:
        skip_.setVisible(true);
        later_.setVisible(true);
        secondary_.setVisible(false);
        primary_.setVisible(offer_ != update_notice::Offer::Nothing);
        primary_.setButtonText(canDownload ? TRANS("Install now") : TRANS("Open release page"));
        primary_.setTooltip(canDownload
                                ? TRANS("Downloads the installer, checks it against the published SHA-256 and "
                                        "then offers to install it. Nothing installs until you choose to restart.")
                                : TRANS("Opens the release on GitHub in your browser"));
        break;
    case Stage::Downloading:
        skip_.setVisible(false);
        later_.setVisible(false);
        primary_.setVisible(false);
        secondary_.setVisible(true);
        secondary_.setButtonText(TRANS("Cancel"));
        secondary_.setTooltip(TRANS("Stop the download. What was downloaded is removed."));
        break;
    case Stage::Ready:
        skip_.setVisible(false);
        later_.setVisible(true);
        secondary_.setVisible(false);
        primary_.setVisible(true);
        primary_.setButtonText(waiting_ ? TRANS("Check again and install") : TRANS("Install and restart"));
        primary_.setTooltip(TRANS("Closes Khensu Mixing, installs the update and opens the new version"));
        break;
    case Stage::Failed:
        skip_.setVisible(false);
        later_.setVisible(true);
        secondary_.setVisible(true);
        secondary_.setButtonText(TRANS("Open release page"));
        secondary_.setTooltip(TRANS("Opens the release on GitHub in your browser"));
        primary_.setVisible(canDownload);
        primary_.setButtonText(TRANS("Try again"));
        primary_.setTooltip(TRANS("Start the download again"));
        break;
    }
    updateAnimation();
    resized();
}

void UpdatePanel::updateAnimation()
{
    const bool move = stage_ == Stage::Downloading && isVisible() && !ui::motion::reduced();
    if (move && !isTimerRunning())
        startTimerHz(30);
    else if (!move && isTimerRunning())
        stopTimer();
}

void UpdatePanel::timerCallback()
{
    if (ui::motion::reduced()) {
        stopTimer();
        shownProgress_ = juce::jmax(0.0, progress_);
    } else {
        sheen_ = std::fmod(sheen_ + 1.0f / 54.0f, 1.0f); // one pass every 1.8 s
        shownProgress_ += (juce::jmax(0.0, progress_) - shownProgress_) * 0.18;
    }
    repaint(progressBounds().expanded(2));
}

juce::Rectangle<int> UpdatePanel::progressBounds() const
{
    auto b = getLocalBounds().reduced(kPad);
    b.removeFromBottom(KhensuTheme::buttonHSmall + KhensuTheme::sp2 + kStatusH + KhensuTheme::sp1);
    return b.removeFromBottom(kProgressH);
}

int UpdatePanel::preferredHeight(int maxHeight) const
{
    // The list is laid out by resized(); measure with the same width.
    auto& list = const_cast<ChangeList&>(list_);
    const int listH = list.layoutFor(kWidth - kPad * 2 - viewport_.getScrollBarThickness() - 2);
    const int chrome = kPad * 2 + kHeaderH + KhensuTheme::sp2 * 3 + kProgressH + kStatusH + KhensuTheme::sp1 +
                       KhensuTheme::buttonHSmall;
    return juce::jlimit(kMinHeight, juce::jmax(kMinHeight, juce::jmin(kMaxHeight, maxHeight)), chrome + listH);
}

void UpdatePanel::paint(juce::Graphics& g)
{
    KhensuLookAndFeel::drawGlassPanel(g, getLocalBounds(), GlassPanelVariant::Raised);
    auto b = getLocalBounds().reduced(kPad);
    auto header = b.removeFromTop(kHeaderH);
    header.removeFromRight(KhensuTheme::buttonHSmall + KhensuTheme::sp2);
    g.setColour(KhensuTheme::textPrimary);
    g.setFont(titleFont());
    g.drawFittedText(headline_, header.removeFromTop(28), juce::Justification::centredLeft, 1, 0.8f);
    g.setColour(KhensuTheme::textSecondary);
    g.setFont(KhensuTheme::bodyFont(type::caption));
    g.drawFittedText(versionLine_, header, juce::Justification::centredLeft, 1, 0.8f);

    // The progress bar: a track always (it marks where the bar will be), the
    // fill only while a download runs or is done.
    const auto bar = progressBounds().toFloat();
    if (stage_ == Stage::Downloading || stage_ == Stage::Ready) paintProgress(g, bar);
}

// A glass tube: a recessed track, liquid in the accent colour with a lit top
// and a highlight that travels along it while bytes arrive, and a bright rim.
void UpdatePanel::paintProgress(juce::Graphics& g, juce::Rectangle<float> bar) const
{
    const float radius = bar.getHeight() * 0.5f;
    const auto white = KhensuTheme::specularWhite();
    g.setGradientFill(juce::ColourGradient::vertical(KhensuTheme::bgBase.darker(0.35f).withAlpha(0.85f), bar.getY(),
                                                     KhensuTheme::bgRaised.withAlpha(0.55f), bar.getBottom()));
    g.fillRoundedRectangle(bar, radius);

    const double shown = stage_ == Stage::Ready ? 1.0 : shownProgress_;
    if (shown > 0.0) {
        const auto inner = bar.reduced(1.5f);
        const float innerRadius = inner.getHeight() * 0.5f;
        const auto liquid = inner.withWidth(
            juce::jmax(inner.getHeight(), inner.getWidth() * static_cast<float>(juce::jmin(1.0, shown))));
        const juce::Colour accent = KhensuTheme::accentTeal;
        const juce::Graphics::ScopedSaveState state(g);
        juce::Path shape;
        shape.addRoundedRectangle(liquid, innerRadius);
        g.reduceClipRegion(shape);
        g.setGradientFill(juce::ColourGradient::vertical(accent.brighter(0.25f), liquid.getY(), accent.darker(0.25f),
                                                         liquid.getBottom()));
        g.fillRect(liquid);
        if (isTimerRunning()) {
            const float w = juce::jmax(40.0f, inner.getWidth() * 0.18f);
            const float x = inner.getX() - w + (inner.getWidth() + w) * sheen_;
            juce::ColourGradient glint(white.withAlpha(0.0f), x, 0.0f, white.withAlpha(0.0f), x + w, 0.0f, false);
            glint.addColour(0.5, white.withAlpha(0.35f));
            g.setGradientFill(glint);
            g.fillRect(liquid);
        }
        g.setColour(white.withAlpha(0.28f));
        g.fillRoundedRectangle(
            liquid.reduced(innerRadius * 0.5f, 0.0f).withHeight(liquid.getHeight() * 0.38f).translated(0.0f, 1.0f),
            liquid.getHeight() * 0.19f);
    }
    g.setColour(white.withAlpha(0.16f));
    g.drawRoundedRectangle(bar.reduced(0.5f), radius, 1.0f);
}

void UpdatePanel::resized()
{
    auto b = getLocalBounds().reduced(kPad);
    auto header = b.removeFromTop(kHeaderH);
    close_.setBounds(header.removeFromRight(KhensuTheme::buttonHSmall).removeFromTop(KhensuTheme::buttonHSmall));
    b.removeFromTop(KhensuTheme::sp2);

    auto buttons = b.removeFromBottom(KhensuTheme::buttonHSmall);
    b.removeFromBottom(KhensuTheme::sp2);
    status_.setBounds(b.removeFromBottom(kStatusH));
    b.removeFromBottom(KhensuTheme::sp1);
    b.removeFromBottom(kProgressH); // painted (progressBounds)
    b.removeFromBottom(KhensuTheme::sp2);

    viewport_.setBounds(b);
    const int listW = juce::jmax(40, b.getWidth() - viewport_.getScrollBarThickness() - 2);
    list_.setSize(listW, juce::jmax(1, list_.layoutFor(listW)));

    const auto widthOf = [](const juce::TextButton& button) {
        return juce::jmax(
            72,
            juce::GlyphArrangement::getStringWidthInt(KhensuTheme::bodyFont(type::body), button.getButtonText()) + 28);
    };
    if (primary_.isVisible()) {
        primary_.setBounds(buttons.removeFromRight(widthOf(primary_)));
        buttons.removeFromRight(KhensuTheme::sp2);
    }
    if (secondary_.isVisible()) {
        secondary_.setBounds(buttons.removeFromRight(widthOf(secondary_)));
        buttons.removeFromRight(KhensuTheme::sp2);
    }
    if (skip_.isVisible()) {
        skip_.setBounds(buttons.removeFromLeft(widthOf(skip_)));
        buttons.removeFromLeft(KhensuTheme::sp2);
    }
    if (later_.isVisible()) later_.setBounds(buttons.removeFromLeft(widthOf(later_)));
}

} // namespace khensu
