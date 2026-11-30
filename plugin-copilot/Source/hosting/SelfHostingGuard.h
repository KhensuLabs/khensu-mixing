#pragma once

#include <JuceHeader.h>
#include <cstdint>

namespace khensu::hosting {

/// LOW-18: recognises any build of the Khensu Copilot - the VST3, the ARA
/// variant ("Khensu Copilot ARA", plugin code KCoA), the CLAP and AU of
/// either, and a copy whose bundle was renamed - so the hosted chain never
/// loads the Copilot inside itself (PLG-24: recursion, and the transport /
/// Mix hub feeding back through the other variant).
///
/// Matches, in order:
///  * a VST3 whose class id is the one JUCE derives from our manufacturer
///    code KhMx and plugin code KCop or KCoA (PluginDescription::uniqueId;
///    survives any rename of the file or the plugin);
///  * an AU / other identifier naming our manufacturer code (",KhMx");
///  * our bundle ids (com.khensu.mixing.copilot[.ara], CLAP com.khensu.copilot)
///    appearing in the identifier;
///  * a name starting with "Khensu Copilot" whose manufacturer is "Khensu"
///    or not reported;
///  * a file whose name (without extension) starts with "Khensu Copilot".
bool isKhensuCopilot(const juce::PluginDescription& description);

/// Packs a JUCE four-character code ('KhMx') the way JucePlugin_*Code does.
constexpr uint32_t fourCharCode(char a, char b, char c, char d) noexcept
{
    return (static_cast<uint32_t>(static_cast<unsigned char>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<unsigned char>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(c)) << 8) |
           static_cast<uint32_t>(static_cast<unsigned char>(d));
}

inline constexpr uint32_t kManufacturerCode = fourCharCode('K', 'h', 'M', 'x');
inline constexpr uint32_t kPluginCode = fourCharCode('K', 'C', 'o', 'p');
inline constexpr uint32_t kAraPluginCode = fourCharCode('K', 'C', 'o', 'A');

/// The PluginDescription::uniqueId JUCE's VST3 host reports for a JUCE-built
/// VST3 (JUCE_VST3_CAN_REPLACE_VST2=0, no JUCE_VST3_COMPONENT_CLASS) with
/// these codes: the hash of the normalised component class id
/// {0xABCDEF01, 0x9182FAEB, manufacturer, plugin}
/// (juce_VST3Interface.h jucePluginId + juce_VST3PluginFormatImpl.h
/// getHashForRange). Exposed for the test.
int juceVst3UniqueId(uint32_t manufacturerCode, uint32_t pluginCode) noexcept;

} // namespace khensu::hosting
