#pragma once

#include <cstdint>

namespace khensu::hosting {

/// This process's id.
uint32_t currentProcessId() noexcept;

/// True when a process with `pid` is still running. Errs on the side of
/// "alive" when the answer is unknown (access denied), so a crash marker left
/// by a live process (a sandboxed plugin host, a second DAW) is never mistaken
/// for one left by a crash.
bool isProcessAlive(uint32_t pid) noexcept;

} // namespace khensu::hosting
