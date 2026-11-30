#include "HostedLoadQuarantine.h"

#include "ProcessAlive.h"

#include <vector>

namespace khensu::hosting {

namespace {

constexpr const char* kHeader = "# Khensu Copilot hosted-plugin load markers v1";

struct ParsedFile {
    juce::StringArray quarantined;
    struct Loading {
        uint32_t pid = 0;
        juce::String token;
        juce::String key;
    };
    std::vector<Loading> loading;
};

ParsedFile parse(const juce::File& file)
{
    ParsedFile parsed;
    if (!file.existsAsFile()) return parsed;
    juce::StringArray lines;
    lines.addLines(file.loadFileAsString());
    for (const auto& raw : lines) {
        const auto line = raw.trimEnd();
        if (line.isEmpty() || line.startsWithChar('#')) continue;
        juce::StringArray fields;
        fields.addTokens(line, "\t", "");
        if (fields.size() == 2 && fields[0] == "Q" && fields[1].isNotEmpty()) {
            parsed.quarantined.addIfNotAlreadyThere(fields[1]);
        } else if (fields.size() == 4 && fields[0] == "L" && fields[3].isNotEmpty()) {
            ParsedFile::Loading entry;
            entry.pid = static_cast<uint32_t>(fields[1].getLargeIntValue());
            entry.token = fields[2];
            entry.key = fields[3];
            parsed.loading.push_back(std::move(entry));
        }
    }
    return parsed;
}

} // namespace

HostedLoadQuarantine::HostedLoadQuarantine(juce::File markerFile)
    : file_(std::move(markerFile)), pid_(currentProcessId()), token_(juce::Uuid().toDashedString())
{
    const juce::ScopedLock sl(lock_);
    loadLocked();
}

HostedLoadQuarantine::~HostedLoadQuarantine() = default;

juce::File HostedLoadQuarantine::defaultMarkerFile()
{
    // Tests point this at a temporary file so a crashed run can't quarantine
    // paths in the user's real marker file.
    const auto overridePath = juce::SystemStats::getEnvironmentVariable("KHENSU_HOSTED_LOAD_MARKERS", {});
    if (overridePath.isNotEmpty() && juce::File::isAbsolutePath(overridePath)) return juce::File(overridePath);
#if JUCE_WINDOWS
    const auto base = juce::File::getSpecialLocation(juce::File::windowsLocalAppData);
#else
    const auto base = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
#endif
    return base.getChildFile("KhensuMixing").getChildFile("copilot-hosted-load-markers.txt");
}

HostedLoadQuarantine& HostedLoadQuarantine::shared()
{
    static HostedLoadQuarantine instance(defaultMarkerFile());
    return instance;
}

juce::String HostedLoadQuarantine::normalise(const juce::String& pluginPath)
{
    auto key = pluginPath.trim();
    if (key.isEmpty()) return {};
    if (juce::File::isAbsolutePath(key)) key = juce::File(key).getFullPathName();
#if JUCE_WINDOWS
    key = key.replaceCharacter('/', '\\').toLowerCase();
#endif
    return key;
}

bool HostedLoadQuarantine::storable(const juce::String& key)
{
    // One entry per line, tab separated: a key holding either cannot round-trip.
    return key.isNotEmpty() && !key.containsAnyOf("\t\r\n");
}

void HostedLoadQuarantine::loadLocked()
{
    const auto parsed = parse(file_);
    for (const auto& key : parsed.quarantined)
        quarantined_.addIfNotAlreadyThere(key);

    // A load mark whose process is gone was never cleared: that load crashed
    // or hung the host (which was then killed).
    bool converted = false;
    for (const auto& entry : parsed.loading) {
        if (entry.pid == pid_ || isProcessAlive(entry.pid)) continue; // a live loader, not a crash
        quarantined_.addIfNotAlreadyThere(entry.key);
        converted = true;
    }
    if (converted) writeLocked();
}

void HostedLoadQuarantine::writeLocked() const
{
    // Merge with what is on disk now: other modules and processes keep their
    // own marks, and a quarantine another one recorded is not dropped.
    const auto onDisk = parse(file_);
    juce::StringArray quarantined = quarantined_;
    for (const auto& key : onDisk.quarantined)
        if (!releasedThisRun_.contains(key)) quarantined.addIfNotAlreadyThere(key);

    juce::String foreignLoads;
    for (const auto& entry : onDisk.loading) {
        if (entry.pid == pid_ && entry.token == token_) continue; // ours, rewritten below
        if (entry.pid != pid_ && !isProcessAlive(entry.pid)) {
            // Another process died mid-load since we started: crash evidence.
            if (!releasedThisRun_.contains(entry.key)) quarantined.addIfNotAlreadyThere(entry.key);
            continue;
        }
        foreignLoads << "L\t" << juce::String(static_cast<juce::int64>(entry.pid)) << "\t" << entry.token << "\t"
                     << entry.key << "\n";
    }

    juce::String text;
    text << kHeader << "\n";
    for (const auto& key : quarantined)
        text << "Q\t" << key << "\n";
    text << foreignLoads;
    for (const auto& [key, count] : inFlight_)
        if (count > 0)
            text << "L\t" << juce::String(static_cast<juce::int64>(pid_)) << "\t" << token_ << "\t" << key << "\n";

    file_.getParentDirectory().createDirectory();
    if (!file_.replaceWithText(text, false, false, "\n"))
        juce::Logger::writeToLog("Khensu Copilot: could not write the hosted-plugin load markers to " +
                                 file_.getFullPathName());
}

bool HostedLoadQuarantine::isQuarantined(const juce::String& pluginPath) const
{
    const auto key = normalise(pluginPath);
    const juce::ScopedLock sl(lock_);
    return key.isNotEmpty() && quarantined_.contains(key);
}

void HostedLoadQuarantine::beginLoad(const juce::String& pluginPath)
{
    const auto key = normalise(pluginPath);
    if (!storable(key)) return;
    const juce::ScopedLock sl(lock_);
    ++inFlight_[key];
    writeLocked();
}

void HostedLoadQuarantine::endLoad(const juce::String& pluginPath)
{
    const auto key = normalise(pluginPath);
    if (!storable(key)) return;
    const juce::ScopedLock sl(lock_);
    const auto it = inFlight_.find(key);
    if (it == inFlight_.end()) return;
    if (--it->second <= 0) inFlight_.erase(it);
    writeLocked();
}

void HostedLoadQuarantine::release(const juce::String& pluginPath)
{
    const auto key = normalise(pluginPath);
    if (key.isEmpty()) return;
    const juce::ScopedLock sl(lock_);
    quarantined_.removeString(key);
    releasedThisRun_.addIfNotAlreadyThere(key);
    writeLocked();
}

juce::StringArray HostedLoadQuarantine::getQuarantinedPaths() const
{
    const juce::ScopedLock sl(lock_);
    return quarantined_;
}

HostedLoadQuarantine::ScopedLoad::ScopedLoad(HostedLoadQuarantine& owner, juce::String pluginPath)
    : owner_(&owner), path_(std::move(pluginPath))
{
    owner_->beginLoad(path_);
}

HostedLoadQuarantine::ScopedLoad::~ScopedLoad() { done(); }

void HostedLoadQuarantine::ScopedLoad::done()
{
    if (owner_ == nullptr) return;
    owner_->endLoad(path_);
    owner_ = nullptr;
}

} // namespace khensu::hosting
