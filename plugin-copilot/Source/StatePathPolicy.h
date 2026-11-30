// plugin-copilot/Source/StatePathPolicy.h
// CRIT-04 / MED-20 (opus audit): which file paths a restored plugin state
// (a project, a track template, a preset) may make the plugin open by itself.
//
// A state blob is data from whoever made the project. Opening a hosted
// plugin path from it loads a DLL (its DllMain and static initialisers run
// in the DAW); opening a reference path from it reads a file, and a UNC path
// makes Windows authenticate to that host over SMB (NetNTLM hash leak). So a
// restored path is only acted on without asking when it is a plain local
// path on a fixed drive - and, for a hosted plugin, when it also lies in a
// standard plugin folder or is one the user has loaded on this machine
// before. Anything else is kept (the state round-trips unchanged) but not
// opened until the user confirms it.
//
// Pure decisions on strings; the caller supplies the drive check and the
// lists, so every rule is unit-testable without touching the disk.
#pragma once
#include <JuceHeader.h>
#include <functional>

namespace khensu::copilot::state_paths {

enum class PathVerdict {
    Ok,           ///< an absolute local path (and on a fixed drive, when checked)
    Empty,        ///< no path
    NotAbsolute,  ///< relative, or drive-relative ("\\foo", "C:foo")
    NetworkPath,  ///< UNC ("\\\\host\\share"), "//host/share" or a URL ("smb://", "file://")
    DevicePath,   ///< "\\\\?\\", "\\\\.\\", "\\??\\" or a reserved device name (CON, NUL, COM1, ...)
    Malformed,    ///< ".." components, an alternate data stream (":" after the drive), control characters
    NotLocalDrive ///< absolute, but not on a local fixed drive (a mapped network drive, removable media)
};

/// A short reason for the user ("" for Ok).
inline juce::String describe(PathVerdict verdict)
{
    switch (verdict) {
    case PathVerdict::Ok:
        return {};
    case PathVerdict::Empty:
        return "no path";
    case PathVerdict::NotAbsolute:
        return "not an absolute path";
    case PathVerdict::NetworkPath:
        return "a network path";
    case PathVerdict::DevicePath:
        return "a device path";
    case PathVerdict::Malformed:
        return "a malformed path";
    case PathVerdict::NotLocalDrive:
        return "not on a local drive";
    }
    return "an unsupported path";
}

namespace detail {
inline bool isReservedDeviceName(const juce::String& component)
{
    // Windows treats these as devices in any folder and with any extension.
    const auto stem = component.upToFirstOccurrenceOf(".", false, false).trimEnd().toUpperCase();
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$")
        return true;
    if (stem.length() == 4 && (stem.startsWith("COM") || stem.startsWith("LPT"))) {
        const auto digit = stem[3];
        return digit >= '1' && digit <= '9';
    }
    return false;
}

/// Backslashes everywhere, so one set of prefix checks covers both spellings.
inline juce::String normalised(const juce::String& path) { return path.trim().replaceCharacter('/', '\\'); }

/// Case-insensitive on Windows (and macOS's default file system), exact elsewhere.
inline bool samePathText(const juce::String& a, const juce::String& b)
{
#if JUCE_WINDOWS || JUCE_MAC
    return a.equalsIgnoreCase(b);
#else
    return a == b;
#endif
}
} // namespace detail

/// The text-only rules: no network, device or malformed paths; absolute.
/// Never touches the file system.
inline PathVerdict classifyPathText(const juce::String& path)
{
    const auto trimmed = path.trim();
    if (trimmed.isEmpty()) return PathVerdict::Empty;
    for (auto p = trimmed.getCharPointer(); !p.isEmpty(); ++p)
        if (static_cast<juce::uint32>(*p) < 0x20u) return PathVerdict::Malformed;
    if (trimmed.contains("://") || trimmed.startsWithIgnoreCase("file:")) return PathVerdict::NetworkPath;

    const auto norm = detail::normalised(trimmed);
    if (norm.startsWith("\\\\?\\") || norm.startsWith("\\\\.\\") || norm.startsWith("\\??\\"))
        return PathVerdict::DevicePath;
    if (norm.startsWith("\\\\")) return PathVerdict::NetworkPath;

    juce::StringArray components;
    components.addTokens(norm, "\\", "");
    for (const auto& c : components)
        if (c == "..") return PathVerdict::Malformed;

#if JUCE_WINDOWS
    const bool driveAbsolute =
        norm.length() >= 3 && juce::CharacterFunctions::isLetter(norm[0]) && norm[1] == ':' && norm[2] == '\\';
    if (!driveAbsolute) return PathVerdict::NotAbsolute;
    if (norm.substring(2).containsChar(':')) return PathVerdict::Malformed; // file:stream
    for (const auto& c : components)
        if (detail::isReservedDeviceName(c)) return PathVerdict::DevicePath;
#else
    if (!trimmed.startsWithChar('/')) return PathVerdict::NotAbsolute;
    if (trimmed.startsWith("//")) return PathVerdict::NetworkPath;
#endif
    return PathVerdict::Ok;
}

/// The text rules, then `onLocalFixedDrive` (only called for a path that
/// passed them, so it never makes Windows contact a network host).
inline PathVerdict classifyRestoredPath(const juce::String& path,
                                        const std::function<bool(const juce::String&)>& onLocalFixedDrive)
{
    const auto verdict = classifyPathText(path);
    if (verdict != PathVerdict::Ok) return verdict;
    if (onLocalFixedDrive && !onLocalFixedDrive(path.trim())) return PathVerdict::NotLocalDrive;
    return PathVerdict::Ok;
}

/// The default drive check: a local fixed disk (not a network, removable or
/// optical drive). Call only after classifyPathText() returned Ok.
inline bool isOnLocalFixedDrive(const juce::String& path)
{
    const juce::File file(path.trim());
    return file.isOnHardDisk();
}

/// True when `path` is `root` itself or lies inside it (component-wise, so
/// "C:\\VST3x" is not inside "C:\\VST3").
inline bool isInsideRoot(const juce::String& path, const juce::String& root)
{
    auto p = detail::normalised(path);
    auto r = detail::normalised(root);
    while (r.endsWithChar('\\'))
        r = r.dropLastCharacters(1);
    if (r.isEmpty()) return false;
    if (detail::samePathText(p, r)) return true;
    if (p.length() <= r.length()) return false;
    return detail::samePathText(p.substring(0, r.length()), r) && p[r.length()] == '\\';
}

/// What a restored hosted-plugin slot does.
enum class HostedRestore {
    Load,          ///< load the module now (as before)
    AwaitApproval, ///< keep a placeholder; load only after the user confirms the path
    Refuse         ///< keep a placeholder; never load from the state (network / device / malformed)
};

/// The hosted-plugin rule (CRIT-04): a plain local path on a fixed drive,
/// in one of `standardRoots` (the platform's plugin folders) or equal to one
/// of `approvedPaths` (plugins the user loaded or confirmed on this
/// machine). A network, device or malformed path is refused outright; any
/// other path waits for the user.
inline HostedRestore decideHostedRestore(const juce::String& path, const juce::StringArray& standardRoots,
                                         const juce::StringArray& approvedPaths,
                                         const std::function<bool(const juce::String&)>& onLocalFixedDrive)
{
    const auto text = classifyPathText(path);
    if (text == PathVerdict::NetworkPath || text == PathVerdict::DevicePath || text == PathVerdict::Malformed)
        return HostedRestore::Refuse;
    if (text != PathVerdict::Ok) return HostedRestore::AwaitApproval;
    for (const auto& approved : approvedPaths)
        if (detail::samePathText(detail::normalised(approved), detail::normalised(path))) {
            // A path the user chose stays approved even off a fixed drive
            // (an external SSD with their plugins); never a network share,
            // which the text rules above already refused.
            return HostedRestore::Load;
        }
    if (onLocalFixedDrive && !onLocalFixedDrive(path.trim())) return HostedRestore::AwaitApproval;
    for (const auto& root : standardRoots)
        if (isInsideRoot(path, root)) return HostedRestore::Load;
    return HostedRestore::AwaitApproval;
}

/// The reference-track rule (MED-20): load automatically only a plain local
/// path on a fixed drive; anything else asks the user to choose it again.
inline bool mayAutoLoadReference(const juce::String& path,
                                 const std::function<bool(const juce::String&)>& onLocalFixedDrive,
                                 juce::String* reason = nullptr)
{
    const auto verdict = classifyRestoredPath(path, onLocalFixedDrive);
    if (reason != nullptr) *reason = describe(verdict);
    return verdict == PathVerdict::Ok;
}

} // namespace khensu::copilot::state_paths
