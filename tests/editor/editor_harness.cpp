#include "editor_harness.h"

#include <QListWidget>

#include "engine/glwidget.h"
#include "ui/components/timeline.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QEventLoop>
#include <QFileDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QProgressDialog>
#include <cmath>

EditorHarness::EditorHarness(MainWindow& window) : w(window) {
    clock.start();
    w.glWidget->setPresentObserver([this](double pts, double timeline) {
        paintLog.push_back({clock.nsecsElapsed(), pts, timeline, w.currentPlayhead});
    });
    heartbeat.setTimerType(Qt::PreciseTimer);
    heartbeat.setInterval(2);
    QObject::connect(&heartbeat, &QTimer::timeout, [this] {
        const qint64 now = clock.nsecsElapsed();
        if (lastBeatNs > 0) {
            gapsMs.push_back((now - lastBeatNs) / 1.0e6);
            gapEndsNs.push_back(now);
        }
        lastBeatNs = now;
    });
    dialogWatcher.setInterval(25);
    QObject::connect(&dialogWatcher, &QTimer::timeout, [this] { handleModalDialogs(); });
    dialogWatcher.start();
}

EditorHarness::~EditorHarness() {
    w.glWidget->setPresentObserver({});
}

void EditorHarness::pump(int milliseconds) {
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}

bool EditorHarness::waitUntil(const std::function<bool()>& done, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 1);
    }
    return true;
}

qint64 EditorHarness::waitForPaint(qint64 sinceNs, const std::function<bool(const Paint&)>& match, int timeoutMs) {
    qint64 found = -1;
    waitUntil([&] {
        for (auto it = paintLog.rbegin(); it != paintLog.rend() && it->ns >= sinceNs; ++it) {
            if (match(*it)) {
                // Earliest matching paint after sinceNs.
                found = it->ns;
            }
        }
        return found >= 0;
    }, timeoutMs);
    return found;
}

void EditorHarness::startHeartbeat() {
    gapsMs.clear();
    gapEndsNs.clear();
    lastBeatNs = 0;
    heartbeat.start();
}

void EditorHarness::stopHeartbeat() {
    heartbeat.stop();
}

void EditorHarness::handleModalDialogs() {
    if (QWidget* popup = QApplication::activePopupWidget()) {
        dialogs << QStringLiteral("Popup: %1").arg(QString::fromLatin1(popup->metaObject()->className()));
        popup->close();
        return;
    }
    QWidget* modal = QApplication::activeModalWidget();
    if (!modal) return;
    if (customHandler && customHandler(modal)) return;
    if (qobject_cast<QProgressDialog*>(modal)) return; // progress: let it run
    if (auto* box = qobject_cast<QMessageBox*>(modal)) {
        dialogs << QStringLiteral("%1: %2").arg(box->windowTitle(), box->text());
        QAbstractButton* choice = nullptr;
        for (QAbstractButton* button : box->buttons()) {
            const auto role = box->buttonRole(button);
            if (dialogPolicy == DialogPolicy::Discard && role == QMessageBox::DestructiveRole) choice = button;
            if (dialogPolicy == DialogPolicy::Accept && (role == QMessageBox::AcceptRole || role == QMessageBox::YesRole)) choice = button;
            if (dialogPolicy == DialogPolicy::Reject && (role == QMessageBox::RejectRole || role == QMessageBox::NoRole)) choice = button;
        }
        if (!choice && !box->buttons().isEmpty()) choice = box->buttons().front();
        if (choice) choice->click();
        else box->close();
        return;
    }
    if (auto* fileDialog = qobject_cast<QFileDialog*>(modal)) {
        dialogs << QStringLiteral("FileDialog: %1").arg(fileDialog->windowTitle());
        fileDialog->reject();
        return;
    }
    if (auto* dialog = qobject_cast<QDialog*>(modal)) {
        dialogs << QStringLiteral("Dialog: %1").arg(dialog->windowTitle());
        if (dialogPolicy == DialogPolicy::Accept) dialog->accept();
        else dialog->reject();
    }
}

bool EditorHarness::openProject(const QString& path) {
    return w.openProjectFile(path);
}

bool EditorHarness::saveProjectTo(const QString& path) {
    return w.writeProject(path);
}

QAction* EditorHarness::action(const QString& text) const {
    for (QAction* candidate : w.findChildren<QAction*>()) {
        if (candidate->text() == text) return candidate;
    }
    return nullptr;
}

QPoint EditorHarness::clipPoint(int trackIndex, int clipIndex, double offsetSeconds) const {
    const auto& clip = Project::instance().getTracks()[trackIndex].clips[clipIndex];
    const double offset = offsetSeconds < 0.0 ? clip.sourceDuration * 0.5 : std::min(offsetSeconds, clip.sourceDuration * 0.5);
    const double t = clip.timelineStart + offset;
    return {w.timelinePanel->timeToX(t), 25 + trackIndex * 35 + 10};
}

QPoint EditorHarness::clipEdgePoint(int trackIndex, int clipIndex, bool rightEdge) const {
    const auto& clip = Project::instance().getTracks()[trackIndex].clips[clipIndex];
    const double t = rightEdge ? clip.timelineStart + clip.sourceDuration : clip.timelineStart;
    return {w.timelinePanel->timeToX(t) + (rightEdge ? -1 : 1), 25 + trackIndex * 35 + 10};
}

QPoint EditorHarness::rulerPoint(double timelineTime) const {
    return {w.timelinePanel->timeToX(timelineTime), 10};
}

void EditorHarness::click(QWidget* target, const QPoint& pos) {
    QMouseEvent press(QEvent::MouseButtonPress, pos, target->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, target->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(target, &release);
}

void EditorHarness::clickWith(QWidget* target, const QPoint& pos, Qt::KeyboardModifiers modifiers) {
    QMouseEvent press(QEvent::MouseButtonPress, pos, target->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, modifiers);
    QApplication::sendEvent(target, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, target->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, modifiers);
    QApplication::sendEvent(target, &release);
}

void EditorHarness::drag(QWidget* target, const QPoint& from, const QPoint& to, Qt::KeyboardModifiers modifiers) {
    QMouseEvent press(QEvent::MouseButtonPress, from, target->mapToGlobal(from), Qt::LeftButton, Qt::LeftButton, modifiers);
    QApplication::sendEvent(target, &press);
    for (int step = 1; step <= 5; ++step) {
        const QPoint p = from + (to - from) * step / 5;
        QMouseEvent move(QEvent::MouseMove, p, target->mapToGlobal(p), Qt::NoButton, Qt::LeftButton, modifiers);
        QApplication::sendEvent(target, &move);
    }
    QMouseEvent release(QEvent::MouseButtonRelease, to, target->mapToGlobal(to), Qt::LeftButton, Qt::NoButton, modifiers);
    QApplication::sendEvent(target, &release);
}

QString EditorHarness::activeEffectsText() const {
    QStringList names;
    if (w.activeEffectsList) {
        for (int row = 0; row < w.activeEffectsList->count(); ++row) names << w.activeEffectsList->item(row)->text();
    }
    return names.join(" | ");
}

QString EditorHarness::saveStatusText() const {
    return w.saveStatusLabel ? w.saveStatusLabel->text() : QString();
}

void EditorHarness::markSaved() {
    w.savedProjectSnapshot = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
    w.projectModified = false;
}

bool EditorHarness::covers(double pts, double sourceTime, double fps) {
    if (!std::isfinite(pts) || fps <= 0.0) return false;
    constexpr double kSlack = 0.0005;
    return sourceTime >= pts - kSlack && sourceTime < pts + 1.0 / fps - kSlack;
}
