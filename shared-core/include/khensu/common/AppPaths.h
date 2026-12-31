#pragma once
#include <string>

namespace khensu {

/// Resolves platform-appropriate application data locations.
/// THREAD_CONTEXT(AnyThread) - pure path resolution + directory creation.
///
/// `KHENSU_DATA_DIR` (AUD-DB-001) replaces every location below with one
/// folder, so tests, the verify script, CI and the screenshot harness never
/// touch the user's real khensu.db, caches or settings. The service reads the
/// same variable (`common/config.py`), and a process the app spawns inherits
/// it. The desktop's `--data-dir=<folder>` sets it for the run.
struct AppPaths {
    static constexpr const char* kDataDirEnv = "KHENSU_DATA_DIR";

    /// <userApplicationDataDirectory>/KhensuMixing, or the override; created if absent.
    static std::string dataDirectory();

    /// <dataDirectory>/khensu.db
    static std::string databaseFile();

    /// Machine-local data that must not roam (crash dumps, load markers):
    /// %LOCALAPPDATA%/KhensuMixing on Windows, the data directory elsewhere
    /// and whenever the override is set. Not created.
    static std::string localDataDirectory();

    /// The override folder, or empty when the run uses the real profile.
    static std::string overrideDirectory();

    /// The per-user folder with no override applied (where an installed app
    /// keeps its data). Only for proving a run was redirected away from it.
    static std::string defaultDataDirectory();

    /// Points this process, and every process it starts, at `directory`.
    /// Call before anything opens the database. Empty clears the override.
    static void setOverrideDirectory(const std::string& directory);

    /// Sets (empty: clears) an environment variable for this process and the
    /// processes it starts - on Windows both the Win32 block a child inherits
    /// and the C runtime's copy.
    static void setProcessEnvironment(const char* name, const std::string& value);
};

} // namespace khensu
