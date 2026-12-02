#include <QApplication>
#include <QMessageBox>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QSettings>
#include <QSurfaceFormat>
#include <QTimer>
#include <QDebug>
#include "utils/logging.h"
#include "ui/mainwindow.h"
#include "ui/thememanager.h"

#ifndef Z_APP_VERSION
#define Z_APP_VERSION "1.1.22"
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
    if (!packageSmokeTest && !supportsOpenGL()) {
        const QString message = QStringLiteral(
            "Z requires desktop OpenGL 3.3 or newer. Update your graphics driver "
            "and check that hardware acceleration is available, then try again.");
        qCritical().noquote() << message;
        if (!smokeTest) QMessageBox::critical(nullptr, QStringLiteral("Unable to start Z"), message);
        return 1;
    }
    ThemeManager::instance().initialize(app);

    MainWindow mainWin;
    mainWin.resize(1600, 900);
    if (!packageSmokeTest) mainWin.show();
    if (smokeTest || packageSmokeTest) {
        QTimer::singleShot(packageSmokeTest ? 500 : 4000, &app, &QCoreApplication::quit);
    }
    return app.exec();
}
