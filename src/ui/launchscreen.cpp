#include "ui/launchscreen.h"

#include <QApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFont>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QScreen>
#include <algorithm>

namespace {
std::function<void(const QString&, int)>& reporterSlot() {
    static std::function<void(const QString&, int)> reporter;
    return reporter;
}

constexpr int kWidth = 520;
constexpr int kHeight = 220;
const QColor kPanel(17, 17, 22);
const QColor kBorder(48, 48, 54);
const QColor kAccent(255, 79, 145);
const QColor kAccentLight(255, 114, 170);
const QColor kText(195, 190, 195);
const QColor kMuted(145, 139, 146);

QPixmap drawArtwork(const QString& version, bool developerBuild, qreal devicePixelRatio) {
    QPixmap pixmap(QSize(kWidth, kHeight) * devicePixelRatio);
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(kPanel);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    painter.setPen(kBorder);
    painter.drawRect(QRect(0, 0, kWidth - 1, kHeight - 1));

    QFont titleFont("Segoe UI");
    titleFont.setPixelSize(30);
    titleFont.setWeight(QFont::DemiBold);
    painter.setFont(titleFont);
    painter.setPen(Qt::white);
    painter.drawText(QRectF(40, 32, kWidth - 80, 40), Qt::AlignLeft | Qt::AlignVCenter, "Z Video Editor");

    QFont detailFont("JetBrains Mono");
    detailFont.setStyleHint(QFont::Monospace);
    detailFont.setPixelSize(12);
    painter.setFont(detailFont);
    painter.setPen(kMuted);
    painter.drawText(QRectF(42, 76, kWidth - 80, 20), Qt::AlignLeft | Qt::AlignVCenter,
        QString("Version %1").arg(version));

    if (developerBuild) {
        const QRectF badge(42, 102, 92, 20);
        QPainterPath badgePath;
        badgePath.addRoundedRect(badge, 4, 4);
        painter.fillPath(badgePath, QColor(255, 79, 145, 40));
        painter.setPen(kAccentLight);
        painter.drawText(badge, Qt::AlignCenter, "DEV BUILD");
    }
    return pixmap;
}
} // namespace

namespace StartupProgress {
QString displayVersion() {
    QString version = QApplication::applicationVersion();
    if (version.isEmpty()) version = QStringLiteral(Z_APP_VERSION);
#ifdef Z_BUILD_LABEL
    version += QStringLiteral(" (" Z_BUILD_LABEL ")");
#endif
    return version;
}

void setReporter(std::function<void(const QString&, int)> reporter) {
    reporterSlot() = std::move(reporter);
}

void report(const QString& status, int percent) {
    // time since the first stage, so a slow launch can be read off the log
    static QElapsedTimer sinceFirstStage;
    if (!sinceFirstStage.isValid()) sinceFirstStage.start();
    qInfo().noquote() << "[Startup]" << sinceFirstStage.elapsed() << "ms:" << status;
    if (reporterSlot()) reporterSlot()(status, percent);
}
} // namespace StartupProgress

LaunchScreen::LaunchScreen(const QString& version, bool developerBuild)
    : QSplashScreen(drawArtwork(version, developerBuild,
          QGuiApplication::primaryScreen() ? QGuiApplication::primaryScreen()->devicePixelRatio() : 1.0)) {
    setWindowTitle("Z Video Editor");
    m_status = "Starting…";
}

void LaunchScreen::setStatus(const QString& status, int percent) {
    m_status = status;
    m_percent = std::clamp(percent, 0, 100);
    repaint();
    // startup work runs on this thread; let the window paint between steps
    QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
}

void LaunchScreen::drawContents(QPainter* painter) {
    painter->setRenderHint(QPainter::Antialiasing, true);
    QFont statusFont("Segoe UI");
    statusFont.setPixelSize(12);
    painter->setFont(statusFont);
    painter->setPen(kText);
    painter->drawText(QRectF(40, kHeight - 66, kWidth - 80, 20), Qt::AlignLeft | Qt::AlignVCenter, m_status);

    const QRectF track(40, kHeight - 40, kWidth - 80, 4);
    QPainterPath trackPath;
    trackPath.addRoundedRect(track, 2, 2);
    painter->fillPath(trackPath, kBorder);
    if (m_percent > 0) {
        QRectF fill = track;
        fill.setWidth(track.width() * m_percent / 100.0);
        QPainterPath fillPath;
        fillPath.addRoundedRect(fill, 2, 2);
        painter->fillPath(fillPath, kAccent);
    }
}
