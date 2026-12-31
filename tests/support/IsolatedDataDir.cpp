// tests/support/IsolatedDataDir.cpp
// AUD-DB-001: no test suite runs in the user's profile. Before any test (and
// any static that asks AppPaths for a path) this points KHENSU_DATA_DIR at a
// folder of this process's own, with a token.txt in it so the identity tests
// have something to prove, and removes the folder when the run ends. A caller
// that already set KHENSU_DATA_DIR (verify_all.ps1, CI) keeps its folder.
#include <catch2/catch_test_case_info.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>
#include <juce_core/juce_core.h>
#include <khensu/common/AppPaths.h>

namespace {

struct IsolatedDataDir {
    juce::File created;

    IsolatedDataDir()
    {
        if (!khensu::AppPaths::overrideDirectory().empty()) return;
        created = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("khensu-tests-data-" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()));
        created.createDirectory();
        khensu::AppPaths::setOverrideDirectory(created.getFullPathName().toStdString());
    }

    void ensureToken() const
    {
        const auto token = juce::File(juce::String(khensu::AppPaths::dataDirectory())).getChildFile("token.txt");
        if (!token.existsAsFile())
            token.replaceWithText("test-" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()));
    }

    void remove()
    {
        if (created == juce::File()) return;
        created.deleteRecursively();
        // Generated audio of a redirected run goes beside its data folder
        // (generated_files::defaultRoot, AUD-UI-001).
        created.getSiblingFile(created.getFileName() + "-files").deleteRecursively();
    }
};

IsolatedDataDir& isolated()
{
    static IsolatedDataDir dir;
    return dir;
}

// Run before main(): a test file's own statics may open a path.
const bool kIsolatedBeforeMain = (isolated(), true);

class IsolatedDataDirListener final : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo&) override
    {
        (void) kIsolatedBeforeMain;
        isolated().ensureToken();
    }

    void testRunEnded(const Catch::TestRunStats&) override { isolated().remove(); }
};

} // namespace

CATCH_REGISTER_LISTENER(IsolatedDataDirListener)
