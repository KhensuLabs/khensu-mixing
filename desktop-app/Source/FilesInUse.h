// desktop-app/Source/FilesInUse.h
// AUD-SEC-002: which programs have a file open. The update installer cannot
// replace a plug-in a DAW has loaded, so "Install and restart" asks first.
#pragma once
#include <string>
#include <vector>

namespace khensu::files_in_use {

/// The display names ("FL Studio") of the programs that have any of `paths`
/// open. This process counts only when `includeThisProcess` (tests). Windows
/// asks the Restart Manager, which needs no write access to the files; on
/// other systems the list is empty.
std::vector<std::wstring> programsUsing(const std::vector<std::wstring>& paths, bool includeThisProcess = false);

} // namespace khensu::files_in_use
