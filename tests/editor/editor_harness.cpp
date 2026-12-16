#include "editor_harness.h"
#include <QComboBox>
#include <QKeyEvent>
#include <cmath>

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
        if (popupHandler && popupHandler(popup)) return;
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

// A point on the clip body that is not on a control: video clips near the
// top (as before), audio clips near the bottom (below the 0 dB volume line,
// away from the fade handles in the top band).
int EditorHarness::clipBodyY(int trackIndex, const ProjectClip& clip) const {
    const QRect rect = w.timelinePanel->clipRect(trackIndex, clip);
    const bool audio = Project::instance().getTracks()[trackIndex].type == TimelineTrackType::Audio;
    return audio ? rect.bottom() - 5 : rect.top() + 7;
}

QPoint EditorHarness::clipPoint(int trackIndex, int clipIndex, double offsetSeconds) const {
    const auto& clip = Project::instance().getTracks()[trackIndex].clips[clipIndex];
    const double offset = offsetSeconds < 0.0 ? clip.sourceDuration * 0.5 : std::min(offsetSeconds, clip.sourceDuration * 0.5);
    const double t = clip.timelineStart + offset;
    return {w.timelinePanel->timeToX(t), clipBodyY(trackIndex, clip)};
}

QPoint EditorHarness::clipEdgePoint(int trackIndex, int clipIndex, bool rightEdge) const {
    const auto& clip = Project::instance().getTracks()[trackIndex].clips[clipIndex];
    const double t = rightEdge ? clip.timelineStart + clip.sourceDuration : clip.timelineStart;
    return {w.timelinePanel->timeToX(t) + (rightEdge ? -1 : 1), clipBodyY(trackIndex, clip)};
}

int EditorHarness::timeX(double timelineTime) const {
    return w.timelinePanel->timeToX(timelineTime);
}

QPoint EditorHarness::fadeHandlePoint(int trackIndex, int clipIndex, bool fadeIn) const {
    const auto& clip = Project::instance().getTracks()[trackIndex].clips[clipIndex];
    const QRect rect = w.timelinePanel->clipRect(trackIndex, clip);
    const double pps = w.timelinePanel->pixelsPerSecond;
    const double length = fadeIn ? std::max(0.0, clip.fadeIn - clip.fadeInOutside) : std::max(0.0, clip.fadeOut - clip.fadeOutOutside);
    const int offset = static_cast<int>(std::round(length * pps)) + 3;
    return {fadeIn ? rect.left() + offset : rect.left() + rect.width() - 1 - offset, rect.top() + 4};
}

int EditorHarness::volumeLineY(int trackIndex, int clipIndex, double db) const {
    const auto& clip = Project::instance().getTracks()[trackIndex].clips[clipIndex];
    const QRect lane = w.timelinePanel->volumeLane(w.timelinePanel->clipRect(trackIndex, clip));
    return static_cast<int>(std::round(w.timelinePanel->laneDbToY(lane, db)));
}

int EditorHarness::speedLineY(int trackIndex, int clipIndex, double speed) const {
    const auto& clip = Project::instance().getTracks()[trackIndex].clips[clipIndex];
    const QRect lane = w.timelinePanel->clipRect(trackIndex, clip).adjusted(0, 3, 0, -3);
    return static_cast<int>(std::round(w.timelinePanel->speedToY(lane, speed)));
}

QPoint EditorHarness::headerButtonPoint(int trackIndex, const QString& button) const {
    const QStringList buttons = w.timelinePanel->headerButtons(trackIndex);
    const int slot = static_cast<int>(buttons.indexOf(button));
    if (slot < 0) return {-1, -1};
    return w.timelinePanel->headerButtonRect(trackIndex, slot).center();
}

QPoint EditorHarness::headerFaderKnob(int trackIndex) const {
    const QRect fader = w.timelinePanel->headerFaderRect(trackIndex);
    const double gain = Project::instance().getTracks()[trackIndex].volume;
    const double db = gain <= 0.0 ? Timeline::kLineMinDb : std::clamp(20.0 * std::log10(gain), Timeline::kLineMinDb, Timeline::kLineMaxDb);
    const double f = (db - Timeline::kLineMinDb) / (Timeline::kLineMaxDb - Timeline::kLineMinDb);
    return {fader.left() + static_cast<int>(std::round(f * fader.width())), fader.center().y()};
}

QPoint EditorHarness::trackResizePoint(int trackIndex) const {
    const QRect header = w.timelinePanel->headerRect(trackIndex);
    return {header.left() + 20, header.top() + header.height()};
}

QPoint EditorHarness::masterFaderKnob() const {
    const QRect fader = w.timelinePanel->masterFaderRect();
    const double gain = Project::instance().getMasterVolume();
    const double db = gain <= 0.0 ? Timeline::kLineMinDb : std::clamp(20.0 * std::log10(gain), Timeline::kLineMinDb, Timeline::kLineMaxDb);
    const double f = (db - Timeline::kLineMinDb) / (Timeline::kLineMaxDb - Timeline::kLineMinDb);
    return {fader.left() + static_cast<int>(std::round(f * fader.width())), fader.center().y()};
}

float EditorHarness::trackMeterLevel(int trackIndex) const {
    return trackIndex >= 0 && trackIndex < static_cast<int>(w.timelinePanel->trackMeters.size())
        ? std::max(w.timelinePanel->trackMeters[static_cast<size_t>(trackIndex)].level,
                   w.timelinePanel->trackMeters[static_cast<size_t>(trackIndex)].hold)
        : 0.0f;
}

float EditorHarness::masterMeterLevel() const {
    return std::max(w.timelinePanel->masterMeters[0].hold, w.timelinePanel->masterMeters[1].hold);
}

void EditorHarness::doubleClick(QWidget* target, const QPoint& pos, Qt::KeyboardModifiers modifiers) {
    const QPoint global = target->mapToGlobal(pos);
    QMouseEvent press(QEvent::MouseButtonPress, pos, global, Qt::LeftButton, Qt::LeftButton, modifiers);
    QApplication::sendEvent(target, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, global, Qt::LeftButton, Qt::NoButton, modifiers);
    QApplication::sendEvent(target, &release);
    QMouseEvent twice(QEvent::MouseButtonDblClick, pos, global, Qt::LeftButton, Qt::LeftButton, modifiers);
    QApplication::sendEvent(target, &twice);
    QMouseEvent release2(QEvent::MouseButtonRelease, pos, global, Qt::LeftButton, Qt::NoButton, modifiers);
    QApplication::sendEvent(target, &release2);
}

void EditorHarness::keyPress(QWidget* target, int key, Qt::KeyboardModifiers modifiers) {
    QKeyEvent press(QEvent::KeyPress, key, modifiers);
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers);
    QApplication::sendEvent(target, &release);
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

void EditorHarness::rightClick(QWidget* target, const QPoint& pos) {
    QMouseEvent press(QEvent::MouseButtonPress, pos, target->mapToGlobal(pos), Qt::RightButton, Qt::RightButton, Qt::NoModifier);
    QApplication::sendEvent(target, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, target->mapToGlobal(pos), Qt::RightButton, Qt::NoButton, Qt::NoModifier);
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
    // "Name → applies to" for each row, e.g. "Glow → Inside “Rect 1”".
    QStringList names;
    if (w.activeEffectsList) {
        for (int row = 0; row < w.activeEffectsList->count(); ++row) {
            QListWidgetItem* item = w.activeEffectsList->item(row);
            QString text = item->data(Qt::UserRole + 2).toString();
            if (auto* combo = effectRegionCombo(row)) text += " → " + combo->currentText();
            names << text;
        }
    }
    return names.join(" | ");
}

void EditorHarness::setClipLabel(const std::string& hex) {
    w.timelinePanel->setSelectionLabel(hex);
}

void EditorHarness::selectLabelGroup(int trackIndex, int clipIndex) {
    w.timelinePanel->selectLabelGroup(trackIndex, clipIndex);
}

QPoint EditorHarness::markerPoint(const TimelineMarker& marker) const {
    return w.timelinePanel->markerRect(marker).center();
}

QPoint EditorHarness::trackNamePoint(int trackIndex) const {
    return w.timelinePanel->headerNameRect(trackIndex).center();
}

QComboBox* EditorHarness::effectRegionCombo(int row) const {
    if (!w.activeEffectsList || row < 0 || row >= w.activeEffectsList->count()) return nullptr;
    QWidget* rowWidget = w.activeEffectsList->itemWidget(w.activeEffectsList->item(row));
    return rowWidget ? rowWidget->findChild<QComboBox*>("effectAppliesTo") : nullptr;
}

bool EditorHarness::chooseEffectRegion(int row, const QString& key) {
    QComboBox* combo = effectRegionCombo(row);
    if (!combo) return false;
    const int index = combo->findData(key);
    if (index < 0) return false;
    // As a user pick: activated, then the queued apply.
    combo->setCurrentIndex(index);
    emit combo->activated(index);
    QApplication::processEvents();
    QApplication::processEvents();
    return true;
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
