// tests/plugin/SelfHostingGuardTest.cpp
// LOW-18: the self-hosting guard (PLG-24) must catch every Copilot build -
// the ARA variant, a renamed bundle or product, the AU - not only a plugin
// named exactly like this binary.
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/hosting/SelfHostingGuard.h"

#ifndef KHENSU_COPILOT_VST3_PATH
#define KHENSU_COPILOT_VST3_PATH ""
#endif

using khensu::hosting::isKhensuCopilot;
using khensu::hosting::juceVst3UniqueId;
using khensu::hosting::kAraPluginCode;
using khensu::hosting::kManufacturerCode;
using khensu::hosting::kPluginCode;

TEST_CASE("The self-hosting guard recognises every Copilot build (LOW-18)", "[plugin][plg24][low18]")
{
    juce::PluginDescription ara;
    ara.name = "Khensu Copilot ARA";
    ara.manufacturerName = "Khensu";
    CHECK(isKhensuCopilot(ara));

    juce::PluginDescription plain;
    plain.name = "Khensu Copilot";
    CHECK(isKhensuCopilot(plain)); // manufacturer not reported

    // Renamed product and bundle: only the class id gives it away.
    juce::PluginDescription renamed;
    renamed.name = "My Mix Helper";
    renamed.manufacturerName = "Someone";
    renamed.pluginFormatName = "VST3";
    renamed.fileOrIdentifier = "C:/VST3/My Mix Helper.vst3";
    renamed.uniqueId = juceVst3UniqueId(kManufacturerCode, kPluginCode);
    CHECK(isKhensuCopilot(renamed));
    renamed.uniqueId = juceVst3UniqueId(kManufacturerCode, kAraPluginCode);
    CHECK(isKhensuCopilot(renamed));

    juce::PluginDescription au;
    au.name = "Something";
    au.pluginFormatName = "AudioUnit";
    au.fileOrIdentifier = "AudioUnit:Effects/aufx,KCoA,KhMx";
    CHECK(isKhensuCopilot(au));

    juce::PluginDescription araBundle;
    araBundle.name = "Something";
    araBundle.fileOrIdentifier = "C:/Program Files/Common Files/VST3/Khensu Copilot ARA.vst3";
    CHECK(isKhensuCopilot(araBundle));
}

TEST_CASE("The self-hosting guard leaves other plugins alone (LOW-18)", "[plugin][plg24][low18]")
{
    juce::PluginDescription other;
    other.name = "Pro-Q 3";
    other.manufacturerName = "FabFilter";
    other.pluginFormatName = "VST3";
    other.fileOrIdentifier = "C:/Program Files/Common Files/VST3/FabFilter Pro-Q 3.vst3";
    other.uniqueId = juceVst3UniqueId(kManufacturerCode, 0x50726f51u); // another plugin code
    CHECK_FALSE(isKhensuCopilot(other));

    // Our name from someone else's company is not ours.
    juce::PluginDescription impostor;
    impostor.name = "Khensu Copilot";
    impostor.manufacturerName = "OtherCo";
    CHECK_FALSE(isKhensuCopilot(impostor));

    // The class-id hash only means something for VST3.
    juce::PluginDescription notVst3;
    notVst3.name = "Other";
    notVst3.pluginFormatName = "AudioUnit";
    notVst3.fileOrIdentifier = "AudioUnit:Effects/aufx,Othr,Manu";
    notVst3.uniqueId = juceVst3UniqueId(kManufacturerCode, kPluginCode);
    CHECK_FALSE(isKhensuCopilot(notVst3));
}

TEST_CASE("The class-id hash matches what JUCE reports for the built Copilot VST3 (LOW-18)",
          "[plugin][plg24][low18][vst3-roundtrip]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    const juce::File bundle(juce::String(KHENSU_COPILOT_VST3_PATH));
    if (!bundle.exists()) SKIP("built VST3 not found at " + bundle.getFullPathName().toStdString());

    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> types;
    format.findAllTypesForFile(types, bundle.getFullPathName());
    REQUIRE_FALSE(types.isEmpty());
    CHECK(types[0]->uniqueId == juceVst3UniqueId(kManufacturerCode, kPluginCode));

    // Renamed: the guard still knows it.
    auto renamed = *types[0];
    renamed.name = "Renamed";
    renamed.descriptiveName = "Renamed";
    renamed.manufacturerName = "Someone";
    renamed.fileOrIdentifier = "C:/VST3/Renamed.vst3";
    CHECK(isKhensuCopilot(renamed));
}
