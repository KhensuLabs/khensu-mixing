#include "MainWindow.h"
#include "AppController.h"
#include "ui/shared/KhensuTheme.h"
#include "settings/OnlineSettings.h"
#include "ui/shared/WindowBounds.h"
#include "diagnostics/RunProfile.h"
#include <khensu/common/AppPaths.h>

namespace khensu {

MainWindow::MainWindow(const juce::String& name)
    : DocumentWindow(name,
                     KhensuTheme::bgBase, // dark background
                     DocumentWindow::allButtons)
{
    setUsingNativeTitleBar(true);
    setContentOwned(new AppController(), true);
    setResizable(true, true);
    // DSK-16: below this the fixed-width header controls and the two-column
    // Dashboard grid get negative / zero bounds.
    setResizeLimits(1024, 640, 16384, 16384);
    centreWithSize(1440, 900);
    // AUD-CI-002: --window-size=WxH for a harness run (1024 x 640, 2560 x 1440...).
    if (const auto wanted = run_profile::requestedWindowSize(); !wanted.isEmpty())
        centreWithSize(wanted.getWidth(), wanted.getHeight());
    // The size and place it had when it last closed (clamped onto a display
    // that still exists); 1440x900 in the middle on the first launch.
    if (!isDiagnosticLaunch()) restoreWindowState();
    setVisible(true);
#if JUCE_WINDOWS
    // CE-PLT-4: JUCE 8 gives every Windows peer the Direct2D renderer (engine
    // index 1). Nothing in the app disables it; the one way off is the user's
    // Settings opt-out (software GDI fallback for a bad driver), applied here
    // at launch - the Settings screen alone only applied it once it had a peer.
    if (auto* peer = getPeer()) {
        const auto settings = OnlineSettings::load(juce::File(juce::String(AppPaths::dataDirectory())));
        if (!settings.useGpuRendering) peer->setCurrentRenderingEngine(0);
        const auto engines = peer->getAvailableRenderingEngines();
        const int current = peer->getCurrentRenderingEngine();
        juce::Logger::writeToLog("MainWindow: rendering engine " +
                                 (juce::isPositiveAndBelow(current, engines.size()) ? engines[current]
                                                                                    : juce::String(current)));
    }
#endif
}

MainWindow::~MainWindow() { saveWindowState(); }

void MainWindow::closeButtonPressed()
{
    saveWindowState();
    juce::JUCEApplication::getInstance()->systemRequestedQuit();
}

bool MainWindow::isDiagnosticLaunch()
{
    // A harness run - not any flag: --data-dir alone is an ordinary launch
    // with its data elsewhere, and keeps its own window place.
    return run_profile::isDiagnosticsRun();
}

juce::File MainWindow::windowStateFile()
{
    return juce::File(juce::String(AppPaths::dataDirectory())).getChildFile("window_state.txt");
}

bool MainWindow::restoreWindowState()
{
    const auto file = windowStateFile();
    if (!file.existsAsFile()) return false;
    const auto saved = window_bounds::parse(file.loadFileAsString());
    if (!saved.has_value()) return false;
    std::vector<juce::Rectangle<int>> areas;
    const auto& displays = juce::Desktop::getInstance().getDisplays();
    if (const auto* primary = displays.getPrimaryDisplay()) areas.push_back(primary->userBounds.toNearestInt());
    for (const auto& d : displays.displays)
        if (!d.isMain) areas.push_back(d.userBounds.toNearestInt());
    const auto bounds = window_bounds::clampToDisplays(saved->bounds, areas, 1024, 640);
    if (!bounds.has_value()) return false;
    window_bounds::Saved clamped{*bounds, saved->fullScreen};
    return restoreWindowStateFromString(window_bounds::format(clamped));
}

void MainWindow::saveWindowState()
{
    if (isDiagnosticLaunch() || !isOnDesktop() || isMinimised()) return;
    const auto state = getWindowStateAsString();
    if (!window_bounds::parse(state).has_value()) return;
    const auto file = windowStateFile();
    if (!file.getParentDirectory().exists()) return;
    if (!file.replaceWithText(state)) juce::Logger::writeToLog("MainWindow: could not save the window state");
}

} // namespace khensu
