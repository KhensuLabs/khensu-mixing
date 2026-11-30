// plugin-copilot/Source/PluginWorkerPool.h
#pragma once
#include <functional>

namespace khensu::copilot {

/// The plugin's owned pool for long background loads (ENG-9): it replaces the
/// std::thread(...).detach() each session refresh used to start.
///
/// The threads live for the process: a load that overruns an instance's
/// shutdown budget (an uninterruptible native decode) must never be joined
/// on the message thread (audit H3 - a join froze the DAW), and must never
/// run code the host has unmapped. So the pool is created once, pins the
/// plugin module the moment it starts its threads, and is deliberately never
/// torn down (allocated as an intentional leak so the Debug CRT dump stays
/// clean). Two workers: one instance's slow load does not hold up another's.
///
/// LOW-10: every instance in the process shares those two workers, so a
/// short, user-initiated job (a capture write, a reference decode) goes to a
/// separate lane with its own thread - submitShort() - and never waits behind
/// other instances' session loads. Its thread is created on first use, lives
/// for the process like the others, and is never torn down either.
class PluginWorkerPool {
  public:
    static constexpr int kWorkers = 2;
    static constexpr int kShortWorkers = 1;

    /// Queues a long load; returns false if the pool could not start (no
    /// threads), in which case the job was not queued.
    static bool submit(std::function<void()> job) noexcept;

    /// LOW-10: queues a short, interactive job on the short lane (capture
    /// writes, reference decodes). Never put a session load or a service
    /// job wait here. False when the lane could not start.
    static bool submitShort(std::function<void()> job) noexcept;

    /// Jobs queued or running (tests).
    static int pendingForTesting() noexcept;
    static int pendingShortForTesting() noexcept;
};

} // namespace khensu::copilot
