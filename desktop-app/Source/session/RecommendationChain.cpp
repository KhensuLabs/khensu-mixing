// desktop-app/Source/session/RecommendationChain.cpp
// Moved out of RenderService::applyRecommendationChain (P0-2) so the Dashboard
// card can tell a renderable finding from an advice-only one.
#include "RecommendationChain.h"
#include "../JsonSchemaKeys.h"
#include <JuceHeader.h>
#include <khensu/recommendations/MaskingChain.h>
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace khensu {

Recommendation scaledRecommendation(const Recommendation& rec, float amount)
{
    Recommendation out = rec;
    for (auto& [key, value] : out.suggested_parameters) {
        const bool isDb = key.size() > 3 && key.compare(key.size() - 3, 3, "_db") == 0;
        const bool isLevel = key.find("threshold") != std::string::npos;
        if (isDb && !isLevel)
            value *= amount;
        else if (key == "comp_ratio" || key == "stereo_width" || key == "upexp_ratio")
            value = 1.0f + (value - 1.0f) * amount;
    }
    return out;
}

juce::String describeChain(const std::vector<ipc::HttpServiceBridge::EffectSpec>& chain)
{
    static const std::map<juce::String, const char*> names = {
        {"HighpassFilter", "High-pass"},   {"LowShelfFilter", "Low shelf"}, {"HighShelfFilter", "High shelf"},
        {"PeakFilter", "EQ"},              {"DeEsser", "De-esser"},         {"SpectralDenoise", "Denoise"},
        {"TransientShaper", "Transient shaper"}, {"TapeSaturation", "Saturation"}, {"StereoWidener", "Stereo width"},
        {"BassMonoMaker", "Mono bass"},    {"UpwardExpander", "Upward expander"}, {"DynamicEq", "Dynamic EQ"}};
    const auto signedDb = [](float v) { return (v > 0.0f ? "+" : "") + juce::String(v, 1) + " dB"; };
    juce::StringArray out;
    for (const auto& e : chain) {
        const auto name = names.find(e.effect);
        juce::String s = name != names.end() ? juce::translate(name->second) : e.effect;
        const auto has = [&e](const char* key) { return e.parameters.count(key) != 0; };
        const auto get = [&e](const char* key) { return e.parameters.at(key); };
        for (const char* key : {"cutoff_frequency_hz", "frequency_hz", "crossover_hz"})
            if (has(key)) s += " " + juce::String(juce::roundToInt(get(key))) + " Hz";
        for (const char* key : {"gain_db", "attack_gain_db", "drive_db"})
            if (has(key)) s += " " + signedDb(get(key));
        if (has("reduction_db")) s += " " + juce::String(get("reduction_db"), 1) + " dB";
        if (has("ratio")) s += " " + juce::String(get("ratio"), 1) + ":1";
        if (has("threshold_db")) s += " " + TRANS("at") + " " + juce::String(get("threshold_db"), 1) + " dB";
        if (has("width")) s += " x" + juce::String(get("width"), 2);
        out.add(s);
    }
    return out.joinIntoString(", ");
}

bool upwardExpansionFixEnabled()
{
    static const bool on = juce::SystemStats::getEnvironmentVariable("KHENSU_UPWARD_EXPANSION_FIX", {}).trim() == "1";
    return on;
}

std::vector<ipc::HttpServiceBridge::EffectSpec> buildRecommendationChain(const Recommendation& rec,
                                                                         mixerchain::FixTarget target)
{
    const bool master = target == mixerchain::FixTarget::Master;
    // EQ-FIT master guard rails for a static EQ band.
    const auto capGain = [master](float g) {
        return master ? std::clamp(g, -mixerchain::kMasterEqMaxGainDb, mixerchain::kMasterEqMaxGainDb) : g;
    };
    const auto capQ = [master](float q) { return master ? std::min(q, mixerchain::kMasterEqMaxQ) : q; };
    const auto& p = rec.suggested_parameters;
    auto has = [&](const char* k) { return p.count(k) != 0; };
    auto get = [&](const char* k, float def = 0.0f) {
        auto it = p.find(k);
        return it != p.end() ? it->second : def;
    };

    std::vector<ipc::HttpServiceBridge::EffectSpec> chain;
    auto add = [&chain](const char* effect, std::initializer_list<std::pair<const char*, float>> params) {
        ipc::HttpServiceBridge::EffectSpec e;
        e.effect = effect;
        for (const auto& [name, value] : params)
            e.parameters[name] = value;
        chain.push_back(std::move(e));
    };

    // Parameter keys the Feedback Decoder emits besides the EQ/comp/gain set
    // (copilot/feedback_decoder.py), mapped onto the render's effect vocabulary
    // (dsp.py PARAM_RANGES) - unmapped keys were silently dropped.
    if (has("highpass_hz")) add("HighpassFilter", {{"cutoff_frequency_hz", get("highpass_hz")}});

    // ENH-6: a stem-masking finding renders as a dynamic EQ (keyed on the
    // leading stem when the render is given it) instead of a static cut.
    const auto dynamicEq = maskingDynamicEq(rec);
    if (dynamicEq) {
        ipc::HttpServiceBridge::EffectSpec dyn;
        dyn.effect = dynamicEq->stage.effect;
        for (const auto& [name, value] : dynamicEq->stage.parameters) dyn.parameters[name] = value;
        chain.push_back(std::move(dyn));
    }
    if (!dynamicEq && has("eq_freq_hz") && has("eq_gain_db")) {
        ipc::HttpServiceBridge::EffectSpec eq;
        // eq_type (EqCurveComponent's codes): 1 = high shelf, 2 = low shelf,
        // else a bell. The tonal findings advise a shelf; rendering a bell at
        // the shelf's corner moved the band the finding measures by a
        // fraction of the gain (MEAS-4 fix check).
        const int eqType = has("eq_type") ? static_cast<int>(std::lround(get("eq_type"))) : 0;
        eq.effect = eqType == 1 ? "HighShelfFilter" : eqType == 2 ? "LowShelfFilter" : "PeakFilter";
        eq.parameters[khensu::json_keys::params::cutoff_frequency_hz] = get("eq_freq_hz");
        eq.parameters[khensu::json_keys::params::gain_db] = capGain(get("eq_gain_db"));
        eq.parameters["q"] = capQ(has("eq_q") ? get("eq_q") : 0.707f);
        chain.push_back(std::move(eq));
    }
    // A resonance notch (ResonanceRecommender): a cut at the peak. Skipped on
    // a master, where the guard rails would widen it into a broad dip.
    if (has("eq_center_hz") && has("eq_cut_db") && !has("eq_gain_db") && !master) {
        ipc::HttpServiceBridge::EffectSpec notch;
        notch.effect = "PeakFilter";
        notch.parameters[khensu::json_keys::params::cutoff_frequency_hz] = get("eq_center_hz");
        notch.parameters[khensu::json_keys::params::gain_db] = capGain(-std::abs(get("eq_cut_db")));
        notch.parameters["q"] = capQ(has("eq_q") ? get("eq_q") : 6.0f);
        chain.push_back(std::move(notch));
    }
    // T3-A: over_compressed's upward expander replaces its compressor, but
    // only behind the default-off gate - it has not passed the fix check.
    if (has("upexp_ratio") && upwardExpansionFixEnabled()) {
        // TD-13: hard knee, 10 ms release and a full-band detector - the
        // envelope has to fall between hits for the peaks to be lifted over
        // the body; at 100 ms on a limited master it barely moved, and the
        // expander raised everything alike. Gain up to 24 dB: at 12 the cap
        // stopped the peaks short of the gap on crushed masters (a 3:1 slope
        // over a 7-10 dB crest wants 14-20 dB). With upexp_crest_gain_db the
        // render solves the ratio (up to upexp_ratio) for that crest gain.
        add("UpwardExpander", {{"threshold_db", has("upexp_threshold_db") ? get("upexp_threshold_db") : -12.0f},
                               {"ratio", get("upexp_ratio")},
                               {"knee_db", 0.0f},
                               {"attack_ms", 1.0f},
                               {"release_ms", 10.0f},
                               {"max_gain_db", 24.0f},
                               {"auto_gain", 1.0f},
                               {"crest_gain_db", get("upexp_crest_gain_db")}});
    } else if (has("comp_ratio") || has("comp_threshold_db")) {
        ipc::HttpServiceBridge::EffectSpec comp;
        comp.effect = "Compressor";
        comp.parameters[khensu::json_keys::params::threshold_db] = has("comp_threshold_db") ? get("comp_threshold_db") : -18.0f;
        comp.parameters[khensu::json_keys::params::ratio] = has("comp_ratio") ? get("comp_ratio") : 2.0f;
        comp.parameters[khensu::json_keys::params::attack_ms] = has("comp_attack_ms") ? get("comp_attack_ms") : 5.0f;
        comp.parameters[khensu::json_keys::params::release_ms] = has("comp_release_ms") ? get("comp_release_ms") : 100.0f;
        chain.push_back(std::move(comp));
    }
    if (has("deess_threshold_db") || has("deess_freq_hz"))
        add("DeEsser", {{"threshold_db", has("deess_threshold_db") ? get("deess_threshold_db") : -22.0f},
                        {"frequency_hz", has("deess_freq_hz") ? get("deess_freq_hz") : 7000.0f}});
    // FIX-B: steady hiss - the service's spectral denoiser.
    if (has("denoise_reduction_db")) add("SpectralDenoise", {{"reduction_db", get("denoise_reduction_db")}});
    if (has("transient_attack_db")) add("TransientShaper", {{"attack_gain_db", get("transient_attack_db")}});
    if (has("saturation_drive_db")) add("TapeSaturation", {{"drive_db", get("saturation_drive_db")}});
    if (has("stereo_width")) add("StereoWidener", {{"width", get("stereo_width")}});
    // STU-18: a sub too wide - mono below the crossover.
    if (has("bass_mono_hz")) add("BassMonoMaker", {{"crossover_hz", get("bass_mono_hz")}});
    // reverb_wet / reverb_size / reverb_predelay_ms describe a reverb SEND
    // setting ("less reverb" lowers it); adding a Reverb to the bounced file
    // would do the opposite, so those stay advice-only.
    {
        float gainDb = 0.0f;
        bool hasGain = false;
        if (has("limiter_gain_db")) { // "push the limiter": drive into the ceiling below
            gainDb += std::abs(get("limiter_gain_db"));
            hasGain = true;
        }
        if (has("comp_makeup_gain_db")) {
            gainDb += get("comp_makeup_gain_db");
            hasGain = true;
        }
        if (has("reduce_gain_db")) {
            gainDb -= std::abs(get("reduce_gain_db"));
            hasGain = true;
        }
        if (has("increase_gain_db")) {
            gainDb += std::abs(get("increase_gain_db"));
            hasGain = true;
        }
        // EQ-FIT: a tonal EQ's make-up, only with the static EQ it makes up
        // for, shrunk in proportion when the master cap shrinks that EQ.
        if (has("eq_makeup_gain_db") && !dynamicEq && has("eq_freq_hz") && has("eq_gain_db")) {
            float makeup = get("eq_makeup_gain_db");
            const float eqGain = std::abs(get("eq_gain_db"));
            if (master && eqGain > mixerchain::kMasterEqMaxGainDb) makeup *= mixerchain::kMasterEqMaxGainDb / eqGain;
            gainDb += makeup;
            hasGain = true;
        }
        if (hasGain) {
            ipc::HttpServiceBridge::EffectSpec gain;
            gain.effect = "Gain";
            gain.parameters[khensu::json_keys::params::gain_db] = gainDb;
            chain.push_back(std::move(gain));
        }
    }
    if (has("true_peak_ceiling_dbtp")) {
        ipc::HttpServiceBridge::EffectSpec lim;
        lim.effect = "Limiter";
        lim.parameters[khensu::json_keys::params::threshold_db] = get("true_peak_ceiling_dbtp");
        chain.push_back(std::move(lim));
    }

    return chain;
}

} // namespace khensu
