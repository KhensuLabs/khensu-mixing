// tests/plugin/OpusAuditStateTest.cpp
// Opus audit fixes to the plugin's saved state and parameters:
// CRIT-02 (deeply nested state XML), CRIT-04 (restored hosted-plugin paths),
// MED-20 (restored reference path), HIGH-02 / LOW-09 (desktop-pushed values
// saved, non-finite ones ignored), MED-05 (a newer state is not migrated
// again), MED-06 (snapshots / presets / programs carry eq_vintage,
// sat_oversampling and lim_link), MED-18 (parameter version hints, ids
// unchanged) and LOW-22 (units).
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/PluginProcessor.h"
#include "FakeHostedInstances.h"

#include <atomic>
#include <cmath>
#include <limits>
#include <string>
#include <thread>

using khensu::KhensuCopilotProcessor;
using khensu::test::StatefulInstance;
using P = khensu::KhensuCopilotProcessor::ParamIDs;

namespace {
float plain(KhensuCopilotProcessor& proc, const char* id) { return proc.getParamPlain(id); }

void setPlain(KhensuCopilotProcessor& proc, const char* id, float value)
{
    auto* p = proc.getAPVTS().getParameter(id);
    p->setValueNotifyingHost(p->convertTo0to1(value));
}

void pump(int ms = 50) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

template <typename Pred> bool pumpUntil(Pred done, int timeoutMs)
{
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(timeoutMs);
    while (!done()) {
        if (juce::Time::getMillisecondCounter() > deadline) return false;
        pump(10);
    }
    return true;
}

juce::MemoryBlock save(KhensuCopilotProcessor& proc)
{
    juce::MemoryBlock block;
    proc.getStateInformation(block);
    return block;
}

juce::ValueTree toTree(const juce::MemoryBlock& block)
{
    std::unique_ptr<juce::XmlElement> xml(
        juce::AudioProcessor::getXmlFromBinary(block.getData(), static_cast<int>(block.getSize())));
    return xml != nullptr ? juce::ValueTree::fromXml(*xml) : juce::ValueTree();
}

juce::MemoryBlock fromTree(const juce::ValueTree& tree)
{
    juce::MemoryBlock block;
    std::unique_ptr<juce::XmlElement> xml(tree.createXml());
    juce::AudioProcessor::copyXmlToBinary(*xml, block);
    return block;
}

/// A binary state blob around raw XML text (copyXmlToBinary's layout).
juce::MemoryBlock rawStateBlob(const std::string& xmlText)
{
    juce::MemoryBlock block;
    {
        juce::MemoryOutputStream out(block, false);
        out.writeInt(0x21324356);
        out.writeInt(static_cast<int>(xmlText.size()));
        out.write(xmlText.data(), xmlText.size());
        out.writeByte(0);
    }
    return block;
}

float savedParam(const juce::MemoryBlock& block, const char* id)
{
    const auto node = toTree(block).getChildWithProperty("id", juce::String(id));
    return node.isValid() ? static_cast<float>(static_cast<double>(node.getProperty("value"))) : -1.0e9f;
}

struct TempFile {
    juce::File file = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getNonexistentChildFile("khensu-approved-plugins", ".txt");
    TempFile() { KhensuCopilotProcessor::setApprovedPluginListFileForTesting(file); }
    ~TempFile()
    {
        file.deleteFile();
        KhensuCopilotProcessor::setApprovedPluginListFileForTesting(juce::File());
    }
};
} // namespace

// ---- CRIT-02 ------------------------------------------------------------------------

TEST_CASE("A deeply nested state blob is rejected before parsing, without a crash (CRIT-02)",
          "[plugin][opus][crit02][state]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, 48000.0, 512);
    setPlain(proc, P::eqGainDb, -4.0f);
    const auto before = save(proc);

    // 200 000 levels under the correct root: the recursive parser overflowed
    // the stack on this before the fix (the test runner crashed).
    constexpr int kDepth = 200000;
    std::string xml = "<KhensuCopilotState>";
    xml.reserve(static_cast<size_t>(kDepth) * 7 + 64);
    for (int i = 0; i < kDepth; ++i) xml += "<a>";
    for (int i = 0; i < kDepth; ++i) xml += "</a>";
    xml += "</KhensuCopilotState>";
    const auto deep = rawStateBlob(xml);
    proc.setStateInformation(deep.getData(), static_cast<int>(deep.getSize()));
    CHECK(proc.lastStateRejection().contains("nested"));
    CHECK(save(proc) == before);

    // A wide (not deep) flood of elements is refused too.
    std::string wide = "<KhensuCopilotState>";
    for (int i = 0; i < KhensuCopilotProcessor::kMaxStateXmlElements + 10; ++i) wide += "<b/>";
    wide += "</KhensuCopilotState>";
    const auto flood = rawStateBlob(wide);
    proc.setStateInformation(flood.getData(), static_cast<int>(flood.getSize()));
    CHECK(proc.lastStateRejection().contains("elements"));
    CHECK(save(proc) == before);

    // Quoted values and comments do not confuse the depth count, and the real
    // state (3 deep, with a hosted chain) still loads.
    proc.prepareToPlay(48000.0, 512);
    proc.addPluginInstanceToChain(std::make_unique<StatefulInstance>(juce::MemoryBlock("x>y<z", 5)), "S",
                                  "C:/plugins/not-here.vst3");
    const auto withChain = save(proc);
    KhensuCopilotProcessor restored;
    restored.setStateInformation(withChain.getData(), static_cast<int>(withChain.getSize()));
    CHECK(restored.lastStateRejection().isEmpty());
    CHECK(plain(restored, P::eqGainDb) == Catch::Approx(-4.0f).margin(0.05f));

    auto tree = toTree(before);
    REQUIRE(tree.isValid());
    std::unique_ptr<juce::XmlElement> xmlEl(tree.createXml());
    auto text = xmlEl->toString(juce::XmlElement::TextFormat().singleLine()).toStdString();
    const auto rootEnd = text.find('>', text.find("<KhensuCopilotState")) + 1;
    text.insert(rootEnd, "<!-- <<<< </a></a> -->");
    const auto commented = rawStateBlob(text);
    KhensuCopilotProcessor parsed;
    parsed.setStateInformation(commented.getData(), static_cast<int>(commented.getSize()));
    CHECK(parsed.lastStateRejection().isEmpty());
    CHECK(plain(parsed, P::eqGainDb) == Catch::Approx(-4.0f).margin(0.05f));
    pumpUntil([&] { return !restored.isHostedRestorePending(); }, 2000);
}

// ---- CRIT-04 ------------------------------------------------------------------------

TEST_CASE("Restored hosted plugins outside the policy stay placeholders until confirmed (CRIT-04)",
          "[plugin][opus][crit04][state]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    TempFile approvedList;
    const auto temp = juce::File::getSpecialLocation(juce::File::tempDirectory);
    const juce::String unc = "\\\\127.0.0.1\\share\\evil.vst3";
    const auto unknown = temp.getChildFile("khensu-unknown-" + juce::Uuid().toString() + ".vst3").getFullPathName();
    const auto approved = temp.getChildFile("khensu-approved-" + juce::Uuid().toString() + ".vst3").getFullPathName();
    KhensuCopilotProcessor::approveHostedPluginPath(approved);
    CHECK(KhensuCopilotProcessor::isHostedPluginPathApproved(approved));
    CHECK(approvedList.file.loadFileAsString().contains(approved));

    const juce::MemoryBlock childState("opaque-child", 12);
    juce::MemoryBlock saved;
    {
        KhensuCopilotProcessor source;
        source.setPlayConfigDetails(2, 2, 48000.0, 512);
        source.prepareToPlay(48000.0, 512);
        for (const auto& path : {unc, unknown, approved})
            source.addPluginInstanceToChain(std::make_unique<StatefulInstance>(childState), "Slot", path);
        saved = save(source);
        source.clearHostedPluginChain();
    }

    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, 48000.0, 512);
    proc.prepareToPlay(48000.0, 512);
    proc.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    REQUIRE(pumpUntil([&] { return !proc.isHostedRestorePending(); }, 3000));

    const auto slots = proc.getHostedPluginSlots();
    REQUIRE(slots.size() == 3);
    for (const auto& slot : slots) CHECK(slot.missing); // nothing loaded from the project
    // The UNC path is refused outright: never offered for loading.
    CHECK_FALSE(proc.isHostedSlotAwaitingApproval(0));
    CHECK_FALSE(slots[0].needsConfirmation);
    CHECK_FALSE(proc.approveAndLoadHostedSlot(0));
    // A local path the user never chose waits for a confirmation.
    CHECK(proc.isHostedSlotAwaitingApproval(1));
    CHECK(slots[1].needsConfirmation);
    // An approved path went down the normal load path (missing here, so a
    // plain placeholder - not one that asks).
    CHECK_FALSE(proc.isHostedSlotAwaitingApproval(2));

    // Nothing is lost: a save writes every slot back with its path and state.
    const auto chain = toTree(save(proc)).getChildWithName("KhensuHostedChain");
    REQUIRE(chain.getNumChildren() == 3);
    CHECK(chain.getChild(0).getProperty("filePath").toString() == unc);
    CHECK(chain.getChild(1).getProperty("filePath").toString() == unknown);
    const auto* blob = chain.getChild(1).getProperty("pluginState").getBinaryData();
    REQUIRE(blob != nullptr);
    CHECK(*blob == childState);

    // Confirming the slot remembers the path; the load then fails here (no
    // such file) and the slot becomes an ordinary missing placeholder.
    std::atomic<int> completed{-1};
    CHECK(proc.approveAndLoadHostedSlot(1, [&completed](bool ok) { completed.store(ok ? 1 : 0); }));
    REQUIRE(pumpUntil([&] { return completed.load() >= 0; }, 3000));
    CHECK(completed.load() == 0);
    CHECK(KhensuCopilotProcessor::isHostedPluginPathApproved(unknown));
    CHECK_FALSE(proc.isHostedSlotAwaitingApproval(1));
    CHECK(proc.getHostedPluginSlots().size() == 3);
    proc.clearHostedPluginChain();
}

// ---- MED-20 -------------------------------------------------------------------------

TEST_CASE("A UNC reference path from a project is never opened (MED-20)", "[plugin][opus][med20][state]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor source;
    auto tree = toTree(save(source));
    const juce::String unc = "\\\\127.0.0.1\\x\\a.wav";
    tree.setProperty("khensuReferencePath", unc, nullptr);
    const auto blob = fromTree(tree);

    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, 48000.0, 512);
    proc.prepareToPlay(48000.0, 512);
    proc.setStateInformation(blob.getData(), static_cast<int>(blob.getSize()));
    pump(100);
    CHECK_FALSE(proc.isReferenceLoading()); // loadReferenceAsync was never called
    CHECK(proc.getReference() == nullptr);
    CHECK(proc.getReferenceStatus().contains("not loaded"));
    // The path itself round-trips (the project is not changed by opening it).
    CHECK(proc.getReferencePath() == unc);
    CHECK(toTree(save(proc)).getProperty("khensuReferencePath").toString() == unc);
}

// ---- HIGH-02 / LOW-09 ---------------------------------------------------------------

TEST_CASE("Every desktop-pushed value is saved, not only the first (HIGH-02)", "[plugin][opus][high02][state]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, 48000.0, 512);
    for (const float value : {-3.0f, -6.0f}) {
        std::thread worker([&proc, value] { proc.setParamThreadSafe(P::eqGainDb, value); });
        worker.join();
        pump(50);
    }
    CHECK(plain(proc, P::eqGainDb) == Catch::Approx(-6.0f).margin(0.05f)); // what the audio thread reads
    const auto blob = save(proc);
    CHECK(savedParam(blob, P::eqGainDb) == Catch::Approx(-6.0f).margin(0.05f)); // was -3 before the fix

    KhensuCopilotProcessor reloaded;
    reloaded.setStateInformation(blob.getData(), static_cast<int>(blob.getSize()));
    CHECK(plain(reloaded, P::eqGainDb) == Catch::Approx(-6.0f).margin(0.05f));

    // A user edit after the push wins (nothing queued overwrites it).
    setPlain(proc, P::eqGainDb, 2.0f);
    pump(50);
    CHECK(plain(proc, P::eqGainDb) == Catch::Approx(2.0f).margin(0.05f));
}

TEST_CASE("A non-finite pushed value is ignored (LOW-09)", "[plugin][opus][low09][state]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, 48000.0, 512);
    proc.prepareToPlay(48000.0, 512);
    setPlain(proc, P::eqOn, 1.0f);
    setPlain(proc, P::eqGainDb, -2.0f);
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()}) {
        std::thread worker([&proc, bad] { proc.setParamThreadSafe(P::eqGainDb, bad); });
        worker.join();
    }
    pump(50);
    CHECK(plain(proc, P::eqGainDb) == Catch::Approx(-2.0f).margin(0.05f));

    juce::AudioBuffer<float> buffer(2, 512);
    juce::MidiBuffer midi;
    float peak = 0.0f;
    bool finite = true;
    for (int b = 0; b < 8; ++b) {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 512; ++i)
                buffer.setSample(c, i, 0.3f * std::sin(0.05f * static_cast<float>(b * 512 + i)));
        proc.processBlock(buffer, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 512; ++i) {
                finite = finite && std::isfinite(buffer.getSample(c, i));
                peak = juce::jmax(peak, std::abs(buffer.getSample(c, i)));
            }
    }
    CHECK(finite);
    CHECK(peak > 0.05f);
    CHECK(proc.getNonFiniteChainBlocks() == 0);
}

// ---- MED-05 -------------------------------------------------------------------------

TEST_CASE("A v6 state re-saved by an older build keeps its explicit v6 choices (MED-05)",
          "[plugin][opus][med05][state][migration]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor source;
    setPlain(source, P::eqVintage, 0.0f);
    setPlain(source, P::satAutoGain, 1.0f);
    auto tree = toTree(save(source));
    REQUIRE(tree.isValid());
    // What a v5 build writes after loading this v6 state: the unknown PARAM
    // nodes kept, its own version stamped, its own raw-value list (no v6 ids).
    tree.setProperty("khensuStateVersion", 5, nullptr);
    juce::StringArray raw;
    for (const auto& entry : juce::StringArray::fromTokens(tree.getProperty("khensuBoolRaw").toString(), ",", "")) {
        const auto id = entry.upToFirstOccurrenceOf("=", false, false);
        if (id != P::eqVintage && id != P::satAutoGain && id != P::satCurve && id != P::satSoftClip
            && id != P::satOversampling)
            raw.add(entry);
    }
    tree.setProperty("khensuBoolRaw", raw.joinIntoString(","), nullptr);
    const auto restamped = fromTree(tree);

    KhensuCopilotProcessor loaded;
    loaded.setStateInformation(restamped.getData(), static_cast<int>(restamped.getSize()));
    CHECK(loaded.lastStateRejection().isEmpty());
    CHECK(plain(loaded, P::eqVintage) < 0.5f);   // was forced to 1 before the fix
    CHECK(plain(loaded, P::satAutoGain) > 0.5f); // was forced to 0 before the fix

    // A genuine v5 state (no v6 nodes) is still migrated as before.
    for (const char* id : {P::eqVintage, P::satAutoGain}) {
        const auto node = tree.getChildWithProperty("id", juce::String(id));
        if (node.isValid()) tree.removeChild(node, nullptr);
    }
    const auto genuine = fromTree(tree);
    KhensuCopilotProcessor migrated;
    migrated.setStateInformation(genuine.getData(), static_cast<int>(genuine.getSize()));
    CHECK(plain(migrated, P::eqVintage) > 0.5f);
    CHECK(plain(migrated, P::satAutoGain) < 0.5f);
}

TEST_CASE("A state from a newer build keeps its version when saved here (MED-05)", "[plugin][opus][med05][state]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor source;
    auto tree = toTree(save(source));
    tree.setProperty("khensuStateVersion", KhensuCopilotProcessor::kStateVersion + 3, nullptr);
    const auto newer = fromTree(tree);

    KhensuCopilotProcessor proc;
    proc.setStateInformation(newer.getData(), static_cast<int>(newer.getSize()));
    CHECK(proc.lastStateRejection().isEmpty());
    CHECK(proc.getSavedStateVersion() == KhensuCopilotProcessor::kStateVersion + 3);
    CHECK(static_cast<int>(toTree(save(proc)).getProperty("khensuStateVersion"))
          == KhensuCopilotProcessor::kStateVersion + 3);
    // A current state loaded afterwards stamps the current version again.
    const auto current = save(source);
    proc.setStateInformation(current.getData(), static_cast<int>(current.getSize()));
    CHECK(static_cast<int>(toTree(save(proc)).getProperty("khensuStateVersion")) == KhensuCopilotProcessor::kStateVersion);
}

// ---- MED-06 -------------------------------------------------------------------------

TEST_CASE("A/B snapshots carry lim_link, eq_vintage and sat_oversampling (MED-06)", "[plugin][opus][med06][state]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    proc.setPlayConfigDetails(2, 2, 48000.0, 512);
    setPlain(proc, P::limLink, 0.3f);
    setPlain(proc, P::eqVintage, 1.0f);
    setPlain(proc, P::satOversampling, 2.0f);
    proc.switchSnapshot(1); // B starts as a copy of A
    setPlain(proc, P::limLink, 1.0f);
    setPlain(proc, P::eqVintage, 0.0f);
    setPlain(proc, P::satOversampling, 0.0f);
    proc.switchSnapshot(0);
    CHECK(plain(proc, P::limLink) == Catch::Approx(0.3f).margin(0.01f));
    CHECK(plain(proc, P::eqVintage) > 0.5f);
    CHECK(plain(proc, P::satOversampling) == Catch::Approx(2.0f));
    proc.switchSnapshot(1);
    CHECK(plain(proc, P::limLink) == Catch::Approx(1.0f).margin(0.01f));
    CHECK(plain(proc, P::eqVintage) < 0.5f);
    CHECK(plain(proc, P::satOversampling) == Catch::Approx(0.0f));

    // The held snapshot survives a save / load, byte-stable.
    const auto blob = save(proc);
    CHECK(toTree(blob).getProperty("khensuSnapOther").toString().contains(P::limLink));
    KhensuCopilotProcessor restored;
    restored.setStateInformation(blob.getData(), static_cast<int>(blob.getSize()));
    CHECK(save(restored) == blob);
    restored.switchSnapshot(0);
    CHECK(plain(restored, P::limLink) == Catch::Approx(0.3f).margin(0.01f));
    CHECK(plain(restored, P::eqVintage) > 0.5f);
}

TEST_CASE("A snapshot saved before MED-06 keeps the live values of the late controls", "[plugin][opus][med06][state]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor source;
    setPlain(source, P::compOn, 1.0f);
    source.switchSnapshot(1);
    setPlain(source, P::compOn, 0.0f);
    setPlain(source, P::limLink, 0.4f);
    setPlain(source, P::eqVintage, 1.0f); // e.g. a migrated v5 project
    auto tree = toTree(save(source));
    // An older build's snapshot string: no late ids in it.
    juce::StringArray kept;
    for (const auto& entry : juce::StringArray::fromTokens(tree.getProperty("khensuSnapOther").toString(), ",", "")) {
        const auto id = entry.upToFirstOccurrenceOf("=", false, false);
        if (id != P::limLink && id != P::eqVintage && id != P::satOversampling) kept.add(entry);
    }
    REQUIRE(kept.size() > 0);
    tree.setProperty("khensuSnapOther", kept.joinIntoString(","), nullptr);
    const auto old = fromTree(tree);

    KhensuCopilotProcessor proc;
    proc.setStateInformation(old.getData(), static_cast<int>(old.getSize()));
    REQUIRE(proc.getActiveSnapshot() == 1);
    proc.switchSnapshot(0);
    CHECK(plain(proc, P::compOn) > 0.5f);                                  // A's own value
    CHECK(plain(proc, P::limLink) == Catch::Approx(0.4f).margin(0.01f)); // not reset to 100 %
    CHECK(plain(proc, P::eqVintage) > 0.5f);                              // not reset to matched
}

TEST_CASE("User presets and factory programs set lim_link, eq_vintage and sat_oversampling (MED-06)",
          "[plugin][opus][med06][presets]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getNonexistentChildFile("khensu-opus-presets", "");
    proc.setUserPresetDirectoryForTesting(dir);
    proc.setLegacyUserPresetDirectoryForTesting(dir.getChildFile("legacy"));

    setPlain(proc, P::limLink, 0.25f);
    setPlain(proc, P::eqVintage, 1.0f);
    setPlain(proc, P::satOversampling, 1.0f);
    juce::String error;
    REQUIRE(proc.saveUserPreset("Linked quarter", error));
    const auto files = proc.listUserPresets();
    REQUIRE(files.size() == 1);
    CHECK(files[0].preset.params.at(P::limLink) == Catch::Approx(0.25f).margin(0.01f));

    proc.setCurrentProgram(0); // Bypass (flat): the defaults
    CHECK(plain(proc, P::limLink) == Catch::Approx(1.0f).margin(0.01f));
    CHECK(plain(proc, P::eqVintage) < 0.5f);
    CHECK(plain(proc, P::satOversampling) == Catch::Approx(0.0f));

    REQUIRE(proc.loadUserPreset(files[0].file, error));
    CHECK(plain(proc, P::limLink) == Catch::Approx(0.25f).margin(0.01f));
    CHECK(plain(proc, P::eqVintage) > 0.5f);
    CHECK(plain(proc, P::satOversampling) == Catch::Approx(1.0f));

    // An older preset without them still loads; they take their defaults.
    auto preset = files[0].preset;
    for (const char* id : {P::limLink, P::eqVintage, P::satOversampling}) preset.params.erase(id);
    preset.name = "Old preset";
    juce::File written;
    REQUIRE(khensu::presets::save(preset, dir, written, error));
    REQUIRE(proc.loadUserPreset(written, error));
    CHECK(plain(proc, P::limLink) == Catch::Approx(1.0f).margin(0.01f));
    CHECK(plain(proc, P::eqVintage) < 0.5f);
    dir.deleteRecursively();
}

// ---- MED-18 / LOW-22 ----------------------------------------------------------------

TEST_CASE("Every parameter has a version hint and the same string id (MED-18)", "[plugin][opus][med18][params]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    int count = 0;
    for (auto* parameter : proc.getParameters()) {
        auto* ranged = dynamic_cast<juce::RangedAudioParameter*>(parameter);
        REQUIRE(ranged != nullptr);
        INFO(ranged->getParameterID());
        CHECK(ranged->getVersionHint() >= 1);
        // The ids hosts key automation and VST3 / CLAP parameter numbers on
        // are the plain strings - unchanged by the hint.
        CHECK(proc.getAPVTS().getParameter(ranged->getParameterID()) == ranged);
        ++count;
    }
    CHECK(count > 100);
    for (const char* id : KhensuCopilotProcessor::kDspParamIds) CHECK(proc.getAPVTS().getParameter(id) != nullptr);
    CHECK(proc.getAPVTS().getParameter("hpf_freq") != nullptr);
    CHECK(proc.getAPVTS().getParameter("lim_link") != nullptr);
}

TEST_CASE("Continuous parameters carry units; their text round-trips (LOW-22)", "[plugin][opus][low22][params]")
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    KhensuCopilotProcessor proc;
    const auto label = [&proc](const char* id) { return proc.getAPVTS().getParameter(id)->getLabel(); };
    CHECK(label(P::hpfFreq) == "Hz");
    CHECK(label(P::bassMonoFreq) == "Hz");
    CHECK(label(P::compAttackMs) == "ms");
    CHECK(label(P::tsReleaseMs) == "ms");
    CHECK(label(P::eqGainDb) == "dB");
    CHECK(label(P::outGainDb) == "dB");
    CHECK(label(P::satDriveDb) == "dB");
    CHECK(label(P::eqQ).isEmpty());
    CHECK(label(P::satMix).isEmpty()); // its text already says "%"
    for (const char* id : {P::hpfFreq, P::compAttackMs, P::eqGainDb, P::outGainDb}) {
        INFO(id);
        auto* p = proc.getAPVTS().getParameter(id);
        for (const float v : {0.1f, 0.37f, 0.8f}) {
            const auto text = p->getText(v, 64);
            CHECK(p->getText(p->getValueForText(text), 64) == text);
        }
    }
}
