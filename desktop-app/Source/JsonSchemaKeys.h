// desktop-app/Source/JsonSchemaKeys.h
// Centralized compile-time JSON key constants for local app schemas (settings,
// MIDI/OSC mappings, DSP parameter maps, onboarding/session prefs) and
// dynamic response sub-objects not modeled as typed structs in ApiSchema.h.
#pragma once

namespace khensu::json_keys {

namespace settings {
inline constexpr const char* accelerator = "accelerator";
inline constexpr const char* acoustid = "acoustid";
inline constexpr const char* ambient_backdrop = "ambient_backdrop";
inline constexpr const char* anthropic_api_key = "anthropic_api_key";
inline constexpr const char* api_key = "api_key";
inline constexpr const char* auto_separate_stems = "auto_separate_stems";
inline constexpr const char* beside_source = "beside_source";
inline constexpr const char* files = "files";
inline constexpr const char* generated_dir = "generated_dir";
inline constexpr const char* auto_download = "auto_download";
inline constexpr const char* autopilot_level = "autopilot_level";
inline constexpr const char* backup = "backup";
inline constexpr const char* cert_path = "cert_path";
inline constexpr const char* compute = "compute";
inline constexpr const char* daw = "daw";
inline constexpr const char* deepseek_api_key = "deepseek_api_key";
inline constexpr const char* diagnostics = "diagnostics";
inline constexpr const char* dismissed_version = "dismissed_version";
inline constexpr const char* gemini_api_key = "gemini_api_key";
inline constexpr const char* gguf_path = "gguf_path";
inline constexpr const char* input_identifier = "input_identifier";
inline constexpr const char* key_path = "key_path";
inline constexpr const char* last_success_iso = "last_success_iso";
inline constexpr const char* listening = "listening";
inline constexpr const char* llm = "llm";
inline constexpr const char* local_url = "local_url";
inline constexpr const char* midi = "midi";
inline constexpr const char* model = "model";
inline constexpr const char* monitoring = "monitoring";
inline constexpr const char* moonshot_api_key = "moonshot_api_key";
inline constexpr const char* online = "online";
inline constexpr const char* openai_api_key = "openai_api_key";
inline constexpr const char* perf_traces = "perf_traces";
inline constexpr const char* provenance = "provenance";
inline constexpr const char* provider = "provider";
inline constexpr const char* reduced_motion = "reduced_motion";
inline constexpr const char* releases_url = "releases_url";
inline constexpr const char* rendering = "rendering";
inline constexpr const char* scheduled = "scheduled";
inline constexpr const char* session_health_strip = "session_health_strip";
inline constexpr const char* share_session_context = "share_session_context";
inline constexpr const char* tsa_url = "tsa_url";
inline constexpr const char* updates = "updates";
inline constexpr const char* use_direct2d = "use_direct2d";
} // namespace settings

namespace midi {
inline constexpr const char* channel = "channel";
inline constexpr const char* curve = "curve";
inline constexpr const char* invert = "invert";
inline constexpr const char* mappings = "mappings";
inline constexpr const char* max = "max";
inline constexpr const char* midi_ci = "midi_ci";
inline constexpr const char* min = "min";
inline constexpr const char* number = "number";
inline constexpr const char* osc_address = "osc_address";
inline constexpr const char* osc_allow_network = "osc_allow_network";
inline constexpr const char* osc_port = "osc_port";
inline constexpr const char* target = "target";
inline constexpr const char* type = "type";
} // namespace midi

namespace params {
inline constexpr const char* attack_ms = "attack_ms";
inline constexpr const char* cutoff_frequency_hz = "cutoff_frequency_hz";
inline constexpr const char* eq_freq_hz = "eq_freq_hz";
inline constexpr const char* eq_gain_db = "eq_gain_db";
inline constexpr const char* eq_q = "eq_q";
inline constexpr const char* gain_db = "gain_db";
inline constexpr const char* preset_idx = "preset_idx";
inline constexpr const char* ratio = "ratio";
inline constexpr const char* release_ms = "release_ms";
inline constexpr const char* threshold_db = "threshold_db";
inline constexpr const char* vocals = "vocals";
} // namespace params

namespace prefs {
inline constexpr const char* chat = "chat";
inline constexpr const char* genre_id = "genre_id";
inline constexpr const char* platform = "platform";
} // namespace prefs

namespace api_dyn {
inline constexpr const char* applicable = "applicable";
inline constexpr const char* brickwall_detected = "brickwall_detected";
inline constexpr const char* category = "category";
inline constexpr const char* chain = "chain";
inline constexpr const char* confidence = "confidence";
inline constexpr const char* content = "content";
inline constexpr const char* crest_factor_db = "crest_factor_db";
inline constexpr const char* ecosystem = "ecosystem";
inline constexpr const char* effect = "effect";
inline constexpr const char* evidence = "evidence";
inline constexpr const char* genres = "genres";
inline constexpr const char* likely_source = "likely_source";
inline constexpr const char* lra = "lra";
inline constexpr const char* lufs = "lufs";
inline constexpr const char* lufs_integrated = "lufs_integrated";
inline constexpr const char* measurements = "measurements";
inline constexpr const char* median = "median";
inline constexpr const char* name = "name";
inline constexpr const char* note = "note";
inline constexpr const char* p10 = "p10";
inline constexpr const char* p90 = "p90";
inline constexpr const char* parameters = "parameters";
inline constexpr const char* quality_flag = "quality_flag";
inline constexpr const char* role = "role";
inline constexpr const char* score = "score";
inline constexpr const char* settings_description = "settings_description";
inline constexpr const char* spectral_tilt_db_per_octave = "spectral_tilt_db_per_octave";
inline constexpr const char* true_peak_dbtp = "true_peak_dbtp";
inline constexpr const char* upsampled_suspected = "upsampled_suspected";
inline constexpr const char* verdict = "verdict";
inline constexpr const char* worst_band_hz = "worst_band_hz";
} // namespace api_dyn

} // namespace khensu::json_keys
