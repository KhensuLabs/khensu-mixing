// desktop-app/Source/settings/GeneratedFilesSettings.h
// Applies the Settings choice of where generated audio goes (AUD-UI-001).
#pragma once
#include "OnlineSettings.h"
#include "../ui/shared/RenderPaths.h"

namespace khensu {

/// Points uniqueRenderFile() and the stems folder at the user's choice, and
/// tells the engine (through the environment it inherits; settings.json
/// covers a change made while it runs) which folder it may write under.
/// Call before the engine is started and after the setting is saved.
inline void applyGeneratedFilesSettings(const OnlineSettings& settings)
{
    using generated_files::Mode;
    generated_files::configure(settings.generatedFilesBesideSource ? Mode::BesideSource : Mode::Folder,
                               settings.generatedFilesDir.trim());
    AppPaths::setProcessEnvironment(generated_files::kRootEnv, generated_files::root().getFullPathName().toStdString());
}

} // namespace khensu
