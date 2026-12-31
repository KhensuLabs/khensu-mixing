// khensu/session/DatabaseRestore.h
// Restoring khensu.db from a backup (AUD-DB-002). The database is open in the
// app, the engine and every DAW plug-in, so it cannot be swapped while Khensu
// runs: a chosen backup is checked and copied beside the database, and the
// next launch puts it in place before anything opens the file. The database it
// replaces is kept in backups/.
#pragma once
#include "../common/Result.h"
#include <juce_core/juce_core.h>

namespace khensu::database_restore {

struct BackupInfo {
    int sessions = 0;
    int schemaVersion = 0;
};

/// Opens `file` read-only and checks that it is an intact Khensu database this
/// build can read: integrity_check, a sessions table, a schema version that is
/// not newer than this build's. Reads the whole file: call it off the message
/// thread.
Result<BackupInfo> inspect(const juce::File& file);

/// Where the chosen backup waits for the next launch.
juce::File pendingFile(const juce::File& database);

/// Checks `backup` (inspect) and copies it to pendingFile().
Result<BackupInfo> stage(const juce::File& backup, const juce::File& database);

enum class Outcome { NothingPending, Restored, Failed };
struct Applied {
    Outcome outcome = Outcome::NothingPending;
    juce::File replaced; ///< the database that was in use until now (if there was one)
    juce::String error;  ///< Failed: why; the old database is still in place
};

/// At launch, before anything opens `database`: moves it (with its -wal and
/// -shm) to backups/khensu-replaced-<time>.db and the pending copy into its
/// place. If any step fails everything goes back as it was, and the pending
/// copy stays for the next launch.
Applied applyPending(const juce::File& database);

} // namespace khensu::database_restore
