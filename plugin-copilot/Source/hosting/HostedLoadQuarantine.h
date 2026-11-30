#pragma once

#include <JuceHeader.h>
#include <cstdint>
#include <map>

namespace khensu::hosting {

/// MED-08 crash quarantine for hosted plugins (a dead-man's pedal, like the
/// desktop app's plugin scanner): before a third-party module is loaded,
/// instantiated and handed its state, its path is written to a small
/// per-machine marker file; once the load is over (success or failure) the
/// mark is cleared. A mark still there when the next process starts means
/// that load crashed or hung the host, and the path is quarantined: the
/// restore keeps the slot as a placeholder
/// (HostedPluginChainManager::PlaceholderReason::Quarantined) instead of
/// taking the DAW down again on every project open. The user can confirm the
/// slot, which release()s the path and loads it.
///
/// File format (UTF-8 text, one entry per line, tab separated):
///   Q <path>                    quarantined
///   L <pid> <token> <path>      being loaded now by process <pid>, module <token>
/// Marks from another LIVE process (a sandboxed plugin host, a second DAW)
/// or another Copilot module in this process (VST3 / ARA / CLAP binaries)
/// are kept as they are, never mistaken for a crash.
///
/// Thread-safe. Writes are a few hundred bytes, through a temporary file;
/// call it from the message thread (where hosted plugins are loaded).
class HostedLoadQuarantine final {
  public:
    explicit HostedLoadQuarantine(juce::File markerFile);
    ~HostedLoadQuarantine();

    /// %LOCALAPPDATA%\KhensuMixing\copilot-hosted-load-markers.txt on Windows,
    /// <user application data>/KhensuMixing/... elsewhere.
    static juce::File defaultMarkerFile();
    /// The module-wide instance on defaultMarkerFile(), shared by every
    /// processor in this binary.
    static HostedLoadQuarantine& shared();

    /// True when loading `pluginPath` crashed or hung a previous process and
    /// the user has not released it since.
    bool isQuarantined(const juce::String& pluginPath) const;

    /// Marks `pluginPath` as being loaded (counted: several instances may
    /// load the same plugin at once) and writes the file before returning.
    /// Call before the module is touched - description lookup included, it
    /// loads the module - and pair with endLoad() on EVERY path.
    void beginLoad(const juce::String& pluginPath);
    /// Clears one beginLoad() mark of `pluginPath`.
    void endLoad(const juce::String& pluginPath);

    /// The user confirmed the plugin: lift its quarantine.
    void release(const juce::String& pluginPath);

    juce::StringArray getQuarantinedPaths() const;
    const juce::File& getMarkerFile() const noexcept { return file_; }

    /// beginLoad() now, endLoad() when it goes out of scope (or on done()).
    class ScopedLoad final {
      public:
        ScopedLoad(HostedLoadQuarantine& owner, juce::String pluginPath);
        ~ScopedLoad();
        void done();

      private:
        HostedLoadQuarantine* owner_ = nullptr;
        juce::String path_;
        JUCE_DECLARE_NON_COPYABLE(ScopedLoad)
    };

    /// How a path is compared (absolute paths normalised; case-insensitive on
    /// Windows). Exposed for the test.
    static juce::String normalise(const juce::String& pluginPath);

  private:
    void loadLocked();
    void writeLocked() const;
    static bool storable(const juce::String& key);

    juce::File file_;
    uint32_t pid_ = 0;
    juce::String token_;
    mutable juce::CriticalSection lock_;
    juce::StringArray quarantined_;        ///< normalised keys
    juce::StringArray releasedThisRun_;    ///< removed from any Q line read back
    std::map<juce::String, int> inFlight_; ///< normalised key -> open beginLoad() count

    // No leak detector: shared() is a function-local static, destroyed during
    // static destruction, possibly after JUCE's leak counters.
    JUCE_DECLARE_NON_COPYABLE(HostedLoadQuarantine)
};

} // namespace khensu::hosting
