// shared-core/src/session/DatabaseRestore.cpp
#include <khensu/session/DatabaseRestore.h>
#include <khensu/session/SessionManager.h>

#include <SQLiteCpp/Backup.h>
#include <SQLiteCpp/SQLiteCpp.h>

#include <vector>

namespace khensu::database_restore {

namespace {
juce::File sidecar(const juce::File& database, const char* suffix)
{
    return database.getSiblingFile(database.getFileName() + suffix);
}
} // namespace

juce::File pendingFile(const juce::File& database) { return sidecar(database, ".restore"); }

Result<BackupInfo> inspect(const juce::File& file)
{
    using R = Result<BackupInfo>;
    if (!file.existsAsFile()) return R::err("The file does not exist.");
    // A backup is a WAL database: reading one makes -wal and -shm files beside
    // it. Leave the user's folder as it was.
    const bool hadWal = sidecar(file, "-wal").exists(), hadShm = sidecar(file, "-shm").exists();
    const juce::ScopeGuard tidy{[&] {
        if (!hadWal) sidecar(file, "-wal").deleteFile();
        if (!hadShm) sidecar(file, "-shm").deleteFile();
    }};
    try {
        SQLite::Database db(file.getFullPathName().toStdString(), SQLite::OPEN_READONLY, 2000);
        {
            SQLite::Statement check(db, "PRAGMA integrity_check(1)");
            if (!check.executeStep() || std::string(check.getColumn(0).getText()) != "ok")
                return R::err("The backup is damaged.");
        }
        if (!db.tableExists("sessions") || !db.tableExists("schema_version"))
            return R::err("This is not a Khensu database.");
        BackupInfo info;
        SQLite::Statement version(db, "SELECT COALESCE(MAX(version), 0) FROM schema_version");
        if (version.executeStep()) info.schemaVersion = version.getColumn(0).getInt();
        if (info.schemaVersion > SessionManager::latestSchemaVersion())
            return R::err("The backup was made by a newer version of Khensu. Update Khensu first.");
        SQLite::Statement sessions(db, "SELECT COUNT(*) FROM sessions");
        if (sessions.executeStep()) info.sessions = sessions.getColumn(0).getInt();
        return R::ok(info);
    } catch (const std::exception& e) {
        return R::err(std::string("The file could not be read as a database: ") + e.what());
    }
}

Result<BackupInfo> stage(const juce::File& backup, const juce::File& database)
{
    using R = Result<BackupInfo>;
    if (backup == database) return R::err("This is the database Khensu is using now, not a backup of it.");
    auto info = inspect(backup);
    if (!info.is_ok()) return info;
    const auto pending = pendingFile(database);
    const auto partial = sidecar(database, ".restore-partial");
    try {
        partial.deleteFile();
        {
            // SQLite's own copy: it includes what a -wal beside the backup holds.
            SQLite::Database source(backup.getFullPathName().toStdString(), SQLite::OPEN_READONLY, 2000);
            SQLite::Database copy(partial.getFullPathName().toStdString(),
                                  SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
            SQLite::Backup run(copy, source);
            run.executeStep();
            copy.exec("PRAGMA journal_mode = DELETE"); // one file; the app turns WAL on again when it opens it
        }
    } catch (const std::exception& e) {
        partial.deleteFile();
        return R::err(std::string("The backup could not be copied: ") + e.what());
    }
    if (auto copied = inspect(partial); !copied.is_ok()) {
        partial.deleteFile();
        return copied;
    }
    const bool placed = pending.existsAsFile() ? partial.replaceFileIn(pending) : partial.moveFileTo(pending);
    if (!placed) {
        partial.deleteFile();
        return R::err("The backup could not be copied into Khensu's data folder.");
    }
    return info;
}

Applied applyPending(const juce::File& database)
{
    Applied out;
    const auto pending = pendingFile(database);
    if (!pending.existsAsFile()) return out;
    const auto fail = [&](const juce::String& why) {
        out.outcome = Outcome::Failed;
        out.replaced = juce::File();
        out.error = why;
        return out;
    };
    if (auto info = inspect(pending); !info.is_ok()) {
        pending.deleteFile(); // it was intact when staged: useless now, and it would fail on every launch
        return fail(juce::String(info.error()));
    }

    std::vector<std::pair<juce::File, juce::File>> moved; // from, to
    const auto putBack = [&] {
        for (auto it = moved.rbegin(); it != moved.rend(); ++it)
            it->second.moveFileTo(it->first);
    };
    const auto folder = database.getSiblingFile("backups");
    if (!folder.createDirectory()) return fail("The backups folder could not be created.");
    const auto kept = folder.getNonexistentChildFile(
        "khensu-replaced-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S"), ".db", false);
    for (const char* suffix : {"", "-wal", "-shm"}) {
        const auto from = sidecar(database, suffix);
        if (!from.existsAsFile()) continue;
        const auto to = sidecar(kept, suffix);
        if (!from.moveFileTo(to)) {
            putBack();
            return fail("The current database is in use by another program. Close every DAW that has the Khensu "
                        "plug-in loaded, then open Khensu again.");
        }
        moved.emplace_back(from, to);
    }
    if (!pending.moveFileTo(database)) {
        putBack();
        return fail("The backup could not be put in place.");
    }
    out.outcome = Outcome::Restored;
    if (!moved.empty()) out.replaced = kept;
    return out;
}

} // namespace khensu::database_restore
