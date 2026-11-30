#include "SelfHostingGuard.h"

#include <array>

namespace khensu::hosting {

int juceVst3UniqueId(uint32_t manufacturerCode, uint32_t pluginCode) noexcept
{
    // Mirrors JUCE's getHashForRange over the normalised TUID (unsigned
    // arithmetic, wrapping, then reinterpreted as int).
    const std::array<uint32_t, 4> words{0xABCDEF01u, 0x9182FAEBu, manufacturerCode, pluginCode};
    uint32_t value = 0;
    for (const auto word : words)
        value = (value * 31u) + word;
    return static_cast<int>(value);
}

namespace {

bool startsWithCopilotName(const juce::String& text) { return text.trim().startsWithIgnoreCase("Khensu Copilot"); }

bool isOurManufacturer(const juce::String& manufacturer)
{
    const auto m = manufacturer.trim();
    return m.isEmpty() || m.equalsIgnoreCase("Khensu") || m.startsWithIgnoreCase("Khensu ");
}

} // namespace

bool isKhensuCopilot(const juce::PluginDescription& description)
{
    // 1. The VST3 class id JUCE derives from our codes - independent of any
    //    name, so a renamed bundle or a renamed product is still caught.
    if (description.pluginFormatName.equalsIgnoreCase("VST3")) {
        if (description.uniqueId == juceVst3UniqueId(kManufacturerCode, kPluginCode) ||
            description.uniqueId == juceVst3UniqueId(kManufacturerCode, kAraPluginCode))
            return true;
    }

    // 2. AU identifiers carry the codes as text: "AudioUnit:Effects/aufx,KCop,KhMx".
    const auto& id = description.fileOrIdentifier;
    if (id.contains(",KhMx") || id.containsIgnoreCase("com.khensu.mixing.copilot") ||
        id.containsIgnoreCase("com.khensu.copilot"))
        return true;

    // 3. Our product name (either variant) from our manufacturer.
    if (startsWithCopilotName(description.name) && isOurManufacturer(description.manufacturerName)) return true;
    if (startsWithCopilotName(description.descriptiveName) && isOurManufacturer(description.manufacturerName))
        return true;

    // 4. The bundle itself ("Khensu Copilot.vst3", "Khensu Copilot ARA.vst3").
    return juce::File::isAbsolutePath(id) && startsWithCopilotName(juce::File(id).getFileNameWithoutExtension());
}

} // namespace khensu::hosting
