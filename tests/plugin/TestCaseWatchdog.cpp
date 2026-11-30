// tests/plugin/TestCaseWatchdog.cpp
// STU-15: a KhensuPluginTests run once sat for 45 minutes at ~0 CPU (beside
// other test runs) and the rerun passed in seconds; fifteen looped runs under
// load did not hang again. Whatever it was, the next one must not cost an
// evening and leave nothing behind, so this listener:
//
//  * turns off Windows' crash / abort dialogs for the run. A test thread that
//    crashed or called abort() (a REQUIRE that throws on a worker thread
//    ends in std::terminate) otherwise waits on a Windows Error Reporting
//    window forever - exactly "hung at ~0 CPU" from the outside;
//  * watches every visible test case: one still running after
//    KHENSU_TEST_CASE_TIMEOUT_S (default 600 s; the slowest case takes ~5 s)
//    prints its name, writes a full minidump of the process to %TEMP%
//    (KhensuPluginTests-hang-<pid>.dmp - every thread's stack, for WinDbg or
//    Visual Studio) and ends the run with exit code 3.
//
// Hidden cases ([.measure] and friends) run as long as their corpus needs and
// are not watched. The watchdog thread neither locks nor allocates while it
// waits, so the allocation-guard tests do not see it.
#include <catch2/catch_test_case_info.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// windows.h first: dbghelp.h needs its types.
#include <dbghelp.h>
#endif

namespace {

std::atomic<long long> g_caseStartMs{0}; ///< 0 while no watched case runs
char g_caseName[512] = {};
std::atomic<bool> g_started{false};

long long nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

long long timeoutMs()
{
    char env[32] = {};
#ifdef _WIN32
    GetEnvironmentVariableA("KHENSU_TEST_CASE_TIMEOUT_S", env, sizeof(env));
#else
    if (const char* v = std::getenv("KHENSU_TEST_CASE_TIMEOUT_S")) std::snprintf(env, sizeof(env), "%s", v);
#endif
    const long long s = std::atoll(env);
    return (s > 0 ? s : 600) * 1000;
}

[[noreturn]] void reportHangAndExit(long long elapsedMs)
{
    std::fprintf(stderr, "\n[watchdog] test case \"%s\" still running after %lld s\n", g_caseName, elapsedMs / 1000);
#ifdef _WIN32
    char dir[MAX_PATH] = {};
    const DWORD n = GetTempPathA(MAX_PATH, dir);
    char path[MAX_PATH + 64] = {};
    std::snprintf(path, sizeof(path), "%sKhensuPluginTests-hang-%lu.dmp", n > 0 ? dir : ".\\",
                  static_cast<unsigned long>(GetCurrentProcessId()));
    if (HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll")) {
        using WriteDump = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                        PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
        auto write = reinterpret_cast<WriteDump>(reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")));
        HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (write != nullptr && file != INVALID_HANDLE_VALUE) {
            const auto type =
                static_cast<MINIDUMP_TYPE>(MiniDumpWithFullMemory | MiniDumpWithThreadInfo | MiniDumpWithHandleData);
            if (write(GetCurrentProcess(), GetCurrentProcessId(), file, type, nullptr, nullptr, nullptr))
                std::fprintf(stderr, "[watchdog] every thread's stack: %s\n", path);
        }
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 3);
#endif
    std::fflush(stderr);
    std::_Exit(3);
}

[[noreturn]] void watch()
{
    const long long limit = timeoutMs();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const long long start = g_caseStartMs.load(std::memory_order_acquire);
        if (start != 0 && nowMs() - start > limit) reportHangAndExit(nowMs() - start);
    }
}

#ifdef _WIN32
DWORD WINAPI watchThread(LPVOID)
{
    watch();
}
#endif

class TestCaseWatchdog final : public Catch::EventListenerBase {
  public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo&) override
    {
#ifdef _WIN32
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
        if (g_started.exchange(true)) return;
        // Hosted-load crash markers go to a per-run temp file, never the user's.
        {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            const auto markers = (std::filesystem::temp_directory_path() /
                                  ("khensu-plugin-tests-" + std::to_string(stamp) + "-load-markers.txt"))
                                     .string();
#ifdef _WIN32
            _putenv_s("KHENSU_HOSTED_LOAD_MARKERS", markers.c_str());
#else
            setenv("KHENSU_HOSTED_LOAD_MARKERS", markers.c_str(), 1);
#endif
        }
        // Lives until the process exits. On Windows a plain CreateThread: a
        // detached std::thread heap-allocates its state, which the never-ending
        // thread never frees, so the Debug CRT reported a leak in every case.
#ifdef _WIN32
        if (HANDLE h = CreateThread(nullptr, 0, &watchThread, nullptr, 0, nullptr)) CloseHandle(h);
#else
        std::thread(watch).detach();
#endif
    }

    void testCaseStarting(const Catch::TestCaseInfo& info) override
    {
        if (info.isHidden()) return;
        const auto& name = info.name;
        const size_t len = name.size() < sizeof(g_caseName) - 1 ? name.size() : sizeof(g_caseName) - 1;
        std::memcpy(g_caseName, name.data(), len);
        g_caseName[len] = '\0';
        g_caseStartMs.store(nowMs(), std::memory_order_release);
    }

    void testCaseEnded(const Catch::TestCaseStats&) override { g_caseStartMs.store(0, std::memory_order_release); }
};

} // namespace

CATCH_REGISTER_LISTENER(TestCaseWatchdog)
