// desktop-app/Source/UpdateInstaller.h
#pragma once
#include <JuceHeader.h>

// Installs a downloaded update when the user chooses "Install and restart"
// (SHIP-4, AUD-SEC-001).
//
// The user starts the download from the update notice; the service keeps the
// installer in <config dir>/updates/ only if it matches the SHA-256 GitHub
// publishes. The desktop records it here as pending, and "Install and restart"
// runs it silently into the same folders and opens the new version. Nothing
// installs on its own: closing the app with an update downloaded leaves it
// for next time. Only an installed copy updates itself: a build run from a
// source tree never launches an installer.
namespace khensu::update_installer {

/// The installer the service reported ready, or {} - only a file inside an
/// "updates" folder named like a Khensu installer for this OS is accepted.
bool setPending(const juce::File& installer, const juce::String& version);
juce::File pendingInstaller();
juce::String pendingVersion();
void clearPending();

/// Whether `installer` looks like one the service downloaded for this OS.
bool isAcceptableInstaller(const juce::File& installer);

/// True for a copy installed by the Khensu installer: on Windows the exe sits
/// beside unins000.exe; on macOS the app bundle lives in an Applications folder.
bool isInstalledCopy(const juce::File& runningExecutable);

/// The silent-install arguments (Windows / Inno Setup). `allUsers` keeps an
/// elevated install under Program Files; `relaunch` opens the new version.
juce::StringArray windowsInstallerArgs(bool relaunch, bool allUsers, const juce::File& log);

/// AUD-SEC-002: the installed Khensu plug-in binaries (VST3, ARA, CLAP) in the
/// system-wide and per-user plug-in folders.
juce::Array<juce::File> installedPluginBinaries();

/// The programs that have any of `files` open, by name ("FL Studio"). This
/// process counts only when `includeThisProcess` (tests). Windows asks the
/// Restart Manager, which needs no write access to the files; elsewhere the
/// list is empty.
juce::StringArray programsUsing(const juce::Array<juce::File>& files, bool includeThisProcess = false);

/// The DAWs that have a Khensu plug-in loaded. While one does, the installer
/// cannot replace the plug-in and would leave the app and the plug-in on
/// different versions, so "Install and restart" waits for them to close.
juce::StringArray pluginHostsRunning();

/// Starts the pending installer as a detached process. Returns false (and does
/// nothing) when there is none, it is not acceptable, this copy is not an
/// installed one, or it was already launched in this run.
bool launchPending(bool relaunch);

} // namespace khensu::update_installer
