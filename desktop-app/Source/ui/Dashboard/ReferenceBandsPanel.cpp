// desktop-app/Source/ui/Dashboard/ReferenceBandsPanel.cpp
#include "ReferenceBandsPanel.h"
#include "../../IAppController.h"
#include "../shared/KhensuTheme.h"
#include "../shared/VizMaps.h"
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/ipc/generated/ApiSchema.h>
#include <cmath>

namespace khensu {

namespace af = api::fields; // generated service field names (ApiSchema.h)

namespace {
juce::String hzText(float hz)
{
    return hz >= 1000.0f ? juce::String(hz / 1000.0f, hz >= 10000.0f ? 0 : 1) + " kHz"
                         : juce::String(juce::roundToInt(hz)) + " Hz";
}

juce::String signedDb(float v) { return (v >= 0.0f ? "+" : "") + juce::String(v, 1) + " dB"; }
} // namespace

ReferenceBandsPanel::Data ReferenceBandsPanel::parse(const juce::var& v)
{
    Data d;
    d.toleranceDb = static_cast<float>(static_cast<double>(v[af::ReferenceCompareResponse::tolerance_db]));
    d.matchPercent = static_cast<float>(static_cast<double>(v[af::ReferenceCompareResponse::match_percent]));
    if (!(d.toleranceDb > 0.0f)) d.toleranceDb = 3.0f;
    if (auto* arr = v[af::ReferenceCompareResponse::bands].getArray())
        for (const auto& b : *arr) {
            const auto num = [&b](const char* key) { return static_cast<float>(static_cast<double>(b[key])); };
            Band band;
            band.loHz = num(af::ReferenceCompareBand::lo_hz);
            band.hiHz = num(af::ReferenceCompareBand::hi_hz);
            band.toneDb = num(af::ReferenceCompareBand::tone_delta_db);
            band.widthDb = num(af::ReferenceCompareBand::width_delta_db);
            band.punchDb = num(af::ReferenceCompareBand::punch_delta_db);
            band.mixCorrelation = num(af::ReferenceCompareBand::mix_correlation);
            band.refCorrelation = num(af::ReferenceCompareBand::ref_correlation);
            if (band.hiHz > band.loHz && band.loHz > 0.0f) d.bands.push_back(band);
        }
    return d;
}

juce::String ReferenceBandsPanel::summary(const Data& d)
{
    if (d.bands.empty()) return {};
    int outside = 0;
    const Band* worst = nullptr;
    for (const auto& b : d.bands)
        if (std::abs(b.toneDb) > d.toleranceDb) {
            ++outside;
            if (worst == nullptr || std::abs(b.toneDb) > std::abs(worst->toneDb)) worst = &b;
        }
    juce::String s = TRANS("Match") + " " + juce::String(juce::roundToInt(d.matchPercent)) + "%";
    if (outside == 0)
        return s + " - " + TRANS("every band within") + " +-" + juce::String(juce::roundToInt(d.toleranceDb)) + " dB";
    s << " - " << juce::String(outside) << " " << TRANS("of") << " " << juce::String(static_cast<int>(d.bands.size()))
      << " " << TRANS("bands outside") << " +-" << juce::String(juce::roundToInt(d.toleranceDb)) << " dB";
    if (worst != nullptr)
        s << " (" << (worst->toneDb > 0.0f ? TRANS("hot") : TRANS("shy")) << " " << TRANS("at") << " "
          << hzText(worst->loHz) << "-" << hzText(worst->hiHz) << ")";
    return s;
}

ReferenceBandsPanel::ReferenceBandsPanel(IAppController& c) : PanelCard(c, TRANS("Reference by Band"))
{
    setExplainer(TRANS("Reference by Band"),
                 TRANS("Your mix against the session's reference, octave by octave. Tone: tonal balance "
                       "(level removed) - inside the shaded +-3 dB band counts as matched. Width: side-to-mid "
                       "ratio, up = wider than the reference. Punch: the band's peak-to-average level, down = "
                       "more compressed than the reference. Mono: the mix's left/right correlation per band; "
                       "red below 0 cancels in mono. Match % is 100 minus 10 x the average tone gap from 40 Hz "
                       "to 16 kHz - a summary, not a grade. Load the reference on Reference Compare."));
    compareButton_.setTooltip(TRANS("Compare the mix with the session's reference, band by band."));
    compareButton_.onClick = [this] { runAnalysis(); };
    addAndMakeVisible(compareButton_);
    run_.onRetry([this] { runAnalysis(); });
    run_.setIdle(TRANS("Load a reference on Reference Compare, then compare."));
}

void ReferenceBandsPanel::runAnalysis()
{
    const auto* s = controller_.getActiveSession();
    if (s == nullptr || s->files.empty()) {
        run_.setIdle(TRANS("No active session."));
        autoScan_.finish();
        return;
    }
    const juce::String ref = controller_.analysis().getReferenceTrack();
    if (ref.isEmpty() || !juce::File(ref).existsAsFile()) {
        run_.setIdle(TRANS("Load a reference on Reference Compare, then compare."));
        autoScan_.finish();
        return;
    }
    const juce::String target(s->files[0].path);
    FetchOptions options;
    options.onSettled = [this] { autoScan_.finish(); };
    options.failedText = TRANS("Comparison failed.");
    fetchThenPublish(
        *this, controller_, run_, TRANS("Comparing band by band..."),
        [target, ref] {
            juce::DynamicObject::Ptr body = new juce::DynamicObject();
            body->setProperty(af::ReferenceCompareRequest::target_path, target);
            body->setProperty(af::ReferenceCompareRequest::reference_path, ref);
            return ipc::HttpServiceBridge{}.postAnalyzeJson(khensu::api::routes::post_analyze_reference_compare.path, juce::var(body.get()));
        },
        [](ReferenceBandsPanel& self, const juce::var& v) -> juce::String {
            self.controller_.analysis().recordScanResult("reference_compare", v); // WF-14
            self.data_ = parse(v);
            self.repaint();
            return summary(self.data_);
        },
        std::move(options));
}

void ReferenceBandsPanel::paint(juce::Graphics& g)
{
    PanelCard::paint(g);
    if (!run_.showsResult() || data_.bands.empty()) {
        if (!run_.hasError())
            drawEmptyState(g, TRANS("No band comparison yet"),
                           TRANS("Load a reference on Reference Compare, then compare."), 28);
        return;
    }
    auto b = bodyArea();
    b.removeFromTop(28);
    const int labelW = 46;
    auto freqRow = b.removeFromBottom(14);
    freqRow.removeFromLeft(labelW);
    plotArea_ = b.withTrimmedLeft(labelW).toFloat();

    const int n = static_cast<int>(data_.bands.size());
    const float cellW = plotArea_.getWidth() / static_cast<float>(n);
    // Rows: tone (tallest), width, punch, mono. Each is a bar per band around
    // a zero line; the colour says direction (VIS-2 diverging map), not
    // severity - except mono, where below 0 cancels and is red.
    struct Row {
        const char* label;
        float weight, fullScale;
        bool tolerance;
    };
    const Row rows[] = {{NEEDS_TRANS("Tone"), 2.0f, 9.0f, true},
                        {NEEDS_TRANS("Width"), 1.0f, 12.0f, false},
                        {NEEDS_TRANS("Punch"), 1.0f, 6.0f, false},
                        {NEEDS_TRANS("Mono"), 0.8f, 1.0f, false}};
    float totalWeight = 0.0f;
    for (const auto& r : rows)
        totalWeight += r.weight;
    auto area = plotArea_;
    const float gap = 6.0f;
    const float usable = area.getHeight() - gap * 3.0f;
    g.setFont(KhensuTheme::labelFont(type::caption));
    for (int ri = 0; ri < 4; ++ri) {
        const auto& row = rows[ri];
        auto r = area.removeFromTop(usable * row.weight / totalWeight);
        area.removeFromTop(gap);
        g.setColour(KhensuTheme::textSecondary);
        g.drawText(juce::translate(row.label),
                   juce::Rectangle<float>(r.getX() - labelW, r.getY(), labelW - 4.0f, r.getHeight()),
                   juce::Justification::centredRight, false);
        g.setColour(KhensuTheme::bgRaised);
        g.fillRect(r);
        const float mid = r.getCentreY();
        if (row.tolerance) {
            const float t = data_.toleranceDb / row.fullScale * (r.getHeight() * 0.5f);
            g.setColour(KhensuTheme::accentTeal.withAlpha(0.14f));
            g.fillRect(juce::Rectangle<float>(r.getX(), mid - t, r.getWidth(), 2.0f * t));
        }
        g.setColour(KhensuTheme::borderSubtle);
        g.drawHorizontalLine(juce::roundToInt(mid), r.getX(), r.getRight());
        for (int i = 0; i < n; ++i) {
            const auto& band = data_.bands[static_cast<size_t>(i)];
            const float x = r.getX() + cellW * static_cast<float>(i) + 2.0f;
            const float w = cellW - 4.0f;
            if (ri == 3) {
                // Mono: a dot at the correlation (top = +1, middle = 0).
                const float c = juce::jlimit(-1.0f, 1.0f, band.mixCorrelation);
                const float y = mid - c * (r.getHeight() * 0.5f - 3.0f);
                g.setColour(c < 0.0f ? KhensuTheme::accentRed : KhensuTheme::textPrimary);
                g.fillEllipse(x + w * 0.5f - 3.0f, y - 3.0f, 6.0f, 6.0f);
                continue;
            }
            const float value = ri == 0 ? band.toneDb : (ri == 1 ? band.widthDb : band.punchDb);
            const float norm = juce::jlimit(-1.0f, 1.0f, value / row.fullScale);
            const float h = std::abs(norm) * (r.getHeight() * 0.5f - 1.0f);
            const bool outside = row.tolerance && std::abs(value) > data_.toleranceDb;
            g.setColour(ui::viz::themedDiverging(norm).withAlpha(row.tolerance && !outside ? 0.55f : 0.95f));
            g.fillRect(juce::Rectangle<float>(x, norm >= 0.0f ? mid - h : mid, w, juce::jmax(1.0f, h)));
        }
    }
    g.setColour(KhensuTheme::textTertiary);
    for (int i = 0; i < n; i += (n > 8 ? 2 : 1)) {
        const auto& band = data_.bands[static_cast<size_t>(i)];
        g.drawText(hzText(std::sqrt(band.loHz * band.hiHz)),
                   juce::Rectangle<float>(plotArea_.getX() + cellW * static_cast<float>(i),
                                          static_cast<float>(freqRow.getY()), cellW * (n > 8 ? 2.0f : 1.0f),
                                          static_cast<float>(freqRow.getHeight())),
                   juce::Justification::centredLeft, false);
    }
}

void ReferenceBandsPanel::mouseMove(const juce::MouseEvent& e)
{
    if (data_.bands.empty() || !plotArea_.contains(e.position)) {
        setTooltip({});
        return;
    }
    const int n = static_cast<int>(data_.bands.size());
    const int i = juce::jlimit(
        0, n - 1, static_cast<int>((e.position.x - plotArea_.getX()) / plotArea_.getWidth() * static_cast<float>(n)));
    const auto& b = data_.bands[static_cast<size_t>(i)];
    juce::StringArray lines;
    lines.add(hzText(b.loHz) + " - " + hzText(b.hiHz));
    lines.add(TRANS("Tone") + ": " + signedDb(b.toneDb) + " " + TRANS("vs the reference"));
    lines.add(TRANS("Width") + ": " + signedDb(b.widthDb) + " " + TRANS("side-to-mid"));
    lines.add(TRANS("Punch") + ": " + signedDb(b.punchDb) + " " + TRANS("peak-to-average"));
    lines.add(TRANS("Correlation") + ": " + juce::String(b.mixCorrelation, 2) + " (" + TRANS("reference") + " " +
              juce::String(b.refCorrelation, 2) + ")");
    setTooltip(lines.joinIntoString("\n"));
}

void ReferenceBandsPanel::resized()
{
    PanelCard::resized();
    auto b = bodyArea();
    auto controls = b.removeFromTop(24);
    compareButton_.setBounds(controls.removeFromLeft(110));
    controls.removeFromLeft(8);
    run_.label().setBounds(controls);
    b.removeFromTop(4);
    run_.errorState().setBounds(b);
}

} // namespace khensu
