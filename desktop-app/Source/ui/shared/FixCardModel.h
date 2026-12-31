// desktop-app/Source/ui/shared/FixCardModel.h
// AUD-UX-002: what a fix's result card says - the number the finding was
// raised on before and after, the target it was held to, what else moved,
// the processing and the file. Pure (unit-tested in tests/ui/FixCardTest.cpp);
// FixResultCard draws it.
// THREAD_CONTEXT(AnyThread) - plain data and functions.
#pragma once
#include <JuceHeader.h>
#include <cmath>
#include "../../analysis/FixVerification.h"
#include "../../services/IIssues.h"

namespace khensu::fix_card {

enum class Verdict { Checking, Fixed, Improved, NoChange, Worse, NotChecked };

struct Model {
    Verdict verdict = Verdict::NotChecked;
    juce::String state;                 ///< the verdict in a word or two ("Fixed", "No change")
    juce::String measure;               ///< "True peak"; empty when the finding has no single number
    juce::String before, after, target; ///< with units; target "at most -1.0 dBTP"
    juce::String note;                  ///< one sentence, when the verdict needs one
    juce::String sideEffects;           ///< what else moved, or that nothing did
    juce::String what;                  ///< the processing
    juce::String path;                  ///< the rendered file
    bool isCurrent = false;             ///< Undo takes this fix out
};

/// Whether the check still raises the finding: the issue is open then.
inline bool stillRaised(Verdict v) noexcept
{
    return v == Verdict::Improved || v == Verdict::NoChange || v == Verdict::Worse;
}

inline int decimalsFor(const juce::String& name, const juce::String& unit)
{
    if (unit == "Hz" || name.startsWithIgnoreCase("Clipped")) return 0;
    if (name.startsWithIgnoreCase("DC offset")) return 4;
    return unit.isEmpty() || unit == "dB/oct" ? 2 : 1;
}

/// A value at the precision its unit is read at: "-1.0". Never "-0.0".
inline juce::String number(float v, const juce::String& name, const juce::String& unit)
{
    const int places = decimalsFor(name, unit);
    const double scale = std::pow(10.0, places);
    const double rounded = std::round(static_cast<double>(v) * scale) / scale;
    return places == 0 ? juce::String(juce::roundToInt(rounded)) : juce::String(rounded == 0.0 ? 0.0 : rounded, places);
}

/// ... with its unit: "-1.0 dBTP".
inline juce::String formatted(float v, const juce::String& name, const juce::String& unit)
{
    return unit.isEmpty() ? number(v, name, unit) : number(v, name, unit) + " " + unit;
}

/// The evidence name without its bracketed method ("True peak (4x ...)").
inline juce::String shortName(const std::string& name)
{
    return juce::String(name).upToFirstOccurrenceOf(" (", false, false);
}

inline juce::String targetText(const fix_verification::Measured& m)
{
    if (!m.limit) return {};
    const juce::String name(m.name), unit(m.unit);
    const auto edge = formatted(*m.limit, name, unit);
    if (m.limitLow) return number(*m.limitLow, name, unit) + " " + TRANS("to") + " " + edge;
    if (m.comparison == "above") return TRANS("at most") + " " + edge;
    if (m.comparison == "below") return TRANS("at least") + " " + edge;
    return edge;
}

/// What else the version moved: each headline metric but the finding's own
/// that changed by more than re-measuring does, and the findings it raised.
inline juce::String sideEffects(const fix_verification::Result& check, const std::string& ownCode,
                                const juce::String& ownMeasure)
{
    const auto floorFor = [](const std::string& name) {
        if (name == "Stereo width" || name == "Correlation") return 0.02f;
        if (name == "Loudness range" || name == "Crest factor") return 0.2f;
        return 0.1f;
    };
    juce::StringArray moved;
    for (const auto& m : check.metrics) {
        const juce::String name(m.name), unit(m.unit);
        if (ownMeasure.containsIgnoreCase(name) || name.containsIgnoreCase(ownMeasure)) continue;
        // The rounding is taken into account, so a listed move always shows one.
        const auto a = formatted(m.before, name, unit), b = formatted(m.after, name, unit);
        if (std::abs(m.delta()) < floorFor(m.name) || a == b) continue;
        moved.add(juce::translate(name) + " " + number(m.before, name, unit) + " -> " + b);
    }
    juce::StringArray raised;
    for (const auto& f : check.findings)
        if (f.code != ownCode &&
            (f.outcome == fix_verification::Outcome::New || f.outcome == fix_verification::Outcome::Worse))
            raised.add(juce::String(f.title).upToFirstOccurrenceOf("\n", false, false));
    auto text = moved.isEmpty() ? TRANS("nothing else moved (loudness, peaks, dynamics, tone, width)")
                                : moved.joinIntoString(", ");
    if (!raised.isEmpty())
        text += ". " +
                (raised.size() == 1 ? TRANS("It also raised:")
                                    : TRANS("It also raised %n findings:").replace("%n", juce::String(raised.size()))) +
                " " + raised[0];
    return text;
}

/// The card of `issue`, whose fix is in the current version. `check` is the
/// check of that version, or null while there is none.
inline Model build(const IIssues::Issue& issue, const fix_verification::Result* check)
{
    Model m;
    if (!issue.fix) return m;
    m.what = issue.fix->what;
    if (issue.fix->amount < 0.999f)
        m.what += " " + TRANS("at %n% of the suggested move")
                            .replace("%n", juce::String(juce::roundToInt(issue.fix->amount * 100.0f)));
    m.path = issue.fix->path;
    m.isCurrent = issue.fix->current;
    if (issue.fix->checking) {
        m.verdict = Verdict::Checking;
        m.state = TRANS("Checking...");
        m.note = TRANS("Measuring the fixed version. You can listen to it already.");
        return m;
    }
    const auto* f = check != nullptr ? check->find(issue.code) : nullptr;
    if (f == nullptr || f->outcome == fix_verification::Outcome::NotChecked) {
        m.verdict = Verdict::NotChecked;
        m.state = TRANS("Could not check");
        m.note = TRANS("The fixed version was rendered, but what this finding is measured on is missing. Check again.");
    }
    const juce::String name = f != nullptr && f->measured ? juce::String(f->measured->name) : juce::String();
    if (f != nullptr && f->measured) {
        const juce::String unit(f->measured->unit);
        m.measure = shortName(f->measured->name);
        m.before = formatted(f->measured->before, name, unit);
        m.after = formatted(f->measured->after, name, unit);
        m.target = targetText(*f->measured);
    }
    if (check != nullptr)
        m.sideEffects = sideEffects(*check, issue.code, m.measure.isEmpty() ? juce::String("-") : m.measure);
    if (m.verdict == Verdict::NotChecked && m.note.isNotEmpty()) return m;

    switch (f->outcome) {
    case fix_verification::Outcome::Resolved:
        m.verdict = Verdict::Fixed;
        m.state = TRANS("Fixed");
        if (m.measure.isEmpty()) m.note = TRANS("The check of the fixed version no longer finds it.");
        break;
    case fix_verification::Outcome::Improved:
        m.verdict = Verdict::Improved;
        m.state = TRANS("Better, not fixed yet");
        m.note = TRANS("The finding is weaker (%a -> %b of 100) but still there, so it stays open.");
        break;
    case fix_verification::Outcome::Worse:
        m.verdict = Verdict::Worse;
        m.state = TRANS("Worse");
        m.note = TRANS(
            "The finding is stronger than before the fix (%a -> %b of 100), so it stays open. Undo takes the fix out.");
        break;
    default:
        m.verdict = Verdict::NoChange;
        m.state = TRANS("No change");
        m.note = m.measure.isEmpty() ? TRANS("The fix changed nothing this finding is judged on, so it stays open.")
                 : m.before == m.after
                     ? TRANS("%m is still %v, so the issue stays open.").replace("%m", m.measure).replace("%v", m.after)
                     : TRANS("%m barely moved, so the issue stays open.").replace("%m", m.measure);
        // The one cause the numbers show by themselves: a boost into a peak
        // that is already at the ceiling.
        if (issue.code == "lufs_too_quiet" && check != nullptr)
            for (const auto& d : check->metrics)
                if (d.name == "True peak" && d.after >= -1.5f)
                    m.note +=
                        " " + TRANS("The peaks are already at the ceiling (%p), which leaves no room for more level.")
                                  .replace("%p", formatted(d.after, d.name, d.unit));
        break;
    }
    m.note = m.note.replace("%a", juce::String(juce::roundToInt(f->severityBefore)))
                 .replace("%b", juce::String(juce::roundToInt(f->severityAfter)));
    return m;
}

/// The collapsed row's line: "Fixed: True peak -0.6 -> -1.0 dBTP".
inline juce::String headline(const Model& m)
{
    if (m.measure.isEmpty() || m.verdict == Verdict::Checking) return m.state;
    return m.state + ": " + m.measure + " " + m.before.upToFirstOccurrenceOf(" ", false, false) + " -> " + m.after;
}

} // namespace khensu::fix_card
