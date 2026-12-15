#pragma once

// In-process driver for the real Z main window, used by the editor tests
// (ctest) and the editing-experience benchmarks. It is a friend of
// MainWindow and Timeline, so it calls the same slots and actions that the
// UI uses; there are no test-only code paths in the editor itself apart from
// the paint observer on GLWidget.

#include "core/project.h"
#include "engine/videoengine.h"
#include "ui/mainwindow.h"

#include <QElapsedTimer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <vector>

class QAction;
class QWidget;

class EditorHarness {
public:
    struct Paint {
        qint64 ns = 0;          // harness clock
        double pts = 0.0;       // source timestamp on screen (NaN: none)
        double timeline = 0.0;  // timeline time the paint was rendered for
        double playhead = 0.0;  // MainWindow::currentPlayhead at paint time
    };

    // What to do with a modal dialog that appears while the harness waits.
    enum class DialogPolicy { Accept, Reject, Discard };

    explicit EditorHarness(MainWindow& window);
    ~EditorHarness();

    MainWindow& window() { return w; }
    qint64 nowNs() const { return clock.nsecsElapsed(); }

    // Event loop helpers.
    void pump(int milliseconds);
    // Processes events until `done` returns true or the timeout passes.
    bool waitUntil(const std::function<bool()>& done, int timeoutMs);

    // Preview paints since the last clear.
    const std::vector<Paint>& paints() const { return paintLog; }
    void clearPaints() { paintLog.clear(); }
    // Waits for a paint at or after `sinceNs` that satisfies `match`;
    // returns its time or -1.
    qint64 waitForPaint(qint64 sinceNs, const std::function<bool(const Paint&)>& match, int timeoutMs);

    // UI-thread heartbeat: a 2 ms precise timer whose late wake-ups measure
    // how long the event loop was blocked.
    void startHeartbeat();
    void stopHeartbeat();
    const std::vector<double>& heartbeatGapsMs() const { return gapsMs; }
    // Harness-clock time (ns) at which each gap ended.
    const std::vector<qint64>& heartbeatGapEndsNs() const { return gapEndsNs; }

    // Modal dialogs: auto-answered and recorded. A custom handler, when set,
    // sees every modal widget first and returns true if it handled it.
    void setDialogPolicy(DialogPolicy policy) { dialogPolicy = policy; }
    void setDialogHandler(std::function<bool(QWidget*)> handler) { customHandler = std::move(handler); }
    const QStringList& dialogLog() const { return dialogs; }
    void clearDialogLog() { dialogs.clear(); }

    // Project helpers.
    bool openProject(const QString& path);
    bool saveProjectTo(const QString& path);
    QAction* action(const QString& text) const;

    // Timeline geometry for synthetic input.
    // Point inside a clip, away from its edges (cut points carry a
    // transition button that opens a menu).
    QPoint clipPoint(int trackIndex, int clipIndex, double offsetSeconds = -1.0) const;
    QPoint rulerPoint(double timelineTime) const;
    QPoint clipEdgePoint(int trackIndex, int clipIndex, bool rightEdge) const;
    void click(QWidget* target, const QPoint& pos);
    // Press at `from`, move to `to` in a few steps, release (with modifiers).
    void drag(QWidget* target, const QPoint& from, const QPoint& to, Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    void clickWith(QWidget* target, const QPoint& pos, Qt::KeyboardModifiers modifiers);
    void editCommand(const QString& command) { w.runEditCommand(command); }
    void deleteSelection() { w.deleteSelectedClip(); }
    QAction* undo() const { return w.undoAct; }

    static bool covers(double pts, double sourceTime, double fps);

    // Forwarders to MainWindow internals (EditorHarness is its friend).
    void scrub(double time) { w.onTimelineScrubbed(time); }
    void togglePlayback() { w.togglePlayback(); }
    bool isPlaying() const { return w.isPlaying; }
    double playhead() const { return w.currentPlayhead; }
    class GLWidget* gl() const { return w.glWidget; }
    class Timeline* timeline() const { return w.timelinePanel; }
    class QComboBox* qualityCombo() const { return w.playbackQualityControl; }
    class QListWidget* effectsList() const { return w.activeEffectsList; }
    QAction* cutAction() const { return w.cutAct; }
    QAction* undoAction() const { return w.undoAct; }
    QAction* redoAction() const { return w.redoAct; }
    QAction* zoomInAction() const { return w.zoomInAct; }
    QAction* zoomOutAction() const { return w.zoomOutAct; }
    QAction* stepForwardAction() const { return w.stepFwdAct; }
    QAction* saveAction() const { return w.saveAct; }
    void selectClip(int track, int clip) { w.selectClip(track, clip); }
    void refreshEffects() {
        w.refreshActiveEffectsList();
        w.syncEffectStackToRenderer();
    }
    void parameterChanged(const QString& effectId, const QString& param, double value) {
        w.onParameterChanged(effectId, param, value);
    }
    void activeEffectSelected(class QListWidgetItem* item) { w.onActiveEffectSelected(item); }
    // What a double-click in the effects browser does.
    void applyEffect(const QString& effectId) { w.onEffectSelected(effectId); }
    // The packet datamosh engine was asked for (proxy job started or done).
    bool datamoshPacketSourceRequested(const std::string& mediaId) const {
        return w.datamoshProxyInProgress.contains(mediaId) || VideoEngine::instance().hasDatamoshPacketSource(mediaId);
    }
    QString activeEffectsText() const;
    bool projectModified() { w.updateProjectModifiedState(); return w.projectModified; }
    QString currentProjectPath() const { return w.currentProjectPath; }
    // Marks the current state as saved so closing doesn't prompt.
    void markSaved();
    MainWindow::PreviewFrameStats& previewStats() { return w.previewFrameStats; }
    // Recovery / save / export internals for the functional tests.
    void checkForRecovery() { w.checkForRecovery(); }
    RecoveryManager* recovery() { return w.recovery.get(); }
    void runAutosave() { w.runAutosave(QStringLiteral("test")); }
    quint64 editCounter() const { return w.editCounter; }
    quint64 autosavedEditCounter() const { return w.autosavedEditCounter; }
    double lastAutosaveSerializeMs() const { return w.lastAutosaveSerializeMs; }
    double lastAutosaveWriteMs() const { return w.lastAutosaveWriteMs; }
    QString saveStatusText() const;
    void setMarks(double in, double out) { w.markIn = in; w.markOut = out; }
    void exportVideo() { w.exportVideo(); }
    void cutAtPlayhead() { w.cutClipAtPlayhead(); }
    void deleteSelectedClip() { w.deleteSelectedClip(); }
    void selectTrack(int index) { w.selectTrackIndex(index); }
    void toggleTrackHidden() { w.toggleSelectedTrackHidden(); }
    void duplicateTrack() { w.duplicateSelectedTrack(); }
    // What a completed drag in the preview does (interactive drawing aside).
    void createMask() { w.createCustomMaskFromPreview(MaskShapeType::Ellipse, 0.5, 0.5, 0.3, 0.3); }
    void keyframeMask() { w.keyframeSelectedMaskTransform(); }
    void importMedia(const QString& path) { w.importMediaFile(path); }
    bool importBusy() const { return w.importInProgress; }
    void closeWindow() { w.close(); }

private:
    MainWindow& w;
    QElapsedTimer clock;
    std::vector<Paint> paintLog;
    QTimer heartbeat;
    qint64 lastBeatNs = 0;
    std::vector<double> gapsMs;
    std::vector<qint64> gapEndsNs;
    QTimer dialogWatcher;
    DialogPolicy dialogPolicy = DialogPolicy::Reject;
    std::function<bool(QWidget*)> customHandler;
    QStringList dialogs;
    void handleModalDialogs();
};
