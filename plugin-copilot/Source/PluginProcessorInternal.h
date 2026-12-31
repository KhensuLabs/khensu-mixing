// plugin-copilot/Source/PluginProcessorInternal.h
// Shared internal helpers across PluginProcessor translation units.
#pragma once
#include "PluginProcessor.h"
#include "CopilotServiceClient.h"
// The short pool's shutdown wait is sized for one ServiceClient request.
static_assert(khensu::copilot::ServiceClient::kShortRequestMs == khensu::KhensuCopilotProcessor::kShortJobTimeoutMs);
#include "PluginEditor.h"
#include "PluginCrashHandler.h"
#include "PluginWorkerPool.h"
#include "ModuleLifetime.h"
#include "UnloadReaper.h"
#include "StatePathPolicy.h"
#include "CaptureToDesktop.h"
#include "hosting/HostedLoadQuarantine.h"
#include "hosting/SelfHostingGuard.h"
#include <khensu/common/Version.h>
#include <khensu/common/AppPaths.h>
#if JucePlugin_Enable_ARA
#include "ara/KhensuAraDocumentController.h"
#endif
#include <khensu/recommendations/Recommendation.h>
#include <khensu/ipc/HttpServiceBridge.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>

namespace khensu::processor_detail {
// Live processor instances in this module; the last one to go shuts down the
// shared-core static workers while JUCE is still alive (audit L1).
inline std::atomic<int> liveProcessorInstances{0};

// Unload budget (AUDIT-029, HIGH-03): one deadline covers every wait in the
// destructor. A worker still busy at the deadline (a job inside a <= 3 s
// service request, a transport HTTP call, a starved analysis thread) is
// handed to the UnloadReaper with the module pinned - never force-killed
// inside the host, never waited for past the deadline.
inline std::atomic<int> unloadBudgetOverrideMs{0};
// MED-08 tests: replaces the module lookup + instantiation of a restored slot.
inline KhensuCopilotProcessor::HostedRestoreLoader& hostedRestoreLoaderOverride()
{
    static KhensuCopilotProcessor::HostedRestoreLoader loader;
    return loader;
}
// MED-18: the version hint of every parameter in the layout (see
// createParameterLayout). Not part of any id.
constexpr int kParameterVersionHint = 1;

// LOW-01: added to the plugin's own tail (latency + compressor release).
constexpr double kOwnTailMarginSeconds = 0.05;

/// HIGH-03: hands `object`, still running at the unload deadline, to the
/// UnloadReaper, which destroys it once `finished(*object)` holds. The
/// module is pinned first. `keepAlive` is shared data the object still uses
/// and that must outlive it. Never throws; if the hand-over fails the object
/// (and `keepAlive`) is leaked for the process lifetime - still never killed.
template <typename T, typename Finished>
void handOffUnfinished(std::unique_ptr<T> object, Finished finished, std::shared_ptr<void> keepAlive = {}) noexcept
{
    pinPluginModuleForProcessLifetime();
    T* raw = object.release();
    if (raw == nullptr) return;
    try {
        if (copilot::UnloadReaper::adopt([raw, finished] { return finished(*raw); },
                                         [raw, keepAlive] {
                                             juce::ignoreUnused(keepAlive);
                                             delete raw;
                                         }))
            return;
    } catch (...) {}
    try {
        if (keepAlive != nullptr) juce::ignoreUnused(new std::shared_ptr<void>(keepAlive));
    } catch (...) {}
}

// CRIT-04: plugins the user loaded or confirmed (process-wide; persisted).
struct ApprovedPluginStore {
    std::mutex mutex;
    juce::StringArray paths;
    bool loaded = false;
    juce::File fileOverride;
};
inline ApprovedPluginStore& approvedPluginStore()
{
    static ApprovedPluginStore store;
    return store;
}
inline juce::File approvedPluginListFile(const ApprovedPluginStore& store)
{
    if (store.fileOverride != juce::File()) return store.fileOverride;
    return juce::File(juce::String(juce::CharPointer_UTF8(khensu::AppPaths::dataDirectory().c_str())))
        .getChildFile("copilot_approved_plugins.txt");
}
/// Caller holds store.mutex.
inline void loadApprovedPluginsLocked(ApprovedPluginStore& store)
{
    if (store.loaded) return;
    store.loaded = true;
    const auto file = approvedPluginListFile(store);
    if (!file.existsAsFile()) return;
    juce::StringArray lines;
    file.readLines(lines);
    for (const auto& line : lines)
        if (line.trim().isNotEmpty()) store.paths.addIfNotAlreadyThere(line.trim());
}

// CRIT-02: a linear pass over the state's XML text before the recursive
// parser sees it: nesting depth and element count, ignoring comments, CDATA,
// processing instructions, DOCTYPEs and quoted attribute values. "" when the
// text is within bounds, else why it is not.
inline juce::String checkStateXmlShape(const char* text, size_t length, int maxDepth, int maxElements)
{
    constexpr size_t npos = static_cast<size_t>(-1);
    const auto startsWith = [text, length](size_t at, const char* s) {
        const size_t n = std::strlen(s);
        return at + n <= length && std::memcmp(text + at, s, n) == 0;
    };
    const auto find = [text, length](size_t from, const char* s) {
        const size_t n = std::strlen(s);
        for (size_t k = from; k + n <= length; ++k)
            if (std::memcmp(text + k, s, n) == 0) return k;
        return static_cast<size_t>(-1);
    };
    int depth = 0;
    int elements = 0;
    size_t i = 0;
    while (i < length) {
        const char c = text[i];
        if (c == '\0') break; // copyXmlToBinary's terminator
        if (c != '<') {
            ++i;
            continue;
        }
        if (startsWith(i, "<!--")) {
            const auto end = find(i + 4, "-->");
            if (end == npos) return "an unterminated comment";
            i = end + 3;
            continue;
        }
        if (startsWith(i, "<![CDATA[")) {
            const auto end = find(i + 9, "]]>");
            if (end == npos) return "an unterminated CDATA section";
            i = end + 3;
            continue;
        }
        if (startsWith(i, "<?")) {
            const auto end = find(i + 2, "?>");
            if (end == npos) return "an unterminated processing instruction";
            i = end + 2;
            continue;
        }
        if (startsWith(i, "<!")) { // DOCTYPE, possibly with an internal subset
            int brackets = 0;
            size_t k = i + 2;
            for (; k < length; ++k) {
                if (text[k] == '[')
                    ++brackets;
                else if (text[k] == ']')
                    --brackets;
                else if (text[k] == '>' && brackets <= 0)
                    break;
            }
            if (k >= length) return "an unterminated declaration";
            i = k + 1;
            continue;
        }
        if (startsWith(i, "</")) {
            if (--depth < 0) return "a closing tag without an opening one";
            const auto end = find(i + 2, ">");
            if (end == npos) return "an unterminated closing tag";
            i = end + 1;
            continue;
        }
        // An opening tag: count it, then skip to its '>' (quotes may hold '>').
        ++elements;
        if (++depth > maxDepth) return "XML nested deeper than " + juce::String(maxDepth) + " levels";
        if (elements > maxElements) return "more than " + juce::String(maxElements) + " XML elements";
        char quote = 0;
        size_t k = i + 1;
        for (; k < length; ++k) {
            const char t = text[k];
            if (quote != 0) {
                if (t == quote) quote = 0;
            } else if (t == '"' || t == '\'') {
                quote = t;
            } else if (t == '>') {
                break;
            }
        }
        if (k >= length) return "an unterminated tag";
        if (text[k - 1] == '/') --depth; // <empty/>
        i = k + 1;
    }
    return {};
}

// Instance ids live in this process (PLG-04). A restored id that another live
// instance already uses (the host duplicated a track, copying its state) must
// not be adopted, or both would share one transport slot again.
inline std::mutex& instanceIdRegistryMutex()
{
    static std::mutex m;
    return m;
}
inline std::set<juce::String>& instanceIdRegistry()
{
    static std::set<juce::String> ids;
    return ids;
}

inline const juce::Identifier kStateVersionId{"khensuStateVersion"};
inline const juce::Identifier kInstanceIdProp{"khensuInstanceId"};
inline const juce::Identifier kMixRoleProp{"khensuMixRole"};
inline const juce::Identifier kBoundSessionProp{"khensuBoundSession"}; // WF-8
// State v3 (UI-8 / UI-9): editor view, program / preset, A/B snapshot.
inline const juce::Identifier kViewCompactProp{"khensuViewCompact"};
inline const juce::Identifier kViewSizeProp{"khensuViewSize"};
inline const juce::Identifier kViewTabProp{"khensuViewTab"};
// LOW-16: the free-resized editor size (optional; absent in older states).
inline const juce::Identifier kViewWidthProp{"khensuViewWidth"};
inline const juce::Identifier kViewHeightProp{"khensuViewHeight"};
inline const juce::Identifier kProgramProp{"khensuProgram"};
inline const juce::Identifier kPresetNameProp{"khensuPresetName"};
inline const juce::Identifier kSnapActiveProp{"khensuSnapActive"};
inline const juce::Identifier kSnapOtherProp{"khensuSnapOther"};
// State v4 (ENH-10 / VIS-9): the reference, its match mode, the palette.
inline const juce::Identifier kReferencePathProp{"khensuReferencePath"};
inline const juce::Identifier kReferenceMatchProp{"khensuReferenceMatch"};
inline const juce::Identifier kUiPaletteProp{"khensuUiPalette"};

// The built-in EQ bands an Unmask cut may take, most preferred first: the
// last band, so the low bands stay free for the fixes (ENH-10; six bands
// since STU-10).
using EqBandIds = mixerchain::EqBandParamIds;
constexpr const EqBandIds* kUnmaskBands[] = {
    &mixerchain::kEqBandParamIds[5], &mixerchain::kEqBandParamIds[4], &mixerchain::kEqBandParamIds[3],
    &mixerchain::kEqBandParamIds[2], &mixerchain::kEqBandParamIds[1], &mixerchain::kEqBandParamIds[0],
};
inline const EqBandIds* unmaskBand(int number)
{
    for (const auto* band : kUnmaskBands)
        if (band->number == number) return band;
    return nullptr;
}

/// Same value from the host's point of view: a discrete (bool / choice)
/// parameter compares by the step its normalised value lands on.
inline bool sameDiscreteStep(juce::RangedAudioParameter& p, float a, float b)
{
    return p.convertFrom0to1(a) == p.convertFrom0to1(b);
}

inline bool isBlockFinite(const juce::AudioBuffer<float>& buffer) noexcept
{
    for (int c = 0; c < buffer.getNumChannels(); ++c) {
        const float* data = buffer.getReadPointer(c);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            if (!std::isfinite(data[i])) return false;
    }
    return true;
}
} // namespace khensu::processor_detail
