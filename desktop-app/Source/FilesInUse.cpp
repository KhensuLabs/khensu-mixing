// Deliberately free of JuceHeader.h: <windows.h> is confined to this TU so
// its macros can't collide with JUCE names elsewhere (as HeadlessCliProcess.cpp).
#include "FilesInUse.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <RestartManager.h>
#include <algorithm>
#pragma comment(lib, "Rstrtmgr.lib")
#endif

namespace khensu::files_in_use {

std::vector<std::wstring> programsUsing(const std::vector<std::wstring>& paths, bool includeThisProcess)
{
    std::vector<std::wstring> names;
#if defined(_WIN32)
    if (paths.empty()) return names;
    DWORD session = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1] = {};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return names;
    std::vector<LPCWSTR> raw;
    raw.reserve(paths.size());
    for (const auto& p : paths)
        raw.push_back(p.c_str());
    if (RmRegisterResources(session, static_cast<UINT>(raw.size()), raw.data(), 0, nullptr, 0, nullptr) ==
        ERROR_SUCCESS) {
        UINT needed = 0, count = 0;
        DWORD reasons = 0;
        std::vector<RM_PROCESS_INFO> info;
        auto rc = RmGetList(session, &needed, &count, nullptr, &reasons);
        // The list can grow between the two calls: ask again while it does.
        for (int attempt = 0; rc == ERROR_MORE_DATA && attempt < 4; ++attempt) {
            info.resize(needed);
            count = needed;
            rc = RmGetList(session, &needed, &count, info.data(), &reasons);
        }
        if (rc == ERROR_SUCCESS) {
            const auto self = GetCurrentProcessId();
            for (UINT i = 0; i < count && i < info.size(); ++i) {
                if (info[i].Process.dwProcessId == self && !includeThisProcess) continue;
                std::wstring name(info[i].strAppName);
                if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end())
                    names.push_back(std::move(name));
            }
        }
    }
    RmEndSession(session);
#else
    (void)paths;
    (void)includeThisProcess;
#endif
    return names;
}

} // namespace khensu::files_in_use
