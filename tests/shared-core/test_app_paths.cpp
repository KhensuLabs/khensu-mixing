#include <catch2/catch_test_macros.hpp>
#include <khensu/common/AppPaths.h>
#include <juce_core/juce_core.h>

using namespace khensu;

TEST_CASE("AppPaths: the default data directory ends with KhensuMixing", "[paths]")
{
    CHECK(juce::String(AppPaths::defaultDataDirectory()).endsWith("KhensuMixing"));
}

TEST_CASE("AppPaths: the test run is redirected away from the real profile (AUD-DB-001)", "[paths]")
{
    const auto redirected = AppPaths::overrideDirectory();
    REQUIRE_FALSE(redirected.empty());
    const juce::File data{juce::String(AppPaths::dataDirectory())};
    const juce::File real{juce::String(AppPaths::defaultDataDirectory())};
    CHECK(data.isDirectory());
    CHECK(data == juce::File(juce::String(redirected)));
    CHECK(data != real);
    CHECK_FALSE(data.isAChildOf(real));
    // Machine-local data follows the override too.
    CHECK(juce::File(juce::String(AppPaths::localDataDirectory())) == data);
}

TEST_CASE("AppPaths::databaseFile sits inside the data directory", "[paths]")
{
    const juce::File db{juce::String(AppPaths::databaseFile())};
    CHECK(db.getFileName() == "khensu.db");
    CHECK(db.getParentDirectory() == juce::File(juce::String(AppPaths::dataDirectory())));
}

TEST_CASE("AppPaths: the override can be set and cleared for this process", "[paths]")
{
    const auto before = AppPaths::overrideDirectory();
    const auto other = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("khensu-paths-probe");
    AppPaths::setOverrideDirectory(other.getFullPathName().toStdString());
    CHECK(juce::File(juce::String(AppPaths::overrideDirectory())) == other);
    AppPaths::setOverrideDirectory("relative/is/ignored");
    CHECK(AppPaths::overrideDirectory().empty());
    AppPaths::setOverrideDirectory(before);
    CHECK(AppPaths::overrideDirectory() == before);
    other.deleteRecursively();
}
