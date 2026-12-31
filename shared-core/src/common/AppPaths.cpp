#include <khensu/common/AppPaths.h>
#include <juce_core/juce_core.h>

#include <cstdlib>
#if JUCE_WINDOWS
#include <windows.h>
#endif

namespace khensu {

namespace {
juce::File defaultDir()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("KhensuMixing");
}

juce::File overrideDir()
{
    const auto raw = juce::SystemStats::getEnvironmentVariable(AppPaths::kDataDirEnv, {}).trim().unquoted();
    if (raw.isEmpty() || !juce::File::isAbsolutePath(raw)) return {};
    return juce::File(raw);
}
} // namespace

std::string AppPaths::overrideDirectory()
{
    const auto dir = overrideDir();
    return dir == juce::File() ? std::string() : dir.getFullPathName().toStdString();
}

std::string AppPaths::defaultDataDirectory()
{
    return defaultDir().getFullPathName().toStdString();
}

std::string AppPaths::dataDirectory()
{
    auto dir = overrideDir();
    if (dir == juce::File()) dir = defaultDir();
    if (!dir.isDirectory()) dir.createDirectory();
    return dir.getFullPathName().toStdString();
}

std::string AppPaths::databaseFile()
{
    return juce::File(juce::String(dataDirectory())).getChildFile("khensu.db").getFullPathName().toStdString();
}

std::string AppPaths::localDataDirectory()
{
    const auto redirected = overrideDir();
    if (redirected != juce::File()) return redirected.getFullPathName().toStdString();
#if JUCE_WINDOWS
    return juce::File::getSpecialLocation(juce::File::windowsLocalAppData)
        .getChildFile("KhensuMixing")
        .getFullPathName()
        .toStdString();
#else
    return defaultDir().getFullPathName().toStdString();
#endif
}

void AppPaths::setOverrideDirectory(const std::string& directory) { setProcessEnvironment(kDataDirEnv, directory); }

void AppPaths::setProcessEnvironment(const char* name, const std::string& directory)
{
    const auto value = juce::String(juce::CharPointer_UTF8(directory.c_str()));
#if JUCE_WINDOWS
    // Both copies: the Win32 block (inherited by the service the app starts,
    // read by juce::SystemStats) and the CRT's (getenv in this process).
    SetEnvironmentVariableW(juce::String(name).toWideCharPointer(),
                            value.isEmpty() ? nullptr : value.toWideCharPointer());
    _putenv_s(name, value.toRawUTF8());
#else
    if (value.isEmpty())
        unsetenv(name);
    else
        setenv(name, value.toRawUTF8(), 1);
#endif
}

} // namespace khensu
