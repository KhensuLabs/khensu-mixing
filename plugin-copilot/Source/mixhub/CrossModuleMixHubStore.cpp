#include "CrossModuleMixHubStore.h"
#include "MixHub.h"

#include <khensu/common/AppPaths.h>

#include <algorithm>
#include <cerrno>
#include <memory>
#include <mutex>

#if JUCE_WINDOWS
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <unistd.h>
#if JUCE_MAC
#include <libproc.h>
#endif
#endif

namespace khensu::mixhub {
namespace {
constexpr int kStoreVersion = 1;
constexpr int kMaxFrames = 64;
constexpr int kMaxRequests = 128;
constexpr double kRequestExpiryMs = 10.0 * 60.0 * 1000.0;

juce::int64 processId() noexcept
{
#if JUCE_WINDOWS
    return static_cast<juce::int64>(::GetCurrentProcessId());
#else
    return static_cast<juce::int64>(::getpid());
#endif
}

const juce::String kFilePrefix = "mix-hub-";
const juce::String kFileSuffix = ".json";

#if JUCE_WINDOWS
juce::int64 fileTimeTicks(const FILETIME& t) noexcept
{
    return (static_cast<juce::int64>(t.dwHighDateTime) << 32) | static_cast<juce::int64>(t.dwLowDateTime);
}
#endif

/// When this process started, in the platform's own unit (0 when it cannot be
/// read). The system reuses process ids; the id and this value together name
/// one run of a host (AUD-PLUG-002). Read from the system, not kept in a
/// static: the VST3 and CLAP binaries are separate modules in one process
/// and must agree on it.
juce::int64 processStartStamp() noexcept
{
#if JUCE_WINDOWS
    FILETIME created{}, exited{}, kernel{}, user{};
    if (::GetProcessTimes(::GetCurrentProcess(), &created, &exited, &kernel, &user) == 0) return 0;
    return fileTimeTicks(created);
#elif JUCE_MAC
    struct proc_bsdinfo info{};
    if (::proc_pidinfo(::getpid(), PROC_PIDTBSDINFO, 0, &info, static_cast<int>(sizeof(info))) !=
        static_cast<int>(sizeof(info)))
        return 0;
    return static_cast<juce::int64>(info.pbi_start_tvsec) * 1000000 + static_cast<juce::int64>(info.pbi_start_tvusec);
#else
    // /proc/self/stat is "pid (comm) state ..."; the start time is field 22,
    // the 20th after the closing bracket of the command name.
    const auto stat = juce::File("/proc/self/stat").loadFileAsString();
    const auto fields = juce::StringArray::fromTokens(stat.fromLastOccurrenceOf(")", false, false).trim(), " ", "");
    return fields.size() > 19 ? fields[19].getLargeIntValue() : 0;
#endif
}

juce::File storeDirectory()
{
    return juce::File(juce::String(juce::String::fromUTF8(khensu::AppPaths::dataDirectory().c_str())));
}

juce::File storeFile() { return storeDirectory().getChildFile(kFilePrefix + juce::String(processId()) + kFileSuffix); }

/// True when the file named for `pid` cannot belong to a running process:
/// there is no such process, or (Windows) the process started after the file
/// was last written, so it is a later process that was given the same id.
bool ownerIsGone(juce::int64 pid, const juce::File& file) noexcept
{
    if (pid <= 0) return true;
#if JUCE_WINDOWS
    const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    // Access denied means a process is there; only "no such id" says it is gone.
    if (process == nullptr) return ::GetLastError() == ERROR_INVALID_PARAMETER;
    bool gone = false;
    DWORD exitCode = 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (::GetExitCodeProcess(process, &exitCode) != 0 && exitCode != STILL_ACTIVE) {
        gone = true;
    } else if (::GetProcessTimes(process, &created, &exited, &kernel, &user) != 0) {
        // FILETIME counts 100 ns from 1601; the file time is ms from 1970.
        const juce::int64 startedMs = (fileTimeTicks(created) - 116444736000000000LL) / 10000;
        gone = file.getLastModificationTime().toMilliseconds() < startedMs;
    }
    ::CloseHandle(process);
    return gone;
#else
    juce::ignoreUnused(file);
    return ::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH;
#endif
}

int sweepStaleFilesIn(const juce::File& dir)
{
    int removed = 0;
    const auto own = processId();
    for (const auto& file : dir.findChildFiles(juce::File::findFiles, false, kFilePrefix + "*")) {
        // "mix-hub-<pid>.json", and its ".lock" on POSIX.
        const auto name = file.getFileName();
        if (!name.endsWith(kFileSuffix) && !name.endsWith(kFileSuffix + ".lock")) continue;
        const auto digits = name.substring(kFilePrefix.length()).upToFirstOccurrenceOf(".", false, false);
        if (digits.isEmpty() || !digits.containsOnly("0123456789")) continue;
        const auto pid = digits.getLargeIntValue();
        if (pid == own || !ownerIsGone(pid, file)) continue;
        if (file.deleteFile()) ++removed;
    }
    return removed;
}

juce::var makeState()
{
    auto* state = new juce::DynamicObject();
    state->setProperty("version", kStoreVersion);
    state->setProperty("process_id", juce::String(processId()));
    state->setProperty("process_start", juce::String(processStartStamp()));
    state->setProperty("frames", juce::Array<juce::var>());
    state->setProperty("requests", juce::Array<juce::var>());
    state->setProperty("statuses", juce::Array<juce::var>());
    return juce::var(state);
}

juce::var readState(const juce::File& file)
{
    if (!file.existsAsFile()) return makeState();
    auto parsed = juce::JSON::parse(file.loadFileAsString());
    auto* object = parsed.getDynamicObject();
    if (object == nullptr || static_cast<int>(object->getProperty("version")) != kStoreVersion ||
        object->getProperty("process_id").toString() != juce::String(processId())
        // An earlier process with this id left the file: not this run's state.
        || object->getProperty("process_start").toString() != juce::String(processStartStamp()))
        return makeState();
    return parsed;
}

juce::Array<juce::var> arrayProperty(juce::DynamicObject& object, const juce::Identifier& key)
{
    juce::Array<juce::var> array;
    if (auto* existing = object.getProperty(key).getArray()) array.addArray(*existing);
    return array;
}

juce::String idString(juce::uint64 id) { return juce::String(static_cast<juce::int64>(id)); }

juce::uint64 idValue(const juce::var& value) { return static_cast<juce::uint64>(value.toString().getLargeIntValue()); }

juce::var encodeFrame(const TrackFrame& frame)
{
    auto* object = new juce::DynamicObject();
    object->setProperty("id", idString(frame.instanceId));
    object->setProperty("name", frame.trackName);
    object->setProperty("role", frame.role);
    object->setProperty("user_role", frame.userRole);
    juce::Array<juce::var> bands;
    for (const auto level : frame.bandDb)
        bands.add(level);
    object->setProperty("bands", bands);
    object->setProperty("short_term_lufs", frame.shortTermLufs);
    object->setProperty("peak_db", frame.peakDb);
    object->setProperty("width", frame.width);
    object->setProperty("updated_ms", frame.updatedMs);
    return juce::var(object);
}

bool decodeFrame(const juce::var& value, TrackFrame& frame)
{
    auto* object = value.getDynamicObject();
    if (object == nullptr) return false;
    frame.instanceId = idValue(object->getProperty("id"));
    frame.trackName = object->getProperty("name").toString();
    frame.role = object->getProperty("role").toString();
    frame.userRole = object->getProperty("user_role").toString();
    const auto* bands = object->getProperty("bands").getArray();
    if (frame.instanceId == 0 || bands == nullptr || bands->size() != kNumBands) return false;
    for (int i = 0; i < kNumBands; ++i)
        frame.bandDb[(size_t)i] = static_cast<float>(static_cast<double>((*bands)[i]));
    frame.shortTermLufs = static_cast<float>(static_cast<double>(object->getProperty("short_term_lufs")));
    frame.peakDb = static_cast<float>(static_cast<double>(object->getProperty("peak_db")));
    frame.width = static_cast<float>(static_cast<double>(object->getProperty("width")));
    frame.updatedMs = static_cast<double>(object->getProperty("updated_ms"));
    return true;
}

juce::var encodeRequest(const UnmaskRequest& request, double nowMs)
{
    auto* object = new juce::DynamicObject();
    object->setProperty("source", idString(request.source));
    object->setProperty("target", idString(request.target));
    object->setProperty("remove", request.remove);
    object->setProperty("freq_hz", request.cut.freqHz);
    object->setProperty("gain_db", request.cut.gainDb);
    object->setProperty("q", request.cut.q);
    object->setProperty("source_name", request.sourceName);
    object->setProperty("updated_ms", nowMs);
    return juce::var(object);
}

bool decodeRequest(const juce::var& value, UnmaskRequest& request)
{
    auto* object = value.getDynamicObject();
    if (object == nullptr) return false;
    request.source = idValue(object->getProperty("source"));
    request.target = idValue(object->getProperty("target"));
    request.remove = static_cast<bool>(object->getProperty("remove"));
    request.cut.freqHz = static_cast<float>(static_cast<double>(object->getProperty("freq_hz")));
    request.cut.gainDb = static_cast<float>(static_cast<double>(object->getProperty("gain_db")));
    request.cut.q = static_cast<float>(static_cast<double>(object->getProperty("q")));
    request.sourceName = object->getProperty("source_name").toString();
    return request.source != 0 && request.target != 0;
}

juce::var encodeStatus(juce::uint64 source, juce::uint64 target, const UnmaskStatus& status, double nowMs)
{
    auto* object = new juce::DynamicObject();
    object->setProperty("source", idString(source));
    object->setProperty("target", idString(target));
    object->setProperty("applied", status.applied);
    object->setProperty("band", status.band);
    object->setProperty("freq_hz", status.cut.freqHz);
    object->setProperty("gain_db", status.cut.gainDb);
    object->setProperty("q", status.cut.q);
    object->setProperty("note", status.note);
    object->setProperty("updated_ms", nowMs);
    return juce::var(object);
}

bool decodeStatus(const juce::var& value, juce::uint64 source, juce::uint64 target, UnmaskStatus& status)
{
    auto* object = value.getDynamicObject();
    if (object == nullptr || idValue(object->getProperty("source")) != source ||
        idValue(object->getProperty("target")) != target)
        return false;
    status.applied = static_cast<bool>(object->getProperty("applied"));
    status.band = static_cast<int>(object->getProperty("band"));
    status.cut.freqHz = static_cast<float>(static_cast<double>(object->getProperty("freq_hz")));
    status.cut.gainDb = static_cast<float>(static_cast<double>(object->getProperty("gain_db")));
    status.cut.q = static_cast<float>(static_cast<double>(object->getProperty("q")));
    status.note = object->getProperty("note").toString();
    return true;
}

class StoreMutex final {
  public:
    explicit StoreMutex(const juce::File& file)
#if JUCE_WINDOWS
        : lock_("KhensuMixHub-" + juce::String(processId())), guard_(lock_)
#else
        : file_(file.getSiblingFile(file.getFileName() + ".lock")),
          fd_(::open(file_.getFullPathName().toUTF8(), O_CREAT | O_RDWR, 0600))
#endif
    {
#if !JUCE_WINDOWS
        if (fd_ >= 0) locked_ = ::flock(fd_, LOCK_EX) == 0;
#endif
    }
    ~StoreMutex()
    {
#if !JUCE_WINDOWS
        if (locked_) ::flock(fd_, LOCK_UN);
        if (fd_ >= 0) ::close(fd_);
#endif
    }
    bool locked() const noexcept
    {
#if JUCE_WINDOWS
        return guard_.isLocked();
#else
        return locked_;
#endif
    }

  private:
#if JUCE_WINDOWS
    juce::InterProcessLock lock_;
    juce::InterProcessLock::ScopedLockType guard_;
#else
    juce::File file_;
    int fd_ = -1;
    bool locked_ = false;
#endif
};

class LockedStore final {
  public:
    LockedStore() : file_(storeFile()), lock_(file_), state_(readState(file_))
    {
        // Once per module: clear the files that hosts which have gone left behind.
        static std::once_flag swept;
        std::call_once(swept, [dir = file_.getParentDirectory()] { sweepStaleFilesIn(dir); });
    }
    bool locked() const noexcept { return lock_.locked(); }
    juce::DynamicObject* object() const noexcept { return lock_.locked() ? state_.getDynamicObject() : nullptr; }
    const juce::File& file() const noexcept { return file_; }
    void commit() { dirty_ = true; }
    ~LockedStore()
    {
        if (!dirty_ || !locked()) return;
        if (isEmpty())
            file_.deleteFile(); // the last instance left: nothing to keep
        else
            file_.replaceWithText(juce::JSON::toString(state_, true));
    }

  private:
    bool isEmpty() const
    {
        auto* state = state_.getDynamicObject();
        if (state == nullptr) return true;
        for (const char* key : {"frames", "requests", "statuses"}) {
            const auto* array = state->getProperty(key).getArray();
            if (array != nullptr && !array->isEmpty()) return false;
        }
        return true;
    }

    juce::File file_;
    StoreMutex lock_;
    juce::var state_;
    bool dirty_ = false;
};

void cleanExpiredFrames(juce::Array<juce::var>& frames, double nowMs, double expiryMs)
{
    for (int i = frames.size(); --i >= 0;) {
        auto* object = frames.getReference(i).getDynamicObject();
        const double updated = object == nullptr ? 0.0 : static_cast<double>(object->getProperty("updated_ms"));
        if (object == nullptr || nowMs - updated > expiryMs) frames.remove(i);
    }
}

} // namespace

juce::File CrossModuleMixHubStore::stateFile() { return storeFile(); }

int CrossModuleMixHubStore::sweepStaleFiles() { return sweepStaleFilesIn(storeDirectory()); }

void CrossModuleMixHubStore::publishFrames(const std::vector<TrackFrame>& frames, double nowMs, double expiryMs)
{
    LockedStore store;
    auto* state = store.object();
    if (state == nullptr) return;
    auto current = arrayProperty(*state, "frames");
    cleanExpiredFrames(current, nowMs, expiryMs);
    for (const auto& frame : frames) {
        bool replaced = false;
        for (int i = 0; i < current.size(); ++i) {
            auto* object = current.getReference(i).getDynamicObject();
            if (object != nullptr && idValue(object->getProperty("id")) == frame.instanceId) {
                current.set(i, encodeFrame(frame));
                replaced = true;
                break;
            }
        }
        if (!replaced) current.add(encodeFrame(frame));
    }
    while (current.size() > kMaxFrames)
        current.remove(0);
    state->setProperty("frames", current);
    store.commit();
}

std::vector<TrackFrame> CrossModuleMixHubStore::snapshot(double nowMs, double expiryMs)
{
    LockedStore store;
    std::vector<TrackFrame> frames;
    auto* state = store.object();
    if (state == nullptr) return frames;
    if (auto* array = state->getProperty("frames").getArray()) {
        frames.reserve((size_t)array->size());
        for (const auto& value : *array) {
            TrackFrame frame;
            if (decodeFrame(value, frame) && nowMs - frame.updatedMs <= expiryMs) frames.push_back(std::move(frame));
        }
    }
    return frames;
}

void CrossModuleMixHubStore::removeInstance(juce::uint64 instanceId)
{
    LockedStore store;
    auto* state = store.object();
    if (state == nullptr) return;
    auto frames = arrayProperty(*state, "frames");
    for (int i = frames.size(); --i >= 0;) {
        auto* object = frames.getReference(i).getDynamicObject();
        if (object != nullptr && idValue(object->getProperty("id")) == instanceId) frames.remove(i);
    }
    auto requests = arrayProperty(*state, "requests");
    for (int i = requests.size(); --i >= 0;) {
        auto* object = requests.getReference(i).getDynamicObject();
        if (object != nullptr && (idValue(object->getProperty("source")) == instanceId ||
                                  idValue(object->getProperty("target")) == instanceId))
            requests.remove(i);
    }
    auto statuses = arrayProperty(*state, "statuses");
    for (int i = statuses.size(); --i >= 0;) {
        auto* object = statuses.getReference(i).getDynamicObject();
        if (object != nullptr && (idValue(object->getProperty("source")) == instanceId ||
                                  idValue(object->getProperty("target")) == instanceId))
            statuses.remove(i);
    }
    state->setProperty("frames", frames);
    state->setProperty("requests", requests);
    state->setProperty("statuses", statuses);
    store.commit();
}

void CrossModuleMixHubStore::postUnmask(const UnmaskRequest& request)
{
    LockedStore store;
    auto* state = store.object();
    if (state == nullptr) return;
    auto requests = arrayProperty(*state, "requests");
    for (int i = requests.size(); --i >= 0;) {
        auto* object = requests.getReference(i).getDynamicObject();
        if (object != nullptr && idValue(object->getProperty("source")) == request.source &&
            idValue(object->getProperty("target")) == request.target)
            requests.remove(i);
    }
    requests.add(encodeRequest(request, MixHub::nowMs()));
    while (requests.size() > kMaxRequests)
        requests.remove(0);
    state->setProperty("requests", requests);
    store.commit();
}

std::vector<UnmaskRequest> CrossModuleMixHubStore::takeUnmaskRequests(juce::uint64 target)
{
    LockedStore store;
    std::vector<UnmaskRequest> result;
    auto* state = store.object();
    if (state == nullptr) return result;
    auto requests = arrayProperty(*state, "requests");
    const double nowMs = MixHub::nowMs();
    for (int i = requests.size(); --i >= 0;) {
        auto* object = requests.getReference(i).getDynamicObject();
        if (object == nullptr || nowMs - static_cast<double>(object->getProperty("updated_ms")) > kRequestExpiryMs) {
            requests.remove(i);
            continue;
        }
        if (idValue(object->getProperty("target")) == target) {
            UnmaskRequest request;
            if (decodeRequest(requests.getReference(i), request)) result.push_back(std::move(request));
            requests.remove(i);
        }
    }
    state->setProperty("requests", requests);
    store.commit();
    std::reverse(result.begin(), result.end());
    return result;
}

void CrossModuleMixHubStore::setUnmaskStatus(juce::uint64 source, juce::uint64 target, const UnmaskStatus& status)
{
    LockedStore store;
    auto* state = store.object();
    if (state == nullptr) return;
    auto statuses = arrayProperty(*state, "statuses");
    bool replaced = false;
    for (int i = 0; i < statuses.size(); ++i) {
        auto* object = statuses.getReference(i).getDynamicObject();
        if (object != nullptr && idValue(object->getProperty("source")) == source &&
            idValue(object->getProperty("target")) == target) {
            statuses.set(i, encodeStatus(source, target, status, MixHub::nowMs()));
            replaced = true;
            break;
        }
    }
    if (!replaced) statuses.add(encodeStatus(source, target, status, MixHub::nowMs()));
    while (statuses.size() > kMaxRequests)
        statuses.remove(0);
    state->setProperty("statuses", statuses);
    store.commit();
}

void CrossModuleMixHubStore::clearUnmaskStatus(juce::uint64 source, juce::uint64 target)
{
    LockedStore store;
    auto* state = store.object();
    if (state == nullptr) return;
    auto statuses = arrayProperty(*state, "statuses");
    for (int i = statuses.size(); --i >= 0;) {
        auto* object = statuses.getReference(i).getDynamicObject();
        if (object != nullptr && idValue(object->getProperty("source")) == source &&
            idValue(object->getProperty("target")) == target)
            statuses.remove(i);
    }
    state->setProperty("statuses", statuses);
    store.commit();
}

std::optional<UnmaskStatus> CrossModuleMixHubStore::unmaskStatus(juce::uint64 source, juce::uint64 target)
{
    LockedStore store;
    auto* state = store.object();
    if (state == nullptr) return std::nullopt;
    if (auto* statuses = state->getProperty("statuses").getArray()) {
        for (const auto& value : *statuses) {
            UnmaskStatus status;
            if (decodeStatus(value, source, target, status)) return status;
        }
    }
    return std::nullopt;
}

bool CrossModuleMixHubStore::hasPendingUnmask(juce::uint64 source, juce::uint64 target)
{
    LockedStore store;
    auto* state = store.object();
    if (state == nullptr) return false;
    if (auto* requests = state->getProperty("requests").getArray()) {
        for (const auto& value : *requests) {
            auto* object = value.getDynamicObject();
            if (object != nullptr && idValue(object->getProperty("source")) == source &&
                idValue(object->getProperty("target")) == target)
                return true;
        }
    }
    return false;
}

} // namespace khensu::mixhub
