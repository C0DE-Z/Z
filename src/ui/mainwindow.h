#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <functional>
#include <list>
#include <optional>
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
#include "core/autoduck.h"
#include "core/silence.h"
#include "core/workerthread.h"
#include "media/datamoshtransition.h"
#include "engine/glwidget.h"
#include "engine/videoengine.h"
#include "engine/previewpacing.h"
#include "ui/components/timeline.h"
#include "ui/components/inspector.h"
#include "ui/components/effectsbrowser.h"
#include "ui/components/mediapool.h"
#include "ui/components/trackcontrol.h"
#include "ui/components/programmonitor.h"
#include "ui/components/motionpanel.h"
#include "ui/components/transformoverlay.h"
#include "engine/stabilizer.h"
#include "engine/detector.h"
#include "engine/detectionworker.h"
#include <QSlider>
#include <QCheckBox>
#include <QLineEdit>
#include <QComboBox>
#include <QElapsedTimer>
#include <QProgressBar>
#include "core/scanpages.h"
#include <QNetworkAccessManager>
#include <QPointer>
#include <atomic>
#include <set>
#include <map>
#include <memory>
#include <cstdint>

class QNetworkReply;
class QProgressDialog;
class QSaveFile;
class QCryptographicHash;
class GeneratorPanel;
class AudioMixerPanel;
class SourceMonitor;
class ScopesPanel;
class StackPreview;
class SpatialEditor;
class SpatialView;
class SpatialPanel;
namespace Spatial {
struct Scene;
struct DepthMap;
class DepthStore;
}

class MainWindow : public QMainWindow {
    Q_OBJECT
    // in-process editor tests and benchmarks (tests/editor) drive the real
    // window through its private slots and members
    friend class EditorHarness;
public:
    MainWindow(QWidget *parent = nullptr);
    ~MainWindow();
    void checkForUpdates(bool interactive);
    // the source length trims and slips are held to: TimelineEdit::kStillMedia for a still
    static double trimLength(const ProjectClip& clip);

private slots:
    void importVideo();
    void newProject();
    void openProject();
    void saveProject();
    void saveProjectAs();
    void exportVideo();
    void showExportResult(const QString& path, const QString& details);
    void togglePlayback();
    void onPlaybackTimer();
    void syncAudioTimeline();

    void onTimelineScrubbed(double time);
    void onEffectSelected(const QString& targetId);
    void onActiveEffectSelected(QListWidgetItem* item);
    void removeSelectedEffect();
    void onParameterChanged(const QString& effectId, const QString& paramName, double value);
    void onPlaybackQualityChanged(int index);
    void onToggleFpsOverlay(bool checked);
    void openPreferences(const QString& initialTab = QString());
    void importMediaFiles(const QStringList& paths, int targetTrack = -1, double targetTime = -1.0);
    void runDetectionOnCurrentFrame();
    void onDetectionSettingsChanged();
    void clearDetections();
    void chooseYoloModel();
    void showModelPicker();
    void downloadYoloModel(int index);
    void detectEntireActiveClip();
    void cancelDetectionScan();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    QList<QDockWidget*> panelDocks;
    QByteArray defaultWorkspaceState;
    QMenu* workspaceMenu = nullptr;
    QMenu* themeMenu = nullptr;
    QDockWidget* panelByName(const QString& objectName) const;
    void createWindowMenu();
    QWidget* createStartSurface();
    void showCommandSearch();
    void showQuickStart();
    void revealPanel(const QString& objectName);
    void updateDockTabs();
    void updateEditingContext();
    void updateHistoryActions();
    void updateToolHint();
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
    AudioBusConfig lastAudioBuses;
    quint64 audioSnapshotRevision = 0;
    qint64 lastPlaybackSlot = -1;
    bool retryPlaybackSlot = false;
    PreviewPacing previewPacing;
    void samplePreviewPacing(int advance, double fps, double renderMs);
    WorkerThread importThread;
    struct ProxyJob {
        std::string mediaId;
        QString source;
        QString cacheKey;
        std::atomic_bool cancelled{false};
        QPointer<QProgressDialog> progress;
    };
    std::shared_ptr<ProxyJob> proxyJob;
    std::set<std::string> pausedProxies;
    void cancelDatamoshProxy();
    void finishDatamoshProxy(const std::shared_ptr<ProxyJob>& job, const QString& path, VideoEngine::PreparedVideo video);
    struct PreviewFrameStats {
        int exact = 0;
        quint64 preRendered = 0;
        int nearest = 0; // late: an earlier frame held while the exact one decodes
        int synchronous = 0;
        int missing = 0;
        double synchronousMsTotal = 0.0;
        double synchronousMsMax = 0.0;
        int deferred = 0;
        quint64 held = 0;
        quint64 skippedClock = 0;
        quint64 coalesced = 0;
        double lastBatchMs = 0.0;
    };
    PreviewFrameStats previewFrameStats;
    std::atomic<bool> previewPending{false};
    double pendingPreviewTime = 0.0;
    QElapsedTimer previewWait;
    std::string failedPreviewSource;
    QString previewNotice;
    struct SpatialPicture {
        QJsonObject settings;
        double time = 0.0, footageTime = 0.0;
        QSize size;
        bool draft = false;
        int meshes = 0; // models that were there
        bool whole = false; // waited for all of them
        QRectF rect;
        std::shared_ptr<const DecodedVideoFrame> footage;
        std::shared_ptr<const Spatial::DepthMap> depth;
        std::shared_ptr<const DecodedVideoFrame> picture;
    };
    int spatialMeshes = 0; // goes up when a model has loaded
    bool waitForModels = false; // for a still, the preview shows up without them first
    std::list<SpatialPicture> spatialPictures; // the last few, newest first
    std::list<std::pair<QJsonObject, std::shared_ptr<const Spatial::Scene>>> spatialScenes;
    void clearProgramPicture();
    void clearPreviewNotice();
    void showPreviewFailure(const std::string& source, double time);
    void setPreviewPending(bool pending, double time = 0.0);
    void updateMonitorSourceSize(const std::string& clipKey);
    void presentTimeline(double time);
    void renderStackedClips(bool selectionOnly);
    void clearStackPreviews();
    bool tryStackPreview(double time, const ProjectClip& top);
    std::shared_ptr<StackPreview> stackPreview;
    QAction* clearStackAct = nullptr;
    bool stackRendering = false;
    quint64 stackRevision = 0;
    void scheduleEditPreview();
    bool editPreviewQueued = false;
    bool resumeAfterDrag = false;
    VideoEngine::FrameKey upcomingShadow(double time, const TimelineTrack& base, const ProjectClip& clip) const;
    bool stagePreview(double time, const TimelineTrack* track, const ProjectClip* clip,
                      const ProjectTransition* transition, const ProjectClip* left, const ProjectClip* right);
    VideoEngine::PreviewFrames previewFrames;
    std::shared_ptr<const DecodedVideoFrame> stagedFrame(const std::string& key, double time) const;
    QString exportLayerError;
    // compositing (motion/opacity, several video tracks)
    struct LayerEffectSetup {
        std::vector<AppliedEffect> shaderEffects;
        size_t layerEffectStart = SIZE_MAX;
        std::vector<AppliedEffect> decoderEffects;
        size_t decoderLayerEffectStart = 0;
        double clipTime = 0.0;
        double contentTime = 0.0;
    };
    LayerEffectSetup computeLayerEffects(double time, const TimelineTrack& track, const ProjectClip& clip,
                                         bool transition = false);
    GLWidget::LayerComposite layerCompositeFor(const TimelineTrack& track, const ProjectClip& clip, double time) const;
    bool layerCoversFrame(const TimelineTrack& track, const ProjectClip& clip, const GLWidget::LayerComposite& composite) const;
    bool buildUnderlay(const TimelineTrack& track, double time, GLWidget::UnderlayLayer& layer, bool& covers);
    std::shared_ptr<const DecodedVideoFrame> underlayFrame(const std::string& clipKey, double sourceTime);
    // true while building the layers under a generated front layer, until
    // the first footage layer takes the (idle) background decoder
    bool underlayPrefetchFree = false;
    static double pictureSourceTime(const ProjectClip& clip, double time, bool handles = false);
    std::shared_ptr<const DecodedVideoFrame> layerFrame(const ProjectClip& clip, double time);
    bool clipFrameAt(const ProjectClip& clip, double timelineTime, double sourceTime, DecodedVideoFrame& out);
    void updateCompositeLayers(double time, const TimelineTrack* topTrack, const ProjectClip* topClip, bool topIsTransition);
    QSize sequenceFrameSize() const;
    double sequenceFrameRate() const;
    void refreshAutoSequenceSize();
    void openSequenceSettings();
    // file > new: text, color matte, bars, counting leader, adjustment layer
    // `range` is a start and a length on the timeline, five seconds at the playhead without one
    QString addGeneratorClip(const std::string& generator, QJsonObject settings, std::optional<std::pair<double, double>> range = {});
    // 3d scenes. the footage is the first video clip on the tracks below
    struct SpatialFootage {
        const ProjectClip* clip = nullptr;
        double time = 0.0; // in the media
        QRectF rect{0, 0, 1, 1};
    };
    SpatialFootage spatialFootageAt(const ProjectClip& scene, double time) const;
    std::shared_ptr<const Spatial::Scene> spatialScene(const ProjectClip& clip);
    std::shared_ptr<const Spatial::DepthMap> spatialDepth(const Spatial::Scene& scene, const SpatialFootage& footage);
    struct SpatialCut {
        std::shared_ptr<const Spatial::DepthMap> from;
        double time = 0;
        QJsonArray choice;
        std::shared_ptr<const Spatial::DepthMap> made;
    };
    std::list<SpatialCut> spatialCuts; // newest first
    std::shared_ptr<Spatial::DepthStore> spatialMaps;
    QString spatialMapsKey;
    std::shared_ptr<const DecodedVideoFrame> spatialLayer(const ProjectClip& clip, double time);
    QString addSpatialScene(Spatial::Scene scene);
    void addSpatialPreset(const QString& id);
    void createSpatialPanels(QDockWidget* left, QDockWidget* right);
    const ProjectClip* findClipById(const QString& id) const;
    void refreshSpatialEditor();
    void onSpatialEdited(const QJsonObject& settings, const QString& what, int gesture);
    SpatialEditor* spatialEditor = nullptr;
    SpatialView* spatialView = nullptr;
    SpatialPanel* spatialPanel = nullptr;
    int lastSpatialGesture = -1;
    QString lastSpatialWhat;
    quint64 spatialEditCounter = 0;
    void addColorMatte();
    void applyDefaultTransition();
    void applyDefaultAudioTransition();
    bool applyAudioTransitionNearPlayhead(const std::string& transitionId);
    void refreshGeneratorPanel();
    // saved layouts (window > workspaces)
    QStringList panelNames() const;
    void placePanelsMissingFrom(const QStringList& known);
    bool restoreLayout(const QByteArray& state, const QVariant& docks);
    void onGeneratorSettingsChanged(const QJsonObject& settings, const QString& what);
    // the picture size a clip's frames have: the media's, or the sequence
    // frame for generated clips (drawn at that size)
    QSize clipSourceSize(const ProjectClip& clip, bool* mayHaveAlpha = nullptr) const;
    GeneratorPanel* generatorPanel = nullptr;
    QElapsedTimer generatorEditClock;
    QString lastGeneratorEditWhat;
    std::string lastGeneratorEditClip;
    // history position after a gesture's undo step: any other step, undo or
    // redo in between starts a new gesture
    quint64 generatorEditCounter = 0;
    quint64 transformEditCounter = 0;
    // project media, the source monitor and source edits (mainwindow_media.cpp)
    SourceMonitor* sourceMonitor = nullptr;
    QDockWidget* sourceMonitorDock = nullptr;
    QAction* insertAct = nullptr;
    QAction* overwriteAct = nullptr;
    QAction* matchFrameAct = nullptr;
    QAction* rateStretchToolAct = nullptr;
    QAction* trackSelectForwardToolAct = nullptr;
    QAction* trackSelectBackwardToolAct = nullptr;
    QAction* handToolAct = nullptr;
    QAction* zoomToolAct = nullptr;
    QAction* pasteInsertAct = nullptr;
    QAction* extendEditAct = nullptr;
    QAction* moveUpAct = nullptr;
    QAction* moveDownAct = nullptr;
    // extend edit (E): the selected clips' edge nearest the playhead moves to it
    void extendSelectedEdit();
    // Alt+Up / Alt+Down: the selection one track up or down (same track type)
    void moveSelectionToTrack(int steps);
    void commitSelectionMove(double delta, int steps, bool copy);
    void createSourceMonitorPanel(QDockWidget* tabWith);
    bool refreshMediaMetadata();
    void refreshProjectPanel();
    void removeUnusedMedia();
    bool ensureMediaLoaded(const std::string& id);
    void openInSourceMonitor(const QString& mediaId);
    // match frame (F): the clip under the playhead in the source
    // monitor at the same frame, with its in and out
    void matchFrame();
    // clip > video options: scale 100% (fitted) or the scale that fills the
    // frame (cropping), for the selected video clips
    void scaleSelectionToFrame(bool fill);
    // clip > scene edit detection: cut the clip (and/or add markers) at the
    // hard cuts found in its footage
    void sceneEditDetection();
    bool runSceneDetection(const std::string& clipId, bool applyCuts, bool addMarkers, double threshold, QString* message);
    // file > import / export captions (SubRip): text clips on a captions track
    QJsonObject captionStyle(const QString& text) const;
    bool importCaptionsFile(const QString& path, QString* message);
    bool exportCaptionsFile(const QString& path, int trackIndex, QString* message);
    void importCaptions();
    void exportCaptions();
    // file > export edl (cmx 3600): the selected (or first) video track and
    // the first four audio tracks
    bool exportEdlFile(const QString& path, QString* message);
    void exportEdl();
    // file > import premiere pro project: one sequence becomes a new unsaved
    // project. no path asks for the file
    bool importPremiereProject(QString path = {});
    // file > export markers (csv): name, comment, in, out, duration, colour
    bool exportMarkersFile(const QString& path, QString* message);
    void exportMarkers();
    bool runAutoDuck(const std::vector<std::string>& musicClipIds, const std::vector<int>& dialogueTracks,
                     const AutoDuck::Options& options, QString* message);
    void autoDuckDialog();
    std::vector<ProjectClip*> audioTargets();
    void refreshClipAudio();
    void audioChannelsDialog();
    bool removeSilence(const std::set<std::string>& clipIds, const Silence::Options& options, QString* message);
    void removeSilenceDialog();
    // apply lut: the effect's .cube file
    bool setEffectLut(const std::string& instanceId, const QString& path, QString* message);
    void chooseLutFile(const std::string& instanceId);
    // clip > warp stabilizer: smooth camera shake as motion keyframes
    void stabilizeClip();
    bool runStabilizer(const std::string& clipId, const Stabilizer::Options& options, QString* message);
    void sourceEdit(bool insert);
    void replaceFromSource();
    // a negative out point means the end of the source
    bool placeMedia(const std::string& mediaId, double in, double out, int targetTrack, double time, bool insert,
                    bool movePlayhead);
    // lumetri scopes: the program monitor's picture measured
    ScopesPanel* scopesPanel = nullptr;
    QDockWidget* scopesDock = nullptr;
    QTimer* scopesTimer = nullptr;
    quint64 scopesFrame = 0;
    void createScopesPanel(QDockWidget* tabWith);
    void refreshScopes(bool force);
    // audio track mixer: pan, mute/solo, faders and meters per audio track
    AudioMixerPanel* audioMixerPanel = nullptr;
    QDockWidget* audioMixerDock = nullptr;
    void createAudioMixerPanel(QDockWidget* tabWith);
    // the loudness of the sequence mix (in to out when marked), measured
    // with a progress dialog and shown in the mixer
    bool measureSequenceLoudness(QString* message);
    // track -1 is the master. group live edits in a single undo step
    void editAudioEffects(int trackIndex);
    // direct manipulation of motion in the program monitor
    TransformOverlay* transformOverlay = nullptr;
    QDockWidget* effectControlsDock = nullptr;
    void updateTransformOverlay();
    TransformOverlay::State overlayStateOf(const ProjectClip& clip) const;
    // double-click in the program monitor: select the front clip there and show its box
    void selectClipInProgramMonitor(const QPointF& position);
    void onDirectEditStarted(const QString& what);
    void onDirectEdited(const TransformOverlay::State& state);
    // effect controls: motion and opacity of the selected video clip
    MotionPanel* motionPanel = nullptr;
    class SelectionControls;
    SelectionControls* selectionControls = nullptr;
    bool multipleClips = false;
    QWidget* createSelectionControls(QWidget* parent);
    void refreshSelectionControls();
    void showSelectionProperties();
    QElapsedTimer transformEditClock;
    int lastTransformEditProperty = -1;
    std::string lastTransformEditClip;
    void createEffectControlsPanel(QDockWidget* tabWith);
    ProjectClip* motionTargetClip(const TimelineTrack** trackOut = nullptr);
    void refreshMotionPanel();
    bool beginTransformEdit(const QString& stepName, int property);
    void finishTransformEdit();
    void onMotionPropertyChanged(int property, double value);
    void onMotionAnimationToggled(int property, bool on);
    void onMotionKeyframeToggled(int property);
    void onMotionKeyframeNavigate(int property, int direction);
    void onMotionUniformScale(bool uniform);
    void onMotionBlendMode(int mode);
    void onMotionReset(bool motion);
    // effect controls keyframe lanes (keys: property and content time)
    void onMotionKeysInterpolation(const QVector<QPair<int, double>>& keys, int command);
    void onMotionKeysMoved(const QVector<QPair<int, double>>& keys, double delta);
    void onMotionKeysDeleted(const QVector<QPair<int, double>>& keys);
    QSize autoSequenceSize;
    double autoSequenceFps = 0.0;
    void onPreviewFrameReady();
    QString currentProjectPath;
    std::set<std::string> offlineMedia;
    QByteArray savedProjectSnapshot;
    bool projectModified = false;
    bool projectStateCheckScheduled = false;
    QTimer projectCheckTimer;
    quint64 projectCheckRevision = 0;
    bool projectCheckInFlight = false;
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
    ProgramMonitor* programMonitor = nullptr;
    QWidget* startSurface = nullptr;
    QLabel* toolHint = nullptr;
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
    bool restoringAutomaticMask = false;
    std::vector<std::string> detectionMaskTargetEffectIds;
    QListWidget* customMaskList = nullptr;
    QWidget* maskSelectionTools = nullptr;
    QLabel* maskGuidance = nullptr;
    QPushButton* customMaskDrawButton = nullptr;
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
    // effects and masks panels edit the selected clip, or its whole layer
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
    QCheckBox* autoMaskOnBake = nullptr;
    QTabWidget* detectionPages = nullptr;
    QJsonObject automaticMaskSettings() const;
    void saveAutomaticMask();
    void restoreAutomaticMask(const ProjectClip& clip);
    QJsonObject guideSettings() const;
    void showGuides(const QJsonObject& settings);
    void saveGuides();
    const ProjectClip* scannedBelow(const TimelineTrack* top, const ProjectClip& front, double time) const;
    QJsonObject looseGuides; // for everything without a saved scan
    QComboBox* detectionShapeCombo = nullptr;
    QComboBox* detectionOverlayStyleCombo = nullptr;
    QComboBox* detectionColorModeCombo = nullptr;
    // installed yolo models (discovered, remembered, loaded)
    struct YoloModelEntry {
        enum class State { Available, Missing, Unsupported, Loading, Loaded, Failed };
        QString path;
        QString name;
        State state = State::Available;
        QString detail;
        QString task;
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
    // enables only the inference sizes the loaded model can run (0 = no model)
    void updateYoloInputSizeOptions(int modelInputSize, bool fixedInput);
    YoloModelEntry* yoloModelEntry(const QString& path);
    QLineEdit* detectionClassFilterEdit = nullptr;
    QListWidget* detectionClassList = nullptr;
    QPushButton* detectionClassAll = nullptr;
    QPushButton* detectionClassNone = nullptr;
    QPushButton* detectEntireClipButton = nullptr;
    QPushButton* cancelDetectionScanButton = nullptr;
    QPushButton* pauseScanButton = nullptr;
    static constexpr const char* pointTrackingHint =
        "Place the mask center over a distinctive detail. Pause or cancel in Detect → Scan.";
    QLabel* featureStatus = nullptr;
    void followMaskPoint(bool backwards);
    QString commitPointTrack(const DetectionWorkerResult& result);
    QLabel* detectionStatusLabel = nullptr;
    QString modelDownloadFolder;
    QNetworkAccessManager* modelDownloadManager = nullptr;
    QNetworkAccessManager* updateCheckManager = nullptr;
    QPointer<QNetworkReply> updateReply;
    bool liveDetectEnabled = false;
    bool preparingExportFrame = false;
    // longest an export frame waits on the decode-ahead worker before decoding it itself
    static constexpr int kExportFrameWaitMs = 500;
    // how long a decoder may sit unused before it is put to sleep
    static constexpr int kDecoderIdleMs = 20000;
    QSize exportCanvas;
    uint64_t liveInFlight = 0;
    QElapsedTimer liveDetectionTimer;
    QTimer* detectionSettingsTimer = nullptr;
    std::unique_ptr<DetectionWorker> detectionWorker;
    DetectionWorkerSettings detectionWorkerSettings;
    bool yoloModelReady = false;
    uint64_t modelLoadGeneration = 0;
    uint64_t detectionGeneration = 0;
    uint64_t maskGeneration = 0;
    // generation of the tracked mask currently handed to the renderer; equal to
    // maskGeneration once the latest settings/detections are on screen
    uint64_t appliedMaskGeneration = 0;
    uint64_t detectionScanGeneration = 0;
    bool detectionScanInProgress = false;
    QElapsedTimer scanClock;
    QLabel* scanStatus = nullptr;
    QProgressBar* scanProgress = nullptr;
    QJsonObject pendingScan;
    QJsonArray pendingSamples; // bounded point solve state; detector uses immutable pages
    ScanPages::Builder pendingPages;
    QComboBox* scanSampling = nullptr;
    QComboBox* subjectView = nullptr;
    QPushButton* peopleOnlyButton = nullptr;
    QCheckBox* peopleDetailCheck = nullptr;
    QPushButton* modelPickerButton = nullptr;
    QWidget* scanOptions = nullptr;
    QWidget* scanActivity = nullptr;
    QWidget* borderWidthRow = nullptr;
    void setScanBusy(bool busy);
    QListWidget* subjectBrowser = nullptr;
    void browseSubjects();
    void startDetectionScan(bool marked);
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
    QJsonValue activeClassFilter{QJsonValue::Undefined};
    QPushButton* clearClassFilter = nullptr;
    void restoreClassFilter(const QJsonValue& selection);
    std::map<std::string, std::set<int>> rejectedDetectionTracks;

    struct CachedDetectionSample {
        double sourceTime = 0.0;
        int width = 0;
        int height = 0;
        std::vector<DetectionBox> detections;
    };
    static QJsonArray encodeSample(const DetectionWorkerResult& result);
    static CachedDetectionSample decodeSample(const QJsonValue& value);
    CachedDetectionSample sampleScan(const ProjectClip& clip, double sourceTime) const;

    QPointer<QNetworkReply> modelDownloadReply;
    QPointer<QProgressDialog> modelDownloadProgress;
    std::unique_ptr<QSaveFile> modelDownloadFile;
    std::unique_ptr<QCryptographicHash> modelDownloadHash;
    qint64 modelDownloadBytes = 0;
    qint64 modelDownloadLimit = 0;
    QString modelDownloadError;
    bool modelDownloadInProgress = false;

    // playhead position; click it and type a time to jump (Timecode::parse)
    QLineEdit* timecodeLabel = nullptr;
    void setupTimecodeField();
    void jumpToTypedTimecode();
    QPushButton* playPauseBtn = nullptr;
    QPushButton* loopBtn = nullptr;
    QLabel* projectInfoStatusLabel = nullptr;
    QLabel* renderStatsStatusLabel = nullptr;
    QTimer* renderStatsTimer = nullptr;
    int timecodeFormat = 0;
    QComboBox* playbackQualityControl = nullptr;
    QComboBox* monitorZoomCombo = nullptr;
    QAction* newTextAct = nullptr;
    QAction* defaultTransitionAct = nullptr;
    QAction* defaultAudioTransitionAct = nullptr;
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
    QAction* commandSearchAct = nullptr;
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
    QAction* speedAct = nullptr;
    QAction* clipAudioAct = nullptr;
    // named, coloured sequence markers
    QAction* addMarkerAct = nullptr;
    QAction* nextMarkerAct = nullptr;
    QAction* prevMarkerAct = nullptr;
    QAction* clearMarkersAct = nullptr;
    // editing: tools, ripple and range edits, navigation
    QAction* selectionToolAct = nullptr;
    QAction* razorToolAct = nullptr;
    QAction* rippleToolAct = nullptr;
    QAction* rollingToolAct = nullptr;
    QAction* slipToolAct = nullptr;
    QAction* slideToolAct = nullptr;
    QAction* groupAct = nullptr;
    QAction* ungroupAct = nullptr;
    QAction* frameHoldAct = nullptr;
    QAction* insertFrameHoldAct = nullptr;
    QAction* audioGainAct = nullptr;
    QAction* snapAct = nullptr;
    QAction* linkedSelectionAct = nullptr;
    QAction* rippleDeleteAct = nullptr;
    QAction* enableClipAct = nullptr;
    QAction* addEditAllAct = nullptr;
    QAction* rippleTrimPrevAct = nullptr;
    QAction* rippleTrimNextAct = nullptr;
    QAction* liftAct = nullptr;
    QAction* extractAct = nullptr;
    QAction* pasteAttributesAct = nullptr;
    QAction* removeAttributesAct = nullptr;
    QAction* stepFwd5Act = nullptr;
    QAction* stepBack5Act = nullptr;
    QAction* nextEditAct = nullptr;
    QAction* prevEditAct = nullptr;
    QAction* markClipAct = nullptr;
    QAction* markSelectionAct = nullptr;
    QAction* goToInAct = nullptr;
    QAction* goToOutAct = nullptr;
    QAction* exportFrameAct = nullptr;
    // J / K / L shuttle: play backward / stop / forward, faster on
    // each press. rates other than normal forward play without sound
    QAction* shuttleLeftAct = nullptr;
    QAction* shuttleStopAct = nullptr;
    QAction* shuttleRightAct = nullptr;
    double shuttleRate = 1.0;
    void shuttle(int direction);
    void setPlaybackRate(double rate);
    QListWidget* historyList = nullptr;
    bool historyNamingOpen = false;
    void createHistoryPanel(QDockWidget* tabWith);
    void refreshHistoryPanel();
    void createMarkersPanel(QDockWidget* tabWith);
    void refreshMarkersPanel();
    void scheduleMarkersRefresh();
    void deleteMarkers(const QStringList& markerIds);
    void setInOutToMarker(const QString& markerId);
    QStringList selectedPanelMarkers() const;
    QTreeWidget* markersList = nullptr;
    QLineEdit* markersSearch = nullptr;
    QComboBox* markersColorFilter = nullptr;
    bool markersRefreshScheduled = false;
    QString markersShownSignature;
    void watchHistoryNames();
    // undo (negative) or redo (positive) that many steps and refresh
    void stepHistory(int steps);
    // view > video thumbnails
    void setThumbnailMode(int mode);

    // tooltips that show an action's active shortcut, refreshed whenever
    // the bindings change (ShortcutManager is the only source of keys)
    struct ShortcutTooltip {
        QPointer<QWidget> widget;
        QString text;
        QString shortcutId;
    };
    std::vector<ShortcutTooltip> shortcutTooltips;
    void bindShortcutTooltip(QWidget* widget, const QString& text, const QString& shortcutId);
    void refreshShortcutHints();

    // transitions: shader parameters, codec (datamosh) transition cache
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

    // timeline selection editing (see core/timelineedit.h)
    TimelineEdit::Clipboard clipClipboard;
    void pasteClipboard(bool insert);
    void commitPaste(const TimelineEdit::Clipboard& source, bool insert, double atTime);
    void startMediaBatch(const QStringList& paths, int targetTrack, double position,
                         std::shared_ptr<TimelineEdit::Clipboard> paste, bool insert);
    std::vector<TimelineTrack> dragBaseTracks;
    std::set<std::string> dragSelection;
    bool selectionDragActive = false;
    bool selectionDragUndoPending = false;
    bool trimLeftEdge = false;
    int trimDragMode = Timeline::TrimNormal;
    void selectAtPlayhead();
    std::set<std::string> currentSelection() const;
    void applySelection(const std::set<std::string>& ids, const std::string& primary);
    void syncSelectionAfterModelChange();
    struct EditView {
        struct Layer {
            int trackId;
            std::string clipId;
            double start;
            bool operator==(const Layer&) const = default;
        };
        QSize frame;
        double fps = 0;
        std::vector<Layer> layers;
        bool transition = false;
        bool operator==(const EditView&) const = default;
    };
    EditView visibleEditView() const;
    enum class ClipEdit { Move, TrackLayout, Remove };
    void afterTimelineEdit(const EditView* before = nullptr, ClipEdit edit = ClipEdit::Move);
    void runEditCommand(const QString& command);
    void nudgeSelection(int frames);
    void positionSelection();
    void moveSelectionInTime(double delta, const QString& label);
    // one frame at the playhead: the front-most clip's frame rate (30 fps
    // when there is none)
    double frameDuration() const;
    void stepFrames(int frames);
    void installNavigationKeyGuard();
    void setMarks(double in, double out);
    // editing commands (see TimelineEdit for the rules)
    void rippleDeleteSelection();
    void rippleDeleteGap(int trackIndex, double gapStart, double gapEnd);
    void goToGap(int direction);
    void liftOrExtract(bool extract);
    void rippleTrimToPlayhead(bool trimStart);
    void addEditToAllTracks();
    void razorCut(int trackIndex, double time, bool allTracks, bool alone);
    void toggleSelectionEnabled();
    void pasteAttributesToSelection();
    void removeAttributesFromSelection();
    void goToEditPoint(int direction);
    void markClip();
    void markSelection();
    void exportFrame();
    // renders the frame at the playhead at its full size (as the video
    // export: effects applied, flattened onto black) and writes an image
    bool exportFrameTo(const QString& path, QString* error = nullptr);
    void setTimelineTool(Timeline::Tool tool);
    void toggleSelectedTrackSyncLock();
    void groupSelection(bool group);
    // add frame hold / insert frame hold segment at the playhead
    void frameHold(bool insertSegment);
    // the video clip a playhead command acts on: the selected one under the
    // playhead, else the front-most one there
    const ProjectClip* videoClipAtPlayhead() const;
    // audio gain dialog (G): set, adjust or normalize clip gain
    void audioGainDialog();
    // shows the result of a ripple/range edit (or why nothing changed)
    bool finishRippleEdit(const TimelineEdit::RippleResult& result, const QString& done);
    // attribute choice dialog for paste / remove attributes
    bool chooseAttributes(const QString& title, const ProjectClip* source, TimelineEdit::ClipAttributes& what);
    QString lastExportFrameDir;
    void setSelectionVolume();
    void setSelectionSpeed();
    void setSelectedTrackVolume();
    // speed curve gestures from the timeline: one undo step, applied to the
    // state when the gesture began (ripple + linked partners)
    void beginSpeedEdit(const QString& clipId);
    void applySpeedEdit(const QString& clipId, const ClipSpeed& speed);
    void finishSpeedEdit();
    std::vector<TimelineTrack> speedEditSnapshot;
    bool speedEditApplied = false;

    void createActions();
    void createMenus();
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
    // where masks are being edited: the selected clip (clip-local time) or
    // the current layer/track (timeline time)
    struct MaskOwner {
        std::vector<ClipMask>* masks = nullptr;
        std::vector<AppliedEffect>* effects = nullptr;
        double localTime = 0.0;
        double timelineOffset = 0.0; // layer masks: timeline time = local time + offset
        const ProjectClip* clip = nullptr; // clip masks: local time is the clip's content time
        std::string idBase;
        bool layer = false;
        explicit operator bool() const { return masks != nullptr; }
    };
    MaskOwner currentMaskOwner();
    ClipMask* selectedCustomMask(MaskOwner* ownerOut);
    bool canEditMasks() const;
    ClipMask* editableMask(MaskOwner* ownerOut);
    bool detectionTrackLocked(const QString& clipId) const;
    double clipLocalPlayhead(const ProjectClip& clip) const;
    std::string uniqueMaskId(const MaskOwner& owner) const;
    // a new mask limits every effect of its owner (or, when duplicated from
    // `copiedFromId`, the same effects as the original)
    void addMaskToOwner(MaskOwner& owner, ClipMask mask, const QString& message, const std::string& copiedFromId = {});
    void refreshMaskEffectTargetLabels(const MaskOwner& owner, const ClipMask& mask);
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
    // mask colours: menu at a point, applied to the selected mask
    void showMaskColorMenu(const QPoint& globalPos);
    void setSelectedMaskColor(const std::string& hex);
    void showMaskListMenu(const QPoint& pos);
    std::string nextMaskColor(const MaskOwner& owner) const;
    void moveSelectedCustomMask(int direction);
    void removeMaskKeyframesAtPlayhead();
    void jumpToMaskKeyframe(int direction);
    void updateEffectMaskBadges();
    void toggleSelectedTrackHidden();
    void toggleSelectedTrackLocked();
    void toggleSelectedTrackMuted();
    void toggleSelectedTrackSolo();
    void renameSelectedTrack();
    void setSelectedTrackColor(const std::string& hex);
    // markers
    void addMarkerAt(double time);
    void editMarker(const QString& markerId);
    void jumpToMarker(int direction);
    void clearMarkers();
    // effects can be renamed; active effects shows the name
    QString effectLabel(const AppliedEffect& effect) const;
    void renameEffect(const QString& instanceId);
    void showActiveEffectMenu(const QPoint& pos);
    void enableEffectReordering();
    enum class StackCommand { Enable, Bypass, Duplicate, Reset, ResetName };
    void changeStackEffect(const QString& instanceId, StackCommand command);
    void refreshStackEdit(const QString& instanceId);
    void chooseStackPreset(bool save);
    QString stackPresetFile(const QString& path, bool save);
    void duplicateSelectedTrack();
    bool rejectIfTrackLocked(int trackIndex);
    bool confirmLargeRemoval(size_t count, bool track = false);
    void trackSelectedCustomMaskFromDetection();
    void removeSelectedCustomMask();
    void updateSelectedCustomMask();
    void keyframeSelectedMaskTransform();
    QString prepareExportFrame(double time, const std::function<bool()>& cancelled, QSize canvas = {});
    float trackedMaskScale();
    void updateTrackedMaskControls();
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
    QString runExportDetection(const std::function<bool()>& cancelled);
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
    void setProjectModified(bool modified);
    void checkSavedStateInBackground();
    void updateWindowTitle();
    bool writeProject(const QString& path);
    bool maybeSaveProject();

    // autosave and crash recovery (core/recovery.h)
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
    double lastAutosaveCaptureMs = 0.0;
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
    // opens a project file (no file dialog). returns false and keeps the
    // current project when the file cannot be read
    bool openProjectFile(const QString& path);
    bool canSwitchProject();
    // `fill` builds the project in memory instead of loading `path` (imports)
    bool switchProject(const QString& path, const std::function<void(Project&)>& fill = {});

    void refreshTrackList();
    void updateEffectsState();
    void refreshActiveEffectsList();
    // active effects rows: where each effect applies (whole clip or layer, a
    // mask, the tracked subjects) and moving it between clip and layer
    QString effectRegionKey(const AppliedEffect& effect, const MaskOwner& owner) const;
    QString effectRegionSummary(const AppliedEffect& effect, const MaskOwner& owner) const;
    void populateEffectRegionCombo(QComboBox* combo, const AppliedEffect& effect, const MaskOwner& owner);
    void setEffectRegion(const QString& instanceId, const QString& key);
    void moveEffectToLayer(const QString& instanceId);
    void moveEffectToClip(const QString& instanceId);
    void selectActiveEffectRow(const QString& instanceId);
    // tracked-subject (detect) mask references; see EffectMasks::kTrackedSubjects
    bool trackedMaskOn(const ProjectClip& clip) const;
    bool trackedMaskInverted(const ProjectClip& clip) const;
    bool canUseTrackedSubjects(const AppliedEffect& effect, const MaskOwner& owner) const;
    void ensureTrackedSubjectRefs(ProjectClip& clip);
    // a new effect starts with the masks every other effect of its owner uses
    void inheritEffectMasks(AppliedEffect& effect, const std::vector<AppliedEffect>& existing,
        const std::vector<ClipMask>& masks, const ProjectClip* clip);
    void refreshInspectorForSelectedEffect();
    void addLibraryEffect(const QString& id, TimelineTrack& track, ProjectClip* clip, bool dropped);
    AppliedEffect* effectForEdit(const QString& key);
    void removeEffectByKey(const QString& key);
    void showEffectsLibrary();
    void refreshLibraryTarget();
    void applyEffectsToRenderer(double time, const TimelineTrack& track, const ProjectClip& clip,
                                bool transition = false);
    void createDatamoshProxyAsync(const ProjectClip& clip);
    TimelineTrack* currentTrack();
    const TimelineTrack* currentTrack() const;
    ProjectClip* currentClip();
    const ProjectClip* currentClip() const;
    std::vector<AppliedEffect>* activeEffects();
    const std::vector<AppliedEffect>* activeEffects() const;
    const ProjectClip* clipAtTime(const TimelineTrack& track, double time) const;
    ProjectClip* clipAtTime(TimelineTrack& track, double time) const;
    static bool isListedEffect(const AppliedEffect& effect);
    QString effectDisplayNameForId(const QString& effectId) const;
    AppliedEffect createEffectTemplate(const QString& effectId) const;
    void selectTrackIndex(int index);
    void selectClip(int trackIndex, int clipIndex);
    void sortTrackClips(TimelineTrack& track);
    void moveSelectedTrack(int direction);
    void deleteSelectedTrack();
    void cutClipAtPlayhead();
    void selectCutResult(const SplitIds& rightIds, const std::string& preferred);
    void deleteSelectedClip();
    bool addTransitionAtCut(int trackIndex, double time, const QString& pluginId, double maxDistance = -1.0);
    void removeTransition(int trackIndex, int transitionIndex);
};

#endif 
