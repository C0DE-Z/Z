#include <QApplication>
#include <QMessageBox>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QSettings>
#include <QSurfaceFormat>
#include <QTimer>
#include <QDebug>
#include <memory>
#include "utils/logging.h"
#include "ui/mainwindow.h"
#include "ui/thememanager.h"
#include "ui/launchscreen.h"

#ifndef Z_APP_VERSION
#define Z_APP_VERSION "1.1.26"
#endif

#ifdef _WIN32
// Hybrid-graphics laptops run unknown OpenGL apps on the integrated GPU. These
// exported symbols ask the NVIDIA (Optimus) and AMD (PowerXpress) drivers to
// use the dedicated GPU instead. Users can still override it in Windows
// Settings > Display > Graphics.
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
    if (smokeTest || packageSmokeTest) QSettings::setDefaultFormat(QSettings::IniFormat);

    AppLogging::install();

#ifdef Z_DEVELOPER_BUILD
    constexpr bool developerBuild = true;
#else
    constexpr bool developerBuild = false;
#endif
    // Loading window for normal launches; smoke tests stay headless.
    std::unique_ptr<LaunchScreen> launchScreen;
    if (!smokeTest && !packageSmokeTest) {
#ifdef Z_BUILD_LABEL
        const QString displayVersion = app.applicationVersion() + QStringLiteral(" (" Z_BUILD_LABEL ")");
#else
        const QString displayVersion = app.applicationVersion();
#endif
        launchScreen = std::make_unique<LaunchScreen>(displayVersion, developerBuild);
        launchScreen->show();
        StartupProgress::setReporter([screen = launchScreen.get()](const QString& status, int percent) {
            screen->setStatus(status, percent);
        });
    }

    StartupProgress::report(QStringLiteral("Checking graphics…"), 5);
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

    MainWindow mainWin;
    mainWin.resize(1600, 900);
    StartupProgress::report(QStringLiteral("Ready"), 100);
    StartupProgress::setReporter({});
    if (!packageSmokeTest) mainWin.show();
    if (launchScreen) launchScreen->finish(&mainWin);
    if (smokeTest || packageSmokeTest) {
        QTimer::singleShot(packageSmokeTest ? 500 : 4000, &app, &QCoreApplication::quit);
    }
    return app.exec();
}
