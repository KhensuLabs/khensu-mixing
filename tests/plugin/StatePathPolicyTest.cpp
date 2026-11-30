// tests/plugin/StatePathPolicyTest.cpp
// CRIT-04 / MED-20 (opus audit): the rules deciding which paths from a
// restored plugin state the plugin may open by itself (StatePathPolicy.h).
// Pure string decisions; the drive check is injected.
#include <catch2/catch_test_macros.hpp>

#include "../../plugin-copilot/Source/StatePathPolicy.h"

namespace sp = khensu::copilot::state_paths;
using sp::HostedRestore;
using sp::PathVerdict;

namespace {
bool alwaysLocal(const juce::String&) { return true; }
bool neverLocal(const juce::String&) { return false; }
} // namespace

TEST_CASE("Network, device and malformed paths are never treated as local (CRIT-04 / MED-20)",
          "[plugin][opus][crit04][med20][paths]")
{
    CHECK(sp::classifyPathText("") == PathVerdict::Empty);
    CHECK(sp::classifyPathText("   ") == PathVerdict::Empty);
    CHECK(sp::classifyPathText("\\\\127.0.0.1\\share\\x.vst3") == PathVerdict::NetworkPath);
    CHECK(sp::classifyPathText("//attacker/share/x.vst3") == PathVerdict::NetworkPath);
    CHECK(sp::classifyPathText("\\\\attacker@SSL\\DavWWWRoot\\x.vst3") == PathVerdict::NetworkPath);
    CHECK(sp::classifyPathText("smb://host/share/a.wav") == PathVerdict::NetworkPath);
    CHECK(sp::classifyPathText("file:///C:/a.wav") == PathVerdict::NetworkPath);
    CHECK(sp::classifyPathText("\\\\?\\C:\\plugins\\x.vst3") == PathVerdict::DevicePath);
    CHECK(sp::classifyPathText("\\\\.\\pipe\\x") == PathVerdict::DevicePath);
    CHECK(sp::classifyPathText("\\??\\C:\\x.vst3") == PathVerdict::DevicePath);
    CHECK(sp::classifyPathText("relative/x.vst3") == PathVerdict::NotAbsolute);
    CHECK(sp::classifyPathText(juce::String("C:\\a") + juce::String::charToString(0x07) + "b.wav")
          == PathVerdict::Malformed);
#if JUCE_WINDOWS
    CHECK(sp::classifyPathText("C:\\Program Files\\Common Files\\VST3\\A.vst3") == PathVerdict::Ok);
    CHECK(sp::classifyPathText("C:/plugins/stateful.vst3") == PathVerdict::Ok);
    CHECK(sp::classifyPathText("\\plugins\\x.vst3") == PathVerdict::NotAbsolute);
    CHECK(sp::classifyPathText("C:plugins\\x.vst3") == PathVerdict::NotAbsolute);
    CHECK(sp::classifyPathText("C:\\x\\..\\..\\y.vst3") == PathVerdict::Malformed);
    CHECK(sp::classifyPathText("C:\\x\\a.wav:hidden") == PathVerdict::Malformed);
    CHECK(sp::classifyPathText("C:\\x\\NUL.wav") == PathVerdict::DevicePath);
    CHECK(sp::classifyPathText("C:\\x\\com1") == PathVerdict::DevicePath);
    CHECK(sp::classifyPathText("C:\\x\\COM10.wav") == PathVerdict::Ok); // only COM1-COM9 are devices
    CHECK(sp::classifyPathText("C:\\x\\console.wav") == PathVerdict::Ok);
#else
    CHECK(sp::classifyPathText("/Library/Audio/Plug-Ins/VST3/A.vst3") == PathVerdict::Ok);
    CHECK(sp::classifyPathText("/x/../y.vst3") == PathVerdict::Malformed);
#endif
}

TEST_CASE("The drive check runs only for paths that passed the text rules", "[plugin][opus][med20][paths]")
{
    int calls = 0;
    const auto counting = [&calls](const juce::String&) {
        ++calls;
        return true;
    };
    CHECK(sp::classifyRestoredPath("\\\\host\\share\\a.wav", counting) == PathVerdict::NetworkPath);
    CHECK(calls == 0); // a UNC path must never reach a call that could touch the network
#if JUCE_WINDOWS
    const juce::String local = "C:\\music\\ref.wav";
#else
    const juce::String local = "/Users/me/ref.wav";
#endif
    CHECK(sp::classifyRestoredPath(local, counting) == PathVerdict::Ok);
    CHECK(calls == 1);
    CHECK(sp::classifyRestoredPath(local, neverLocal) == PathVerdict::NotLocalDrive);

    juce::String why;
    CHECK(sp::mayAutoLoadReference(local, alwaysLocal, &why));
    CHECK(why.isEmpty());
    CHECK_FALSE(sp::mayAutoLoadReference("\\\\127.0.0.1\\x\\a.wav", alwaysLocal, &why));
    CHECK(why == "a network path");
    CHECK_FALSE(sp::mayAutoLoadReference(local, neverLocal, &why));
    CHECK(why == "not on a local drive");
}

TEST_CASE("A restored hosted plugin loads only from a standard folder or an approved path (CRIT-04)",
          "[plugin][opus][crit04][paths]")
{
#if JUCE_WINDOWS
    const juce::StringArray roots{"C:\\Program Files\\Common Files\\VST3"};
    const juce::String inRoot = "C:\\Program Files\\Common Files\\VST3\\Vendor\\Good.vst3";
    const juce::String lookAlike = "C:\\Program Files\\Common Files\\VST3x\\Evil.vst3";
    const juce::String beside = "D:\\Projects\\Song\\plugin.vst3";
    const juce::String mixedCase = "c:/program files/common files/vst3/Vendor/Good.vst3";
#else
    const juce::StringArray roots{"/Library/Audio/Plug-Ins/VST3"};
    const juce::String inRoot = "/Library/Audio/Plug-Ins/VST3/Vendor/Good.vst3";
    const juce::String lookAlike = "/Library/Audio/Plug-Ins/VST3x/Evil.vst3";
    const juce::String beside = "/Users/me/Projects/Song/plugin.vst3";
    const juce::String mixedCase = "/Library/Audio/Plug-Ins/VST3/Vendor/Good.vst3";
#endif
    const juce::StringArray none;

    CHECK(sp::decideHostedRestore(inRoot, roots, none, alwaysLocal) == HostedRestore::Load);
    CHECK(sp::decideHostedRestore(mixedCase, roots, none, alwaysLocal) == HostedRestore::Load);
    CHECK(sp::decideHostedRestore(lookAlike, roots, none, alwaysLocal) == HostedRestore::AwaitApproval);
    // A DLL shipped beside a project: asks first.
    CHECK(sp::decideHostedRestore(beside, roots, none, alwaysLocal) == HostedRestore::AwaitApproval);
    // ... unless the user loaded or confirmed that exact path on this machine.
    CHECK(sp::decideHostedRestore(beside, roots, juce::StringArray{beside}, alwaysLocal) == HostedRestore::Load);
    // A standard folder on a non-fixed drive (a mapped network drive) asks.
    CHECK(sp::decideHostedRestore(inRoot, roots, none, neverLocal) == HostedRestore::AwaitApproval);
    // Network, device and malformed paths are refused - approval or not.
    for (const juce::String bad : {"\\\\attacker\\share\\x.vst3", "//attacker/share/x.vst3",
                                   "\\\\?\\C:\\Program Files\\Common Files\\VST3\\x.vst3"}) {
        INFO(bad);
        CHECK(sp::decideHostedRestore(bad, roots, juce::StringArray{bad}, alwaysLocal) == HostedRestore::Refuse);
    }
    CHECK(sp::decideHostedRestore("", roots, none, alwaysLocal) == HostedRestore::AwaitApproval);
}

TEST_CASE("isInsideRoot compares whole path components", "[plugin][opus][crit04][paths]")
{
    CHECK(sp::isInsideRoot("C:\\VST3\\a.vst3", "C:\\VST3"));
    CHECK(sp::isInsideRoot("C:\\VST3\\a.vst3", "C:\\VST3\\"));
    CHECK(sp::isInsideRoot("C:/VST3/sub/a.vst3", "C:\\VST3"));
    CHECK(sp::isInsideRoot("C:\\VST3", "C:\\VST3"));
    CHECK_FALSE(sp::isInsideRoot("C:\\VST3x\\a.vst3", "C:\\VST3"));
    CHECK_FALSE(sp::isInsideRoot("C:\\VST", "C:\\VST3"));
    CHECK_FALSE(sp::isInsideRoot("C:\\a.vst3", ""));
}
