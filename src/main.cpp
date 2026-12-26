#include <QApplication>
#include <QDirIterator>
#include <QMessageBox>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QSettings>
#include <QSurfaceFormat>
#include <QTimer>
#include <QDebug>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>
#include "core/apppaths.h"
#include "core/logging.h"
#include "engine/pluginmanager.h"
#include "engine/sandboxplugins.h"
#include "engine/shutdown.h"
#include "ui/dialoglayout.h"
#include "ui/mainwindow.h"
#include "ui/thememanager.h"
#include "ui/launchscreen.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// hybrid gpu drivers look for these exports to prefer the dedicated gpu
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace {
bool supportsOpenGL() {
    QSurfaceFormat requested;
    requested.setVersion(3, 3);
    requested.setProfile(QSurfaceFormat::NoProfile);
    requested.setAlphaBufferSize(8);
    requested.setSwapBehavior(QSurfaceFormat::DoubleBuffer);

    QOpenGLContext context;
    context.setFormat(requested);
    if (!context.create() || context.isOpenGLES()) return false;
    const QSurfaceFormat actual = context.format();
    if (actual.majorVersion() < 3 || (actual.majorVersion() == 3 && actual.minorVersion() < 3)) return false;

    QOffscreenSurface surface;
    surface.setFormat(actual);
    surface.create();
    if (!surface.isValid() || !context.makeCurrent(&surface)) return false;
    context.doneCurrent();
    return true;
}

// a package that ships c++ plugins it can't run is broken (missing runtime
// pieces, a jit the system refuses). builds without the runtime skip them on purpose
bool sandboxedPluginsLoaded() {
    if (!SandboxPlugins::available()) return true;
    int modules = 0;
    QDirIterator it(AppPaths::pluginsDirectory(), {QStringLiteral("*.wasm")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++modules;
    }
    const auto& plugins = PluginManager::instance().getPlugins();
    const auto loaded = std::count_if(plugins.begin(), plugins.end(), [](const ShaderPlugin& p) { return p.sandboxed; });
    if (loaded >= modules) return true;
    qCritical().noquote() << "Only" << loaded << "of" << modules << "sandboxed plugins loaded";
    return false;
}

// a smoke test that hung after the window closed once sat on a ci runner for
// six hours. give up loudly and say which step it got stuck on
constexpr int kSmokeTestLimitSeconds = 90;

void startSmokeTestWatchdog() {
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(kSmokeTestLimitSeconds));
        const QByteArray message = QByteArray("Smoke test did not finish in ")
            + QByteArray::number(kSmokeTestLimitSeconds) + " s, stuck while "
            + AppLogging::lastStep() + '\n';
        AppLogging::writeStderr(message.constData(), static_cast<size_t>(message.size()));
#ifdef _WIN32
        // even _Exit detaches every dll and runs qt's static destructors and those can hang too
        TerminateProcess(GetCurrentProcess(), 124);
#endif
        std::_Exit(124);
    }).detach();
}
}

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("Z");
    app.setApplicationDisplayName("Z Video Editor");
    app.setApplicationVersion(Z_APP_VERSION);
    app.setOrganizationName("Z-Creative");
    app.setOrganizationDomain("codezey.dev");

    const bool smokeTest = app.arguments().contains(QStringLiteral("--smoke-test"));
    const bool packageSmokeTest = app.arguments().contains(QStringLiteral("--package-smoke-test"));
    if (smokeTest || packageSmokeTest) {
        // keep startup probes out of an open editor's settings, logs and recovery directory
        app.setApplicationName(QStringLiteral("Z-SmokeTest"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        startSmokeTestWatchdog();
    }

    AppLogging::install();

#ifdef Z_DEVELOPER_BUILD
    constexpr bool developerBuild = true;
#else
    constexpr bool developerBuild = false;
#endif
    // loading window for normal launches; smoke tests stay headless
    std::unique_ptr<LaunchScreen> launchScreen;
    if (!smokeTest && !packageSmokeTest) {
        launchScreen = std::make_unique<LaunchScreen>(StartupProgress::displayVersion(), developerBuild);
        launchScreen->show();
        StartupProgress::setReporter([screen = launchScreen.get()](const QString& status, int percent) {
            screen->setStatus(status, percent);
        });
    }

    StartupProgress::report(QStringLiteral("Checking graphics…"), 5);
    AppLogging::markStep("checking opengl");
    if (!packageSmokeTest && !supportsOpenGL()) {
        const QString message = QStringLiteral(
            "Z requires desktop OpenGL 3.3 or newer. Update your graphics driver "
            "and check that hardware acceleration is available, then try again.");
        qCritical().noquote() << message;
        StartupProgress::setReporter({});
        launchScreen.reset();
        if (!smokeTest) QMessageBox::critical(nullptr, QStringLiteral("Unable to start Z"), message);
        return 1;
    }
    StartupProgress::report(QStringLiteral("Loading theme…"), 12);
    ThemeManager::instance().initialize(app);

    int exitCode = 0;
    {
        AppLogging::markStep("building the editor");
        MainWindow mainWin;
        mainWin.resize(QSize(1600, 900).boundedTo(DialogLayout::workArea(&mainWin).size()));
        StartupProgress::report(QStringLiteral("Ready"), 100);
        StartupProgress::setReporter({});
        if (!packageSmokeTest) mainWin.show();
        if (launchScreen) launchScreen->finish(&mainWin);
        if (smokeTest || packageSmokeTest) {
            QTimer::singleShot(packageSmokeTest ? 500 : 4000, &app, &QCoreApplication::quit);
        } else if (!developerBuild) {
            QTimer::singleShot(1500, &mainWin, [&mainWin] { mainWin.checkForUpdates(false); });
        }
        AppLogging::markStep("running the event loop");
        exitCode = app.exec();
        if (packageSmokeTest && exitCode == 0 && !sandboxedPluginsLoaded()) exitCode = 2;
        AppLogging::markStep("closing the editor");
    }
    shutdownEngines();
    // whatever is left happens in static destructors after main returns
    AppLogging::markStep("exiting");
    return exitCode;
}
