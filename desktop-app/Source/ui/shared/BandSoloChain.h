// desktop-app/Source/ui/shared/BandSoloChain.h
// The live-preview chain that solos one frequency band (the hero spectrum's
// SUB..AIR strip, the spectrogram's Alt spotlight). The native chain clamps a
// HighpassFilter's cutoff to 20-2000 Hz and a LowpassFilter's to 500-20000 Hz
// (ChainProcessor rules), so an edge outside those ranges is cut with two
// -24 dB shelves instead of a filter that would silently move: a SUB solo
// must not play 20-500 Hz.
// THREAD_CONTEXT(UIThread)
#pragma once
#include <JuceHeader.h>
#include <khensu/ipc/bridge/CopilotApi.h>
#include <vector>

namespace khensu::band_solo {

using Effect = ipc::CopilotApi::EffectSpec;

inline constexpr float kHighpassMaxHz = 2000.0f; ///< ChainProcessor: HighpassFilter cutoff range
inline constexpr float kLowpassMinHz = 500.0f;   ///< ChainProcessor: LowpassFilter cutoff range
inline constexpr float kSteepSlope = 48.0f;      ///< dB/oct, the filters' steepest
inline constexpr float kShelfCutDb = -24.0f;     ///< a shelf's deepest cut; two stack to -48 dB
inline constexpr float kShelfOffset = 1.5f;      ///< shelf corner beyond the edge, so the band itself is not cut

/// Below `loHz` and above `hiHz` cut; an edge at the spectrum's end (<= 25 Hz,
/// >= 19.5 kHz) is left open.
inline std::vector<Effect> chainFor(float loHz, float hiHz)
{
    std::vector<Effect> chain;
    if (loHz > 25.0f) {
        if (loHz <= kHighpassMaxHz) {
            chain.push_back({"HighpassFilter", {{"cutoff_frequency_hz", loHz}, {"slope_db_per_oct", kSteepSlope}}});
        } else {
            for (int i = 0; i < 2; ++i)
                chain.push_back(
                    {"LowShelfFilter", {{"cutoff_frequency_hz", loHz / kShelfOffset}, {"gain_db", kShelfCutDb}}});
        }
    }
    if (hiHz < 19500.0f) {
        if (hiHz >= kLowpassMinHz) {
            chain.push_back({"LowpassFilter", {{"cutoff_frequency_hz", hiHz}, {"slope_db_per_oct", kSteepSlope}}});
        } else {
            for (int i = 0; i < 2; ++i)
                chain.push_back(
                    {"HighShelfFilter", {{"cutoff_frequency_hz", hiHz * kShelfOffset}, {"gain_db", kShelfCutDb}}});
        }
    }
    return chain;
}

/// "Band solo (60-200 Hz)": what the preview banner names.
inline juce::String label(const juce::String& what, float loHz, float hiHz)
{
    return what + " (" + juce::String(juce::roundToInt(loHz)) + "-" + juce::String(juce::roundToInt(hiHz)) + " Hz)";
}

} // namespace khensu::band_solo
