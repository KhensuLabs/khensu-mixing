// Kept in its own translation unit: it needs the raw platform headers, which
// must not leak their macros into JUCE-heavy sources (as ModuleLifetime.cpp).
#include "ProcessAlive.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace khensu::hosting {

uint32_t currentProcessId() noexcept
{
#if defined(_WIN32)
    return static_cast<uint32_t>(::GetCurrentProcessId());
#else
    return static_cast<uint32_t>(::getpid());
#endif
}

bool isProcessAlive(uint32_t pid) noexcept
{
    if (pid == 0) return false;
    if (pid == currentProcessId()) return true;
#if defined(_WIN32)
    HANDLE process = ::OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (process == nullptr) return ::GetLastError() == ERROR_ACCESS_DENIED; // exists, not ours to open
    const DWORD wait = ::WaitForSingleObject(process, 0);
    ::CloseHandle(process);
    return wait == WAIT_TIMEOUT; // signalled = exited
#else
    if (::kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno == EPERM; // exists, owned by someone else
#endif
}

} // namespace khensu::hosting
