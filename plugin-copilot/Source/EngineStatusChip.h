// plugin-copilot/Source/EngineStatusChip.h
// The editor's one line about the desktop app (AUD-UX-006): whether it is
// there, what works without it, and a click that opens it. The plug-in never
// starts the engine itself - it opens the app, and only when the user asks.
#pragma once
#include <JuceHeader.h>
#include <khensu/ipc/ServiceHealthTracker.h>

namespace khensu::engine_status {

struct Chip {
    juce::String text, tooltip;
    bool opensApp = false; ///< a click opens Khensu Mixing
    bool warn = false;
};

/// `appInstalled`: findDesktopApp() has something to open.
inline Chip chipFor(ipc::ServiceHealthStatus status, bool appInstalled)
{
    const auto without = TRANS("Meters, the built-in chain, live findings and presets work without it. Deep analysis, "
                               "chat and the desktop's issues need it.");
    const auto click = appInstalled ? TRANS("Click to open Khensu Mixing.") : TRANS("Open Khensu Mixing to use them.");
    switch (status) {
    case ipc::ServiceHealthStatus::Connected:
        return {TRANS("Connected to Khensu Mixing"), TRANS("Everything in the plug-in is available."), false, false};
    case ipc::ServiceHealthStatus::Lost:
        return {appInstalled ? TRANS("Disconnected - open Khensu") : TRANS("Disconnected"),
                TRANS("Khensu Mixing was connected and has closed.") + " " + without + " " + click, appInstalled, true};
    case ipc::ServiceHealthStatus::NeverConnected:
        break;
    }
    return {appInstalled ? TRANS("Standalone - open Khensu") : TRANS("Standalone"),
            TRANS("Khensu Mixing is not open.") + " " + without + " " + click, appInstalled, false};
}

/// The installed desktop app, or an empty File. Reads the installer's
/// uninstall entry (packaging/khensu-installer.iss), so a custom folder is found.
inline juce::File findDesktopApp()
{
#if JUCE_WINDOWS
    for (const char* root : {"HKEY_CURRENT_USER", "HKEY_LOCAL_MACHINE"}) {
        // The AppId really ends in "}}": Inno does not unescape it.
        const auto folder = juce::WindowsRegistry::getValue(
            juce::String(root) + "\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                                 "{B3D0F7B4-6C1E-4E9A-9D2F-4B2C1A7E9F10}}_is1\\InstallLocation");
        if (!juce::File::isAbsolutePath(folder)) continue;
        const auto exe = juce::File(folder).getChildFile("Khensu Mixing.exe");
        if (exe.existsAsFile()) return exe;
    }
#elif JUCE_MAC
    for (const auto& folder : {juce::File("/Applications"), juce::File("~/Applications")}) {
        const auto app = folder.getChildFile("Khensu Mixing.app");
        if (app.exists()) return app;
    }
#endif
    return {};
}

} // namespace khensu::engine_status
