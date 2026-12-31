#pragma once

#include "core/project.h"
#include "engine/videoengine.h"
#include "ui/mainwindow.h"

#include <QElapsedTimer>
#include <QProgressDialog>
#include <QLabel>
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

    // what to do with a modal dialog that appears while the harness waits
    enum class DialogPolicy { Accept, Reject, Discard };

    explicit EditorHarness(MainWindow& window);
    ~EditorHarness();

    MainWindow& window() { return w; }
    bool restorePanels(const QByteArray& state) { return w.restoreLayout(state, w.panelNames()); }
    void editWorkspace() { w.applyWorkspacePreset("Editing"); }
    qint64 nowNs() const { return clock.nsecsElapsed(); }

    // event loop helpers
    void pump(int milliseconds);
    // processes events until `done` returns true or the timeout passes
    bool waitUntil(const std::function<bool()>& done, int timeoutMs);

    // preview paints since the last clear
    const std::vector<Paint>& paints() const { return paintLog; }
    void clearPaints() { paintLog.clear(); }
    // waits for a paint at or after `sinceNs` that satisfies `match`;
    // returns its time or -1
    qint64 waitForPaint(qint64 sinceNs, const std::function<bool(const Paint&)>& match, int timeoutMs);

    // UI-thread heartbeat: a 2 ms precise timer whose late wake-ups measure
    // how long the event loop was blocked
    void startHeartbeat();
    void stopHeartbeat();
    const std::vector<double>& heartbeatGapsMs() const { return gapsMs; }
    // harness-clock time (ns) at which each gap ended
    const std::vector<qint64>& heartbeatGapEndsNs() const { return gapEndsNs; }

    // modal dialogs: auto-answered and recorded. a custom handler, when set,
    // sees every modal widget first and returns true if it handled it
    void setDialogPolicy(DialogPolicy policy) { dialogPolicy = policy; }
    void setDialogHandler(std::function<bool(QWidget*)> handler) { customHandler = std::move(handler); }
    // popups (context menus) go to this handler first; true: handled. unhandled
    // popups are closed and logged
    void setPopupHandler(std::function<bool(QWidget*)> handler) { popupHandler = std::move(handler); }
    const QStringList& dialogLog() const { return dialogs; }
    void clearDialogLog() { dialogs.clear(); }

    // project helpers
    bool openProject(const QString& path);
    bool saveProjectTo(const QString& path);
    QAction* action(const QString& text) const;

    QPoint clipPoint(int trackIndex, int clipIndex, double offsetSeconds = -1.0) const;
    QPoint rulerPoint(double timelineTime) const;
    QPoint clipEdgePoint(int trackIndex, int clipIndex, bool rightEdge) const;
    int clipBodyY(int trackIndex, const ProjectClip& clip) const;
    // audio controls on the timeline (timeline friend access)
    int timeX(double timelineTime) const;
    QPoint fadeHandlePoint(int trackIndex, int clipIndex, bool fadeIn) const;
    int volumeLineY(int trackIndex, int clipIndex, double db) const;
    int speedLineY(int trackIndex, int clipIndex, double speed) const;
    QPoint headerButtonPoint(int trackIndex, const QString& button) const;
    QPoint headerFaderKnob(int trackIndex) const;
    QPoint trackResizePoint(int trackIndex) const;
    QPoint masterFaderKnob() const;
    float trackMeterLevel(int trackIndex) const;
    float masterMeterLevel() const;
    void doubleClick(QWidget* target, const QPoint& pos, Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    void keyPress(QWidget* target, int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    void click(QWidget* target, const QPoint& pos);
    void rightClick(QWidget* target, const QPoint& pos);
    // press at `from`, move to `to` in a few steps, release (with modifiers)
    void drag(QWidget* target, const QPoint& from, const QPoint& to, Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    void clickWith(QWidget* target, const QPoint& pos, Qt::KeyboardModifiers modifiers);
    void editCommand(const QString& command) { w.runEditCommand(command); }
    QString dragHint() const { return w.timelinePanel->dragLabel; }
    double snappedTime() const { return w.timelinePanel->dragSnapTime; }
    void goToEdit(int direction) { w.goToEditPoint(direction); }
    void matchFrame() { w.matchFrame(); }
    auto stackRanges() const { return w.timelinePanel->stackRanges; }
    bool pendingPreview() const { return w.previewPending || w.editPreviewQueued; }
    QString prepareExport(double time, QSize canvas = {}) {
        return w.prepareExportFrame(time, [] { return false; }, canvas);
    }
    void extendEdit() { w.extendSelectedEdit(); }
    bool exportMarkers(const QString& path, QString* message) { return w.exportMarkersFile(path, message); }
    bool removeSilence(const std::set<std::string>& clips, const Silence::Options& options, QString* message) {
        return w.removeSilence(clips, options, message);
    }
    void moveSelectionToTrack(int steps) { w.moveSelectionToTrack(steps); }
    MotionPanel* motionPanel() const { return w.motionPanel; }
    QDockWidget* effectControlsDock() const { return w.effectControlsDock; }
    void refreshMotionPanel() { w.refreshMotionPanel(); }
    void deleteSelection() { w.deleteSelectedClip(); }
    QAction* undo() const { return w.undoAct; }

    static bool covers(double pts, double sourceTime, double fps);

    // forwarders to MainWindow internals (EditorHarness is its friend)
    void scrub(double time) { w.onTimelineScrubbed(time); }
    void togglePlayback() { w.togglePlayback(); }
    void clockTick() { w.onPlaybackTimer(); }
    void pacingSample(int advance, double fps, double ms) { w.samplePreviewPacing(advance, fps, ms); }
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
    void markRange(double start, double end) { w.markIn = start; w.markOut = end; }
    void refreshEffects() {
        w.refreshActiveEffectsList();
        w.onTimelineScrubbed(w.currentPlayhead);
    }
    void parameterChanged(const QString& effectId, const QString& param, double value) {
        w.onParameterChanged(effectId, param, value);
    }
    void activeEffectSelected(class QListWidgetItem* item) { w.onActiveEffectSelected(item); }
    // what a double-click in the effects browser does
    void applyEffect(const QString& effectId) { w.onEffectSelected(effectId); }
    // the packet datamosh engine was asked for (proxy job started or done)
    bool datamoshPacketSourceRequested(const std::string& mediaId) const {
        return (w.proxyJob && w.proxyJob->mediaId == mediaId) || VideoEngine::instance().hasDatamoshPacketSource(mediaId);
    }
    bool proxyBusy() const { return w.proxyJob != nullptr; }
    bool codecsIdle() const { return !w.proxyJob && w.codecTransitionPool.activeThreadCount() == 0; }
    QString activeEffectsText() const;
    class QComboBox* effectRegionCombo(int row) const;
    bool chooseEffectRegion(int row, const QString& key);
    bool projectModified() { w.updateProjectModifiedState(); return w.projectModified; }
    QString currentProjectPath() const { return w.currentProjectPath; }
    // marks the current state as saved so closing doesn't prompt
    void markSaved();
    MainWindow::PreviewFrameStats& previewStats() { return w.previewFrameStats; }
    // recovery / save / export internals for the functional tests
    void checkForRecovery() { w.checkForRecovery(); }
    RecoveryManager* recovery() { return w.recovery.get(); }
    void runAutosave() { w.runAutosave(QStringLiteral("test")); }
    quint64 editCounter() const { return w.editCounter; }
    void deliverLateAutosave(quint64 counter) { w.onAutosaveFinished(true, {}, counter, 4321.25); }
    quint64 autosavedEditCounter() const { return w.autosavedEditCounter; }
    double lastAutosaveCaptureMs() const { return w.lastAutosaveCaptureMs; }
    double lastAutosaveWriteMs() const { return w.lastAutosaveWriteMs; }
    QString saveStatusText() const;
    void setMarks(double in, double out) { w.markIn = in; w.markOut = out; }
    void exportVideo() { w.exportVideo(); }
    void removeSelectedEffect() { w.removeSelectedEffect(); }
    QString stackPreset(const QString& path, bool save) { return w.stackPresetFile(path, save); }
    void cutAtPlayhead() { w.cutClipAtPlayhead(); }
    void deleteSelectedClip() { w.deleteSelectedClip(); }
    void selectTrack(int index) { w.selectTrackIndex(index); }
    void toggleTrackHidden() { w.toggleSelectedTrackHidden(); }
    void duplicateTrack() { w.duplicateSelectedTrack(); }
    // what a completed drag in the preview does (interactive drawing aside)
    void createMask() { w.createCustomMaskFromPreview(MaskShapeType::Ellipse, 0.5, 0.5, 0.3, 0.3); }
    void addMask(MaskShapeType shape, double x, double y, double scaleX, double scaleY) {
        w.createCustomMaskFromPreview(shape, x, y, scaleX, scaleY);
    }
    void removeSelectedMask() { w.removeSelectedCustomMask(); }
    void duplicateSelectedMask() { w.duplicateSelectedCustomMask(); }
    class QListWidget* maskList() const { return w.customMaskList; }
    class QComboBox* maskTargetCombo() const { return w.customMaskTargetCombo; }
    class QComboBox* maskEffectActionCombo() const { return w.customMaskEffectActionCombo; }
    class QComboBox* effectScopeCombo() const { return w.effectScopeCombo; }
    // names, colours and markers
    void setTrackColor(int trackIndex, const std::string& hex) {
        w.selectTrackIndex(trackIndex);
        w.setSelectedTrackColor(hex);
    }
    void setClipLabel(const std::string& hex);
    void selectLabelGroup(int trackIndex, int clipIndex);
    void setMaskColor(const std::string& hex) { w.setSelectedMaskColor(hex); }
    void renameEffect(const QString& instanceId) { w.renameEffect(instanceId); }
    void addMarker(double time) { w.addMarkerAt(time); }
    void editMarker(const QString& markerId) { w.editMarker(markerId); }
    void jumpToMarker(int direction) { w.jumpToMarker(direction); }
    void setInOutToMarker(const QString& markerId) { w.setInOutToMarker(markerId); }
    QPoint markerPoint(const TimelineMarker& marker) const;
    QPoint trackNamePoint(int trackIndex) const;
    void keyframeMask() { w.keyframeSelectedMaskTransform(); }
    void rippleDeleteGap(int trackIndex, double gapStart, double gapEnd) { w.rippleDeleteGap(trackIndex, gapStart, gapEnd); }
    bool exportFrameTo(const QString& path, QString* error = nullptr) { return w.exportFrameTo(path, error); }
    QString activeClipId() const { return w.activeClipId; }
    double markInPoint() const { return w.markIn; }
    double markOutPoint() const { return w.markOut; }
    std::vector<std::string> audibleClipIds() const {
        std::vector<std::string> ids;
        for (const auto& segment : w.lastAudioTimeline) ids.push_back(segment.clipId);
        return ids;
    }
    // file > new items (text, matte, bars, leader, adjustment layer) and
    // sequence > apply default video transition
    QString addGenerator(const std::string& generator, const QJsonObject& settings = {}) {
        return w.addGeneratorClip(generator, settings);
    }
    void workspace(const QString& preset) { w.applyWorkspacePreset(preset); }
    class SpatialEditor* spatialEditor() const { return w.spatialEditor; }
    class SpatialView* spatialView() const { return w.spatialView; }
    class SpatialPanel* spatialPanel() const { return w.spatialPanel; }
    void applyDefaultTransition() { w.applyDefaultTransition(); }
    class TransformOverlay* transformOverlay() const { return w.transformOverlay; }
    class ScopesPanel* scopesPanel() const { return w.scopesPanel; }
    class AudioMixerPanel* audioMixer() const { return w.audioMixerPanel; }
    class QDockWidget* audioMixerDock() const { return w.audioMixerDock; }
    std::vector<AudioTimelineSegment> audibleSegments() const { return w.lastAudioTimeline; }
    AudioBusConfig audibleBuses() const { return w.lastAudioBuses; }
    void refreshScopes() { w.refreshScopes(true); }
    // project panel and source monitor
    class SourceMonitor* sourceMonitor() const { return w.sourceMonitor; }
    class MediaPool* mediaPool() const { return w.mediaPool; }
    void openInSourceMonitor(const QString& mediaId) { w.openInSourceMonitor(mediaId); }
    bool setEffectLut(const std::string& instanceId, const QString& path, QString* message) {
        return w.setEffectLut(instanceId, path, message);
    }
    bool importCaptions(const QString& path, QString* message) { return w.importCaptionsFile(path, message); }
    bool exportCaptions(const QString& path, int track, QString* message) { return w.exportCaptionsFile(path, track, message); }
    bool exportEdl(const QString& path, QString* message) { return w.exportEdlFile(path, message); }
    bool runAutoDuck(const std::vector<std::string>& music, const std::vector<int>& dialogue, const AutoDuck::Options& options,
                     QString* message) {
        return w.runAutoDuck(music, dialogue, options, message);
    }
    bool runStabilizer(const std::string& clipId, const Stabilizer::Options& options, QString* message) {
        return w.runStabilizer(clipId, options, message);
    }
    bool runSceneDetection(const std::string& clipId, bool cuts, bool markers, double threshold, QString* message) {
        return w.runSceneDetection(clipId, cuts, markers, threshold, message);
    }
    bool placeMedia(const std::string& mediaId, double in, double out, int track, double time, bool insert) {
        return w.placeMedia(mediaId, in, out, track, time, insert, false);
    }
    void importMedia(const QString& path) { w.importMediaFiles({path}); }
    bool importBusy() const { return w.importInProgress; }
    void closeWindow() { w.close(); }
    // tracked effect mask (detect → mask): true once the mask for the latest
    // detections and settings has reached the renderer
    bool trackedMaskCurrent() const { return w.appliedMaskGeneration == w.maskGeneration; }
    // the tracked subjects the mask is built from at the playhead (after
    // class filters and hidden subjects), in detector space (y=0 at bottom)
    const std::vector<DetectionBox>& trackedSubjects() const { return w.currentDetections; }
    size_t rawDetectionCount() const { return w.rawCurrentDetections.size(); }
    bool showingScan() const { return w.displayingScan; }
    void useTestModelFolder(const QString& path) { w.modelDownloadFolder = path; }
    bool modelDownloadActive() const { return w.modelDownloadInProgress; }
    QProgressDialog* modelProgressDialog() const { return w.modelDownloadProgress.data(); }
    QString detectionStatus() const { return w.detectionStatusLabel->text(); }
    QString activeModel() const { return w.loadedYoloModelPath; }
    static QJsonArray serializedScanSample(const DetectionWorkerResult& sample) { return MainWindow::encodeSample(sample); }
    static std::vector<DetectionBox> readScanBoxes(const QJsonArray& sample) {
        return MainWindow::decodeSample(sample).detections;
    }
    // source time the current detections were applied for (-1: none)
    double detectionSourceTime() const { return w.lastDetectionPlayhead; }
    QSize detectionFrameSize() const { return QSize(w.currentDetectionFrameWidth, w.currentDetectionFrameHeight); }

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
    std::function<bool(QWidget*)> popupHandler;
    QStringList dialogs;
    void handleModalDialogs();
};
