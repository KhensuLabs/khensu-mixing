// plugin-copilot/Source/UnloadReaper.h
#pragma once

#include <functional>

namespace khensu::copilot {

/// HIGH-03: the owner of whatever a processor's teardown could not stop
/// within its unload budget - a thread pool whose job ignores shouldExit(),
/// a transport worker inside an HTTP call, a starved analysis thread.
///
/// The processor never blocks the host's message thread waiting for them and
/// never lets a destructor kill their threads. It hands each one over here
/// instead: one process-lifetime thread (created once, never joined; the
/// module is pinned first, so the code those threads run stays mapped - the
/// PluginWorkerPool pattern) polls `finished` and, once it returns true,
/// runs `destroy` on the reaper thread, which then has nothing left to wait
/// for. A handed-over object must no longer reach its former owner (the
/// processor detaches providers first and moves shared data in with it).
class UnloadReaper {
  public:
    /// Takes over one unfinished object. Never throws; false when the reaper
    /// thread could not be started - the caller then leaks the object for
    /// the process lifetime (the module is pinned either way).
    static bool adopt(std::function<bool()> finished, std::function<void()> destroy) noexcept;

    /// Objects handed over and not yet destroyed (tests).
    static int pendingForTesting() noexcept;

    static constexpr int kPollMs = 50;
};

} // namespace khensu::copilot
