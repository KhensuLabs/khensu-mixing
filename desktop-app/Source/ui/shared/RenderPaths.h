// desktop-app/Source/ui/shared/RenderPaths.h
#pragma once
#include <JuceHeader.h>
#include <atomic>
#include <regex>
#include <khensu/common/AppPaths.h>

namespace khensu {

/// Where audio the app generates goes (AUD-UI-001): stems, fix renders,
/// previews. It used to be the song's own folder, so opening one 59 MB file
/// left 316 MB of stems beside it, in a folder a DAW or a cloud client also
/// watches. Now one Khensu folder holds a sub-folder per song; "beside the
/// song" is still there as a choice in Settings.
namespace generated_files {

enum class Mode { Folder, BesideSource };

/// Process environment variable the engine reads to allow writes under a
/// folder that is not in the user's home (common/output_paths.py).
inline constexpr const char* kRootEnv = "KHENSU_GENERATED_DIR";

struct Config {
    Mode mode = Mode::Folder;
    juce::File root; ///< empty = defaultRoot()
};

inline juce::CriticalSection& configLock()
{
    static juce::CriticalSection lock;
    return lock;
}

inline Config& configRef()
{
    static Config config;
    return config;
}

/// Documents/Khensu Mixing; a run with a redirected profile (tests, the
/// screenshot harness, CI) keeps its files beside that profile instead, so it
/// never writes to the user's Documents.
inline juce::File defaultRoot()
{
    const auto redirected = AppPaths::overrideDirectory();
    if (!redirected.empty()) {
        const juce::File data{juce::String(juce::CharPointer_UTF8(redirected.c_str()))};
        return data.getSiblingFile(data.getFileName() + "-files");
    }
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Khensu Mixing");
}

inline Mode mode()
{
    const juce::ScopedLock sl(configLock());
    return configRef().mode;
}

inline juce::File root()
{
    const juce::ScopedLock sl(configLock());
    return configRef().root == juce::File() ? defaultRoot() : configRef().root;
}

/// Applies the Settings choice. `folder` empty or not absolute = the default.
inline void configure(Mode mode, const juce::String& folder)
{
    const juce::ScopedLock sl(configLock());
    configRef().mode = mode;
    configRef().root = juce::File::isAbsolutePath(folder) ? juce::File(folder) : juce::File();
}

/// Swaps the configuration for a scope and puts the old one back (tests).
class ScopedConfig {
  public:
    explicit ScopedConfig(Mode mode, const juce::File& root = {})
    {
        const juce::ScopedLock sl(configLock());
        saved_ = configRef();
        configRef().mode = mode;
        configRef().root = root;
    }
    ~ScopedConfig()
    {
        const juce::ScopedLock sl(configLock());
        configRef() = saved_;
    }
    ScopedConfig(const ScopedConfig&) = delete;
    ScopedConfig& operator=(const ScopedConfig&) = delete;

  private:
    Config saved_;
};

inline bool isInside(const juce::File& file) { return file.isAChildOf(root()); }

/// "<title>_<6 hex>": the hash is over the song's folder, so two songs both
/// called "mix.wav" never share generated files (or each other's stems).
inline juce::String folderNameFor(const juce::File& source)
{
    juce::String safe = source.getFileNameWithoutExtension().retainCharacters(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_- ").trim();
    if (safe.isEmpty()) safe = "Untitled";
    juce::uint32 h = 2166136261u; // FNV-1a-32
    const auto key = source.getFullPathName().toLowerCase();
    for (auto* p = key.toRawUTF8(); *p != 0; ++p) {
        h ^= static_cast<juce::uint8>(*p);
        h *= 16777619u;
    }
    return safe + "_" + juce::String::toHexString(static_cast<juce::int64>(h & 0xffffffu)).paddedLeft('0', 6);
}

/// The folder generated audio for `source` goes to. Not created. Something
/// already inside the Khensu folder (a stem, an earlier render) keeps its
/// own folder, so a song's files stay together.
inline juce::File folderFor(const juce::File& source)
{
    if (mode() == Mode::BesideSource || isInside(source)) return source.getParentDirectory();
    return root().getChildFile(folderNameFor(source));
}

/// The song folder to show the user ("Show files").
inline juce::File songFolderFor(const juce::File& source)
{
    if (mode() == Mode::BesideSource) return source.getParentDirectory();
    if (!isInside(source)) return folderFor(source);
    juce::File dir = source.getParentDirectory();
    const auto top = root();
    while (dir.getParentDirectory() != top && dir.isAChildOf(top)) dir = dir.getParentDirectory();
    return dir;
}

/// Removes the song's generated-files folder if nothing is left in it.
inline void removeFolderIfEmpty(const juce::File& source)
{
    if (mode() == Mode::BesideSource || isInside(source)) return;
    const auto dir = folderFor(source);
    if (dir.isDirectory() && dir.getNumberOfChildFiles(juce::File::findFilesAndDirectories) == 0) dir.deleteFile();
}

} // namespace generated_files

/// A fresh output file for a render of `source`: "<name><suffix>_<timestamp>-<n>.wav"
/// in the song's generated-files folder (generated_files::folderFor - created
/// here), made unique if that name already exists.
///
/// Fixed names ("_eq.wav", "_matched.wav", ...) overwrote earlier renders that
/// render history, undo and A/B still referenced, so undoing to an older node
/// silently played the newest audio - and overwrote a file the transport
/// still had open (AUDIT-018). The per-process counter keeps two renders
/// started within the same second (a macro drag queues several) from being
/// handed the same not-yet-written name.
inline juce::File uniqueRenderFile(const juce::File& source, const juce::String& suffix)
{
    static std::atomic<juce::uint32> counter{0};
    const juce::String stamp = juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + "-"
                               + juce::String(counter.fetch_add(1, std::memory_order_relaxed) % 1000u);
    juce::File dir = generated_files::folderFor(source);
    // A folder that can't be made (a read-only or missing drive chosen in
    // Settings) must not fail every render: fall back to beside the song.
    if (!dir.isDirectory() && dir.createDirectory().failed()) dir = source.getParentDirectory();
    const juce::File candidate = dir.getChildFile(source.getFileNameWithoutExtension() + suffix + "_" + stamp + ".wav");
    return candidate.exists() ? candidate.getNonexistentSibling(false) : candidate;
}

/// True if `candidate` is a render THIS APP wrote for `source` via
/// uniqueRenderFile(): in the source's folder or its generated-files folder, a .wav whose name is the source's name
/// + suffix + "_<YYYYMMDD-HHMMSS>[-n]" (+ an optional getNonexistentSibling
/// "_n" / " (n)"), and not the source itself. Session deletion only removes
/// files that pass this AND are in the session's render history, so a user's
/// own file is never deleted (AUDIT-058 policy).
inline bool isAppRenderFileFor(const juce::File& candidate, const juce::File& source)
{
    if (candidate == source) return false;
    const auto dir = candidate.getParentDirectory();
    // Beside the source (the older layout, and the Settings choice) or in the
    // song's generated-files folder.
    if (dir != source.getParentDirectory() && dir != generated_files::folderFor(source)) return false;
    if (!candidate.hasFileExtension("wav")) return false;
    const juce::String name = candidate.getFileNameWithoutExtension();
    const juce::String stem = source.getFileNameWithoutExtension();
    if (stem.isEmpty() || !name.startsWith(stem)) return false;
    static const std::regex kRenderTail(R"(^.*_\d{8}-\d{6}(-\d{1,3})?(_\d+| \(\d+\))?$)");
    return std::regex_match(name.substring(stem.length()).toStdString(), kRenderTail);
}

} // namespace khensu
