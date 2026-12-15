#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QTimer>
#include <QListWidget>
#include <QTabWidget>
#include <QListWidgetItem>
#include <QTreeWidget>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QDockWidget>
#include <QMenu>
#include <QByteArray>
#include <QDateTime>
#include <QThreadPool>
#include "core/project.h"
#include "core/recovery.h"
#include "core/audiotimeline.h"
#include "core/timelineedit.h"
#include "media/datamoshtransition.h"
#include "engine/glwidget.h"
#include "ui/components/timeline.h"
#include "ui/components/inspector.h"
#include "ui/components/effectsbrowser.h"
#include "ui/components/mediapool.h"
#include "ui/components/trackcontrol.h"
#include "engine/detector.h"
#include "engine/detectionworker.h"
#include <QSlider>
#include <QCheckBox>
#include <QLineEdit>
#include <QComboBox>
#include <QElapsedTimer>
#include <QProgressBar>
#include <QNetworkAccessManager>
#include <QPointer>
#include <atomic>
#include <thread>
#include <set>
#include <map>
#include <memory>
#include <cstdint>

class QNetworkReply;
class QProgressDialog;
class QSaveFile;

class MainWindow : public QMainWindow {
    Q_OBJECT
    // In-process editor tests and benchmarks (tests/editor) drive the real
    // window through its private slots and members.
    friend class EditorHarness;
public:
    MainWindow(QWidget *parent = nullptr);
    ~MainWindow();

private slots:
    void importVideo();
    void openProject();
    void saveProject();
    void saveProjectAs();
    void exportVideo();
    void togglePlayback();
    void onPlaybackTimer();
    void syncAudioTimeline();

    void onClipSelected(const QString& clipId);
    void onTimelineScrubbed(double time);
    void onEffectSelected(const QString& targetId);
    void onActiveEffectSelected(QListWidgetItem* item);
    void removeSelectedEffect();
    void onParameterChanged(const QString& effectId, const QString& paramName, double value);
    void onPlaybackQualityChanged(int index);
    void onToggleFpsOverlay(bool checked);
    void openPreferences(const QString& initialTab = QString());
    void importMediaFile(const QString& filePath, int targetTrack = -1, double targetTime = -1.0);
    void runDetectionOnCurrentFrame();
    void onDetectionSettingsChanged();
    void clearDetections();
    void chooseYoloModel();
    void downloadRecommendedYoloModel();
    void detectEntireActiveClip();
    void cancelDetectionScan();
    void checkForUpdates();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    QList<QDockWidget*> panelDocks;
    QByteArray defaultWorkspaceState;
    QByteArray defaultWorkspaceGeometry;
    QMenu* workspaceMenu = nullptr;
    QMenu* themeMenu = nullptr;
    QDockWidget* panelByName(const QString& objectName) const;
    void createWindowMenu();
    void initializeWorkspaces();
    void rebuildWorkspaceMenu();
    void rebuildThemeMenu();
    void saveCurrentLayout();
    bool applyWorkspace(const QString& name);
    void applyWorkspacePreset(const QString& preset);

    QTimer* playbackTimer = nullptr;
    QElapsedTimer playbackWallClock;
    double playbackStartPlayhead = 0.0;
    double lastAudioPlayhead = -1.0;
    qint64 lastAudioAdvanceMs = 0;
    bool playbackUsesWallClock = false;
    std::vector<AudioTimelineSegment> lastAudioTimeline;
    std::thread importThread;
    std::thread datamoshProxyThread;
    std::set<std::string> datamoshProxyInProgress;
    // Where preview frames came from: exact cache hit, nearest cached frame
    // (playback only), or a synchronous decode on the UI thread. Read by the
    // editor tests and benchmarks; cheap counters otherwise.
    struct PreviewFrameStats {
        int exact = 0;
        int nearest = 0; // late: an earlier frame held while the exact one decodes
        int synchronous = 0;
        int missing = 0;
        double synchronousMsTotal = 0.0;
        double synchronousMsMax = 0.0;
        int deferred = 0; // paused seeks handed to the async worker
        int watchdogDecodes = 0; // deferred frames that had to be decoded on the UI thread
    };
    PreviewFrameStats previewFrameStats;
    // Paused preview waiting for a frame that the async worker is decoding
    // (a seek too expensive to do on the UI thread). The previous frame stays
    // on screen with a "Loading frame" indicator until the exact one arrives.
    std::atomic<bool> previewPending{false};
    QTimer* pendingPreviewWatchdog = nullptr;
    std::string pendingPreviewClipKey;
    double pendingPreviewSourceTime = 0.0;
    void setPreviewPending(bool pending, const std::string& clipKey = {}, double sourceTime = 0.0);
    void onPreviewFrameReady(const std::string& clipKey, double timestamp);
    QString currentProjectPath;
    QByteArray savedProjectSnapshot;
    bool projectModified = false;
    bool projectStateCheckScheduled = false;
    double currentPlayhead = 0.0;
    bool isPlaying = false;
    bool importInProgress = false;
    bool loopPlayback = true;
    double markIn = -1.0;
    double markOut = -1.0;

    QString selectedClipId;
    QString activeClipId;
    QString activeFilePath;

    GLWidget* glWidget = nullptr;
    Timeline* timelinePanel = nullptr;
    Inspector* inspectorPanel = nullptr;
    EffectsBrowser* effectsBrowser = nullptr;
    MediaPool* mediaPool = nullptr;
    TrackControl* trackControl = nullptr;
    QListWidget* activeEffectsList = nullptr;
    QTabWidget* bottomTabs = nullptr;

    QListWidget* detectionList = nullptr;
    QListWidget* detectionMaskEffectTargets = nullptr;
    QCheckBox* detectionMaskAllEffectsCheck = nullptr;
    bool syncingDetectionMaskTargets = false;
    std::vector<std::string> detectionMaskTargetEffectIds;
    QListWidget* customMaskList = nullptr;
    QListWidget* customMaskEffectTargets = nullptr;
    QComboBox* customMaskShapeCombo = nullptr;
    QComboBox* customMaskModeCombo = nullptr;
    QSlider* customMaskFeatherSlider = nullptr;
    QSlider* customMaskOpacitySlider = nullptr;
    QSlider* customMaskExpansionSlider = nullptr;
    QCheckBox* customMaskEnabledCheck = nullptr;
    QCheckBox* customMaskInvertCheck = nullptr;
    QCheckBox* customMaskEditCheck = nullptr;
    QComboBox* customMaskTargetCombo = nullptr;
    QComboBox* customMaskEffectActionCombo = nullptr;
    QWidget* customMaskEffectActionRow = nullptr;
    QCheckBox* customMaskClosedCheck = nullptr;
    QLabel* customMaskValueLabels[3] = {nullptr, nullptr, nullptr};
    QPushButton* customMaskTrackButton = nullptr;
    bool syncingCustomMaskControls = false;
    bool clipMoveUndoPending = false;
    // Effects and Masks panels edit the selected clip, or its whole layer.
    bool layerScope = false;
    QComboBox* effectScopeCombo = nullptr;
    QComboBox* maskScopeCombo = nullptr;
    QSlider* detectSensitivitySlider = nullptr;
    QSlider* detectMinAreaSlider = nullptr;
    QSlider* yoloConfidenceSlider = nullptr;
    QSlider* yoloNmsSlider = nullptr;
    QComboBox* yoloInputSizeCombo = nullptr;
    QCheckBox* includeMotionRegionsCheck = nullptr;
    QSlider* liveDetectionIntervalSlider = nullptr;
    QSlider* detectionScanIntervalSlider = nullptr;
    QSlider* detectionLineWidthSlider = nullptr;
    QSlider* detectionFillOpacitySlider = nullptr;
    QSlider* detectionLabelSizeSlider = nullptr;
    QSlider* detectionTrailLengthSlider = nullptr;
    QSlider* detectionTrailWidthSlider = nullptr;
    QSlider* detectionTrailOpacitySlider = nullptr;
    QSlider* detectionLinkDistanceSlider = nullptr;
    QComboBox* detectionTrackMotionCombo = nullptr;
    QSlider* maskFeatherSlider = nullptr;
    QSlider* maskPaddingSlider = nullptr;
    QSlider* maskOutlineWidthSlider = nullptr;
    QCheckBox* liveDetectCheck = nullptr;
    QCheckBox* showBoxesCheck = nullptr;
    QCheckBox* showDetectionLabelsCheck = nullptr;
    QCheckBox* showDetectionConfidenceCheck = nullptr;
    QCheckBox* showDetectionTrackIdsCheck = nullptr;
    QCheckBox* showDetectionTrailsCheck = nullptr;
    QCheckBox* showDetectionLinksCheck = nullptr;
    QCheckBox* showDetectionCentersCheck = nullptr;
    QCheckBox* applyMaskCheck = nullptr;
    QCheckBox* invertMaskCheck = nullptr;
    QCheckBox* openClCheck = nullptr;
    QCheckBox* showEspLinesCheck = nullptr;
    QCheckBox* replaceBoxesWithOutlineCheck = nullptr;
    QComboBox* detectionShapeCombo = nullptr;
    QComboBox* detectionOverlayStyleCombo = nullptr;
    QComboBox* detectionColorModeCombo = nullptr;
    // Installed YOLO models (discovered, remembered, loaded).
    struct YoloModelEntry {
        enum class State { Available, Missing, Unsupported, Loading, Loaded, Failed };
        QString path;
        QString name;
        State state = State::Available;
        QString detail;          // error, or "80 classes (ONNX metadata)"
        std::vector<std::string> classNames; // metadata preview until the worker loads it
        QString classSource;
    };
    std::vector<YoloModelEntry> yoloModels;
    QComboBox* yoloModelCombo = nullptr;
    QPushButton* yoloLoadModelButton = nullptr;
    QLabel* yoloModelInfoLabel = nullptr;
    QLabel* detectionClassSourceLabel = nullptr;
    QString loadedYoloModelPath;
    QString loadingYoloModelPath;
    bool detectPanelVisible = false;
    bool yoloDiscoveryRunning = false;
    QStringList yoloModelSearchFolders() const;
    void refreshYoloModels();
    void populateYoloModelCombo(const QString& select);
    void updateYoloModelInfo();
    void loadSelectedYoloModel();
    void autoLoadSelectedYoloModel();
    void rememberYoloModel(const QString& path);
    void setDetectionClasses(const std::vector<std::string>& names, const QString& source, const QString& state);
    YoloModelEntry* yoloModelEntry(const QString& path);
    QLineEdit* detectionClassFilterEdit = nullptr;
    QListWidget* detectionClassList = nullptr;
    QPushButton* detectionClassAll = nullptr;
    QPushButton* detectionClassNone = nullptr;
    QPushButton* detectEntireClipButton = nullptr;
    QPushButton* cancelDetectionScanButton = nullptr;
    QLabel* detectionStatusLabel = nullptr;
    QNetworkAccessManager* modelDownloadManager = nullptr;
    QNetworkAccessManager* updateCheckManager = nullptr;
    bool liveDetectEnabled = false;
    QElapsedTimer liveDetectionTimer;
    QTimer* detectionSettingsTimer = nullptr;
    std::unique_ptr<DetectionWorker> detectionWorker;
    DetectionWorkerSettings detectionWorkerSettings;
    bool yoloModelReady = false;
    uint64_t modelLoadGeneration = 0;
    uint64_t detectionGeneration = 0;
    uint64_t maskGeneration = 0;
    uint64_t detectionScanGeneration = 0;
    bool detectionScanInProgress = false;
    QElapsedTimer scanClock;
    QLabel* scanStatus = nullptr;
    QProgressBar* scanProgress = nullptr;
    QJsonObject pendingScan;
    QJsonArray pendingSamples;
    QString pendingClipId;
    bool displayingScan = false;
    ProjectClip* detectionClip(const QString& id);
    void renameDetectionTrack();
    void saveTrackVisibility();
    void clearSelectedScan();
    QString detectionWorkerTrackClipId;
    double detectionWorkerTrackSourceTime = -1.0;
    std::vector<DetectionBox> currentDetections;
    std::vector<DetectionBox> rawCurrentDetections;
    std::shared_ptr<const DecodedVideoFrame> latestDetectionFrame;
    QString latestDetectionFrameClipId;
    double latestDetectionFrameSourceTime = -1.0;
    int currentDetectionFrameWidth = 0;
    int currentDetectionFrameHeight = 0;
    QString detectionSourceClipId;
    double lastDetectionPlayhead = -1.0;
    std::set<std::string> allowedDetectionClasses;
    bool detectionClassFilterEnabled = false;
    std::map<std::string, std::set<int>> rejectedDetectionTracks;

    struct CachedDetectionSample {
        double sourceTime = 0.0;
        int width = 0;
        int height = 0;
        std::vector<DetectionBox> detections;
    };
    static QJsonArray encodeSample(const DetectionWorkerResult& result);
    static CachedDetectionSample decodeSample(const QJsonValue& value);

    QPointer<QNetworkReply> modelDownloadReply;
    QPointer<QProgressDialog> modelDownloadProgress;
    std::unique_ptr<QSaveFile> modelDownloadFile;
    qsizetype modelDownloadBytes = 0;
    bool modelDownloadInProgress = false;

    QLabel* timecodeLabel = nullptr;
    QPushButton* playPauseBtn = nullptr;
    QPushButton* loopBtn = nullptr;
    QLabel* projectInfoStatusLabel = nullptr;
    QLabel* renderStatsStatusLabel = nullptr;
    QTimer* renderStatsTimer = nullptr;
    int timecodeFormat = 0;
    QComboBox* playbackQualityControl = nullptr;
    QAction* fpsOverlayAction = nullptr;

    QAction* importAct = nullptr;
    QAction* openAct = nullptr;
    QAction* saveAct = nullptr;
    QAction* saveAsAct = nullptr;
    QAction* exportAct = nullptr;
    QAction* cutAct = nullptr;
    QAction* deleteAct = nullptr;
    QAction* undoAct = nullptr;
    QAction* redoAct = nullptr;
    QAction* prefAct = nullptr;
    QAction* playPauseAct = nullptr;
    QAction* jumpStartAct = nullptr;
    QAction* jumpEndAct = nullptr;
    QAction* stepFwdAct = nullptr;
    QAction* stepBackAct = nullptr;
    QAction* markInAct = nullptr;
    QAction* markOutAct = nullptr;
    QAction* clearInOutAct = nullptr;
    QAction* zoomInAct = nullptr;
    QAction* zoomOutAct = nullptr;
    QAction* zoomFitAct = nullptr;
    QAction* cutSelectionAct = nullptr;
    QAction* copyAct = nullptr;
    QAction* pasteAct = nullptr;
    QAction* duplicateAct = nullptr;
    QAction* selectAllAct = nullptr;
    QAction* deselectAct = nullptr;
    QAction* nudgeLeftAct = nullptr;
    QAction* nudgeRightAct = nullptr;
    QAction* linkAct = nullptr;
    QAction* unlinkAct = nullptr;

    // Tooltips that show an action's active shortcut, refreshed whenever
    // the bindings change (ShortcutManager is the only source of keys).
    struct ShortcutTooltip {
        QPointer<QWidget> widget;
        QString text;
        QString shortcutId;
    };
    std::vector<ShortcutTooltip> shortcutTooltips;
    void bindShortcutTooltip(QWidget* widget, const QString& text, const QString& shortcutId);
    void refreshShortcutHints();

    // Transitions: shader parameters, codec (datamosh) transition cache.
    struct CodecTransitionState {
        enum class Stage { Rendering, Ready, Failed };
        QString key;
        QString path;
        std::string mediaId;
        Stage stage = Stage::Rendering;
        double progress = 0.0;
        QString stageText;
        QString error;
        std::shared_ptr<std::atomic_bool> cancel;
    };
    std::map<QString, CodecTransitionState> codecTransitions; // by cache key
    QThreadPool codecTransitionPool;
    bool updatingTransitionLabels = false;
    std::vector<std::pair<std::string, float>> transitionUniformValues(const ProjectTransition& transition) const;
    bool codecTransitionRequest(const ProjectTransition& transition, const ProjectClip& left, const ProjectClip& right,
                                DatamoshTransition::Request& request, double& windowStart) const;
    CodecTransitionState* ensureCodecTransition(const DatamoshTransition::Request& request);
    void updateTransitionStatusLabels();
    bool prepareCodecTransitionsForExport();
    void editTransition(int trackIndex, int transIndex);

    // Timeline selection editing (see core/timelineedit.h).
    TimelineEdit::Clipboard clipClipboard;
    std::vector<TimelineTrack> dragBaseTracks;
    std::set<std::string> dragSelection;
    bool selectionDragActive = false;
    bool selectionDragUndoPending = false;
    bool trimLeftEdge = false;
    std::set<std::string> currentSelection() const;
    void applySelection(const std::set<std::string>& ids, const std::string& primary);
    void syncSelectionAfterModelChange();
    void afterTimelineEdit();
    void runEditCommand(const QString& command);
    void nudgeSelection(int frames);
    void setSelectionVolume();
    void setSelectedTrackVolume();

    void createActions();
    void createMenus();
    void checkForUpdates(bool interactive);
    void createDocks();
    void createTransportToolbar();
    void updateRenderStats();
    void applyShortcuts();
    void applyDetectionOverlayOptions();
    void refreshDetectionMask();
    void refreshDetectionMaskTargets();
    void updateDetectionMaskTargets();
    void refreshCustomMaskList();
    void selectCustomMask();
    void createCustomMask();
    void createCustomMaskFromDetection();
    void createCustomMaskFromPreview(MaskShapeType shape, double posX, double posY, double scaleX, double scaleY);
    void createCustomMaskFromPreviewPath(const std::vector<MaskPoint>& points, MaskShapeType shape);
    // Where masks are being edited: the selected clip (clip-local time) or
    // the current layer/track (timeline time).
    struct MaskOwner {
        std::vector<ClipMask>* masks = nullptr;
        std::vector<AppliedEffect>* effects = nullptr;
        double localTime = 0.0;
        double timelineOffset = 0.0; // timeline time = local time + offset
        std::string idBase;
        bool layer = false;
        explicit operator bool() const { return masks != nullptr; }
    };
    MaskOwner currentMaskOwner();
    ClipMask* selectedCustomMask(MaskOwner* ownerOut = nullptr);
    double clipLocalPlayhead(const ProjectClip& clip) const;
    std::string uniqueMaskId(const MaskOwner& owner) const;
    void addMaskToOwner(MaskOwner& owner, ClipMask mask, const QString& message);
    void syncMaskToPreview(const MaskOwner& owner);
    TimelineTrack* currentLayer();
    const TimelineTrack* currentLayer() const;
    void setLayerScope(bool layer);
    void applyMaskPathEdit(const std::vector<MaskPoint>& points, bool closed, bool curved);
    void insertMaskVertex(int segment, float t);
    void removeMaskVertex(int index);
    void setSelectedMaskFeather(double feather);
    void convertSelectedMaskToPath();
    void renameSelectedCustomMask();
    void duplicateSelectedCustomMask();
    void moveSelectedCustomMask(int direction);
    void removeMaskKeyframesAtPlayhead();
    void jumpToMaskKeyframe(int direction);
    void updateEffectMaskBadges();
    void toggleSelectedTrackHidden();
    void toggleSelectedTrackLocked();
    void toggleSelectedTrackMuted();
    void renameSelectedTrack();
    void duplicateSelectedTrack();
    bool rejectIfTrackLocked(int trackIndex);
    void trackSelectedCustomMaskFromDetection();
    void removeSelectedCustomMask();
    void updateSelectedCustomMask();
    void keyframeSelectedMaskTransform();
    void prepareExportFrame(double time);
    DetectionWorkerSettings currentDetectionSettings() const;
    void queueDetectionForCurrentFrame(bool forceTrackingReset = false);
    void queueDetectionForSource(
        const QString& sourcePath,
        const QString& sourceClipId,
        double sourceTime,
        bool forceTrackingReset = false);
    void scheduleDetectionSettingsRefresh();
    void postDetectionWorkerResult(DetectionWorkerResult&& result);
    void handleDetectionWorkerResult(const std::shared_ptr<DetectionWorkerResult>& result);
    void runExportDetection();
    void applyDetectionResults(
        std::vector<DetectionBox> detections,
        const QString& sourceClipId,
        double sourceTime,
        int width,
        int height,
        bool fromPrecomputedScan = false);
    void applyCurrentDetectionFilters();
    void refreshDetectionList();
    void updateClassFilterFromUi();
    bool applyPrecomputedDetectionsForClip(const ProjectClip& clip, double sourceTime);
    void beginYoloModelLoad(const QString& path);
    void drainModelDownload(QNetworkReply* reply);
    void updateTimecodeDisplay(double time);
    void updateStatusBar();
    void updateProjectModifiedState();
    void updateWindowTitle();
    bool writeProject(const QString& path);
    bool maybeSaveProject();

    // Autosave and crash recovery (core/recovery.h).
    std::unique_ptr<RecoveryManager> recovery;
    bool recoveryAvailable = false;
    QThreadPool* backgroundIo = nullptr;   // one thread: autosave file writes, in order
    QTimer* autosaveTimer = nullptr;
    QElapsedTimer lastAutosaveClock;
    quint64 editCounter = 0;
    quint64 autosavedEditCounter = 0;
    QDateTime lastSavedAt;
    QDateTime lastAutosavedAt;
    QString lastAutosaveError;
    double lastAutosaveSerializeMs = 0.0;
    double lastAutosaveWriteMs = 0.0;
    QLabel* saveStatusLabel = nullptr;
    QString recoveredSuggestedPath;
    QString lastParameterUndoKey;
    QElapsedTimer lastParameterUndoClock;
    int autosaveIntervalMs() const;
    void runAutosave(const QString& reason);
    void onAutosaveFinished(bool ok, const QString& error, quint64 counter, double writeMs);
    void checkForRecovery();
    bool recoverSnapshot(const RecoveryManager::Snapshot& snapshot);
    void updateSaveStatusLabel();
    void endRecoverySession();
    // Opens a project file (no file dialog). Returns false and keeps the
    // current project when the file cannot be read.
    bool openProjectFile(const QString& path);

    void refreshTrackList();
    void updateEffectsState();
    void refreshActiveEffectsList();
    void refreshInspectorForSelectedEffect();
    void syncEffectStackToRenderer();
    void applyEffectsToRenderer(double time, const TimelineTrack* activeTrack, const ProjectClip* activeClip);
    void createDatamoshProxyAsync(const ProjectClip& clip);
    TimelineTrack* currentTrack();
    const TimelineTrack* currentTrack() const;
    ProjectClip* currentClip();
    const ProjectClip* currentClip() const;
    std::vector<AppliedEffect>* activeEffects();
    const std::vector<AppliedEffect>* activeEffects() const;
    const ProjectClip* clipAtTime(const TimelineTrack& track, double time) const;
    ProjectClip* clipAtTime(TimelineTrack& track, double time) const;
    QString effectDisplayNameForId(const QString& effectId) const;
    QString effectIdForDisplayName(const QString& displayName) const;
    bool trackHasEffect(const TimelineTrack& track, const QString& effectId) const;
    AppliedEffect createEffectTemplate(const QString& effectId) const;
    void selectTrackIndex(int index);
    void selectClip(int trackIndex, int clipIndex);
    void sortTrackClips(TimelineTrack& track);
    void moveSelectedTrack(int direction);
    void deleteSelectedTrack();
    void cutClipAtPlayhead();
    void deleteSelectedClip();
    void playPause();
    bool addTransitionAtCut(int trackIndex, double dropTime, const QString& pluginId);
};

#endif 
