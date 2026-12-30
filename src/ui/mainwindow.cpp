#include "mainwindow.h"
#include "ui/editorcontrols.h"
#include "ui/thememanager.h"
#include <QAbstractButton>
#include <QAbstractItemView>
#include "ui/launchscreen.h"
#include "core/apppaths.h"
#include "core/logging.h"
#include "core/project.h"
#include "core/effectmasks.h"
#include "core/labels.h"
#include "core/timecode.h"
#include "core/audiotransitions.h"
#include "engine/generators.h"
#include "spatial/scene.h"
#include "ui/components/audiomixerpanel.h"
#include "ui/components/sourcemonitor.h"
#include "ui/labelui.h"
#include "engine/audioengine.h"
#include "engine/builtineffects.h"
#include "engine/pluginmanager.h"
#include <QMenuBar>
#include <QActionGroup>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QTreeWidgetItemIterator>
#include <QComboBox>
#include <QToolBar>
#include <QPushButton>
#include <QShortcut>
#include <QThread>
#include <QDoubleSpinBox>
#include <QDialog>
#include <QPlainTextEdit>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QDockWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QApplication>
#include <QStandardPaths>
#include <QCryptographicHash>
#include <QDateTime>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QDebug>
#include <QProgressDialog>
#include <QMetaObject>
#include <QDir>
#include <QLineEdit>
#include <QMessageBox>
#include <QStatusBar>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDesktopServices>
#include <QSettings>
#include "engine/thumbnailcache.h"
#include "engine/stackpreview.h"
#include "engine/waveformcache.h"
#include <QStandardItemModel>
#include <QUuid>
#include <QUrl>
#include "ui/preferencesdialog.h"
#include <algorithm>
#include <array>
#include <set>
#include <thread>
#include <limits>
#include <map>
#include <cmath>
#include <unordered_map>
#include <optional>
#include <tuple>
#include <atomic>
#include "core/logging.h"
#include "engine/videoengine.h"
#include "engine/maskgenerator.h"
#include "media/mediaexporter.h"
#include "core/appstate.h"
#include "core/shortcutmanager.h"
#include "engine/builtintransitions.h"
#include "ui/vector_icons.h"

namespace {
constexpr auto kLatestReleaseApi = "https://api.github.com/repos/C0DE-Z/Z/releases/latest";
std::optional<std::array<int, 3>> parseSemanticVersion(QString version) {
    version = version.trimmed();
    if (version.startsWith('v', Qt::CaseInsensitive)) version.remove(0, 1);
    const QStringList parts = version.split('.');
    if (parts.size() != 3) return std::nullopt;

    std::array<int, 3> parsed{};
    for (int i = 0; i < 3; ++i) {
        bool valid = false;
        parsed[i] = parts[i].toInt(&valid);
        if (!valid || parsed[i] < 0 || QString::number(parsed[i]) != parts[i]) return std::nullopt;
    }
    return parsed;
}

struct PlaybackRange {
    double start;
    double end;
};

PlaybackRange playbackRange(double markIn, double markOut) {
    if (markIn >= 0.0 && markOut > markIn) return {markIn, markOut};
    return {0.0, Project::instance().getDuration()};
}

bool isDeveloperBuild(const std::array<int, 3>& version) {
    return version[0] == 999;
}

QString quotedMaskName(const ClipMask& mask) {
    return QString("“%1”").arg(QString::fromStdString(mask.name));
}

}

// effects shown in active effects (object masks and transitions are not)
bool MainWindow::isListedEffect(const AppliedEffect& effect) {
    if (effect.pluginId == "object_mask") return false;
    if (const auto* plugin = PluginManager::instance().findPlugin(effect.pluginId)) {
        if (QString::fromStdString(plugin->category).startsWith("Transitions", Qt::CaseInsensitive)) return false;
    }
    return true;
}

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setAttribute(Qt::WA_TranslucentBackground, false);
    setAttribute(Qt::WA_NoSystemBackground, false);
    setMinimumSize(UiMetrics::editorMin, 456);
    timecodeFormat = PreferencesDialog::getTimecodeFormat();
    savedProjectSnapshot = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
    updateWindowTitle();

    StartupProgress::report("Starting audio…", 20);
    AudioEngine::instance().setOutputDevice(PreferencesDialog::getAudioOutputDevice().toStdString());
    // opening the device is the slowest part of a launch, so it runs while the window is built
    AudioEngine::instance().initInBackground();
    StartupProgress::report("Loading effects…", 35);
    const QString pluginsPath = AppPaths::pluginsDirectory();
    PluginManager::instance().createDefaultPlugins(pluginsPath.toStdString());
    PluginManager::instance().scanPluginsDir(pluginsPath.toStdString());

    QWidget* centerWidget = new QWidget(this);
    centerWidget->setMinimumHeight(166);
    centerWidget->setAttribute(Qt::WA_TranslucentBackground, false);
    centerWidget->setAttribute(Qt::WA_NoSystemBackground, false);
    QVBoxLayout* centerLayout = new QVBoxLayout(centerWidget);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(0);

    StartupProgress::report("Preparing preview…", 55);
    // the program monitor letterboxes the preview at the footage's aspect
    programMonitor = new ProgramMonitor(centerWidget);
    glWidget = programMonitor->view();
    // keep the gl view alive behind the empty state. the prompt is a sibling,
    // never painted into the video, exports or a captured still
    auto* previewLayout = new QGridLayout();
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->addWidget(programMonitor, 0, 0);
    centerLayout->addLayout(previewLayout, 1);
    modelDownloadFolder = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/models";
    modelDownloadManager = new QNetworkAccessManager(this);
    detectionWorker = std::make_unique<DetectionWorker>();
    detectionSettingsTimer = new QTimer(this);
    detectionSettingsTimer->setSingleShot(true);
    detectionSettingsTimer->setInterval(180);
    connect(detectionSettingsTimer, &QTimer::timeout, this, [this] {
        if (!rawCurrentDetections.empty() || liveDetectEnabled) {
            queueDetectionForCurrentFrame();
        }
    });

    setCentralWidget(centerWidget);

    StartupProgress::report("Building workspace…", 70);
    createActions();
    createMenus();
    createTransportToolbar();
    createDocks();
    startSurface = createStartSurface();
    previewLayout->addWidget(startSurface, 0, 0);
    StartupProgress::report("Finishing up…", 90);
    onPlaybackQualityChanged(playbackQualityControl->currentIndex());
    applyShortcuts();
    installNavigationKeyGuard();
    watchHistoryNames();

    connect(&ShortcutManager::instance(), &ShortcutManager::shortcutsChanged, this, &MainWindow::applyShortcuts);
    projectCheckTimer.setSingleShot(true);
    projectCheckTimer.setInterval(300);
    connect(&projectCheckTimer, &QTimer::timeout, this, &MainWindow::checkSavedStateInBackground);
    connect(&AppState::instance(), &AppState::stateChanged, this, [this] {
        clearStackPreviews();
        ++editCounter;
        ++projectCheckRevision;
        setProjectModified(true);
        projectCheckTimer.start();
        if (projectStateCheckScheduled) return;
        projectStateCheckScheduled = true;
        QTimer::singleShot(0, this, [this] {
            projectStateCheckScheduled = false;
            updateStatusBar();
        });
    });

    VideoEngine::instance().setFrameReadyListener([this](const std::string& clipKey, double) {
        if (!clipKey.empty()) return;
        QMetaObject::invokeMethod(this, &MainWindow::onPreviewFrameReady, Qt::QueuedConnection);
    });

    playbackTimer = new QTimer(this);
    playbackTimer->setObjectName("playbackTimer");
    playbackTimer->setTimerType(Qt::PreciseTimer);
    connect(playbackTimer, &QTimer::timeout, this, &MainWindow::onPlaybackTimer);
    liveDetectionTimer.start();

    renderStatsTimer = new QTimer(this);
    renderStatsTimer->setObjectName("renderStatsTimer");
    connect(renderStatsTimer, &QTimer::timeout, this, &MainWindow::updateRenderStats);
    renderStatsTimer->start(125);

    // autosave and crash recovery
    recovery = std::make_unique<RecoveryManager>();
    recoveryAvailable = recovery->beginSession();
    if (!recoveryAvailable) {
        qWarning() << "[Recovery] Cannot write to" << recovery->directory() << "- autosave is unavailable.";
    }
    backgroundIo = new QThreadPool(this);
    backgroundIo->setMaxThreadCount(1);
    codecTransitionPool.setMaxThreadCount(1);
    autosaveTimer = new QTimer(this);
    autosaveTimer->setObjectName("autosaveTimer");
    autosaveTimer->setInterval(5000);
    connect(autosaveTimer, &QTimer::timeout, this, [this] { runAutosave(QStringLiteral("timer")); });
    autosaveTimer->start();
    lastAutosaveClock.start();

    // decoders that have sat unused give their codec, threads and file handle back.
    // closing a codec joins its threads, so it happens off the ui thread
    auto* decoderIdleTimer = new QTimer(this);
    decoderIdleTimer->setObjectName("decoderIdleTimer");
    decoderIdleTimer->setInterval(5000);
    connect(decoderIdleTimer, &QTimer::timeout, this, [this] {
        if (VideoEngine::instance().awakeDecoderCount() == 0) return;
        // whatever is under the playhead stays open, so the next scrub after a pause doesnt wait for a reopen
        std::vector<std::string> visible;
        for (const auto& track : Project::instance().getTracks()) {
            if (track.type != TimelineTrackType::Video) continue;
            for (const auto& clip : track.clips) {
                if (currentPlayhead >= clip.timelineStart && currentPlayhead <= clip.timelineStart + clip.sourceDuration) {
                    visible.push_back(clip.mediaId);
                }
            }
        }
        VideoEngine::instance().keepAwake(visible);
        backgroundIo->start([] { VideoEngine::instance().sleepIdleDecoders(kDecoderIdleMs); });
    });
    decoderIdleTimer->start();

    // waits for the device if it is still opening
    if (!AudioEngine::instance().init() || !AudioEngine::instance().status().streamOpen) {
        // not fatal: editing and export work; playback runs on the wall clock
        const QString reason = QString::fromStdString(AudioEngine::instance().status().error);
        if (!reason.isEmpty()) qWarning().noquote() << "Audio output unavailable:" << reason;
        QTimer::singleShot(0, this, [this] {
            statusBar()->showMessage("Silent playback. Check your audio device in Preferences > Playback. Export is unaffected.", 10000);
        });
    }
    statusBar()->showMessage("Ready", 3000);
    updateStatusBar();
    updateSaveStatusLabel();
    updateEffectsState();
    QTimer::singleShot(0, this, &MainWindow::checkForRecovery);
}

MainWindow::~MainWindow() {
    // stop worker callbacks before members go away (blocks until a callback
    // in progress has returned)
    AppLogging::markStep("detaching engine callbacks");
    VideoEngine::instance().setFrameReadyListener({});
    ThumbnailCache::instance().invalidate();
    WaveformCache::instance().invalidate();
    // finish any autosave write before the recovery manager goes away
    AppLogging::markStep("finishing the autosave");
    if (backgroundIo) backgroundIo->waitForDone();
    if (modelDownloadReply) modelDownloadReply->abort();
    modelDownloadFile.reset();
    AppLogging::markStep("stopping detection");
    if (detectionWorker) {
        detectionWorker->cancelScan();
        detectionWorker->stop();
    }
    AppLogging::markStep("joining the import thread");
    if (importThread.joinable()) {
        importThread.join();
    }
    AppLogging::markStep("cancelling transition renders");
    cancelDatamoshProxy();
    for (auto& [key, state] : codecTransitions) {
        if (state.cancel) state.cancel->store(true);
    }
    codecTransitionPool.waitForDone();
    AppLogging::markStep("stopping audio");
    AudioEngine::instance().shutdown();
    VideoEngine::instance().clear();
    AppLogging::markStep("destroying the editor widgets");
}

namespace {
class EditorToolbar final : public QToolBar {
public:
    explicit EditorToolbar(QWidget* parent) : QToolBar("Main Toolbar", parent) {}

    void addCaption(const QString& text, QComboBox* control) {
        auto* caption = new QLabel(text, this);
        caption->setBuddy(control);
        captions.append(addWidget(caption));
    }

    void setSearchAction(QAction* action) {
        search = action;
        connect(&ShortcutManager::instance(), &ShortcutManager::shortcutsChanged,
                this, &EditorToolbar::updateCaptions);
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, &EditorToolbar::updateCaptions);
        updateCaptions();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QToolBar::resizeEvent(event);
        updateCaptions();
    }

private:
    QList<QAction*> captions;
    QAction* search = nullptr;

    void updateCaptions() {
        if (!search) return;
        const auto full = ShortcutManager::instance().withShortcut("Find commands", "view.commands");
        // drop captions and then the visible key hint before qt sends actions to overflow.
        // the controls retain their accessible names and shortcut tooltips
        const int smaller = fontMetrics().horizontalAdvance("Import Save Undo Redo 100% 25% (Quarter) FPS Export ") + 402;
        const int withKey = smaller + fontMetrics().horizontalAdvance(full);
        const int withLabels = withKey + fontMetrics().horizontalAdvance(" Zoom  Preview ") + 2 * UiMetrics::gap;
        const bool horizontal = orientation() == Qt::Horizontal;
        for (auto* action : captions) action->setVisible(!horizontal || width() >= withLabels);
        const QString label = horizontal && width() < withKey ? QStringLiteral("Find commands") : full;
        if (search->iconText() != label) search->setIconText(label);
    }
};

class TransportBar final : public QWidget {
public:
    explicit TransportBar(QWidget* parent) : QWidget(parent) {
        setObjectName("transportBar");
        setFixedHeight(38);
        setMinimumWidth(UiMetrics::transportMin);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        rows = new QBoxLayout(QBoxLayout::LeftToRight, this);
        rows->setContentsMargins(8, 3, 8, 3);
        rows->setSpacing(14);
        playback = new QHBoxLayout();
        range = new QHBoxLayout();
        playback->setSpacing(5);
        range->setSpacing(5);
        rows->addLayout(playback);
        rows->addLayout(range, 1);
    }

    QHBoxLayout* playback;
    QHBoxLayout* range;

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        const bool compact = width() < playback->minimumSize().width() + range->minimumSize().width() + 30;
        if (compact == (rows->direction() == QBoxLayout::TopToBottom)) return;
        rows->setDirection(compact ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
        rows->setSpacing(compact ? 4 : 14);
        setFixedHeight(compact ? 68 : 38);
    }

private:
    QBoxLayout* rows;
};
} // namespace

void MainWindow::createTransportToolbar() {
    auto* transportWidget = new TransportBar(this);
    auto* layout = transportWidget->playback;

    timecodeLabel = new QLineEdit("00:00:00:00", transportWidget);
    timecodeLabel->setObjectName("timecodeField");
    timecodeLabel->setAccessibleName("Playhead timecode");
    timecodeLabel->setAccessibleDescription("Type a time and press Enter to go there.");
    timecodeLabel->setAlignment(Qt::AlignCenter);
    timecodeLabel->setFixedWidth(118);
    setupTimecodeField();
    layout->addWidget(timecodeLabel);

    layout->addSpacing(8);

    // tooltips name the action's active shortcut (if any) and follow
    // changes in preferences > shortcuts (see bindShortcutTooltip)
    auto makeBtn = [this, transportWidget](VectorIcon::Type iconType, const QString& tooltip, const QString& shortcutId, int width = 30) {
        QPushButton* btn = new QPushButton(transportWidget);
        btn->setIcon(VectorIcon::create(iconType));
        btn->setIconSize(QSize(UiMetrics::icon, UiMetrics::icon));
        btn->setAccessibleName(tooltip);
        bindShortcutTooltip(btn, tooltip, shortcutId);
        btn->setFixedSize(width, UiMetrics::control);
        return btn;
    };

    QPushButton* jumpStartBtn = makeBtn(VectorIcon::Type::JumpStart, "Jump to Start", "playback.jump_start");
    connect(jumpStartBtn, &QPushButton::clicked, this, [this]() {
        onTimelineScrubbed(0.0);
    });
    layout->addWidget(jumpStartBtn);

    QPushButton* stepBackBtn = makeBtn(VectorIcon::Type::StepBackward, "Previous Frame", "playback.step_back");
    connect(stepBackBtn, &QPushButton::clicked, this, [this]() { stepFrames(-1); });
    layout->addWidget(stepBackBtn);

    playPauseBtn = new QPushButton(transportWidget);
    playPauseBtn->setIcon(VectorIcon::create(isPlaying ? VectorIcon::Type::Pause : VectorIcon::Type::Play, VectorIcon::Tone::OnAccent));
    playPauseBtn->setIconSize(QSize(18, 18));
    playPauseBtn->setAccessibleName("Play or pause");
    bindShortcutTooltip(playPauseBtn, "Play / Pause", "playback.toggle");
    playPauseBtn->setFixedSize(44, UiMetrics::control);
    playPauseBtn->setProperty("zRole", "primary");
    connect(playPauseBtn, &QPushButton::clicked, this, &MainWindow::togglePlayback);
    layout->addWidget(playPauseBtn);

    QPushButton* stepFwdBtn = makeBtn(VectorIcon::Type::StepForward, "Next Frame", "playback.step_fwd");
    connect(stepFwdBtn, &QPushButton::clicked, this, [this]() { stepFrames(1); });
    layout->addWidget(stepFwdBtn);

    QPushButton* jumpEndBtn = makeBtn(VectorIcon::Type::JumpEnd, "Jump to End", "playback.jump_end");
    connect(jumpEndBtn, &QPushButton::clicked, this, [this]() {
        onTimelineScrubbed(Project::instance().getDuration());
    });
    layout->addWidget(jumpEndBtn);
    layout = transportWidget->range;

    loopBtn = makeBtn(VectorIcon::Type::Loop, "Toggle Loop Playback", QString(), 32);
    loopBtn->setObjectName("loopPlayback");
    loopBtn->setCheckable(true);
    loopBtn->setChecked(loopPlayback);
    connect(loopBtn, &QPushButton::toggled, this, [this](bool checked) {
        loopPlayback = checked;
    });
    layout->addWidget(loopBtn);

    layout->addSpacing(10);

    QPushButton* markInBtn = makeBtn(VectorIcon::Type::MarkIn, "Set Mark In", "playback.mark_in", 32);
    connect(markInBtn, &QPushButton::clicked, this, [this]() {
        markIn = std::max(0.0, currentPlayhead);
        if (markOut >= 0.0 && markOut < markIn) markOut = markIn;
        if (timelinePanel) timelinePanel->setInOutPoints(markIn, markOut);
    });
    layout->addWidget(markInBtn);

    QPushButton* markOutBtn = makeBtn(VectorIcon::Type::MarkOut, "Set Mark Out", "playback.mark_out", 32);
    connect(markOutBtn, &QPushButton::clicked, this, [this]() {
        markOut = std::max(0.0, currentPlayhead);
        if (markIn >= 0.0 && markOut < markIn) markIn = markOut;
        if (timelinePanel) timelinePanel->setInOutPoints(markIn, markOut);
    });
    layout->addWidget(markOutBtn);

    QPushButton* clearInOutBtn = makeBtn(VectorIcon::Type::Clear, "Clear In/Out Range", "playback.clear_inout", 32);
    connect(clearInOutBtn, &QPushButton::clicked, this, [this]() {
        markIn = -1.0;
        markOut = -1.0;
        if (timelinePanel) timelinePanel->clearInOutPoints();
    });
    layout->addWidget(clearInOutBtn);

    layout->addStretch();

    QPushButton* zoomInBtn = makeBtn(VectorIcon::Type::ZoomIn, "Zoom In Timeline", "view.zoom_in", 30);
    connect(zoomInBtn, &QPushButton::clicked, this, [this]() {
        if (timelinePanel) timelinePanel->zoomIn();
    });
    layout->addWidget(zoomInBtn);

    QPushButton* zoomOutBtn = makeBtn(VectorIcon::Type::ZoomOut, "Zoom Out Timeline", "view.zoom_out", 30);
    connect(zoomOutBtn, &QPushButton::clicked, this, [this]() {
        if (timelinePanel) timelinePanel->zoomOut();
    });
    layout->addWidget(zoomOutBtn);

    QPushButton* zoomFitBtn = makeBtn(VectorIcon::Type::ZoomFit, "Fit Timeline to Window", "view.zoom_fit", 30);
    connect(zoomFitBtn, &QPushButton::clicked, this, [this]() {
        if (timelinePanel) timelinePanel->fitSequence();
    });
    layout->addWidget(zoomFitBtn);

    centralWidget()->layout()->addWidget(transportWidget);
}

void MainWindow::updateTimecodeDisplay(double time) {
    // while the user types a time, the field is theirs
    if (!timecodeLabel || timecodeLabel->hasFocus()) return;
    // frames at the frame rate of the picture at the playhead
    timecodeLabel->setText(Timecode::format(time, 1.0 / frameDuration(), timecodeFormat));
}

void MainWindow::updateStatusBar() {
    if (!statusBar()) return;
    double dur = Project::instance().getDuration();
    int mins = static_cast<int>(dur) / 60;
    int secs = static_cast<int>(dur) % 60;
    size_t clipCount = 0;
    for (const auto& t : Project::instance().getTracks()) {
        clipCount += t.clips.size();
    }
    if (!projectInfoStatusLabel) {
        projectInfoStatusLabel = new QLabel(this);
        projectInfoStatusLabel->setObjectName("sequenceSummary");
        statusBar()->addPermanentWidget(projectInfoStatusLabel);
    }
    const auto duration = QString("%1:%2:%3").arg(mins / 60, 2, 10, QChar('0'))
                              .arg(mins % 60, 2, 10, QChar('0')).arg(secs, 2, 10, QChar('0'));
    projectInfoStatusLabel->setText(QString("%1 %2  ·  %3").arg(clipCount).arg(clipCount == 1 ? "clip" : "clips", duration));
    projectInfoStatusLabel->setToolTip(QString("%1 tracks  ·  %2 clips  ·  %3 duration  ·  %4 undo steps")
        .arg(Project::instance().getTracks().size()).arg(clipCount).arg(duration).arg(AppState::instance().undoStackSize()));

    updateEditingContext();
    updateRenderStats();
}

void MainWindow::setProjectModified(bool modified) {
    if (modified != projectModified) {
        projectModified = modified;
        updateWindowTitle();
    }
    updateSaveStatusLabel();
}

void MainWindow::updateProjectModifiedState() {
    projectCheckTimer.stop();
    ++projectCheckRevision;
    const auto json = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
    setProjectModified(json != savedProjectSnapshot);
}

void MainWindow::checkSavedStateInBackground() {
    if (!projectModified || savedProjectSnapshot.isEmpty()) return;
    if (projectCheckInFlight || isPlaying || importInProgress || timelinePanel->clipDragActive()) {
        projectCheckTimer.start();
        return;
    }
    projectCheckInFlight = true;
    const auto revision = projectCheckRevision;
    backgroundIo->start([this, revision, copy = Project::instance(), saved = savedProjectSnapshot] {
        const bool changed = QJsonDocument(copy.toJson()).toJson(QJsonDocument::Compact) != saved;
        QMetaObject::invokeMethod(this, [this, revision, changed] {
            projectCheckInFlight = false;
            if (revision == projectCheckRevision) setProjectModified(changed);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::updateWindowTitle() {
    QString title = "Z Video Editor";
    if (!currentProjectPath.isEmpty()) {
        title += " - " + QFileInfo(currentProjectPath).fileName();
    } else if (!recoveredSuggestedPath.isEmpty()) {
        title += " - " + QFileInfo(recoveredSuggestedPath).fileName();
    }
    if (projectModified) title += " *";
    setWindowTitle(title);
}

void MainWindow::updateRenderStats() {
    if (!statusBar()) return;
    if (!renderStatsStatusLabel) {
        renderStatsStatusLabel = new QLabel(this);
        renderStatsStatusLabel->setObjectName("previewStatus");
        statusBar()->addPermanentWidget(renderStatsStatusLabel);
    }

    const bool empty = startSurface && !startSurface->isHidden();
    renderStatsStatusLabel->setVisible(!empty);
    if (empty || !glWidget) return;

    double lastMs = glWidget->getLastRenderTimeMs();
    double avgMs = glWidget->getAvgRenderTimeMs();
    double fps = glWidget->getCurrentFps();
    int w = glWidget->getLastFrameWidth();
    int h = glWidget->getLastFrameHeight();

    size_t cacheCount = VideoEngine::instance().getCacheFrameCount();
    size_t cacheBytes = VideoEngine::instance().getCacheByteSize();
    double cacheMb = cacheBytes / (1024.0 * 1024.0);

    QString resText = (w > 0 && h > 0) ? QString("%1×%2").arg(w).arg(h) : "--";

    if (playbackQualityControl && playbackQualityControl->currentIndex() == 3) {
        const auto target = glWidget->previewRenderSize();
        resText = QString("Adaptive %1×%2").arg(target.width()).arg(target.height());
    }
    const bool cached = isPlaying && stackPreview && glWidget->showingStackPreview();
    if (cached) {
        const auto size = stackPreview->size();
        resText = QString("%1×%2").arg(size.width()).arg(size.height());
    }
    const QString summary = (cached ? "Cached  ·  " : isPlaying ? "Playing  ·  " : "Paused  ·  ") + resText;
    if (summary != renderStatsStatusLabel->text()) renderStatsStatusLabel->setText(summary);
    const auto batch = VideoEngine::instance().previewMetrics();
    const auto& stats = previewFrameStats;
    const QString performance = QString("Preview · %1 paints/s · %2 fps sequence\n"
        "Render: %3 ms (average %4 ms) · RAM cache: %5 frames (%6 MB)\n")
        .arg(fps, 0, 'f', 1).arg(sequenceFrameRate(), 0, 'f', 2).arg(lastMs, 0, 'f', 1)
        .arg(avgMs, 0, 'f', 1).arg(cacheCount).arg(cacheMb, 0, 'f', 0);
    renderStatsStatusLabel->setToolTip(performance + QString(
        "Normal-speed clock slots skipped: %1 · Late frame reuses: %2 · Missing: %3\n"
        "Layer waits: %4 · Last wait: %5 ms · Pending sources: %6\n"
        "Batch cache: %7 hits / %8 misses · Superseded batches: %9\n"
        "Batch sources decoded: %10 · Total worker time: %11 ms\nAudio callback underruns: %12 · Pre-rendered frames played: %13")
        .arg(stats.skippedClock).arg(stats.nearest).arg(stats.missing).arg(stats.held)
        .arg(stats.lastBatchMs, 0, 'f', 1).arg(batch.outstanding).arg(batch.hits).arg(batch.misses)
        .arg(batch.cancelled).arg(batch.decoded).arg(batch.decodeUs / 1000).arg(AudioEngine::instance().underrunCount())
        .arg(stats.preRendered));
}

void MainWindow::openPreferences(const QString& initialTab) {
    const int oldScale = PreferencesDialog::getDefaultPlaybackQuality();
    const bool oldOverlay = PreferencesDialog::getDefaultFpsOverlay();
    PreferencesDialog dlg(this);
    if (!initialTab.isEmpty()) dlg.showTab(initialTab);
    if (dlg.exec() == QDialog::Accepted) {
        timecodeFormat = PreferencesDialog::getTimecodeFormat();
        if (sourceMonitor) sourceMonitor->setTimecodeStyle(timecodeFormat);
        refreshProjectPanel();
        auto& themes = ThemeManager::instance();
        themes.setReducedMotion(QSettings().value("Interface/ReducedMotion", false).toBool());
        setAnimated(!themes.reducedMotion());
        effectsBrowser->getTreeWidget()->setAnimated(!themes.reducedMotion());
        const int scale = PreferencesDialog::getDefaultPlaybackQuality();
        if (playbackQualityControl && oldScale != scale) {
            playbackQualityControl->setCurrentIndex(std::max(0, playbackQualityControl->findData(scale)));
        }
        const bool overlay = PreferencesDialog::getDefaultFpsOverlay();
        if (fpsOverlayAction && oldOverlay != overlay) fpsOverlayAction->setChecked(overlay);
        if (timelinePanel) {
            timelinePanel->setSnapDistancePx(PreferencesDialog::getSnappingDistancePx());
        }
        updateTimecodeDisplay(currentPlayhead);
        statusBar()->showMessage("Preferences updated.", 3000);
    }
}

void MainWindow::createActions() {
    importAct = new QAction("&Import Media…", this);
    importAct->setIcon(VectorIcon::create(VectorIcon::Type::Import));
    connect(importAct, &QAction::triggered, this, &MainWindow::importVideo);

    openAct = new QAction("&Open Project…", this);
    connect(openAct, &QAction::triggered, this, &MainWindow::openProject);

    saveAct = new QAction("&Save Project", this);
    connect(saveAct, &QAction::triggered, this, &MainWindow::saveProject);

    saveAsAct = new QAction("Save Project &As…", this);
    connect(saveAsAct, &QAction::triggered, this, &MainWindow::saveProjectAs);

    exportAct = new QAction("&Export Video…", this);
    connect(exportAct, &QAction::triggered, this, &MainWindow::exportVideo);

    cutAct = new QAction("Split at Playhead", this);
    cutAct->setIcon(VectorIcon::create(VectorIcon::Type::Cut));
    cutAct->setAutoRepeat(false);
    connect(cutAct, &QAction::triggered, this, &MainWindow::cutClipAtPlayhead);

    deleteAct = new QAction("Delete Selected", this);
    deleteAct->setIcon(VectorIcon::create(VectorIcon::Type::Trash));
    connect(deleteAct, &QAction::triggered, this, &MainWindow::deleteSelectedClip);

    undoAct = new QAction("Undo", this);
    connect(undoAct, &QAction::triggered, this, [this]() { stepHistory(-1); });

    redoAct = new QAction("Redo", this);
    connect(redoAct, &QAction::triggered, this, [this]() { stepHistory(1); });

    commandSearchAct = new QAction("Find Commands and Panels…", this);
    commandSearchAct->setObjectName("commandSearchAction");
    connect(commandSearchAct, &QAction::triggered, this, &MainWindow::showCommandSearch);

    prefAct = new QAction("Preferences…", this);
    prefAct->setIcon(VectorIcon::create(VectorIcon::Type::Settings));
    connect(prefAct, &QAction::triggered, this, [this] { openPreferences(); });

    playPauseAct = new QAction("Toggle Play / Pause", this);
    connect(playPauseAct, &QAction::triggered, this, &MainWindow::togglePlayback);

    jumpStartAct = new QAction("Jump to Start", this);
    connect(jumpStartAct, &QAction::triggered, this, [this]() { onTimelineScrubbed(0.0); });

    jumpEndAct = new QAction("Jump to End", this);
    connect(jumpEndAct, &QAction::triggered, this, [this]() { onTimelineScrubbed(Project::instance().getDuration()); });

    stepFwdAct = new QAction("Step Forward 1 Frame", this);
    connect(stepFwdAct, &QAction::triggered, this, [this]() { stepFrames(1); });

    stepBackAct = new QAction("Step Backward 1 Frame", this);
    connect(stepBackAct, &QAction::triggered, this, [this]() { stepFrames(-1); });

    markInAct = new QAction("Set Mark In", this);
    connect(markInAct, &QAction::triggered, this, [this]() {
        markIn = std::max(0.0, currentPlayhead);
        if (markOut >= 0.0 && markOut < markIn) markOut = markIn;
        if (timelinePanel) timelinePanel->setInOutPoints(markIn, markOut);
    });

    markOutAct = new QAction("Set Mark Out", this);
    connect(markOutAct, &QAction::triggered, this, [this]() {
        markOut = std::max(0.0, currentPlayhead);
        if (markIn >= 0.0 && markOut < markIn) markIn = markOut;
        if (timelinePanel) timelinePanel->setInOutPoints(markIn, markOut);
    });

    clearInOutAct = new QAction("Clear In/Out Range", this);
    connect(clearInOutAct, &QAction::triggered, this, [this]() {
        markIn = -1.0;
        markOut = -1.0;
        if (timelinePanel) timelinePanel->clearInOutPoints();
    });

    addMarkerAct = new QAction("Add Marker", this);
    connect(addMarkerAct, &QAction::triggered, this, [this] { addMarkerAt(currentPlayhead); });
    nextMarkerAct = new QAction("Go to Next Marker", this);
    connect(nextMarkerAct, &QAction::triggered, this, [this] { jumpToMarker(1); });
    prevMarkerAct = new QAction("Go to Previous Marker", this);
    connect(prevMarkerAct, &QAction::triggered, this, [this] { jumpToMarker(-1); });
    clearMarkersAct = new QAction("Clear All Markers", this);
    connect(clearMarkersAct, &QAction::triggered, this, [this] { clearMarkers(); });

    zoomInAct = new QAction("Zoom In Timeline", this);
    connect(zoomInAct, &QAction::triggered, this, [this]() { if (timelinePanel) timelinePanel->zoomIn(); });

    zoomOutAct = new QAction("Zoom Out Timeline", this);
    connect(zoomOutAct, &QAction::triggered, this, [this]() { if (timelinePanel) timelinePanel->zoomOut(); });

    zoomFitAct = new QAction("Fit Timeline to Window", this);
    connect(zoomFitAct, &QAction::triggered, this, [this]() { if (timelinePanel) timelinePanel->fitSequence(); });

    // keep text editing shortcuts local to the focused field
    cutSelectionAct = new QAction("Cut Clips", this);
    connect(cutSelectionAct, &QAction::triggered, this, [this] { runEditCommand("cut"); });
    copyAct = new QAction("Copy Clips", this);
    connect(copyAct, &QAction::triggered, this, [this] { runEditCommand("copy"); });
    pasteAct = new QAction("Paste Clips at Playhead", this);
    connect(pasteAct, &QAction::triggered, this, [this] { runEditCommand("paste"); });
    duplicateAct = new QAction("Duplicate Clips", this);
    connect(duplicateAct, &QAction::triggered, this, [this] { runEditCommand("duplicate"); });
    selectAllAct = new QAction("Select All Clips", this);
    connect(selectAllAct, &QAction::triggered, this, [this] { runEditCommand("select_all"); });
    deselectAct = new QAction("Deselect All", this);
    connect(deselectAct, &QAction::triggered, this, [this] { runEditCommand("deselect"); });
    nudgeLeftAct = new QAction("Nudge Selection Left", this);
    connect(nudgeLeftAct, &QAction::triggered, this, [this] { nudgeSelection(-1); });
    nudgeRightAct = new QAction("Nudge Selection Right", this);
    connect(nudgeRightAct, &QAction::triggered, this, [this] { nudgeSelection(1); });
    linkAct = new QAction("Link Clips", this);
    connect(linkAct, &QAction::triggered, this, [this] { runEditCommand("link"); });
    unlinkAct = new QAction("Unlink Clips", this);
    connect(unlinkAct, &QAction::triggered, this, [this] { runEditCommand("unlink"); });
    speedAct = new QAction("Speed/Duration…", this);
    connect(speedAct, &QAction::triggered, this, [this] { runEditCommand("speed"); });
    clipAudioAct = new QAction("Clip Volume && Fades…", this);
    connect(clipAudioAct, &QAction::triggered, this, [this] { runEditCommand("volume"); });
    selectionToolAct = new QAction("Selection Tool", this);
    selectionToolAct->setObjectName("selectionToolAction");
    selectionToolAct->setCheckable(true);
    selectionToolAct->setChecked(true);
    connect(selectionToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::Selection); });
    razorToolAct = new QAction("Razor Tool", this);
    razorToolAct->setCheckable(true);
    connect(razorToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::Razor); });
    rippleToolAct = new QAction("Ripple Edit Tool", this);
    rippleToolAct->setCheckable(true);
    connect(rippleToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::Ripple); });
    rollingToolAct = new QAction("Rolling Edit Tool", this);
    rollingToolAct->setCheckable(true);
    connect(rollingToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::Rolling); });
    slipToolAct = new QAction("Slip Tool", this);
    slipToolAct->setCheckable(true);
    connect(slipToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::Slip); });
    slideToolAct = new QAction("Slide Tool", this);
    slideToolAct->setCheckable(true);
    connect(slideToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::Slide); });
    rateStretchToolAct = new QAction("Rate Stretch Tool", this);
    rateStretchToolAct->setObjectName("rateStretchToolAction");
    rateStretchToolAct->setCheckable(true);
    connect(rateStretchToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::RateStretch); });
    trackSelectForwardToolAct = new QAction("Track Select Forward Tool", this);
    trackSelectForwardToolAct->setObjectName("trackSelectForwardToolAction");
    trackSelectForwardToolAct->setCheckable(true);
    connect(trackSelectForwardToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::TrackSelectForward); });
    trackSelectBackwardToolAct = new QAction("Track Select Backward Tool", this);
    trackSelectBackwardToolAct->setObjectName("trackSelectBackwardToolAction");
    trackSelectBackwardToolAct->setCheckable(true);
    connect(trackSelectBackwardToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::TrackSelectBackward); });
    handToolAct = new QAction("Hand Tool", this);
    handToolAct->setObjectName("handToolAction");
    handToolAct->setCheckable(true);
    connect(handToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::Hand); });
    zoomToolAct = new QAction("Zoom Tool", this);
    zoomToolAct->setObjectName("zoomToolAction");
    zoomToolAct->setCheckable(true);
    connect(zoomToolAct, &QAction::triggered, this, [this] { setTimelineTool(Timeline::Tool::Zoom); });
    pasteInsertAct = new QAction("Paste Insert", this);
    pasteInsertAct->setObjectName("pasteInsertAction");
    connect(pasteInsertAct, &QAction::triggered, this, [this] { runEditCommand("paste_insert"); });
    extendEditAct = new QAction("Extend Edit to Playhead", this);
    extendEditAct->setObjectName("extendEditAction");
    connect(extendEditAct, &QAction::triggered, this, [this] { extendSelectedEdit(); });
    moveUpAct = new QAction("Move Selection Up a Track", this);
    moveUpAct->setObjectName("moveUpAction");
    connect(moveUpAct, &QAction::triggered, this, [this] { moveSelectionToTrack(-1); });
    moveDownAct = new QAction("Move Selection Down a Track", this);
    moveDownAct->setObjectName("moveDownAction");
    connect(moveDownAct, &QAction::triggered, this, [this] { moveSelectionToTrack(1); });
    auto* toolGroup = new QActionGroup(this);
    toolGroup->setExclusive(true);
    for (QAction* tool : {selectionToolAct, razorToolAct, rippleToolAct, rollingToolAct, slipToolAct, slideToolAct, rateStretchToolAct,
                          trackSelectForwardToolAct, trackSelectBackwardToolAct, handToolAct, zoomToolAct}) {
        toolGroup->addAction(tool);
    }
    groupAct = new QAction("Group", this);
    connect(groupAct, &QAction::triggered, this, [this] { groupSelection(true); });
    ungroupAct = new QAction("Ungroup", this);
    connect(ungroupAct, &QAction::triggered, this, [this] { groupSelection(false); });
    frameHoldAct = new QAction("Add Frame Hold", this);
    connect(frameHoldAct, &QAction::triggered, this, [this] { frameHold(false); });
    insertFrameHoldAct = new QAction("Insert Frame Hold Segment", this);
    connect(insertFrameHoldAct, &QAction::triggered, this, [this] { frameHold(true); });
    audioGainAct = new QAction("Audio Gain…", this);
    connect(audioGainAct, &QAction::triggered, this, [this] { audioGainDialog(); });
    snapAct = new QAction("Snap in Timeline", this);
    snapAct->setCheckable(true);
    snapAct->setChecked(true);
    connect(snapAct, &QAction::toggled, this, [this](bool on) {
        if (timelinePanel) timelinePanel->setSnappingEnabled(on);
        statusBar()->showMessage(on ? "Snapping on." : "Snapping off.", 1500);
    });
    linkedSelectionAct = new QAction("Linked Selection", this);
    linkedSelectionAct->setCheckable(true);
    linkedSelectionAct->setChecked(true);
    connect(linkedSelectionAct, &QAction::toggled, this, [this](bool on) {
        if (timelinePanel) timelinePanel->setLinkedSelection(on);
        statusBar()->showMessage(on ? "Linked Selection on: linked clips select and move together."
                                    : "Linked Selection off: linked clips select and move on their own.", 2500);
    });
    rippleDeleteAct = new QAction("Ripple Delete", this);
    connect(rippleDeleteAct, &QAction::triggered, this, [this] { rippleDeleteSelection(); });
    enableClipAct = new QAction("Enable / Disable Clip", this);
    connect(enableClipAct, &QAction::triggered, this, [this] { toggleSelectionEnabled(); });
    addEditAllAct = new QAction("Add Edit to All Tracks", this);
    connect(addEditAllAct, &QAction::triggered, this, [this] { addEditToAllTracks(); });
    rippleTrimPrevAct = new QAction("Ripple Trim Previous Edit to Playhead", this);
    connect(rippleTrimPrevAct, &QAction::triggered, this, [this] { rippleTrimToPlayhead(true); });
    rippleTrimNextAct = new QAction("Ripple Trim Next Edit to Playhead", this);
    connect(rippleTrimNextAct, &QAction::triggered, this, [this] { rippleTrimToPlayhead(false); });
    liftAct = new QAction("Lift", this);
    connect(liftAct, &QAction::triggered, this, [this] { liftOrExtract(false); });
    extractAct = new QAction("Extract", this);
    connect(extractAct, &QAction::triggered, this, [this] { liftOrExtract(true); });
    pasteAttributesAct = new QAction("Paste Attributes…", this);
    connect(pasteAttributesAct, &QAction::triggered, this, [this] { pasteAttributesToSelection(); });
    removeAttributesAct = new QAction("Remove Attributes…", this);
    connect(removeAttributesAct, &QAction::triggered, this, [this] { removeAttributesFromSelection(); });
    stepFwd5Act = new QAction("Step Forward 5 Frames", this);
    connect(stepFwd5Act, &QAction::triggered, this, [this] { stepFrames(5); });
    stepBack5Act = new QAction("Step Backward 5 Frames", this);
    connect(stepBack5Act, &QAction::triggered, this, [this] { stepFrames(-5); });
    nextEditAct = new QAction("Go to Next Edit Point", this);
    connect(nextEditAct, &QAction::triggered, this, [this] { goToEditPoint(1); });
    prevEditAct = new QAction("Go to Previous Edit Point", this);
    connect(prevEditAct, &QAction::triggered, this, [this] { goToEditPoint(-1); });
    markClipAct = new QAction("Mark Clip", this);
    connect(markClipAct, &QAction::triggered, this, [this] { markClip(); });
    markSelectionAct = new QAction("Mark Selection", this);
    connect(markSelectionAct, &QAction::triggered, this, [this] { markSelection(); });
    goToInAct = new QAction("Go to In", this);
    connect(goToInAct, &QAction::triggered, this, [this] {
        if (markIn >= 0.0) onTimelineScrubbed(markIn);
        else statusBar()->showMessage("No In point set.", 2000);
    });
    goToOutAct = new QAction("Go to Out", this);
    connect(goToOutAct, &QAction::triggered, this, [this] {
        if (markOut >= 0.0) onTimelineScrubbed(markOut);
        else statusBar()->showMessage("No Out point set.", 2000);
    });
    exportFrameAct = new QAction("Export Frame…", this);
    connect(exportFrameAct, &QAction::triggered, this, [this] { exportFrame(); });
    shuttleLeftAct = new QAction("Shuttle Left (play backward, faster each press)", this);
    connect(shuttleLeftAct, &QAction::triggered, this, [this] { shuttle(-1); });
    shuttleStopAct = new QAction("Shuttle Stop", this);
    connect(shuttleStopAct, &QAction::triggered, this, [this] { shuttle(0); });
    shuttleRightAct = new QAction("Shuttle Right (play forward, faster each press)", this);
    connect(shuttleRightAct, &QAction::triggered, this, [this] { shuttle(1); });

    for (QAction* action : {cutSelectionAct, copyAct, pasteAct, duplicateAct, selectAllAct, deselectAct,
                            nudgeLeftAct, nudgeRightAct, linkAct, unlinkAct, speedAct, clipAudioAct,
                            addMarkerAct, nextMarkerAct, prevMarkerAct, clearMarkersAct,
                            selectionToolAct, razorToolAct, rippleToolAct, rollingToolAct, slipToolAct, slideToolAct,
                            rateStretchToolAct, trackSelectForwardToolAct, trackSelectBackwardToolAct, handToolAct, zoomToolAct,
                            pasteInsertAct, extendEditAct, moveUpAct, moveDownAct,
                            groupAct, ungroupAct, frameHoldAct, insertFrameHoldAct, audioGainAct,
                            snapAct, linkedSelectionAct, rippleDeleteAct,
                            enableClipAct, addEditAllAct, rippleTrimPrevAct, rippleTrimNextAct, liftAct, extractAct,
                            pasteAttributesAct, removeAttributesAct, stepFwd5Act, stepBack5Act, nextEditAct,
                            prevEditAct, markClipAct, markSelectionAct, goToInAct, goToOutAct, exportFrameAct,
                            shuttleLeftAct, shuttleStopAct, shuttleRightAct}) {
        addAction(action); // active even when the menu bar is hidden
    }
}

void MainWindow::bindShortcutTooltip(QWidget* widget, const QString& text, const QString& shortcutId) {
    if (!widget) return;
    shortcutTooltips.push_back({QPointer<QWidget>(widget), text, shortcutId});
    widget->setToolTip(shortcutId.isEmpty() ? text : ShortcutManager::instance().withShortcut(text, shortcutId));
}

void MainWindow::refreshShortcutHints() {
    auto& sm = ShortcutManager::instance();
    shortcutTooltips.erase(std::remove_if(shortcutTooltips.begin(), shortcutTooltips.end(),
        [](const ShortcutTooltip& entry) { return entry.widget.isNull(); }), shortcutTooltips.end());
    for (const ShortcutTooltip& entry : shortcutTooltips) {
        entry.widget->setToolTip(entry.shortcutId.isEmpty() ? entry.text : sm.withShortcut(entry.text, entry.shortcutId));
    }
    const std::tuple<QAction*, QString, const char*> actionTips[] = {
        {selectionToolAct, "Selection tool: drag to move, drag below a group for a new track. Hold Alt while moving to copy; drag an edge to trim", "tool.selection"},
        {razorToolAct, "Razor tool: click to split a clip (Shift: all tracks, Alt: just this clip)", "tool.razor"},
        {rippleToolAct, "Ripple Edit tool: drag a clip edge to trim it; later clips move to close or open the gap", "tool.ripple"},
        {rollingToolAct, "Rolling Edit tool: drag a cut to move it; one clip gets longer, the other shorter", "tool.rolling"},
        {slipToolAct, "Slip tool: drag a clip to show earlier or later footage in the same place", "tool.slip"},
        {slideToolAct, "Slide tool: drag a clip between its neighbours; they get longer and shorter to fit", "tool.slide"},
        {rateStretchToolAct, "Rate Stretch tool: drag a clip edge to change its speed so the same footage fills the new length",
         "tool.rate_stretch"},
        {trackSelectForwardToolAct, "Track Select Forward tool: click to select every clip from there on (Shift: one track); "
         "drag to move them together", "tool.track_select_forward"},
        {trackSelectBackwardToolAct, "Track Select Backward tool: click to select every clip before that point (Shift: one track)",
         "tool.track_select_backward"},
        {handToolAct, "Hand tool: drag to move the view", "tool.hand"},
        {zoomToolAct, "Zoom tool: click to zoom in there (Alt-click: zoom out)", "tool.zoom"},
        {snapAct, "Snap in Timeline: drags, trims and the razor snap to edits, markers and the playhead", "view.snap"},
        {linkedSelectionAct, "Linked Selection: clicking a linked clip selects its partners too", "view.linked_selection"},
        {exportFrameAct, "Export the frame at the playhead as an image", "file.export_frame"},
    };
    for (const auto& [action, text, id] : actionTips) {
        if (!action) continue;
        action->setToolTip(sm.withShortcut(text, id));
        action->setProperty("toolHelp", text);
    }
    commandSearchAct->setToolTip(sm.withShortcut("Find commands, effects, panels and workspaces", "view.commands"));
    importAct->setToolTip(sm.withShortcut("Import videos, pictures, GIFs or audio in order on the timeline", "file.import"));
    saveAct->setToolTip(sm.withShortcut("Save project", "file.save_project"));
    exportAct->setToolTip(sm.withShortcut("Export video", "file.export_video"));
    cutAct->setToolTip(sm.withShortcut("Split the clip at the playhead", "edit.cut_clip"));
    updateHistoryActions();
    updateToolHint();
    if (trackControl) trackControl->setShortcutHints(sm.displayText("sequence.video_track"), sm.displayText("sequence.audio_track"));
    if (mediaPool) mediaPool->setImportShortcutHint(sm.displayText("file.import"));
    if (timelinePanel) timelinePanel->update(); // empty-timeline hint names the import key
    if (markersList) {
        markersShownSignature.clear();
        refreshMarkersPanel();
    }
}

void MainWindow::applyShortcuts() {
    auto& sm = ShortcutManager::instance();
    if (importAct) importAct->setShortcut(sm.getShortcut("file.import"));
    if (openAct) openAct->setShortcut(sm.getShortcut("file.open_project"));
    if (saveAct) saveAct->setShortcut(sm.getShortcut("file.save_project"));
    if (exportAct) exportAct->setShortcut(sm.getShortcut("file.export_video"));
    if (newTextAct) newTextAct->setShortcut(sm.getShortcut("file.new_text"));
    if (defaultTransitionAct) defaultTransitionAct->setShortcut(sm.getShortcut("sequence.default_transition"));
    if (defaultAudioTransitionAct) defaultAudioTransitionAct->setShortcut(sm.getShortcut("sequence.default_audio_transition"));
    if (insertAct) insertAct->setShortcut(sm.getShortcut("edit.insert"));
    if (overwriteAct) overwriteAct->setShortcut(sm.getShortcut("edit.overwrite"));
    if (matchFrameAct) matchFrameAct->setShortcut(sm.getShortcut("edit.match_frame"));
    if (sourceMonitor) {
        sourceMonitor->setKeys(sm.getShortcut("playback.toggle"), sm.getShortcut("playback.mark_in"), sm.getShortcut("playback.mark_out"),
                               sm.getShortcut("playback.step_back"), sm.getShortcut("playback.step_fwd"), sm.getShortcut("edit.insert"),
                               sm.getShortcut("edit.overwrite"));
    }
    if (cutAct) cutAct->setShortcut(sm.getShortcut("edit.cut_clip"));
    if (deleteAct) deleteAct->setShortcut(sm.getShortcut("edit.delete_clip"));
    if (undoAct) undoAct->setShortcut(sm.getShortcut("edit.undo"));
    if (redoAct) redoAct->setShortcut(sm.getShortcut("edit.redo"));
    if (prefAct) prefAct->setShortcut(sm.getShortcut("edit.preferences"));
    commandSearchAct->setShortcut(sm.getShortcut("view.commands"));
    if (playPauseAct) playPauseAct->setShortcut(sm.getShortcut("playback.toggle"));
    if (jumpStartAct) jumpStartAct->setShortcut(sm.getShortcut("playback.jump_start"));
    if (jumpEndAct) jumpEndAct->setShortcut(sm.getShortcut("playback.jump_end"));
    if (stepFwdAct) stepFwdAct->setShortcut(sm.getShortcut("playback.step_fwd"));
    if (stepBackAct) stepBackAct->setShortcut(sm.getShortcut("playback.step_back"));
    if (markInAct) markInAct->setShortcut(sm.getShortcut("playback.mark_in"));
    if (markOutAct) markOutAct->setShortcut(sm.getShortcut("playback.mark_out"));
    if (clearInOutAct) clearInOutAct->setShortcut(sm.getShortcut("playback.clear_inout"));
    if (zoomInAct) zoomInAct->setShortcut(sm.getShortcut("view.zoom_in"));
    if (zoomOutAct) zoomOutAct->setShortcut(sm.getShortcut("view.zoom_out"));
    if (zoomFitAct) zoomFitAct->setShortcut(sm.getShortcut("view.zoom_fit"));
    if (cutSelectionAct) cutSelectionAct->setShortcut(sm.getShortcut("edit.cut_selection"));
    if (copyAct) copyAct->setShortcut(sm.getShortcut("edit.copy"));
    if (pasteAct) pasteAct->setShortcut(sm.getShortcut("edit.paste"));
    if (duplicateAct) duplicateAct->setShortcut(sm.getShortcut("edit.duplicate"));
    if (selectAllAct) selectAllAct->setShortcut(sm.getShortcut("edit.select_all"));
    if (deselectAct) deselectAct->setShortcut(sm.getShortcut("edit.deselect"));
    if (nudgeLeftAct) nudgeLeftAct->setShortcut(sm.getShortcut("edit.nudge_left"));
    if (nudgeRightAct) nudgeRightAct->setShortcut(sm.getShortcut("edit.nudge_right"));
    if (linkAct) linkAct->setShortcut(sm.getShortcut("edit.link"));
    if (unlinkAct) unlinkAct->setShortcut(sm.getShortcut("edit.unlink"));
    if (speedAct) speedAct->setShortcut(sm.getShortcut("edit.speed"));
    if (clipAudioAct) clipAudioAct->setShortcut(sm.getShortcut("edit.clip_audio"));
    if (addMarkerAct) addMarkerAct->setShortcut(sm.getShortcut("marker.add"));
    if (nextMarkerAct) nextMarkerAct->setShortcut(sm.getShortcut("marker.next"));
    if (prevMarkerAct) prevMarkerAct->setShortcut(sm.getShortcut("marker.previous"));
    if (clearMarkersAct) clearMarkersAct->setShortcut(sm.getShortcut("marker.clear"));
    const std::pair<QAction*, const char*> premiereKeys[] = {
        {selectionToolAct, "tool.selection"}, {razorToolAct, "tool.razor"}, {snapAct, "view.snap"},
        {rippleToolAct, "tool.ripple"}, {rollingToolAct, "tool.rolling"}, {slipToolAct, "tool.slip"},
        {slideToolAct, "tool.slide"}, {rateStretchToolAct, "tool.rate_stretch"},
        {trackSelectForwardToolAct, "tool.track_select_forward"}, {trackSelectBackwardToolAct, "tool.track_select_backward"},
        {handToolAct, "tool.hand"}, {zoomToolAct, "tool.zoom"}, {pasteInsertAct, "edit.paste_insert"},
        {extendEditAct, "edit.extend_edit"}, {moveUpAct, "edit.move_up"}, {moveDownAct, "edit.move_down"},
        {groupAct, "edit.group"}, {ungroupAct, "edit.ungroup"},
        {frameHoldAct, "edit.frame_hold"}, {insertFrameHoldAct, "edit.insert_frame_hold"}, {audioGainAct, "edit.audio_gain"},
        {linkedSelectionAct, "view.linked_selection"}, {rippleDeleteAct, "edit.ripple_delete"},
        {enableClipAct, "edit.enable_clip"}, {addEditAllAct, "edit.add_edit_all"},
        {rippleTrimPrevAct, "edit.ripple_trim_prev"}, {rippleTrimNextAct, "edit.ripple_trim_next"},
        {liftAct, "edit.lift"}, {extractAct, "edit.extract"}, {pasteAttributesAct, "edit.paste_attributes"},
        {removeAttributesAct, "edit.remove_attributes"}, {stepFwd5Act, "playback.step_fwd5"},
        {stepBack5Act, "playback.step_back5"}, {nextEditAct, "playback.next_edit"}, {prevEditAct, "playback.prev_edit"},
        {markClipAct, "playback.mark_clip"}, {markSelectionAct, "playback.mark_selection"},
        {goToInAct, "playback.goto_in"}, {goToOutAct, "playback.goto_out"}, {exportFrameAct, "file.export_frame"},
        {shuttleLeftAct, "playback.shuttle_left"}, {shuttleStopAct, "playback.shuttle_stop"},
        {shuttleRightAct, "playback.shuttle_right"},
    };
    for (const auto& [action, id] : premiereKeys) {
        if (action) action->setShortcut(sm.getShortcut(id));
    }
    for (QAction* action : findChildren<QAction*>()) {
        const QString id = action->property("shortcutId").toString();
        if (!id.isEmpty()) action->setShortcut(sm.getShortcut(id));
    }
    refreshShortcutHints();
}

void MainWindow::createMenus() {
    QMenu* fileMenu = menuBar()->addMenu("&File");
    fileMenu->addAction("&New Project", this, &MainWindow::newProject)->setProperty("shortcutId", "file.new_project");
    fileMenu->addAction(openAct);
    fileMenu->addAction(importAct);
    fileMenu->addAction("Import Premiere Pro Project…", this, [this] { importPremiereProject(); })
        ->setObjectName("importPremiereAction");
    fileMenu->addAction(saveAct);
    saveAsAct->setProperty("shortcutId", "file.save_as");
    fileMenu->addAction(saveAsAct);
    fileMenu->addAction(exportAct);
    fileMenu->addAction(exportFrameAct);
    fileMenu->addSeparator();
    QMenu* newItemMenu = fileMenu->addMenu("New");
    newItemMenu->setObjectName("newItemMenu");
    newTextAct = newItemMenu->addAction("Text", this, [this] { addGeneratorClip(Generators::kText, {}); });
    newTextAct->setObjectName("newTextAction");
    newItemMenu->addAction("Color Matte…", this, [this] { addColorMatte(); })->setObjectName("newColorMatteAction");
    newItemMenu->addAction("Black Video", this, [this] {
        QJsonObject settings;
        settings["color"] = "#000000";
        addGeneratorClip(Generators::kColor, settings);
    })->setObjectName("newBlackVideoAction");
    newItemMenu->addAction("Bars", this, [this] { addGeneratorClip(Generators::kBars, {}); })->setObjectName("newBarsAction");
    newItemMenu->addAction("Counting Leader", this, [this] { addGeneratorClip(Generators::kCountdown, {}); })
        ->setObjectName("newCountdownAction");
    QMenu* shapeMenu = newItemMenu->addMenu("Shape");
    shapeMenu->setObjectName("newShapeMenu");
    for (const auto& [label, kind, name] : {std::tuple<const char*, const char*, const char*>{"Rectangle", "rectangle", "newRectangleAction"},
                                            {"Rounded Rectangle", "rounded", "newRoundedRectangleAction"},
                                            {"Ellipse", "ellipse", "newEllipseAction"}}) {
        const QString shapeKind = QString::fromLatin1(kind);
        shapeMenu->addAction(label, this, [this, shapeKind] {
            QJsonObject settings;
            settings["shape"] = shapeKind;
            addGeneratorClip(Generators::kShape, settings);
        })->setObjectName(name);
    }
    auto* sceneAct = newItemMenu->addAction("3D Scene", this, [this] {
        Spatial::Scene scene = Spatial::Scene::starter();
        scene.add(Spatial::ObjectType::Mesh, "cube", "Cube").values[Spatial::PositionY] = 0.5;
        addSpatialScene(std::move(scene));
    });
    sceneAct->setObjectName("newSpatialAction");
    newItemMenu->addSeparator();
    auto* adjustment = newItemMenu->addAction("Adjustment Layer", this, [this] { addGeneratorClip(Generators::kAdjustment, {}); });
    adjustment->setObjectName("newAdjustmentAction");
    adjustment->setProperty("shortcutId", "file.adjustment");
    fileMenu->addSeparator();
    fileMenu->addAction("Import Captions (SRT)…", this, [this] { importCaptions(); })->setObjectName("importCaptionsAction");
    fileMenu->addAction("Export Captions (SRT)…", this, [this] { exportCaptions(); })->setObjectName("exportCaptionsAction");
    fileMenu->addAction("Export EDL (CMX 3600)…", this, [this] { exportEdl(); })->setObjectName("exportEdlAction");
    fileMenu->addAction("Export Markers (CSV)…", this, [this] { exportMarkers(); })->setObjectName("exportMarkersAction");
    fileMenu->addSeparator();
    fileMenu->addAction("Exit", this, &QWidget::close);

    QMenu* editMenu = menuBar()->addMenu("&Edit");
    editMenu->addAction(undoAct);
    editMenu->addAction(redoAct);
    editMenu->addSeparator();
    editMenu->addAction(cutSelectionAct);
    editMenu->addAction(copyAct);
    editMenu->addAction(pasteAct);
    editMenu->addAction(pasteInsertAct);
    editMenu->addAction(duplicateAct);
    editMenu->addAction(deleteAct);
    editMenu->addAction(rippleDeleteAct);
    editMenu->addSeparator();
    editMenu->addAction(cutAct);
    editMenu->addAction(addEditAllAct);
    auto* trimMenu = editMenu->addMenu("Move and Trim");
    trimMenu->addAction(moveUpAct);
    trimMenu->addAction(moveDownAct);
    trimMenu->addAction(nudgeLeftAct);
    trimMenu->addAction(nudgeRightAct);
    trimMenu->addAction("Move Selection to Time…", this, &MainWindow::positionSelection)->setObjectName("positionSelection");
    trimMenu->addSeparator();
    trimMenu->addAction(extendEditAct);
    trimMenu->addAction(rippleTrimPrevAct);
    trimMenu->addAction(rippleTrimNextAct);
    trimMenu->addAction(liftAct);
    trimMenu->addAction(extractAct);
    auto* clipMenu = editMenu->addMenu("Clip");
    clipMenu->addAction(enableClipAct);
    clipMenu->addAction(speedAct);
    clipMenu->addAction(audioGainAct);
    clipMenu->addAction(clipAudioAct);
    clipMenu->addSeparator();
    clipMenu->addAction(frameHoldAct);
    clipMenu->addAction(insertFrameHoldAct);
    clipMenu->addAction(pasteAttributesAct);
    clipMenu->addAction(removeAttributesAct);
    editMenu->addSeparator();
    editMenu->addAction(linkAct);
    editMenu->addAction(unlinkAct);
    editMenu->addAction(groupAct);
    editMenu->addAction(ungroupAct);
    editMenu->addSeparator();
    editMenu->addAction("Select Clip at Playhead", this, &MainWindow::selectAtPlayhead)
        ->setProperty("shortcutId", "edit.select_at_playhead");
    editMenu->addAction(selectAllAct);
    editMenu->addAction(deselectAct);
    editMenu->addSeparator();
    editMenu->addAction(prefAct);

    QMenu* playbackMenu = menuBar()->addMenu("&Playback");
    playbackMenu->addAction("Go to Timecode", this, [this] {
        timecodeLabel->setFocus(Qt::ShortcutFocusReason);
        timecodeLabel->selectAll();
    })->setProperty("shortcutId", "playback.timecode");
    playbackMenu->addAction(playPauseAct);
    playbackMenu->addAction(shuttleLeftAct);
    playbackMenu->addAction(shuttleStopAct);
    playbackMenu->addAction(shuttleRightAct);
    playbackMenu->addAction(stepBackAct);
    playbackMenu->addAction(stepFwdAct);
    playbackMenu->addAction(stepBack5Act);
    playbackMenu->addAction(stepFwd5Act);
    playbackMenu->addAction(prevEditAct);
    playbackMenu->addAction(nextEditAct);
    playbackMenu->addAction(jumpStartAct);
    playbackMenu->addAction(jumpEndAct);
    playbackMenu->addSeparator();
    playbackMenu->addAction(markInAct);
    playbackMenu->addAction(markOutAct);
    playbackMenu->addAction(markClipAct);
    playbackMenu->addAction(markSelectionAct);
    playbackMenu->addAction(goToInAct);
    playbackMenu->addAction(goToOutAct);
    playbackMenu->addAction(clearInOutAct);

    QMenu* toolsMenu = menuBar()->addMenu("&Tools");
    toolsMenu->addAction(selectionToolAct);
    toolsMenu->addAction(razorToolAct);
    toolsMenu->addAction(rippleToolAct);
    toolsMenu->addAction(rollingToolAct);
    toolsMenu->addAction(slipToolAct);
    toolsMenu->addAction(slideToolAct);
    toolsMenu->addAction(rateStretchToolAct);
    toolsMenu->addAction(trackSelectForwardToolAct);
    toolsMenu->addAction(trackSelectBackwardToolAct);
    toolsMenu->addAction(handToolAct);
    toolsMenu->addAction(zoomToolAct);
    toolsMenu->addSeparator();
    toolsMenu->addAction(snapAct);
    toolsMenu->addAction(linkedSelectionAct);

    QMenu* sequenceMenu = menuBar()->addMenu("&Sequence");
    QAction* sequenceSettingsAct = sequenceMenu->addAction("Sequence Settings…", this, &MainWindow::openSequenceSettings);
    sequenceSettingsAct->setObjectName("sequenceSettingsAction");
    sequenceMenu->addSeparator();
    auto* preRender = sequenceMenu->addAction("Pre-render Stacked Clips", this, [this] { renderStackedClips(false); });
    preRender->setObjectName("preRenderStackedClips");
    preRender->setProperty("shortcutId", "sequence.prerender");
    preRender->setStatusTip("Cache overlapping video layers between In and Out, or across the whole sequence.");
    clearStackAct = sequenceMenu->addAction("Clear Stacked Previews", this, [this] {
        clearStackPreviews();
        statusBar()->showMessage("Stacked previews cleared.", 3000);
    });
    clearStackAct->setObjectName("clearStackPreviews");
    clearStackAct->setEnabled(false);
    sequenceMenu->addSeparator();
    sequenceMenu->addAction("Add Video Track", this, [this] { trackControl->newVideoTrackRequested(); })
        ->setProperty("shortcutId", "sequence.video_track");
    sequenceMenu->addAction("Add Audio Track", this, [this] { trackControl->newAudioTrackRequested(); })
        ->setProperty("shortcutId", "sequence.audio_track");
    sequenceMenu->addSeparator();
    defaultTransitionAct = sequenceMenu->addAction("Apply Default Video Transition", this, [this] { applyDefaultTransition(); });
    defaultTransitionAct->setObjectName("defaultTransitionAction");
    defaultAudioTransitionAct = sequenceMenu->addAction("Apply Default Audio Transition", this, [this] { applyDefaultAudioTransition(); });
    defaultAudioTransitionAct->setObjectName("defaultAudioTransitionAction");
    defaultAudioTransitionAct->setToolTip("A Constant Power crossfade at the audio edit nearest the playhead.");
    sequenceMenu->addSeparator();
    sequenceMenu->addAction("Delete Empty Tracks", this, [this] {
        auto& tracks = Project::instance().getTracks();
        std::vector<TimelineTrack> trimmed = tracks;
        const int removed = TimelineEdit::deleteEmptyTracks(trimmed);
        if (removed == 0) {
            statusBar()->showMessage("No empty tracks to delete (locked tracks are kept).", 3000);
            return;
        }
        AppState::instance().pushUndoState("Delete Empty Tracks");
        tracks = std::move(trimmed);
        refreshTrackList();
        afterTimelineEdit();
        statusBar()->showMessage(QString("Deleted %1 empty track%2.").arg(removed).arg(removed == 1 ? "" : "s"), 3000);
    })->setObjectName("deleteEmptyTracksAction");
    sequenceMenu->addSeparator();
    insertAct = sequenceMenu->addAction("Insert (Source In to Out at the playhead)", this, [this] { sourceEdit(true); });
    insertAct->setObjectName("insertAction");
    overwriteAct = sequenceMenu->addAction("Overwrite (Source In to Out at the playhead)", this, [this] { sourceEdit(false); });
    overwriteAct->setObjectName("overwriteAction");
    auto* replace = sequenceMenu->addAction("Replace from Source Monitor", this, &MainWindow::replaceFromSource);
    replace->setObjectName("replaceFromSourceAction");
    replace->setToolTip("Use the marked footage for the selected clip and its linked streams. Keep timing and effects.");
    matchFrameAct = sequenceMenu->addAction("Match Frame", this, [this] { matchFrame(); });
    matchFrameAct->setObjectName("matchFrameAction");
    sequenceMenu->addAction(addEditAllAct);
    sequenceMenu->addAction(liftAct);
    sequenceMenu->addAction(extractAct);
    sequenceMenu->addSeparator();
    sequenceMenu->addAction("Previous Gap", this, [this] { goToGap(-1); })->setObjectName("previousGapAction");
    sequenceMenu->addAction("Next Gap", this, [this] { goToGap(1); })->setObjectName("nextGapAction");
    sequenceMenu->addAction("Close Gap at Playhead", this, [this] { goToGap(0); })->setObjectName("closeGapAction");
    sequenceMenu->addSeparator();
    sequenceMenu->addAction(snapAct);
    sequenceMenu->addAction(linkedSelectionAct);

    QMenu* markerMenu = menuBar()->addMenu("&Markers");
    markerMenu->addAction(addMarkerAct);
    markerMenu->addAction(nextMarkerAct);
    markerMenu->addAction(prevMarkerAct);
    markerMenu->addSeparator();
    markerMenu->addAction(clearMarkersAct);

    QMenu* effectsMenu = menuBar()->addMenu("&Effects");
    auto* browse = effectsMenu->addAction("Browse Effects and Transitions", this, &MainWindow::showEffectsLibrary);
    browse->setProperty("shortcutId", "view.effects");
    browse->setProperty("panelTarget", "panelEffects");
    const auto panelAction = [this](QMenu* menu, const QString& label, const QString& id, const char* binding) {
        auto* action = menu->addAction(label, this, [this, id] {
            revealPanel(id);
            if (id == "panelTimeline") timelinePanel->setFocus(Qt::ShortcutFocusReason);
        });
        action->setProperty("shortcutId", binding);
        action->setProperty("panelTarget", id);
    };
    panelAction(effectsMenu, "Show Active Effects", "panelActiveEffects", "view.active_effects");
    panelAction(effectsMenu, "Open Effect Controls", "panelEffectControls", "view.effect_controls");
    panelAction(effectsMenu, "Open Inspector", "panelInspector", "view.inspector");
    effectsMenu->addSeparator();
    effectsMenu->addAction("Save Effect Stack Preset…", this, [this] { chooseStackPreset(true); })
        ->setObjectName("saveEffectStack");
    effectsMenu->addAction("Apply Effect Stack Preset…", this, [this] { chooseStackPreset(false); })
        ->setObjectName("applyEffectStack");
    effectsMenu->addSeparator();
    effectsMenu->addAction("Reload Plugins", this, [this]() {
        if (!PluginManager::instance().reload()) {
            statusBar()->showMessage("Can't read the plugins folder. Keeping the current effects. Check the folder and try again.", 6000);
            return;
        }
        clearStackPreviews();
        glWidget->invalidatePluginShaders();
        updateEffectsState();
        scheduleEditPreview();
        statusBar()->showMessage("Plugins reloaded.", 2000);
    });

    QMenu* viewMenu = menuBar()->addMenu("&View");
    panelAction(viewMenu, "Focus Timeline", "panelTimeline", "view.timeline");
    auto* advanced = viewMenu->addMenu("Advanced");
    QAction* verboseLogsAct = advanced->addAction("Verbose Logs");
    verboseLogsAct->setCheckable(true);
    verboseLogsAct->setChecked(AppLogging::enabled());
    connect(verboseLogsAct, &QAction::toggled, this, [](bool enabled) {
        AppLogging::setEnabled(enabled);
    });

    QAction* asyncDecodeAct = advanced->addAction("Async Video Decode");
    asyncDecodeAct->setCheckable(true);
    asyncDecodeAct->setChecked(true);
    connect(asyncDecodeAct, &QAction::toggled, this, [](bool enabled) {
        VideoEngine::instance().setAsyncDecodeEnabled(enabled);
    });

    QMenu* rendererMenu = advanced->addMenu("Rendering Engine");
    QActionGroup* rendererGroup = new QActionGroup(rendererMenu);
    rendererGroup->setExclusive(true);
    QAction* compatibilityRenderer = rendererMenu->addAction("Compatibility OpenGL");
    compatibilityRenderer->setCheckable(true);
    rendererGroup->addAction(compatibilityRenderer);
    QAction* pipelinedRenderer = rendererMenu->addAction("Pipelined OpenGL (Experimental)");
    pipelinedRenderer->setCheckable(true);
    pipelinedRenderer->setChecked(true);
    rendererGroup->addAction(pipelinedRenderer);
    connect(compatibilityRenderer, &QAction::triggered, this, [this] {
        glWidget->setRendererBackend(RenderBackendKind::OpenGLCompatibility);
        statusBar()->showMessage("Compatibility OpenGL renderer enabled", 2500);
    });
    connect(pipelinedRenderer, &QAction::triggered, this, [this] {
        glWidget->setRendererBackend(RenderBackendKind::OpenGLPipelined);
        statusBar()->showMessage("Pipelined OpenGL renderer enabled", 2500);
    });

    QAction* duplicateFramesAct = viewMenu->addAction("Show Duplicate Frame Markers");
    duplicateFramesAct->setObjectName("duplicateFramesAction");
    duplicateFramesAct->setCheckable(true);
    duplicateFramesAct->setToolTip("A coloured stripe under parts of video clips whose footage another clip also uses.");
    duplicateFramesAct->setChecked(QSettings().value("Timeline/DuplicateFrames", false).toBool());
    connect(duplicateFramesAct, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue("Timeline/DuplicateFrames", on);
        if (timelinePanel) timelinePanel->setShowDuplicateFrames(on);
    });
    if (timelinePanel) timelinePanel->setShowDuplicateFrames(duplicateFramesAct->isChecked());
    QMenu* guidesMenu = viewMenu->addMenu("Guide Overlay");
    QActionGroup* guideGroup = new QActionGroup(guidesMenu);
    guideGroup->setExclusive(true);
    const std::vector<std::pair<QString, GLWidget::GuideOverlay>> guides = {
        {"No Guides", GLWidget::GuideOverlay::None},
        {"Center Cross", GLWidget::GuideOverlay::Center},
        {"Rule of Thirds", GLWidget::GuideOverlay::RuleOfThirds},
        {"Title / Action Safe Areas", GLWidget::GuideOverlay::SafeAreas},
        {"8 × 8 Alignment Grid", GLWidget::GuideOverlay::Grid},
    };
    for (const auto& [label, guide] : guides) {
        QAction* action = guidesMenu->addAction(label);
        action->setCheckable(true);
        action->setChecked(guide == GLWidget::GuideOverlay::None);
        guideGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, guide] {
            glWidget->setGuideOverlay(guide);
        });
    }

    QMenu* thumbnailsMenu = viewMenu->addMenu("Video Thumbnails");
    auto* thumbnailGroup = new QActionGroup(thumbnailsMenu);
    thumbnailGroup->setExclusive(true);
    const int savedThumbnails = QSettings().value("Timeline/Thumbnails", 3).toInt();
    const std::pair<QString, int> thumbnailModes[] = {
        {"Off", 0}, {"Head", 1}, {"Head and Tail", 2}, {"Continuous", 3},
    };
    for (const auto& [label, mode] : thumbnailModes) {
        QAction* action = thumbnailsMenu->addAction(label);
        action->setCheckable(true);
        action->setChecked(mode == savedThumbnails);
        thumbnailGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, mode] { setThumbnailMode(mode); });
    }

    viewMenu->addSeparator();
    viewMenu->addAction(zoomInAct);
    viewMenu->addAction(zoomOutAct);
    viewMenu->addAction(zoomFitAct);
    viewMenu->addAction("Fit Selected Clips", this, [this] {
        if (!timelinePanel->fitSelection()) statusBar()->showMessage("Select clips to fit in the timeline.", 2500);
    })->setObjectName("fitSelection");
    viewMenu->addAction("Zoom to Playhead", this, [this] { timelinePanel->zoomPlayhead(false); });
    viewMenu->addAction("Frame-Level Zoom", this, [this] { timelinePanel->zoomPlayhead(true); });

    createWindowMenu();

    QMenu* helpMenu = menuBar()->addMenu("&Help");
    helpMenu->addAction("Quick Start", this, &MainWindow::showQuickStart)->setProperty("shortcutId", "help.quick_start");
    helpMenu->addAction(commandSearchAct);
    helpMenu->addAction("Keyboard Shortcuts…", this, [this] { openPreferences("Shortcuts"); })
        ->setProperty("shortcutId", "view.shortcuts");
    helpMenu->addSeparator();
    helpMenu->addAction("Open Log Folder", this, [this] {
        const QString log = AppLogging::logFilePath();
        if (log.isEmpty() || !QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(log).absolutePath()))) {
            statusBar()->showMessage("Z could not open its log folder.", 6000);
        }
    });
    helpMenu->addAction("Check for Updates…", this, [this] { checkForUpdates(true); });
    helpMenu->addAction("&About Z…", this, [this] {
        QMessageBox::about(this, "About Z",
            "<h2>Z Video Editor</h2>"
            "<p>Version " + StartupProgress::displayVersion().toHtmlEscaped() + "</p>"
            "<p>Made for experimental video art.</p>"
            "<p>Free software under the GNU General Public License v3. "
            "Built with Qt, FFmpeg, OpenCV, PortAudio and SQLite.</p>"
            "<p><a href='https://z.codezey.dev'>z.codezey.dev</a></p>");
    });

    VideoEngine::instance().setAsyncDecodeEnabled(true);
    auto* mainToolBar = new EditorToolbar(this);
    addToolBar(mainToolBar);
    mainToolBar->setObjectName("mainToolBar");
    mainToolBar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    const auto shortcutButton = [mainToolBar](QAction* action, const QString& label, const QString& name) {
        action->setIconText(label);
        mainToolBar->addAction(action);
        if (auto* button = mainToolBar->widgetForAction(action)) {
            button->setObjectName(name);
            button->setAccessibleName(label);
        }
    };
    shortcutButton(importAct, "Import", "quickImport");
    shortcutButton(saveAct, "Save", "quickSave");
    mainToolBar->addSeparator();
    shortcutButton(undoAct, "Undo", "quickUndo");
    shortcutButton(redoAct, "Redo", "quickRedo");
    mainToolBar->addSeparator();
    monitorZoomCombo = new FocusWheel<QComboBox>(this);
    mainToolBar->addCaption(" Zoom ", monitorZoomCombo);
    monitorZoomCombo->setObjectName("monitorZoomCombo");
    monitorZoomCombo->setAccessibleName("Program monitor zoom");
    for (int level : ProgramMonitor::zoomLevels()) {
        monitorZoomCombo->addItem(ProgramMonitor::zoomLabel(level), level);
    }
    const auto updateZoomTip = [this] {
        if (!monitorZoomCombo || !programMonitor) return;
        const QSize source = programMonitor->sourceSize();
        monitorZoomCombo->setToolTip(QString("Program monitor zoom. Fit shows the whole picture at its own aspect ratio "
                                             "(now %1% of %2x%3); a percentage shows it at that size of the footage.")
                                         .arg(std::lround(programMonitor->effectiveZoom() * 100.0))
                                         .arg(source.width()).arg(source.height()));
    };
    connect(programMonitor, &ProgramMonitor::displayChanged, this, updateZoomTip);
    connect(monitorZoomCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        const int level = monitorZoomCombo->itemData(index).toInt();
        programMonitor->setZoom(level);
        QSettings().setValue("Monitor/Zoom", level);
    });
    connect(programMonitor, &ProgramMonitor::zoomChanged, this, [this](int level) {
        const int index = monitorZoomCombo->findData(level);
        if (index >= 0 && index != monitorZoomCombo->currentIndex()) monitorZoomCombo->setCurrentIndex(index);
    });
    {
        const int savedZoom = QSettings().value("Monitor/Zoom", ProgramMonitor::kFit).toInt();
        const int index = std::max(0, monitorZoomCombo->findData(savedZoom));
        monitorZoomCombo->setCurrentIndex(index);
        programMonitor->setZoom(monitorZoomCombo->itemData(index).toInt());
    }
    updateZoomTip();
    mainToolBar->addWidget(monitorZoomCombo);
    playbackQualityControl = new FocusWheel<QComboBox>(this);
    mainToolBar->addCaption(" Preview ", playbackQualityControl);
    playbackQualityControl->setAccessibleName("Preview quality");
    playbackQualityControl->setToolTip("Full, Half and Quarter set the decode resolution. Adaptive adjusts the effects and compositing resolution during playback. Export is unchanged.");
    playbackQualityControl->addItem("100% (Full)", 1);
    playbackQualityControl->addItem("50% (Half)", 2);
    playbackQualityControl->addItem("25% (Quarter)", 4);
    playbackQualityControl->addItem("Adaptive", 0);
    const int playbackScale = PreferencesDialog::getDefaultPlaybackQuality();
    playbackQualityControl->setCurrentIndex(std::max(0, playbackQualityControl->findData(playbackScale)));
    connect(playbackQualityControl, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onPlaybackQualityChanged);
    mainToolBar->addWidget(playbackQualityControl);
    mainToolBar->addSeparator();
    fpsOverlayAction = mainToolBar->addAction("Show FPS Overlay");
    fpsOverlayAction->setIconText("FPS");
    fpsOverlayAction->setToolTip("Show frame rate, render time and cache size on the preview");
    fpsOverlayAction->setCheckable(true);
    fpsOverlayAction->setChecked(PreferencesDialog::getDefaultFpsOverlay());
    connect(fpsOverlayAction, &QAction::toggled, this, &MainWindow::onToggleFpsOverlay);
    onToggleFpsOverlay(fpsOverlayAction->isChecked());
    auto* space = new QWidget(mainToolBar);
    space->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    mainToolBar->addWidget(space);
    shortcutButton(commandSearchAct, "Find commands", "quickFind");
    shortcutButton(exportAct, "Export", "quickExport");
    mainToolBar->setSearchAction(commandSearchAct);
}

void MainWindow::refreshTrackList() {
    if (trackControl) {
        trackControl->populateTracks(Project::instance().getTracks());
        if (timelinePanel && !selectedClipId.isEmpty() && timelinePanel->primaryClip() == selectedClipId.toStdString()) {
            const int row = timelinePanel->getSelectedTrackIndex();
            if (row >= 0) trackControl->selectTrack(row);
        }
        if (timelinePanel) timelinePanel->setSelectedTrack(trackControl->getSelectedTrack());
    }
    if (audioMixerPanel) audioMixerPanel->refresh();
    refreshSelectionControls();
    refreshLibraryTarget();
    updateEditingContext();
    // which media the sequence uses may have changed
    refreshProjectPanel();
    refreshCustomMaskList();
}

void MainWindow::sortTrackClips(TimelineTrack& track) {
    const auto earlier = [](const ProjectClip& a, const ProjectClip& b) {
        if (a.timelineStart == b.timelineStart) return a.id < b.id;
        return a.timelineStart < b.timelineStart;
    };
    if (!std::is_sorted(track.clips.begin(), track.clips.end(), earlier)) {
        std::sort(track.clips.begin(), track.clips.end(), earlier);
    }
}

void MainWindow::selectTrackIndex(int index) {
    const auto& tracks = Project::instance().getTracks();
    if (tracks.empty()) {
        refreshActiveEffectsList();
        inspectorPanel->clearInspector();
        timelinePanel->update();
        return;
    }

    if (index < 0 || index >= static_cast<int>(tracks.size())) {
        index = 0;
    }

    if (trackControl) trackControl->selectTrack(index);
    timelinePanel->setSelectedTrack(index);

    refreshActiveEffectsList();
    timelinePanel->update();

    if (activeEffectsList && activeEffectsList->currentItem()) {
        onActiveEffectSelected(activeEffectsList->currentItem());
    } else {
        inspectorPanel->clearInspector();
    }
}

void MainWindow::selectClip(int trackIndex, int clipIndex) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return;
    auto& track = tracks[trackIndex];
    if (clipIndex < 0 || clipIndex >= static_cast<int>(track.clips.size())) return;

    const auto& clip = track.clips[clipIndex];
    if (timelinePanel && timelinePanel->primaryClip() != clip.id) {
        auto ids = timelinePanel->selectedClips();
        if (!ids.contains(clip.id)) {
            ids = TimelineEdit::expandGroups(tracks, {clip.id});
            if (timelinePanel->linkedSelection()) ids = TimelineEdit::expandLinked(tracks, ids);
        }
        timelinePanel->setSelection(ids, clip.id);
    }
    selectedClipId = QString::fromStdString(clip.id);
    if (trackControl) trackControl->selectTrack(trackIndex);
    if (timelinePanel) timelinePanel->setSelectedTrack(trackIndex);
    if (mediaPool) mediaPool->selectMedia(QString::fromStdString(clip.mediaId.empty() ? clip.id : clip.mediaId));
    refreshActiveEffectsList();
    refreshInspectorForSelectedEffect();
    showSelectionProperties();
}

void MainWindow::refreshInspectorForSelectedEffect() {
    if (activeEffectsList && activeEffectsList->currentItem()) {
        onActiveEffectSelected(activeEffectsList->currentItem());
    } else if (inspectorPanel) {
        inspectorPanel->clearInspector();
    }
}

const ProjectClip* MainWindow::clipAtTime(const TimelineTrack& track, double time) const {
    for (const auto& clip : track.clips) {
        const double endTime = clip.timelineStart + clip.sourceDuration;
        if (time >= clip.timelineStart && time < endTime) {
            return &clip;
        }
    }
    return nullptr;
}

ProjectClip* MainWindow::clipAtTime(TimelineTrack& track, double time) const {
    for (auto& clip : track.clips) {
        const double endTime = clip.timelineStart + clip.sourceDuration;
        if (time >= clip.timelineStart && time < endTime) {
            return &clip;
        }
    }
    return nullptr;
}

void MainWindow::moveSelectedTrack(int direction) {
    auto& tracks = Project::instance().getTracks();
    if (!trackControl || tracks.size() < 2) return;

    const int index = trackControl->getSelectedTrack();
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    const int target = index + (tracks[index].type == TimelineTrackType::Video ? -direction : direction);
    if (target < 0 || target >= static_cast<int>(tracks.size())) return;
    if (tracks[index].type != tracks[target].type || rejectIfTrackLocked(index) || rejectIfTrackLocked(target)) return;

    AppState::instance().pushUndoState("Reorder tracks");
    std::swap(tracks[index], tracks[target]);
    refreshTrackList();
    selectTrackIndex(target);
    onTimelineScrubbed(currentPlayhead);
}

bool MainWindow::rejectIfTrackLocked(int trackIndex) {
    const auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || !tracks[trackIndex].locked) return false;
    if (statusBar()) statusBar()->showMessage(
        QString("Track \"%1\" is locked. Unlock it to edit.").arg(QString::fromStdString(tracks[trackIndex].name)), 3000);
    return true;
}

void MainWindow::toggleSelectedTrackHidden() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    if (tracks[index].type == TimelineTrackType::Audio) {
        if (statusBar()) statusBar()->showMessage("Only video tracks can be hidden.", 2500);
        return;
    }
    AppState::instance().pushUndoState();
    tracks[index].hidden = !tracks[index].hidden;
    refreshTrackList();
    trackControl->selectTrack(index);
    if (timelinePanel) timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::toggleSelectedTrackLocked() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    AppState::instance().pushUndoState(tracks[index].locked ? "Unlock track" : "Lock track");
    tracks[index].locked = !tracks[index].locked;
    refreshTrackList();
    trackControl->selectTrack(index);
    refreshActiveEffectsList();
    if (timelinePanel) timelinePanel->update();
}

void MainWindow::toggleSelectedTrackMuted() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    AppState::instance().pushUndoState();
    tracks[index].muted = !tracks[index].muted;
    refreshTrackList();
    trackControl->selectTrack(index);
    if (timelinePanel) timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
    if (statusBar()) statusBar()->showMessage(tracks[index].muted ? "Track muted." : "Track unmuted.", 2000);
}

void MainWindow::toggleSelectedTrackSolo() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    AppState::instance().pushUndoState();
    tracks[index].solo = !tracks[index].solo;
    refreshTrackList();
    trackControl->selectTrack(index);
    if (timelinePanel) timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
    if (statusBar()) {
        statusBar()->showMessage(tracks[index].solo ? "Track soloed: only soloed tracks are heard." : "Solo off.", 2500);
    }
}

void MainWindow::renameSelectedTrack() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (rejectIfTrackLocked(index)) return;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, "Rename Track", "Name:", QLineEdit::Normal,
        QString::fromStdString(tracks[index].name), &ok).trimmed();
    if (!ok || name.isEmpty() || name.toStdString() == tracks[index].name) return;
    AppState::instance().pushUndoState();
    tracks[index].name = name.toStdString();
    refreshTrackList();
    trackControl->selectTrack(index);
    if (timelinePanel) timelinePanel->update();
}

void MainWindow::setSelectedTrackColor(const std::string& hex) {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (rejectIfTrackLocked(index)) return;
    if (index < 0 || index >= static_cast<int>(tracks.size()) || tracks[index].color == hex) return;
    AppState::instance().pushUndoState();
    tracks[index].color = hex;
    refreshTrackList();
    trackControl->selectTrack(index);
    if (timelinePanel) timelinePanel->update();
}

namespace {
QString markerTimeText(double seconds) {
    const int total = static_cast<int>(std::floor(std::max(0.0, seconds) * 100.0 + 0.5));
    return QString("%1:%2.%3").arg(total / 6000, 2, 10, QChar('0')).arg((total / 100) % 60, 2, 10, QChar('0'))
        .arg(total % 100, 2, 10, QChar('0'));
}
} // namespace

void MainWindow::addMarkerAt(double time) {
    auto& markers = Project::instance().getMarkers();
    time = std::max(0.0, time);
    // pressing M on an existing marker opens it
    for (const auto& marker : markers) {
        if (std::abs(marker.time - time) < 1.0 / 60.0) {
            editMarker(QString::fromStdString(marker.id));
            return;
        }
    }
    TimelineMarker marker;
    marker.id = "marker_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toStdString();
    marker.time = time;
    int number = static_cast<int>(markers.size()) + 1;
    const auto nameTaken = [&markers](const std::string& name) {
        return std::any_of(markers.begin(), markers.end(), [&name](const TimelineMarker& m) { return m.name == name; });
    };
    while (nameTaken("Marker " + std::to_string(number))) ++number;
    marker.name = "Marker " + std::to_string(number);
    AppState::instance().pushUndoState("Add marker");
    const QString name = QString::fromStdString(marker.name);
    markers.push_back(std::move(marker));
    Project::instance().sortMarkers();
    if (timelinePanel) timelinePanel->update();
    if (statusBar()) {
        statusBar()->showMessage(QString("%1 added at %2. Double-click it to rename, recolor or add a comment.")
            .arg(name, markerTimeText(time)), 4000);
    }
}

void MainWindow::editMarker(const QString& markerId) {
    auto& markers = Project::instance().getMarkers();
    const std::string id = markerId.toStdString();
    const auto found = std::find_if(markers.begin(), markers.end(), [&id](const TimelineMarker& m) { return m.id == id; });
    if (found == markers.end()) return;
    const TimelineMarker original = *found;

    QDialog dialog(this);
    dialog.setWindowTitle("Marker");
    dialog.setObjectName("markerDialog");
    auto* form = new QFormLayout(&dialog);
    auto* nameEdit = new QLineEdit(QString::fromStdString(original.name), &dialog);
    nameEdit->setObjectName("markerName");
    auto* timeSpin = new FocusWheel<QDoubleSpinBox>(&dialog);
    timeSpin->setObjectName("markerTime");
    timeSpin->setDecimals(3);
    timeSpin->setRange(0.0, std::max(36000.0, original.time + 1.0));
    timeSpin->setSuffix(" s");
    timeSpin->setValue(original.time);
    auto* durationSpin = new FocusWheel<QDoubleSpinBox>(&dialog);
    durationSpin->setObjectName("markerDuration");
    durationSpin->setDecimals(3);
    durationSpin->setRange(0.0, 36000.0);
    durationSpin->setSuffix(" s");
    durationSpin->setSpecialValueText("None (point marker)");
    durationSpin->setToolTip("A duration makes this a range marker: a band on the ruler from its time to its out point.");
    durationSpin->setValue(original.duration);
    auto* colorCombo = new FocusWheel<QComboBox>(&dialog);
    colorCombo->setObjectName("markerColor");
    colorCombo->addItem(LabelUi::swatch(LabelUi::color(std::string(), Labels::kDefaultMarker)), "Default (Forest)", QString());
    for (const Labels::Label& label : Labels::kPalette) {
        colorCombo->addItem(LabelUi::swatch(QColor(label.hex)), label.name, QString::fromLatin1(label.hex));
    }
    const std::string originalColor = Labels::normalized(original.color);
    if (!originalColor.empty() && colorCombo->findData(QString::fromStdString(originalColor)) < 0) {
        colorCombo->addItem(LabelUi::swatch(QColor(QString::fromStdString(originalColor))), "Custom",
            QString::fromStdString(originalColor));
    }
    colorCombo->setCurrentIndex(std::max(0, colorCombo->findData(QString::fromStdString(originalColor))));
    auto* commentEdit = new QPlainTextEdit(QString::fromStdString(original.comment), &dialog);
    commentEdit->setObjectName("markerComment");
    commentEdit->setPlaceholderText("Notes for this point in the edit");
    commentEdit->setMaximumHeight(90);
    form->addRow("Name", nameEdit);
    form->addRow("Time", timeSpin);
    form->addRow("Duration", durationSpin);
    form->addRow("Color", colorCombo);
    form->addRow("Comment", commentEdit);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QPushButton* deleteButton = buttons->addButton("Delete Marker", QDialogButtonBox::DestructiveRole);
    bool deleteRequested = false;
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(deleteButton, &QPushButton::clicked, &dialog, [&dialog, &deleteRequested] {
        deleteRequested = true;
        dialog.accept();
    });
    form->addRow(buttons);
    nameEdit->selectAll();
    nameEdit->setFocus();
    if (dialog.exec() != QDialog::Accepted) return;

    // the marker list may have changed while the dialog was open
    const auto current = std::find_if(markers.begin(), markers.end(), [&id](const TimelineMarker& m) { return m.id == id; });
    if (current == markers.end()) return;
    if (deleteRequested) {
        AppState::instance().pushUndoState("Delete marker");
        markers.erase(current);
    } else {
        TimelineMarker edited = original;
        edited.name = nameEdit->text().trimmed().toStdString();
        edited.time = timeSpin->value();
        edited.duration = durationSpin->value();
        edited.color = colorCombo->currentData().toString().toStdString();
        edited.comment = commentEdit->toPlainText().toStdString();
        if (edited.name == original.name && std::abs(edited.time - original.time) < 1e-9 &&
            std::abs(edited.duration - original.duration) < 1e-9 &&
            edited.color == original.color && edited.comment == original.comment) return;
        AppState::instance().pushUndoState("Edit marker");
        *current = std::move(edited);
        Project::instance().sortMarkers();
    }
    if (timelinePanel) timelinePanel->update();
}

void MainWindow::jumpToMarker(int direction) {
    const auto& markers = Project::instance().getMarkers();
    if (markers.empty()) return;
    constexpr double kEpsilon = 1e-3;
    if (direction > 0) {
        for (const auto& marker : markers) {
            if (marker.time > currentPlayhead + kEpsilon) {
                onTimelineScrubbed(marker.time);
                return;
            }
        }
    } else {
        for (auto it = markers.rbegin(); it != markers.rend(); ++it) {
            if (it->time < currentPlayhead - kEpsilon) {
                onTimelineScrubbed(it->time);
                return;
            }
        }
    }
    if (statusBar()) statusBar()->showMessage(direction > 0 ? "No marker after the playhead." : "No marker before the playhead.", 2000);
}

void MainWindow::clearMarkers() {
    auto& markers = Project::instance().getMarkers();
    if (markers.empty()) return;
    AppState::instance().pushUndoState("Clear markers");
    const size_t count = markers.size();
    markers.clear();
    if (timelinePanel) timelinePanel->update();
    if (statusBar()) statusBar()->showMessage(QString("Cleared %1 marker(s). Undo restores them.").arg(count), 3000);
}

QString MainWindow::effectLabel(const AppliedEffect& effect) const {
    return effect.name.empty() ? effectDisplayNameForId(QString::fromStdString(effect.pluginId))
                               : QString::fromStdString(effect.name);
}

void MainWindow::renameEffect(const QString& instanceId) {
    auto* effects = activeEffects();
    if (!effects) return;
    const std::string id = instanceId.toStdString();
    const auto it = std::find_if(effects->begin(), effects->end(), [&id](const AppliedEffect& e) { return e.instanceId == id; });
    if (it == effects->end()) return;
    bool ok = false;
    const QString pluginName = effectDisplayNameForId(QString::fromStdString(it->pluginId));
    const QString name = QInputDialog::getText(this, "Rename Effect",
        QString("Name for this %1 (empty: its own name):").arg(pluginName), QLineEdit::Normal, effectLabel(*it), &ok).trimmed();
    if (!ok) return;
    const std::string stored = name == pluginName ? std::string() : name.toStdString();
    if (stored == it->name) return;
    AppState::instance().pushUndoState();
    it->name = stored;
    refreshActiveEffectsList();
}

void MainWindow::duplicateSelectedTrack() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    TimelineTrack copy = tracks[index];
    const int nextId = TrackLayout::nextId(tracks);
    copy.id = nextId;
    copy.name += " copy";
    copy.locked = false;
    copy.targeted = false;
    // share media, not clip, effect or link identities
    const std::string suffix = "_dup" + std::to_string(nextId);
    std::map<std::string, std::string> clipIds;
    for (auto& clip : copy.clips) {
        if (clip.mediaId.empty()) clip.mediaId = clip.id;
        clipIds[clip.id] = clip.id + suffix;
        clip.id += suffix;
        clip.linkId.clear();
        for (auto& effect : clip.effects) effect.instanceId += suffix;
        std::map<std::string, std::string> maskIds;
        for (auto& mask : clip.masks) {
            maskIds[mask.id] = mask.id + suffix;
            mask.id += suffix;
        }
        EffectMasks::renameMasks(clip.effects, maskIds);
    }
    for (auto& effect : copy.effects) effect.instanceId += suffix;
    for (auto& effect : copy.layerEffects) effect.instanceId += suffix;
    std::map<std::string, std::string> layerMaskIds;
    for (auto& mask : copy.layerMasks) {
        layerMaskIds[mask.id] = mask.id + suffix;
        mask.id += suffix;
    }
    EffectMasks::renameMasks(copy.layerEffects, layerMaskIds);
    for (auto& transition : copy.transitions) {
        transition.id += suffix;
        if (clipIds.count(transition.leftClipId)) transition.leftClipId = clipIds[transition.leftClipId];
        if (clipIds.count(transition.rightClipId)) transition.rightClipId = clipIds[transition.rightClipId];
    }
    AppState::instance().pushUndoState();
    tracks.insert(tracks.begin() + index + 1, std::move(copy));
    refreshTrackList();
    selectTrackIndex(index + 1);
    if (timelinePanel) timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
    if (statusBar()) statusBar()->showMessage("Track duplicated (it is in front of the original).", 3000);
}

bool MainWindow::confirmLargeRemoval(size_t count, bool track) {
    if (count < (track ? 10u : 25u)) return true;
    const QString question = track ? QString("Delete this track and its %1 clips?").arg(count)
                                   : QString("Delete %1 selected clips?").arg(count);
    QMessageBox box(QMessageBox::Warning, "Delete Clips", question, QMessageBox::Cancel, this);
    box.setInformativeText("You can undo this edit. Source files will not be deleted.");
    const auto* remove = box.addButton("Delete", QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    return box.clickedButton() == remove;
}

void MainWindow::deleteSelectedTrack() {
    auto& tracks = Project::instance().getTracks();
    if (!trackControl || tracks.empty()) return;
    const int index = trackControl->getSelectedTrack();
    if (index < 0 || index >= static_cast<int>(tracks.size()) || rejectIfTrackLocked(index)) return;
    const int id = tracks[index].id;
    if (!confirmLargeRemoval(tracks[index].clips.size(), true)) return;
    if (index >= static_cast<int>(tracks.size()) || tracks[index].id != id || tracks[index].locked) return;
    const auto before = visibleEditView();
    AppState::instance().pushUndoState("Delete track");
    tracks.erase(tracks.begin() + index);
    if (!activeClipId.isEmpty() && !TimelineEdit::clipById(tracks, activeClipId.toStdString())) {
        activeClipId.clear();
        activeFilePath.clear();
    }
    afterTimelineEdit(&before, ClipEdit::TrackLayout);
    selectTrackIndex(std::min(index, static_cast<int>(tracks.size()) - 1));
    statusBar()->showMessage("Track deleted. Undo restores its clips.", 2000);
}

std::set<std::string> MainWindow::currentSelection() const {
    const auto& tracks = Project::instance().getTracks();
    if (timelinePanel && !timelinePanel->selectedClips().empty()) {
        return TimelineEdit::existingOnly(tracks, timelinePanel->selectedClips());
    }
    if (!selectedClipId.isEmpty()) {
        const TimelineEdit::ClipIdSet primary{selectedClipId.toStdString()};
        return timelinePanel && !timelinePanel->linkedSelection() ? primary : TimelineEdit::expandLinked(tracks, primary);
    }
    return {};
}

void MainWindow::applySelection(const std::set<std::string>& ids, const std::string& primary) {
    if (timelinePanel) timelinePanel->setSelection(ids, primary);
    const std::string chosen = timelinePanel ? timelinePanel->primaryClip() : primary;
    const auto at = TimelineEdit::findClip(Project::instance().getTracks(), chosen);
    if (at) {
        selectClip(at.track, at.clip);
    } else {
        selectedClipId.clear();
        refreshActiveEffectsList();
    }
    if (pasteAct && timelinePanel) timelinePanel->setPasteAvailable(!clipClipboard.empty());
}

void MainWindow::syncSelectionAfterModelChange() {
    if (timelinePanel) timelinePanel->pruneSelection();
    if (!selectedClipId.isEmpty() && !TimelineEdit::clipById(Project::instance().getTracks(), selectedClipId.toStdString())) {
        selectedClipId.clear();
        if (inspectorPanel) inspectorPanel->clearInspector();
    }
}

void MainWindow::afterTimelineEdit(const EditView* before, ClipEdit edit) {
    if (!before) {
        for (auto& track : Project::instance().getTracks()) sortTrackClips(track);
    }
    updateTransitionStatusLabels();
    syncSelectionAfterModelChange();
    if (!before || edit == ClipEdit::TrackLayout) {
        refreshTrackList();
    } else if (edit == ClipEdit::Remove) {
        refreshProjectPanel();
    }
    refreshActiveEffectsList();
    if (timelinePanel) {
        timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
        timelinePanel->setPasteAvailable(!clipClipboard.empty());
        timelinePanel->update();
    }
    if (!before) {
        onTimelineScrubbed(currentPlayhead);
        updateStatusBar();
        return;
    }
    updateMonitorSourceSize({});
    if (!sourceMonitor || !sourceMonitor->isPlaying()) syncAudioTimeline();
    if (before->fps != sequenceFrameRate() && isPlaying) {
        playbackTimer->setInterval(PreviewPacing::wakeIntervalMs(sequenceFrameRate()));
    }
    if (before->transition || *before != visibleEditView()) scheduleEditPreview();
}

void MainWindow::runEditCommand(const QString& command) {
    if (command == "prerender_selection") {
        renderStackedClips(true);
        return;
    }
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    const auto rejectLocked = [&]() {
        if (!TimelineEdit::anyOnLockedTrack(tracks, selection)) return false;
        statusBar()->showMessage("A selected clip is on a locked track. Unlock the track to edit it.", 3500);
        return true;
    };
    const auto plural = [](size_t n) { return n == 1 ? QString("1 clip") : QString("%1 clips").arg(n); };

    if (command == "select_all") {
        std::set<std::string> all;
        for (const auto& track : tracks) {
            for (const auto& clip : track.clips) all.insert(clip.id);
        }
        applySelection(all, timelinePanel ? timelinePanel->primaryClip() : std::string());
        statusBar()->showMessage(QString("%1 selected.").arg(plural(all.size())), 2000);
        return;
    }
    if (command == "deselect") {
        applySelection({}, {});
        return;
    }
    if (command == "paste" || command == "paste_insert") {
        pasteClipboard(command == "paste_insert");
        return;
    }
    if (selection.empty()) {
        statusBar()->showMessage("Select one or more clips first.", 2500);
        return;
    }
    if (command == "copy" || command == "cut") {
        if (command == "cut" && rejectLocked()) return;
        clipClipboard = TimelineEdit::copyClips(tracks, selection);
        if (timelinePanel) timelinePanel->setPasteAvailable(true);
        if (command == "copy") {
            statusBar()->showMessage(QString("Copied %1.").arg(plural(clipClipboard.clips.size())), 2000);
            return;
        }
    }
    if (command == "delete" || command == "cut") {
        if (command == "delete" && (rejectLocked() || !confirmLargeRemoval(selection.size()))) return;
        const auto before = visibleEditView();
        const auto action = command == "cut" ? QStringLiteral("Cut") : QStringLiteral("Delete");
        AppState::instance().pushUndoState(action + " " + plural(selection.size()));
        const int removed = TimelineEdit::deleteClips(tracks, selection);
        if (selection.count(activeClipId.toStdString())) {
            activeClipId.clear();
            activeFilePath.clear();
        }
        selectedClipId.clear();
        if (timelinePanel) timelinePanel->setSelection({}, {});
        if (mediaPool) mediaPool->clearSelection();
        if (inspectorPanel) inspectorPanel->clearInspector();
        afterTimelineEdit(&before, ClipEdit::Remove);
        statusBar()->showMessage(QString(command == "cut" ? "Cut %1." : "Deleted %1.").arg(plural(removed)), 2000);
        return;
    }
    if (command == "duplicate") {
        if (rejectLocked()) return;
        AppState::instance().pushUndoState();
        const auto copies = TimelineEdit::duplicateClips(tracks, selection);
        afterTimelineEdit();
        applySelection(copies, copies.empty() ? std::string() : *copies.begin());
        statusBar()->showMessage(QString("Duplicated %1.").arg(plural(copies.size())), 2000);
        return;
    }
    if ((command == "link" || command == "unlink") &&
        TimelineEdit::anyOnLockedTrack(tracks, TimelineEdit::expandLinked(tracks, selection))) {
        statusBar()->showMessage("Unlock the affected tracks before changing clip links.", 3500);
        return;
    }
    if (command == "link") {
        if (!TimelineEdit::canLink(tracks, selection)) {
            statusBar()->showMessage("Select at least one video clip and one audio clip to link.", 3500);
            return;
        }
        AppState::instance().pushUndoState();
        TimelineEdit::linkClips(tracks, selection);
        afterTimelineEdit();
        applySelection(selection, timelinePanel ? timelinePanel->primaryClip() : std::string());
        statusBar()->showMessage(QString("Linked %1: they now select and move together.").arg(plural(selection.size())), 3000);
        return;
    }
    if (command == "unlink") {
        if (!TimelineEdit::canUnlink(tracks, selection)) {
            statusBar()->showMessage("The selected clips are not linked.", 2500);
            return;
        }
        AppState::instance().pushUndoState();
        TimelineEdit::unlinkClips(tracks, selection);
        afterTimelineEdit();
        statusBar()->showMessage("Clips unlinked: they can now be selected and edited separately.", 3000);
        return;
    }
    if (command == "ripple_delete") {
        rippleDeleteSelection();
        return;
    }
    if (command == "enable") {
        toggleSelectionEnabled();
        return;
    }
    if (command == "paste_attributes") {
        pasteAttributesToSelection();
        return;
    }
    if (command == "group" || command == "ungroup") {
        groupSelection(command == "group");
        return;
    }
    if (command == "frame_hold" || command == "insert_frame_hold") {
        frameHold(command == "insert_frame_hold");
        return;
    }
    if (command == "audio_gain") {
        audioGainDialog();
        return;
    }
    if (command == "remove_attributes") {
        removeAttributesFromSelection();
        return;
    }
    if (command == "volume") {
        setSelectionVolume();
        return;
    }
    if (command == "speed") {
        setSelectionSpeed();
        return;
    }
    if (command == "fit_frame" || command == "fill_frame") {
        scaleSelectionToFrame(command == "fill_frame");
        return;
    }
    if (command == "replace_source") {
        replaceFromSource();
        return;
    }
    if (command == "match_frame") {
        matchFrame();
        return;
    }
    if (command == "scene_detect") {
        sceneEditDetection();
        return;
    }
    if (command == "stabilize") {
        stabilizeClip();
        return;
    }
    if (command == "auto_duck") {
        autoDuckDialog();
        return;
    }
    if (command == "audio_channels") {
        audioChannelsDialog();
        return;
    }
    if (command == "remove_silence") {
        removeSilenceDialog();
        return;
    }
}

void MainWindow::nudgeSelection(int frames) {
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    if (selection.empty()) return;
    if (TimelineEdit::anyOnLockedTrack(tracks, selection)) {
        statusBar()->showMessage("A selected clip is on a locked track.", 2500);
        return;
    }
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    const auto* anchor = TimelineEdit::clipById(tracks, *selection.begin());
    if (!anchor) return;
    const double start = anchor->timelineStart;
    moveSelectionInTime(grid.shifted(start, frames) - start, "Nudge selection");
}

void MainWindow::positionSelection() {
    const auto& tracks = Project::instance().getTracks();
    const auto selection = currentSelection();
    double start = std::numeric_limits<double>::infinity();
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (selection.count(clip.id)) start = std::min(start, clip.timelineStart);
        }
    }
    if (!std::isfinite(start)) {
        statusBar()->showMessage("Select one or more clips to position.", 3000);
        return;
    }
    const double fps = sequenceFrameRate();
    bool ok = false;
    const auto initial = Timecode::format(start, fps);
    const auto entry = QInputDialog::getText(this, "Move Selection to Time",
        "Start of the first clip (HH:MM:SS:FF, seconds with s, or signed frames):",
        QLineEdit::Normal, initial, &ok);
    if (!ok || entry == initial) return;
    double target = 0.0;
    if (!Timecode::parse(entry, fps, start, target)) {
        statusBar()->showMessage("Invalid position. Try 00:00:12:05, 2.5s or +12.", 3500);
        return;
    }
    moveSelectionInTime(target - start, "Move selection to time");
}

void MainWindow::moveSelectionInTime(double delta, const QString& label) {
    auto& tracks = Project::instance().getTracks();
    const auto selection = currentSelection();
    if (selection.empty()) return;
    delta = TimelineEdit::clampMoveDelta(tracks, selection, delta);
    if (std::abs(delta) < 1e-10) return;
    std::vector<TimelineEdit::MoveTarget> targets;
    const auto plan = TimelineEdit::planMove(tracks, selection, delta, 0, targets);
    if (!plan.ok) {
        statusBar()->showMessage(QString::fromStdString(plan.error), 3000);
        return;
    }
    AppState::instance().pushUndoState(label);
    TimelineEdit::moveClips(tracks, selection, delta, 0);
    afterTimelineEdit();
}

namespace {
// speed ramp presets, as speed points across a clip's source range,
// multiplied by the dialog's base speed
ClipSpeed speedPreset(int preset, double baseSpeed, bool reverse, double sourceStart, double span, const ClipSpeed& current) {
    ClipSpeed speed;
    speed.reverse = reverse;
    speed.speed = ClipTime::clampSpeed(baseSpeed);
    const auto at = [&](double fraction, double factor) {
        speed.points.push_back({sourceStart + span * fraction, ClipTime::clampSpeed(baseSpeed * factor)});
    };
    switch (preset) {
    case 1: // keep the current ramp
        speed.points = current.points;
        break;
    case 2: // smooth slow motion: 1x -> 0.3x (hold) -> 1x
        at(0.25, 1.0);
        at(0.40, 0.3);
        at(0.60, 0.3);
        at(0.75, 1.0);
        break;
    case 3: // slow down: 1x -> 0.25x
        at(0.30, 1.0);
        at(0.70, 0.25);
        break;
    case 4: // speed up: 1x -> 3x
        at(0.30, 1.0);
        at(0.70, 3.0);
        break;
    case 5: // ease into slow motion and hold: 1x -> 0.4x
        at(0.20, 1.0);
        at(0.50, 0.4);
        break;
    default:
        break;
    }
    return ClipTime::sanitized(speed);
}
} // namespace

void MainWindow::setSelectionSpeed() {
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    if (selection.empty()) {
        statusBar()->showMessage("Select a clip to change its speed.", 2500);
        return;
    }
    if (TimelineEdit::anyOnLockedTrack(tracks, selection)) {
        statusBar()->showMessage("A selected clip is on a locked track. Unlock the track to change its speed.", 3500);
        return;
    }
    const ProjectClip* primary = TimelineEdit::clipById(tracks, timelinePanel ? timelinePanel->primaryClip() : std::string());
    if (!primary || !selection.count(primary->id)) primary = TimelineEdit::clipById(tracks, *selection.begin());
    if (!primary) return;
    std::set<std::string> videoIds, videoLinks;
    bool legacySound = true;
    for (const auto& track : tracks) {
        if (track.type == TimelineTrackType::Audio) legacySound = false;
        for (const auto& clip : track.clips) {
            if (!selection.count(clip.id)) continue;
            if (clip.speed.hold) {
                statusBar()->showMessage("A frame hold has no playback speed. Trim its edges to change its length.", 4500);
                return;
            }
            if (track.type != TimelineTrackType::Video) continue;
            videoIds.insert(clip.id);
            if (!clip.linkId.empty()) videoLinks.insert(clip.linkId);
        }
    }
    // selecting two independent streams does not make them a linked pair
    std::set<std::string> audioIds;
    bool hasLinkedAudio = false;
    bool preservePitch = legacySound && primary->preservePitch;
    for (const auto& track : tracks) {
        if (track.type != TimelineTrackType::Audio) continue;
        for (const auto& clip : track.clips) {
            const bool partner = videoLinks.contains(clip.linkId);
            if (!partner && !selection.count(clip.id)) continue;
            hasLinkedAudio = hasLinkedAudio || partner;
            preservePitch = preservePitch || clip.preservePitch;
            audioIds.insert(clip.id);
        }
    }
    const double primarySpan = primary->sourceSpan();
    const double primaryDuration = primary->sourceDuration;

    QDialog dialog(this);
    dialog.setWindowTitle(selection.size() == 1 ? QString("Clip Speed / Duration") : QString("Clip Speed / Duration (%1 clips)").arg(selection.size()));
    auto* form = new QFormLayout(&dialog);
    auto* speedSpin = new FocusWheel<QDoubleSpinBox>(&dialog);
    speedSpin->setRange(kMinClipSpeed, kMaxClipSpeed);
    speedSpin->setDecimals(3);
    speedSpin->setSingleStep(0.05);
    speedSpin->setSuffix(QString::fromUtf8(" \xC3\x97"));
    const double currentSpeed = primary->speed.isRamp() && primaryDuration > 0.0 ? primarySpan / primaryDuration
                                                                                 : ClipTime::clampSpeed(primary->speed.speed);
    speedSpin->setValue(currentSpeed);
    form->addRow("Speed:", speedSpin);
    auto* presetRow = new QHBoxLayout();
    for (double preset : {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 4.0}) {
        auto* button = new QPushButton(QString::number(preset) + QString::fromUtf8("\xC3\x97"), &dialog);
        button->setMaximumWidth(48);
        connect(button, &QPushButton::clicked, speedSpin, [speedSpin, preset] { speedSpin->setValue(preset); });
        presetRow->addWidget(button);
    }
    form->addRow("Presets:", presetRow);
    auto* rampCombo = new FocusWheel<QComboBox>(&dialog);
    rampCombo->addItem("Constant speed", 0);
    if (primary->speed.isRamp()) rampCombo->addItem(QString("Keep the current ramp (%1 points)").arg(primary->speed.points.size()), 1);
    rampCombo->addItem(QString::fromUtf8("Ramp: smooth slow motion (1\xC3\x97 \xE2\x86\x92 0.3\xC3\x97 \xE2\x86\x92 1\xC3\x97)"), 2);
    rampCombo->addItem(QString::fromUtf8("Ramp: slow down (1\xC3\x97 \xE2\x86\x92 0.25\xC3\x97)"), 3);
    rampCombo->addItem(QString::fromUtf8("Ramp: speed up (1\xC3\x97 \xE2\x86\x92 3\xC3\x97)"), 4);
    rampCombo->addItem(QString::fromUtf8("Ramp: ease into slow motion and hold (1\xC3\x97 \xE2\x86\x92 0.4\xC3\x97)"), 5);
    if (primary->speed.isRamp()) rampCombo->setCurrentIndex(1);
    form->addRow("Curve:", rampCombo);
    auto* durationSpin = new FocusWheel<QDoubleSpinBox>(&dialog);
    durationSpin->setRange(0.01, 1e6);
    durationSpin->setDecimals(3);
    durationSpin->setSuffix(" s");
    form->addRow("Duration:", durationSpin);
    auto* reverseCheck = new QCheckBox("Reverse (play the footage backwards)", &dialog);
    reverseCheck->setChecked(primary->speed.reverse);
    form->addRow("", reverseCheck);

    QComboBox* audioMode = nullptr;
    if (legacySound || !audioIds.empty()) {
        audioMode = new FocusWheel<QComboBox>(&dialog);
        if (hasLinkedAudio) {
            audioMode->addItem("Follow the video, pitch changes (varispeed)", 0);
            audioMode->addItem("Follow the video, keep the pitch (time-stretch)", 1);
            audioMode->addItem("Keep the audio at its current speed", 2);
            audioMode->addItem("Unlink the audio and leave it unchanged", 3);
        } else {
            audioMode->addItem("Pitch changes with speed (varispeed)", 0);
            audioMode->addItem("Keep the pitch (time-stretch)", 1);
        }
        audioMode->setCurrentIndex(preservePitch ? 1 : 0);
        form->addRow(hasLinkedAudio ? "Linked audio:" : "Audio pitch:", audioMode);
    }
    auto* rippleCheck = new QCheckBox("Ripple: move later clips by the change in length", &dialog);
    rippleCheck->setChecked(true);
    form->addRow("", rippleCheck);
    auto* info = new QLabel(&dialog);
    info->setWordWrap(true);
    form->addRow(info);
    auto* note = new QLabel("Video at other speeds shows the source frame due at each moment: slow motion repeats frames and "
                            "fast motion skips them. No frames are interpolated.", &dialog);
    note->setWordWrap(true);
    note->setProperty("zRole", "hint");
    form->addRow(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    const auto speedFor = [&](const ProjectClip& clip) {
        return speedPreset(rampCombo->currentData().toInt(), speedSpin->value(), reverseCheck->isChecked(), clip.sourceStart,
                           clip.sourceSpan(), clip.speed);
    };
    bool updating = false;
    const auto refresh = [&](bool fromDuration) {
        if (updating) return;
        updating = true;
        if (fromDuration && rampCombo->currentData().toInt() == 0 && durationSpin->value() > 0.0) {
            speedSpin->setValue(ClipTime::clampSpeed(primarySpan / durationSpin->value()));
        }
        const double newDuration = ClipTime::durationForSpan(primary->sourceStart, primarySpan, speedFor(*primary));
        if (!fromDuration) durationSpin->setValue(newDuration);
        durationSpin->setEnabled(rampCombo->currentData().toInt() == 0);
        QString text = QString("\"%1\": %2 s \xE2\x86\x92 %3 s on the timeline (%4 s of footage).")
            .arg(QString::fromStdString(primary->name)).arg(primaryDuration, 0, 'f', 3).arg(newDuration, 0, 'f', 3).arg(primarySpan, 0, 'f', 3);
        if (hasLinkedAudio && audioMode->currentData().toInt() >= 2) {
            text += " The audio keeps its length and may no longer end with the video.";
        }
        info->setText(text);
        updating = false;
    };
    connect(speedSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [&] { refresh(false); });
    connect(durationSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, [&] { refresh(true); });
    connect(rampCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&] { refresh(false); });
    connect(reverseCheck, &QCheckBox::toggled, &dialog, [&] { refresh(false); });
    if (audioMode) connect(audioMode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&] { refresh(false); });
    refresh(false);
    if (dialog.exec() != QDialog::Accepted) return;

    const int mode = audioMode ? audioMode->currentData().toInt() : 0;
    if (mode == 3 && !TimelineEdit::canUnlink(tracks, videoIds)) {
        statusBar()->showMessage("Unlock the linked tracks before unlinking the audio.", 4000);
        return;
    }
    auto edited = tracks;
    if (mode == 3) TimelineEdit::unlinkClips(edited, videoIds);
    std::map<std::string, ClipSpeed> speeds;
    bool changed = mode == 3;
    for (auto& track : edited) {
        for (auto& clip : track.clips) {
            const bool audioTarget = mode <= 1 && audioIds.contains(clip.id);
            if (!videoIds.contains(clip.id) && !audioTarget) continue;
            const auto speed = speedFor(clip);
            changed = changed || speed != clip.speed;
            speeds.emplace(clip.id, speed);
            if (legacySound || audioTarget) {
                changed = changed || clip.preservePitch != (mode == 1);
                clip.preservePitch = mode == 1;
            }
        }
    }
    if (!changed) return;
    const auto result = TimelineEdit::setClipSpeeds(edited, speeds, rippleCheck->isChecked(), frameDuration());
    if (!result.ok) {
        QMessageBox::information(this, "Clip Speed", QString::fromStdString(result.error));
        return;
    }
    AppState::instance().pushUndoState();
    const std::string primaryId = primary->id; // `primary` points into the tracks being replaced
    tracks = std::move(edited);
    primary = nullptr;
    afterTimelineEdit();
    const ProjectClip* after = TimelineEdit::clipById(Project::instance().getTracks(), primaryId);
    statusBar()->showMessage(after ? QString("Speed applied: \"%1\" is now %2 s long.").arg(QString::fromStdString(after->name))
                                         .arg(after->sourceDuration, 0, 'f', 3)
                                   : QString("Speed applied."), 4000);
}

void MainWindow::beginSpeedEdit(const QString& clipId) {
    Q_UNUSED(clipId);
    speedEditSnapshot = Project::instance().getTracks();
    speedEditApplied = false;
}

void MainWindow::applySpeedEdit(const QString& clipId, const ClipSpeed& speed) {
    if (speedEditSnapshot.empty()) beginSpeedEdit(clipId);
    const auto members = TimelineEdit::expandLinked(speedEditSnapshot, {clipId.toStdString()});
    if (TimelineEdit::anyOnLockedTrack(speedEditSnapshot, members)) {
        statusBar()->showMessage("Unlock the linked tracks before changing the speed curve.", 3500);
        return;
    }
    auto edited = speedEditSnapshot;
    std::map<std::string, ClipSpeed> speeds;
    for (const auto& member : members) speeds.emplace(member, speed);
    const auto result = TimelineEdit::setClipSpeeds(edited, speeds, true, frameDuration());
    if (!result.ok) {
        statusBar()->showMessage(QString::fromStdString(result.error), 2500);
        return;
    }
    if (!speedEditApplied) {
        AppState::instance().pushUndoState("Speed ramp");
        speedEditApplied = true;
    }
    Project::instance().getTracks() = std::move(edited);
    if (timelinePanel) {
        timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
        timelinePanel->update();
    }
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::finishSpeedEdit() {
    speedEditSnapshot.clear();
    if (!speedEditApplied) return;
    speedEditApplied = false;
    afterTimelineEdit();
}

void MainWindow::setSelectedTrackVolume() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (rejectIfTrackLocked(index)) return;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    const double current = tracks[index].volume > 0.0 ? 20.0 * std::log10(tracks[index].volume) : -60.0;
    bool ok = false;
    const double db = QInputDialog::getDouble(this, "Track Volume",
        QString("Volume of \"%1\" (dB):").arg(QString::fromStdString(tracks[index].name)),
        std::round(current * 10.0) / 10.0, -60.0, 12.0, 1, &ok);
    if (!ok) return;
    AppState::instance().pushUndoState();
    tracks[index].volume = db <= -60.0 ? 0.0 : std::pow(10.0, db / 20.0);
    refreshTrackList();
    trackControl->selectTrack(index);
    onTimelineScrubbed(currentPlayhead);
    statusBar()->showMessage(QString("Track volume set to %1 dB.").arg(db, 0, 'f', 1), 2500);
}

void MainWindow::removeTransition(int trackIndex, int transitionIndex) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || rejectIfTrackLocked(trackIndex)) return;
    auto& track = tracks[trackIndex];
    if (transitionIndex < 0 || transitionIndex >= static_cast<int>(track.transitions.size())) return;
    AppState::instance().pushUndoState("Delete Transition");
    track.transitions.erase(track.transitions.begin() + transitionIndex);
    timelinePanel->clearSelection();
    updateTransitionStatusLabels();
    if (track.type == TimelineTrackType::Audio) syncAudioTimeline();
    else scheduleEditPreview();
    statusBar()->showMessage("Transition removed.", 2000);
}

void MainWindow::deleteSelectedClip() {
    if (timelinePanel && timelinePanel->closeSelectedGap()) return;
    if (timelinePanel && timelinePanel->getSelectedTransIndex() >= 0) {
        removeTransition(timelinePanel->getSelectedTransTrackIndex(), timelinePanel->getSelectedTransIndex());
        return;
    }
    runEditCommand("delete");
}

void MainWindow::selectCutResult(const SplitIds& rightIds, const std::string& preferred) {
    if (rightIds.empty()) return;
    const auto& tracks = Project::instance().getTracks();
    std::set<std::string> selected;
    for (const auto& [left, right] : rightIds) selected.insert(right);
    std::string primary = rightIds.contains(preferred) ? rightIds.at(preferred) : std::string();
    const auto at = TimelineEdit::findClip(tracks, primary);
    if (!at || tracks[at.track].type == TimelineTrackType::Audio) {
        for (auto it = tracks.rbegin(); it != tracks.rend(); ++it) {
            if (it->type != TimelineTrackType::Video) continue;
            const auto video = std::find_if(it->clips.begin(), it->clips.end(),
                [&](const auto& candidate) { return selected.contains(candidate.id); });
            if (video != it->clips.end()) {
                primary = video->id;
                break;
            }
        }
    }
    if (primary.empty()) primary = *selected.begin();
    timelinePanel->setSelection(selected, primary);
    selectedClipId = QString::fromStdString(primary);
    const auto loc = TimelineEdit::findClip(tracks, primary);
    if (loc) {
        timelinePanel->setSelectedTrack(loc.track);
        if (trackControl) trackControl->selectTrack(loc.track);
    }
    if (inspectorPanel) inspectorPanel->clearInspector();
}

void MainWindow::cutClipAtPlayhead() {
    auto& tracks = Project::instance().getTracks();
    if (tracks.empty()) return;
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    const double cutTime = grid.seconds(grid.containing(currentPlayhead));
    const auto selection = currentSelection();
    TimelineEdit::ClipIdSet targets;
    if (selection.empty()) {
        int row = trackControl ? trackControl->getSelectedTrack() : 0;
        if (row < 0 || row >= static_cast<int>(tracks.size())) row = 0;
        if (rejectIfTrackLocked(row)) return;
        const auto* clip = clipAtTime(tracks[row], cutTime);
        if (clip && clip->canSplitAt(cutTime)) targets.insert(clip->id);
    } else {
        for (const auto& track : tracks) {
            for (const auto& clip : track.clips) {
                if (selection.contains(clip.id) && clip.canSplitAt(cutTime)) targets.insert(clip.id);
            }
        }
    }
    if (targets.empty()) {
        statusBar()->showMessage("Place the playhead inside a selected clip to split it.", 2500);
        return;
    }
    if (!timelinePanel || timelinePanel->linkedSelection()) targets = TimelineEdit::expandLinked(tracks, targets);
    if (TimelineEdit::anyOnLockedTrack(tracks, targets)) {
        statusBar()->showMessage("Unlock selected and linked tracks before splitting.", 2500);
        return;
    }
    const bool wasPlaying = isPlaying;
    if (wasPlaying) togglePlayback();
    const auto preferred = selectedClipId.toStdString();
    AppState::instance().pushUndoState("Split clip");
    SplitIds rightIds;
    splitClipsAt(tracks, cutTime, {}, &rightIds, [&](const ProjectClip& c) { return targets.contains(c.id); });
    currentPlayhead = cutTime;
    selectCutResult(rightIds, preferred);
    afterTimelineEdit();
    statusBar()->showMessage(rightIds.size() == 1 ? tr("Split clip at the playhead.")
                                                 : tr("Split %1 clips at the playhead.").arg(rightIds.size()), 2000);
    if (wasPlaying) togglePlayback();
}

void MainWindow::updateEffectsState() {
    if (effectsBrowser) {
        effectsBrowser->populateEffects();
    }
    refreshActiveEffectsList();
}

void MainWindow::togglePlayback() {
    if (!isPlaying) {
        const auto [begin, end] = playbackRange(markIn, markOut);
        if (end <= begin) {
            shuttleRate = 1.0;
            statusBar()->showMessage("Add a clip to the timeline to start playback.", 2500);
            return;
        }
        if (sourceMonitor && sourceMonitor->isPlaying()) sourceMonitor->togglePlayback();
        if (shuttleRate > 0.0 && currentPlayhead >= end) onTimelineScrubbed(begin);
    }
    isPlaying = !isPlaying;
    previewPacing = {};
    glWidget->setPreviewDivisor(1);
    if (playPauseBtn) {
        playPauseBtn->setIcon(VectorIcon::create(isPlaying ? VectorIcon::Type::Pause : VectorIcon::Type::Play, VectorIcon::Tone::OnAccent));
    }
    if (isPlaying) {
        lastPlaybackSlot = -1;
        retryPlaybackSlot = false;
        playbackTimer->start(PreviewPacing::wakeIntervalMs(sequenceFrameRate()));
        syncAudioTimeline();
        AudioEngine::instance().setPlayheadTime(currentPlayhead);
        // shuttle rates (J/L) other than normal forward play run on the wall
        // clock without sound
        const bool normalRate = std::abs(shuttleRate - 1.0) < 1e-9;
        const bool audioOk = normalRate && AudioEngine::instance().start();
        playbackWallClock.restart();
        playbackStartPlayhead = currentPlayhead;
        lastAudioPlayhead = currentPlayhead;
        lastAudioAdvanceMs = 0;
        playbackUsesWallClock = !audioOk;
        if (!audioOk && normalRate) {
            const auto audioStatus = AudioEngine::instance().status();
            if (!audioStatus.error.empty()) qWarning() << "[Playback] Audio output:" << QString::fromStdString(audioStatus.error);
            statusBar()->showMessage("Playing without sound. Check your audio device in Preferences > Playback.", 8000);
        }
        qDebug() << "[Playback] START at" << currentPlayhead << "s. Audio output active:" << audioOk;
    } else {
        playbackTimer->stop();
        VideoEngine::instance().cancelShadowWarmup();
        AudioEngine::instance().stop();
        AudioEngine::instance().setPlayheadTime(currentPlayhead);
        shuttleRate = 1.0;
        qDebug() << "[Playback] STOP at" << currentPlayhead << "s";
        if (glWidget->showingStackPreview() && !stackRendering) presentTimeline(currentPlayhead);
        refreshSpatialEditor();
    }
}

void MainWindow::syncAudioTimeline() {
    audioSnapshotRevision = editCounter;
    // the master gain is applied in the device callback: cheap, immediate
    AudioEngine::instance().setMasterGain(static_cast<float>(Project::instance().getMasterVolume()));
    // track and master effect chains
    AudioBusConfig buses = AudioTimeline::buses(Project::instance().getTracks(), Project::instance().masterAudioEffects());
    if (!(buses == lastAudioBuses)) {
        lastAudioBuses = buses;
        AudioEngine::instance().setBuses(std::move(buses));
    }
    std::vector<AudioTimelineSegment> segments =
        AudioTimeline::build(Project::instance().getTracks(), Project::instance().mediaDurations());
    if (segments == lastAudioTimeline) return;
    lastAudioTimeline = segments;
    AudioEngine::instance().setTimeline(std::move(segments), true);
}

void MainWindow::onPlaybackTimer() {
    // drive video from audible samples. fall back to the wall clock if audio stops
    const qint64 nowMs = playbackWallClock.elapsed();
    const double audioTime = AudioEngine::instance().getPlayheadTime();
    if (!playbackUsesWallClock) {
        if (audioTime > lastAudioPlayhead + 0.0005) {
            currentPlayhead = audioTime;
            lastAudioPlayhead = audioTime;
            lastAudioAdvanceMs = nowMs;
        } else if (nowMs - lastAudioAdvanceMs > 750) {
            playbackUsesWallClock = true;
            playbackStartPlayhead = currentPlayhead;
            playbackWallClock.restart();
            qWarning() << "[Playback] Audio clock stalled; continuing on the wall clock at" << currentPlayhead << "s";
            statusBar()->showMessage("Audio output stopped responding; playback continues without sound.", 6000);
        }
    } else {
        currentPlayhead = playbackStartPlayhead + shuttleRate * playbackWallClock.nsecsElapsed() / 1.0e9;
    }

    const auto [loopStart, loopEnd] = playbackRange(markIn, markOut);
    if (loopEnd <= loopStart) {
        togglePlayback();
        onTimelineScrubbed(0.0);
        return;
    }

    if (shuttleRate < 0.0 && currentPlayhead <= loopStart) {
        // playing backward (J) reached the start (or the in point)
        if (loopPlayback) {
            currentPlayhead = loopEnd;
            playbackStartPlayhead = loopEnd;
            playbackWallClock.restart();
        } else {
            togglePlayback();
            currentPlayhead = loopStart;
            onTimelineScrubbed(currentPlayhead);
            return;
        }
    }
    if (shuttleRate > 0.0 && currentPlayhead >= loopEnd) {
        if (loopPlayback) {
            qDebug() << "[Playback] Loop boundary reached (" << loopEnd << "s) -> jumping to" << loopStart << "s";
            currentPlayhead = loopStart;
            playbackStartPlayhead = loopStart;
            playbackWallClock.restart();
            lastAudioPlayhead = loopStart;
            lastAudioAdvanceMs = 0;
            AudioEngine::instance().setPlayheadTime(loopStart);
        } else {
            qDebug() << "[Playback] Track end reached (" << loopEnd << "s) -> stopping playback";
            togglePlayback();
            currentPlayhead = loopEnd;
            onTimelineScrubbed(currentPlayhead);
            return;
        }
    }

    const bool edited = audioSnapshotRevision != editCounter;
    if (edited) {
        syncAudioTimeline();
        updateMonitorSourceSize({});
        const int period = PreviewPacing::wakeIntervalMs(sequenceFrameRate());
        if (period != playbackTimer->interval()) playbackTimer->setInterval(period);
    }
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    const qint64 slot = grid.containing(currentPlayhead);
    timelinePanel->setPlayhead(currentPlayhead);
    if (timelinePanel->clipDragActive()) {
        if (slot != lastPlaybackSlot) updateTimecodeDisplay(currentPlayhead);
        lastPlaybackSlot = slot;
        resumeAfterDrag = true;
        return;
    }
    if (!edited && slot == lastPlaybackSlot && !retryPlaybackSlot) {
        ++previewFrameStats.coalesced;
        return;
    }
    if (lastPlaybackSlot >= 0 && shuttleRate == 1.0 && slot > lastPlaybackSlot) {
        const auto advance = slot - lastPlaybackSlot;
        previewFrameStats.skippedClock += advance - 1;
        samplePreviewPacing(int(std::min<qint64>(advance, 1000)), grid.fps(), glWidget->getLastRenderTimeMs());
    }
    lastPlaybackSlot = slot;
    retryPlaybackSlot = false;
    updateTimecodeDisplay(currentPlayhead);
    inspectorPanel->setCurrentTime(currentPlayhead);
    const double behind = currentPlayhead - pendingPreviewTime;
    if (!edited && previewPending && behind >= 0.0 && behind < 0.10 &&
        (!stackPreview || !stackPreview->contains(slot))) {
        ++previewFrameStats.held;
        retryPlaybackSlot = true;
        return;
    }
    presentTimeline(grid.seconds(slot));
}

void MainWindow::onTimelineScrubbed(double time) {
    lastPlaybackSlot = -1;
    if (isPlaying && std::abs(time - currentPlayhead) > 1e-6) {
        // a seek while playing (timeline click, jump, frame step): restart
        // the audio there and re-anchor both clocks
        AudioEngine::instance().setPlayheadTime(time);
        playbackWallClock.restart();
        playbackStartPlayhead = time;
        lastAudioPlayhead = time;
        lastAudioAdvanceMs = 0;
    }
    currentPlayhead = time;
    updateMonitorSourceSize({});
    updateTimecodeDisplay(time);
    timelinePanel->setPlayhead(time);
    inspectorPanel->setCurrentTime(time);
    if (!preparingExportFrame) {
        syncAudioTimeline();
        if (!isPlaying) AudioEngine::instance().setPlayheadTime(time);
    }
    presentTimeline(time);
}

void MainWindow::scheduleEditPreview() {
    if (editPreviewQueued) return;
    editPreviewQueued = true;
    lastPlaybackSlot = -1;
    if (previewPending) {
        VideoEngine::instance().cancelPreview();
        setPreviewPending(false);
    }
    QTimer::singleShot(0, this, [this] {
        if (!editPreviewQueued) return;
        editPreviewQueued = false;
        if (!isPlaying && !preparingExportFrame) presentTimeline(currentPlayhead);
    });
}

void MainWindow::presentTimeline(double time) {
    if (!preparingExportFrame) {
        editPreviewQueued = false;
        if (timelinePanel->clipDragActive()) {
            resumeAfterDrag = true;
            return;
        }
    }
    const ProjectClip* topClip = nullptr;
    const TimelineTrack* topTrack = nullptr;
    const ProjectTransition* activeTrans = nullptr;
    const ProjectClip* transLeftClip = nullptr;
    const ProjectClip* transRightClip = nullptr;
    const auto& tracks = Project::instance().getTracks();
    // the last visible video track is in front
    for (auto it = tracks.rbegin(); it != tracks.rend(); ++it) {
        if (it->type == TimelineTrackType::Audio || it->hidden) continue;
        for (const auto& trans : it->transitions) {
            if (time < trans.cutTime - trans.duration * 0.5 || time >= trans.cutTime + trans.duration * 0.5) continue;
            const ProjectClip* left = nullptr;
            const ProjectClip* right = nullptr;
            for (const auto& c : it->clips) {
                if (c.id == trans.leftClipId) left = &c;
                if (c.id == trans.rightClipId) right = &c;
            }

            if (!left || !right) {
                const ProjectClip* nearestLeft = nullptr;
                const ProjectClip* nearestRight = nullptr;
                double bestLeftDist = std::numeric_limits<double>::max();
                double bestRightDist = std::numeric_limits<double>::max();
                for (const auto& c : it->clips) {
                    const double clipStart = c.timelineStart;
                    const double clipEnd = c.timelineStart + c.sourceDuration;
                    if (clipEnd <= trans.cutTime + 0.25) {
                        double d = std::abs(trans.cutTime - clipEnd);
                        if (d < bestLeftDist) {
                            bestLeftDist = d;
                            nearestLeft = &c;
                        }
                    }
                    if (clipStart >= trans.cutTime - 0.25) {
                        double d = std::abs(clipStart - trans.cutTime);
                        if (d < bestRightDist) {
                            bestRightDist = d;
                            nearestRight = &c;
                        }
                    }
                }
                if (!left) left = nearestLeft;
                if (!right) right = nearestRight;
            }

            // a transition into or out of a disabled clip is not shown
            if (left && right && left->enabled && right->enabled) {
                double cutPoint = trans.cutTime;
                double transStart = cutPoint - trans.duration / 2.0;
                double transEnd = cutPoint + trans.duration / 2.0;
                if (time >= transStart && time < transEnd) {
                    activeTrans = &trans;
                    transLeftClip = left;
                    transRightClip = right;
                    topTrack = &(*it);
                    break;
                }
            }
        }
        if (activeTrans) break;

        for (const auto& c : it->clips) {
            // adjustment layers have no picture: they apply to what is below
            if (c.enabled && c.generator != Generators::kAdjustment &&
                time >= c.timelineStart && time < c.timelineStart + c.sourceDuration) {
                topClip = &c;
                topTrack = &(*it);
                break;
            }
        }
        if (topClip) break;
    }

    const auto updateDetectionFrame = [&](const ProjectClip& clip, double sourceTime,
                                          std::shared_ptr<const DecodedVideoFrame> frame) {
        clearPreviewNotice();
        const auto id = QString::fromStdString(clip.id);
        if (latestDetectionFrameClipId != id) {
            ++detectionGeneration;
            if (!displayingScan && !detectionSourceClipId.isEmpty() && detectionSourceClipId != id) {
                applyDetectionResults({}, {}, -1, 0, 0);
            }
        }
        latestDetectionFrame = std::move(frame);
        latestDetectionFrameClipId = id;
        latestDetectionFrameSourceTime = sourceTime;
        if (applyPrecomputedDetectionsForClip(clip, sourceTime)) {
            if (liveInFlight && liveInFlight == detectionGeneration) ++detectionGeneration;
            return;
        }
        if (preparingExportFrame || !liveDetectEnabled || detectionScanInProgress || !latestDetectionFrame) return;
        const int interval = liveDetectionIntervalSlider ? liveDetectionIntervalSlider->value() : 200;
        // a slow inference should finish instead of being cancelled on every tick
        if (liveInFlight && liveInFlight == detectionGeneration && detectionWorkerTrackClipId == id &&
            std::abs(sourceTime - detectionWorkerTrackSourceTime) <= 1.0) return;
        if (liveDetectionTimer.elapsed() >= interval || detectionWorkerTrackClipId != id) {
            liveDetectionTimer.restart();
            runDetectionOnCurrentFrame();
            liveInFlight = detectionGeneration;
        }
    };

    // cached pictures bypass source decode and compositing, never the live
    // detection guides. paused editing and final output use the originals
    if (stackPreview && isPlaying && !preparingExportFrame && !stackRendering &&
        !liveDetectEnabled && !detectionScanInProgress && !VideoEngine::instance().isExportPrefetchEnabled()) {
        const auto* front = activeTrans ? (time < activeTrans->cutTime ? transLeftClip : transRightClip) : topClip;
        if (front && tryStackPreview(time, *front)) {
            const double sourceTime = front->generator.empty()
                ? pictureSourceTime(*front, time, activeTrans != nullptr) : front->contentAtTimeline(time);
            const auto* below = activeTrans ? nullptr : scannedBelow(topTrack, *front, time);
            updateDetectionFrame(below ? *below : *front, below ? pictureSourceTime(*below, time) : sourceTime, {});
            refreshMotionPanel();
            return;
        }
    }

    QScopedValueRollback<VideoEngine::PreviewFrames> staged(previewFrames, {});
    if (!stagePreview(time, topTrack, topClip, activeTrans, transLeftClip, transRightClip)) {
        refreshMotionPanel();
        return;
    }
    glWidget->setPlaybackTime(time);

    if (activeTrans) {
        double cutPoint = activeTrans->cutTime;
        double transStart = cutPoint - activeTrans->duration / 2.0;
        double progress = (time - transStart) / activeTrans->duration;
        progress = std::clamp(progress, 0.0, 1.0);

        // extrapolate at the edge speed when a transition uses media handles
        const double localTime1 = pictureSourceTime(*transLeftClip, time, true);
        const double localTime2 = pictureSourceTime(*transRightClip, time, true);

        DecodedVideoFrame frame1, frame2;
        const ProjectClip* effectClip = progress < 0.5 ? transLeftClip : transRightClip;
        const double effectTime = progress < 0.5 ? localTime1 : localTime2;
        const auto showCutFrame = [&](DecodedVideoFrame&& frame) {
            auto shared = std::make_shared<DecodedVideoFrame>(std::move(frame));
            glWidget->updateFrame(shared);
            updateDetectionFrame(*effectClip, effectTime, std::move(shared));
        };
        const std::string mediaId1 = transLeftClip->mediaId.empty() ? transLeftClip->id : transLeftClip->mediaId;
        const std::string mediaId2 = transRightClip->mediaId.empty() ? transRightClip->id : transRightClip->mediaId;
        updateCompositeLayers(time, topTrack, effectClip, true);
        applyEffectsToRenderer(time, *topTrack, *effectClip, true);

        if (BuiltinTransitions::isCodecTransition(activeTrans->pluginId)) {
            // use a plain cut until the codec transition cache is ready
            DatamoshTransition::Request request;
            double windowStart = transStart;
            CodecTransitionState* state = nullptr;
            if (codecTransitionRequest(*activeTrans, *transLeftClip, *transRightClip, request, windowStart)) {
                state = ensureCodecTransition(request);
            }
            DecodedVideoFrame moshFrame;
            if (state && state->stage == CodecTransitionState::Stage::Ready &&
                VideoEngine::instance().getFrame(state->mediaId, std::max(0.0, time - windowStart), moshFrame) &&
                !moshFrame.rgbData.empty()) {
                showCutFrame(std::move(moshFrame));
            } else {
                const bool beforeCut = time < cutPoint;
                DecodedVideoFrame cutFrame;
                if (VideoEngine::instance().getFrame(beforeCut ? mediaId1 : mediaId2, beforeCut ? localTime1 : localTime2, cutFrame) &&
                    !cutFrame.rgbData.empty()) {
                    showCutFrame(std::move(cutFrame));
                } else if (preparingExportFrame) {
                    exportLayerError = "A transition source is unreadable. Check the original video in Project.";
                } else {
                    showPreviewFailure(beforeCut ? mediaId1 : mediaId2, time);
                }
                if (state && !preparingExportFrame && !isPlaying && previewNotice.isEmpty()) {
                    statusBar()->showMessage(state->stage == CodecTransitionState::Stage::Failed
                        ? "Datamosh transition could not be rendered (" + state->error + "); showing a plain cut."
                        : QString("Rendering datamosh transition… %1% (showing a plain cut until it is ready)").arg(qRound(state->progress * 100)),
                        4000);
                }
            }
        } else {
            bool gotFrame1 = clipFrameAt(*transLeftClip, time, localTime1, frame1);
            bool gotFrame2 = clipFrameAt(*transRightClip, time, localTime2, frame2);

            if (preparingExportFrame && (!gotFrame1 || !gotFrame2 || frame1.rgbData.empty() || frame2.rgbData.empty())) {
                exportLayerError = QString("Could not decode both sides of the transition at %1 s.").arg(time, 0, 'f', 3);
            }
            if (gotFrame1 && gotFrame2 && !frame1.rgbData.empty() && !frame2.rgbData.empty()) {
                glWidget->updateTransitionFrames(frame1, frame2, progress, activeTrans->pluginId, transitionUniformValues(*activeTrans));
                updateDetectionFrame(*effectClip, effectTime,
                    std::make_shared<DecodedVideoFrame>(std::move(progress < 0.5 ? frame1 : frame2)));
            } else if (gotFrame1 && !frame1.rgbData.empty()) {
                showCutFrame(std::move(frame1));
            } else if (gotFrame2 && !frame2.rgbData.empty()) {
                showCutFrame(std::move(frame2));
            } else if (!preparingExportFrame) {
                showPreviewFailure(progress < 0.5 ? mediaId1 : mediaId2, time);
            }
        }
    } else if (topClip && !topClip->generator.empty()) {
        updateCompositeLayers(time, topTrack, topClip, false);
        applyEffectsToRenderer(time, *topTrack, *topClip);
        setPreviewPending(false);
        if (auto generated = layerFrame(*topClip, time)) {
            glWidget->updateFrame(generated);
            const auto* below = scannedBelow(topTrack, *topClip, time);
            updateDetectionFrame(below ? *below : *topClip, below ? pictureSourceTime(*below, time) : topClip->contentAtTimeline(time), std::move(generated));
        }
    } else if (topClip) {
        const double localTime = pictureSourceTime(*topClip, time);

        std::shared_ptr<const DecodedVideoFrame> decodedFrame;
        const std::string clipKey = topClip->mediaId.empty() ? topClip->id : topClip->mediaId;
        updateCompositeLayers(time, topTrack, topClip, false);
        applyEffectsToRenderer(time, *topTrack, *topClip);
        bool gotFrame = false;
        const bool asyncPlayback = isPlaying && VideoEngine::instance().isAsyncDecodeEnabled();
        // export: the async worker decodes ahead; only exact frames are used
        const bool exportPrefetch = !isPlaying && VideoEngine::instance().isExportPrefetchEnabled() &&
            VideoEngine::instance().isAsyncDecodeEnabled();
        const bool clipCacheable = VideoEngine::instance().isClipCacheable(clipKey);
        auto cachedFrame = stagedFrame(clipKey, localTime);
        QElapsedTimer syncDecodeTimer;
        auto decodeSynchronously = [&] {
            syncDecodeTimer.start();
            decodedFrame = VideoEngine::instance().getFramePtr(clipKey, localTime);
            gotFrame = decodedFrame != nullptr;
            const double ms = syncDecodeTimer.nsecsElapsed() / 1.0e6;
            ++previewFrameStats.synchronous;
            previewFrameStats.synchronousMsTotal += ms;
            previewFrameStats.synchronousMsMax = std::max(previewFrameStats.synchronousMsMax, ms);
        };
        if (cachedFrame) {
            ++previewFrameStats.exact;
        } else if ((asyncPlayback || exportPrefetch) && clipCacheable) {
            cachedFrame = VideoEngine::instance().tryGetCachedFramePtr(clipKey, localTime);
            if (cachedFrame) ++previewFrameStats.exact;
            if (!cachedFrame && asyncPlayback) {
                retryPlaybackSlot = true;
                // count an earlier cached frame as late. never display a future frame
                const double fps = std::max(1.0, VideoEngine::instance().getFps(clipKey));
                cachedFrame = VideoEngine::instance().tryGetCachedFrameAtOrBefore(clipKey, localTime, 3.0 / fps);
                if (cachedFrame) ++previewFrameStats.nearest;
            }
            if (!cachedFrame && exportPrefetch) {
                // the worker is already on its way to this frame. a second decode here would only race it
                cachedFrame = VideoEngine::instance().waitForFrame(clipKey, localTime, kExportFrameWaitMs);
                if (cachedFrame) ++previewFrameStats.exact;
                else decodeSynchronously();
            }
            VideoEngine::instance().requestFrameAsync(clipKey, localTime);
        } else {
            decodeSynchronously();
        }
        if (!cachedFrame && !gotFrame) ++previewFrameStats.missing;
        if (cachedFrame || gotFrame) setPreviewPending(false);

        std::shared_ptr<const DecodedVideoFrame> sharedFrame = cachedFrame ? cachedFrame : decodedFrame;

        if (sharedFrame && sharedFrame->width > 0 && sharedFrame->height > 0 && !sharedFrame->rgbData.empty()) {
            glWidget->updateFrame(sharedFrame);
            updateDetectionFrame(*topClip, localTime, std::move(sharedFrame));
        } else if (!preparingExportFrame && (!asyncPlayback || !clipCacheable)) {
            // a pending asynchronous frame may still arrive. a failed synchronous read won't
            showPreviewFailure(clipKey, time);
        }
    } else {
        setPreviewPending(false);
        clearPreviewNotice();
        clearProgramPicture();
    }
    if (!stackRendering) refreshMotionPanel();
}

void MainWindow::setPreviewPending(bool pending, double time) {
    if (pending && (!previewPending || pendingPreviewTime != time)) previewWait.start();
    if (!pending && previewPending && previewWait.isValid()) previewFrameStats.lastBatchMs = previewWait.nsecsElapsed() / 1e6;
    pendingPreviewTime = time;
    previewPending = pending;
    if (glWidget) glWidget->setFrameLoading(pending && !isPlaying);
}

void MainWindow::onPreviewFrameReady() {
    if (!previewPending || preparingExportFrame) return;
    const double behind = currentPlayhead - pendingPreviewTime;
    const bool allowLate = isPlaying && behind >= 0.0 && behind < 0.10;
    if (isPlaying && !allowLate) {
        lastPlaybackSlot = -1;
        setPreviewPending(false);
        return;
    }
    presentTimeline(allowLate ? pendingPreviewTime : currentPlayhead);
}

void MainWindow::samplePreviewPacing(int advance, double fps, double renderMs) {
    if (!isPlaying || preparingExportFrame || !playbackQualityControl || playbackQualityControl->currentIndex() != 3) return;
    glWidget->setPreviewDivisor(previewPacing.sample(advance, fps, renderMs));
}

void MainWindow::onPlaybackQualityChanged(int index) {
    clearStackPreviews();
    previewPacing = {};
    glWidget->setPreviewDivisor(1);
    const int scale = index == 1 ? 2 : index == 2 ? 4 : 1;
    VideoEngine::instance().setPlaybackQuality(scale);
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::onToggleFpsOverlay(bool checked) {
    glWidget->setShowOverlay(checked);
}

void MainWindow::checkForUpdates(bool interactive) {
    const auto current = parseSemanticVersion(QApplication::applicationVersion());
    if (!current || isDeveloperBuild(*current)) {
        if (interactive) QMessageBox::information(this, "Z Updates", "Update checks require a numbered release build.");
        return;
    }
    if (updateReply) {
        if (interactive) statusBar()->showMessage("Already checking for updates…", 3000);
        return;
    }
    if (!updateCheckManager) updateCheckManager = new QNetworkAccessManager(this);
    QNetworkRequest request(QUrl(QString::fromLatin1(kLatestReleaseApi)));
    request.setHeader(QNetworkRequest::UserAgentHeader, "Z-VideoEditor/" + QApplication::applicationVersion());
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(10000);
    if (interactive) statusBar()->showMessage("Checking for updates…", 3000);
    auto* reply = updateCheckManager->get(request);
    updateReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, interactive, current] {
        updateReply = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            qWarning() << "[Updates] Release check failed:" << reply->errorString();
            if (interactive) {
                QMessageBox message(QMessageBox::Information, "Z Updates",
                    "Could not check for updates. Check your connection and try again later.", QMessageBox::Ok, this);
                message.setDetailedText(reply->errorString());
                message.exec();
            }
            return;
        }
        const auto release = QJsonDocument::fromJson(reply->readAll()).object();
        const auto tag = release.value("tag_name").toString();
        const auto available = parseSemanticVersion(tag);
        if (!available) {
            if (interactive) QMessageBox::information(this, "Z Updates", "No compatible release information was found.");
            return;
        }
        if (*available <= *current) {
            if (interactive) QMessageBox::information(this, "Z Updates",
                "Z is up to date (version " + QApplication::applicationVersion() + ").");
            return;
        }
        QSettings settings;
        if (!interactive && (settings.value("updates/ignoredVersion").toString() == tag ||
                             QApplication::activeModalWidget() || isPlaying || projectModified)) return;
        QMessageBox dialog(QMessageBox::Information, "Update Available",
            "Z " + tag + " is available. You are using " + QApplication::applicationVersion() + ".",
            QMessageBox::NoButton, this);
        dialog.setInformativeText("Open the Z release page for details and downloads?");
        auto* open = dialog.addButton("Open Release Page", QMessageBox::AcceptRole);
        auto* skip = dialog.addButton("Skip This Version", QMessageBox::ActionRole);
        auto* later = dialog.addButton("Not Now", QMessageBox::RejectRole);
        dialog.setEscapeButton(later);
        dialog.setDefaultButton(later);
        dialog.exec();
        if (dialog.clickedButton() == skip) settings.setValue("updates/ignoredVersion", tag);
        if (dialog.clickedButton() == open &&
            !QDesktopServices::openUrl(QUrl("https://github.com/C0DE-Z/Z/releases/tag/" + tag))) {
            QMessageBox::information(this, "Z Updates", "Open https://github.com/C0DE-Z/Z/releases in your browser.");
        }
    });
}

void MainWindow::applyEffectsToRenderer(double time, const TimelineTrack& track, const ProjectClip& clip,
                                        bool transition) {
    activeClipId = QString::fromStdString(clip.id);
    activeFilePath = QString::fromStdString(clip.filePath);
    const LayerEffectSetup setup = computeLayerEffects(time, track, clip, transition);
    glWidget->setPlaybackTime(setup.clipTime);
    glWidget->setClipMasks(clip.masks, setup.contentTime);
    glWidget->setLayerMasks(track.layerMasks, time);
    glWidget->setDecoderEffects(setup.decoderEffects, setup.decoderLayerEffectStart);
    glWidget->setActiveEffects(setup.shaderEffects, setup.layerEffectStart, clip.id);
}

MainWindow::LayerEffectSetup MainWindow::computeLayerEffects(double time, const TimelineTrack& track,
                                                                 const ProjectClip& clip, bool transition) {
    LayerEffectSetup setup;
    const TimelineTrack* activeTrack = &track;
    const ProjectClip* activeClip = &clip;
    auto evalParam = [time](const ShaderParameter& p) {
        return p.curve.getKeyframes().empty() ? p.currentVal : p.curve.evaluate(time);
    };
    const std::string mediaId = activeClip->mediaId.empty() ? activeClip->id : activeClip->mediaId;
    // shaders use timeline offsets; masks and effect offsets use footage time
    const double clipTime = std::clamp(time - activeClip->timelineStart, 0.0, activeClip->sourceDuration);
    const double contentTime = std::clamp(activeClip->timeMap().sourceAt(clipTime) - activeClip->sourceStart, 0.0,
                                          activeClip->sourceSpan());
    const double sourceTime = activeClip->sourceStart + contentTime;
    setup.clipTime = clipTime;
    setup.contentTime = contentTime;

    // datamosh variants share one packet engine. the stronger value of each setting wins
    bool datamoshRequested = false;
    bool datamoshBloomRequested = false;
    double iDrop = 0.0, pDup = 0.0, pDrop = 0.0;
    int pDupCount = 1;
    bool smearEnabled = false;
    double frameMerge = 0.0, frameSmear = 0.0, colorBleed = 0.0, lumaBias = 0.0;
    std::vector<AppliedEffect> shaderEffects;
    // decoder-side effects with their mask references, clip ones first
    std::vector<AppliedEffect> decoderEffects;
    size_t decoderLayerEffectStart = SIZE_MAX;

    // clip effects first, then the layer's effects (applied to every clip
    // on the track). decoder-side effects from either list go to the decoder
    const auto processEffect = [&](const AppliedEffect& eff, bool layerEffect) {
        if (!eff.enabled) return;
        // clip effects start relative to the clip, layer effects to the timeline
        if ((layerEffect ? time : contentTime) + 1e-5 < eff.startOffset) return;
        if (auto* pluginMeta = PluginManager::instance().findPlugin(eff.pluginId)) {
            const QString cat = QString::fromStdString(pluginMeta->category);
            if (cat.startsWith("Transitions", Qt::CaseInsensitive)) {
                return;
            }
        }

        AppliedEffect evaluatedEffect = eff;
        for (auto& param : evaluatedEffect.parameters) {
            param.currentVal = evalParam(param);
            // the gpu receives the evaluated value. keeping project curves out
            // of this transient copy prevents stale global-time evaluation
            param.curve = AnimationCurve(param.currentVal);
        }
        auto readParam = [&](size_t index, double fallback) {
            return index < evaluatedEffect.parameters.size() ? evaluatedEffect.parameters[index].currentVal : fallback;
        };
        if (eff.pluginId == "datamosh") {
            iDrop = std::max(iDrop, std::clamp(readParam(0, 0.0), 0.0, 1.0));
            pDup = std::max(pDup, std::clamp(readParam(1, 0.0), 0.0, 1.0));
            pDupCount = std::max(pDupCount, std::max(1, static_cast<int>(readParam(2, 1.0))));
            pDrop = std::max(pDrop, std::clamp(readParam(3, 0.0), 0.0, 1.0));
            datamoshRequested = true;
        } else if (eff.pluginId == "datamosh_bloom") {
            pDup = std::max(pDup, std::clamp(readParam(0, 0.25), 0.0, 1.0));
            pDupCount = std::max(pDupCount, std::max(1, static_cast<int>(readParam(1, 8.0))));
            iDrop = std::max(iDrop, std::clamp(readParam(2, 1.0), 0.0, 1.0));
            datamoshBloomRequested = true;
        } else if (transition && eff.pluginId == "optical_smear") {
            // a transition consumes two input pictures before the normal per-layer source pass
            frameMerge = readParam(0, 0.25);
            frameSmear = readParam(1, 0.1);
            colorBleed = readParam(2, 0.25);
            lumaBias = readParam(3, 0.2);
            smearEnabled = frameMerge > 0.0 || frameSmear > 0.0 || colorBleed > 0.0 || lumaBias > 0.0;
        } else {
            shaderEffects.push_back(std::move(evaluatedEffect));
            return;
        }
        AppliedEffect gate;
        gate.instanceId = eff.instanceId;
        gate.pluginId = eff.pluginId;
        gate.maskRefs = eff.maskRefs;
        decoderEffects.push_back(std::move(gate));
        };
    for (const auto& eff : activeClip->effects) processEffect(eff, false);
    const size_t layerEffectStart = shaderEffects.size();
    decoderLayerEffectStart = decoderEffects.size();
    for (const auto& eff : activeTrack->layerEffects) processEffect(eff, true);

    const bool datamoshEnabled = (datamoshRequested || datamoshBloomRequested) &&
        VideoDecoder::hasEffectiveDatamoshSettings(true, iDrop, pDup, pDupCount, pDrop);
    VideoEngine::instance().setDatamoshing(mediaId, datamoshEnabled, iDrop, pDup, pDupCount, pDrop);
    if (datamoshEnabled && VideoEngine::instance().isAsyncDecodeEnabled()) {
        // prefetch while paused to avoid a stall when playback starts
        VideoEngine::instance().requestFrameAsync(mediaId, sourceTime);
    }
    if (datamoshEnabled && !VideoEngine::instance().hasDatamoshPacketSource(mediaId)) {
        createDatamoshProxyAsync(*activeClip);
        if (preparingExportFrame) {
            exportLayerError = proxyJob
                ? "Datamosh is still preparing video. Wait until it is ready, then retry the export."
                : "Datamosh is unavailable. Reapply the effect to prepare the source, or disable it and retry.";
        }
    }
    VideoEngine::instance().setOpticalSmear(mediaId, smearEnabled, frameMerge, frameSmear, colorBleed, lumaBias);

    // decoder-side effects are baked into the frame, so the renderer needs the
    // untouched frame to let their masks restrict them
    const auto decoderEffectActive = [&](const std::string& id) {
        return (id == "datamosh" && datamoshEnabled) || (id == "datamosh_bloom" && datamoshEnabled) ||
            (id == "optical_smear" && smearEnabled);
    };
    std::vector<AppliedEffect> maskedDecoderEffects;
    size_t maskedDecoderLayerStart = 0;
    bool decoderEffectMasked = false;
    for (size_t index = 0; index < decoderEffects.size(); ++index) {
        if (!decoderEffectActive(decoderEffects[index].pluginId)) continue;
        const bool layerEffect = index >= decoderLayerEffectStart;
        if (!layerEffect) ++maskedDecoderLayerStart;
        const auto& masks = layerEffect ? activeTrack->layerMasks : activeClip->masks;
        decoderEffectMasked = decoderEffectMasked ||
            !MaskGenerator::effectUses(masks, decoderEffects[index].maskRefs).empty();
        maskedDecoderEffects.push_back(std::move(decoderEffects[index]));
    }
    VideoEngine::instance().setCaptureBase(mediaId, decoderEffectMasked);
    if (decoderEffectMasked) setup.decoderEffects = std::move(maskedDecoderEffects);
    setup.decoderLayerEffectStart = maskedDecoderLayerStart;
    setup.shaderEffects = std::move(shaderEffects);
    setup.layerEffectStart = layerEffectStart;
    return setup;
}

void MainWindow::showEffectsLibrary() {
    revealPanel("panelEffects");
    refreshLibraryTarget();
    effectsBrowser->focusSearch();
}

void MainWindow::refreshLibraryTarget() {
    if (!effectsBrowser) return;
    const auto* layer = currentLayer();
    const auto* clip = selectedClipId.isEmpty() || multipleClips ? nullptr : currentClip();
    const bool video = layer && layer->type == TimelineTrackType::Video;
    if (inspectorPanel) inspectorPanel->setEnabled(!video || !layer->locked);
    const QString clipName = video && clip ? QString::fromStdString(clip->name.empty() ? clip->id : clip->name) : QString();
    const QString layerName = video ? (layer->name.empty() ? QString("Video %1").arg(layer->id) : QString::fromStdString(layer->name)) : QString();
    const auto* stack = video && (clip || layerScope) ? activeEffects() : nullptr;
    const int count = stack ? static_cast<int>(std::count_if(stack->begin(), stack->end(), isListedEffect)) : 0;
    effectsBrowser->setTarget(clipName, layerName, layerScope, video && layer->locked, count);
}

void MainWindow::onEffectSelected(const QString& targetId) {
    if (targetId.startsWith("spatial:")) {
        addSpatialPreset(targetId);
        return;
    }
    if (AudioTransitions::isAudio(targetId.toStdString())) {
        applyAudioTransitionNearPlayhead(targetId.toStdString());
        return;
    }
    // the target shown in the browser is the selection, not the topmost
    // composited image at the playhead. those often differ in a layered edit
    auto* track = currentLayer();
    if (!track || track->type != TimelineTrackType::Video) {
        statusBar()->showMessage("Select a video clip or track first.", 3500);
        return;
    }
    if (track->locked) {
        statusBar()->showMessage("Unlock the video track to apply an effect or transition.", 3500);
        return;
    }
    if (const auto* plugin = PluginManager::instance().findPlugin(targetId.toStdString())) {
        if (QString::fromStdString(plugin->category).startsWith("Transitions", Qt::CaseInsensitive)) {
            const auto& tracks = Project::instance().getTracks();
            const int index = static_cast<int>(track - tracks.data());
            if (addTransitionAtCut(index, currentPlayhead, targetId)) refreshActiveEffectsList();
            return;
        }
    }
    addLibraryEffect(targetId, *track, selectedClipId.isEmpty() ? nullptr : currentClip(), false);
}

void MainWindow::addLibraryEffect(const QString& id, TimelineTrack& track, ProjectClip* clip, bool dropped) {
    if (!layerScope && (multipleClips || !clip)) {
        statusBar()->showMessage("Select one video clip or drag the effect onto one.", 3500);
        return;
    }
    if (id == "datamosh" || id == "datamosh_bloom") {
        if (layerScope) {
            for (const auto& target : track.clips) pausedProxies.erase(target.mediaId.empty() ? target.id : target.mediaId);
        } else {
            pausedProxies.erase(clip->mediaId.empty() ? clip->id : clip->mediaId);
        }
    }
    const auto effectId = id.toStdString();
    auto& stack = layerScope ? track.layerEffects : clip->effects;
    // opening an effect already on a clip edits it. an explicit drop can
    // create another instance, as can adding multiple passes to a layer
    const auto previous = std::find_if(stack.begin(), stack.end(), [&](const AppliedEffect& effect) {
        return !dropped && !layerScope && effect.pluginId == effectId;
    });
    const bool existing = previous != stack.end();
    const QString name = effectDisplayNameForId(id);
    std::string instance;
    if (existing) {
        instance = previous->instanceId;
        if (!clip->useClipEffects) {
            AppState::instance().pushUndoState("Enable clip effects");
            clip->useClipEffects = true;
        }
    } else {
        AppState::instance().pushUndoState("Apply " + name);
        if (!layerScope && !clip->useClipEffects) {
            if (stack.empty()) stack = track.effects;
            clip->useClipEffects = true;
        }
        AppliedEffect effect = createEffectTemplate(id);
        effect.startOffset = 0.0;
        inheritEffectMasks(effect, stack, layerScope ? track.layerMasks : clip->masks, layerScope ? nullptr : clip);
        instance = effect.instanceId;
        stack.push_back(std::move(effect));
    }
    const QString destination = layerScope ? QString::fromStdString(track.name) : QString::fromStdString(clip->name);
    refreshActiveEffectsList();
    onTimelineScrubbed(currentPlayhead);
    timelinePanel->update();
    if (activeEffectsList->count() && !instance.empty()) {
        selectActiveEffectRow(QString::fromStdString(instance));
        if (activeEffectsList->currentItem()) revealPanel("panelInspector");
    }
    QString feedback = QString(existing ? "Editing %1 on %2." : "Applied %1 to %2.").arg(name, destination);
    if (track.hidden) {
        feedback += " The track is hidden.";
    } else if (!layerScope && !clip->enabled) {
        feedback += " The clip is disabled.";
    } else if (!layerScope && (currentPlayhead < clip->timelineStart || currentPlayhead >= clip->timelineStart + clip->sourceDuration)) {
        feedback += " Move the playhead onto this clip to preview it.";
    } else if (!layerScope && !activeClipId.isEmpty() && activeClipId != QString::fromStdString(clip->id) &&
               clip->generator != Generators::kAdjustment) {
        feedback += " Another clip is in front at the playhead.";
    }
    statusBar()->showMessage(feedback, 4500);
    const ShaderPlugin* added = existing ? nullptr : PluginManager::instance().findPlugin(effectId);
    if (added && added->usesLut) {
        statusBar()->showMessage("Choose a .cube LUT for Apply LUT (later: right-click it in Active Effects > Choose LUT File).", 5000);
        QTimer::singleShot(0, this, [this, instance] { chooseLutFile(instance); });
    }
}

AppliedEffect* MainWindow::effectForEdit(const QString& key) {
    if (!layerScope && (multipleClips || selectedClipId.isEmpty())) return nullptr;
    auto* stack = activeEffects();
    if (!stack || key.isEmpty()) return nullptr;
    const auto id = key.toStdString();
    for (auto& effect : *stack) {
        if (effect.instanceId == id) return &effect;
    }
    // legacy callers that know only the plugin id. the inspector always
    // sends the instance key when one is available
    for (auto& effect : *stack) {
        if (effect.pluginId == id) return &effect;
    }
    return nullptr;
}

void MainWindow::onActiveEffectSelected(QListWidgetItem* item) {
    if (!item || Project::instance().getTracks().empty()) return;
    QString key = item->data(Qt::UserRole + 1).toString();
    if (key.isEmpty()) key = item->data(Qt::UserRole).toString();
    if (const auto* effect = effectForEdit(key)) {
        // inspecting a layer is UI-only. the compositor, not this selection,
        // determines the frontmost stack and evaluates it at the playhead
        inspectorPanel->loadEffect(key, effect->parameters, currentPlayhead, effectLabel(*effect));
    }
}

void MainWindow::removeSelectedEffect() {
    auto* item = activeEffectsList ? activeEffectsList->currentItem() : nullptr;
    if (!item) return;
    const QString key = item->data(Qt::UserRole + 1).toString();
    removeEffectByKey(key.isEmpty() ? item->data(Qt::UserRole).toString() : key);
}

void MainWindow::removeEffectByKey(const QString& key) {
    if (const auto* track = currentLayer(); track && track->locked) {
        statusBar()->showMessage("Unlock the track to remove effects.", 3000);
        return;
    }
    auto* effect = effectForEdit(key);
    if (!effect) return;
    auto* effects = activeEffects();
    const auto index = effect - effects->data();
    AppState::instance().pushUndoState("Remove " + effectLabel(*effect));
    effects->erase(effects->begin() + index);
    inspectorPanel->clearInspector();
    refreshActiveEffectsList();
    timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
}

TimelineTrack* MainWindow::currentTrack() {
    auto& tracks = Project::instance().getTracks();
    if (tracks.empty()) return nullptr;
    int index = trackControl ? trackControl->getSelectedTrack() : 0;
    if (index < 0 || index >= static_cast<int>(tracks.size())) index = 0;
    return &tracks[index];
}

const TimelineTrack* MainWindow::currentTrack() const {
    const auto& tracks = Project::instance().getTracks();
    if (tracks.empty()) return nullptr;
    int index = trackControl ? trackControl->getSelectedTrack() : 0;
    if (index < 0 || index >= static_cast<int>(tracks.size())) index = 0;
    return &tracks[index];
}

ProjectClip* MainWindow::currentClip() {
    auto& tracks = Project::instance().getTracks();
    if (!selectedClipId.isEmpty()) {
        const std::string wantedId = selectedClipId.toStdString();
        for (auto& track : tracks) {
            for (auto& clip : track.clips) {
                if (clip.id == wantedId) {
                    return &clip;
                }
            }
        }
    }

    auto* track = currentTrack();
    if (!track) return nullptr;
    return clipAtTime(*track, currentPlayhead);
}

const ProjectClip* MainWindow::currentClip() const {
    const auto& tracks = Project::instance().getTracks();
    if (!selectedClipId.isEmpty()) {
        const std::string wantedId = selectedClipId.toStdString();
        for (const auto& track : tracks) {
            for (const auto& clip : track.clips) {
                if (clip.id == wantedId) {
                    return &clip;
                }
            }
        }
    }

    const auto* track = currentTrack();
    if (!track) return nullptr;
    return clipAtTime(*track, currentPlayhead);
}

std::vector<AppliedEffect>* MainWindow::activeEffects() {
    if (layerScope) {
        auto* layer = currentLayer();
        return layer ? &layer->layerEffects : nullptr;
    }
    if (auto* clip = currentClip()) {
        return &clip->effects;
    }
    return nullptr;
}

const std::vector<AppliedEffect>* MainWindow::activeEffects() const {
    if (layerScope) {
        const auto* layer = currentLayer();
        return layer ? &layer->layerEffects : nullptr;
    }
    if (const auto* clip = currentClip()) {
        return &clip->effects;
    }
    return nullptr;
}

// the layer being edited: the track of the selected clip, else the selected
// video track
TimelineTrack* MainWindow::currentLayer() {
    if (const ProjectClip* clip = currentClip()) {
        for (auto& track : Project::instance().getTracks()) {
            for (const auto& c : track.clips) {
                if (&c == clip) return &track;
            }
        }
    }
    TimelineTrack* track = currentTrack();
    return track && track->type == TimelineTrackType::Video ? track : nullptr;
}

const TimelineTrack* MainWindow::currentLayer() const {
    return const_cast<MainWindow*>(this)->currentLayer();
}

void MainWindow::setLayerScope(bool layer) {
    if (layerScope == layer && effectScopeCombo && maskScopeCombo &&
        effectScopeCombo->currentIndex() == (layer ? 1 : 0) && maskScopeCombo->currentIndex() == (layer ? 1 : 0)) {
        return;
    }
    layerScope = layer;
    for (QComboBox* combo : { effectScopeCombo, maskScopeCombo }) {
        if (!combo) continue;
        const QSignalBlocker blocker(combo);
        combo->setCurrentIndex(layer ? 1 : 0);
    }
    if (glWidget) glWidget->setActiveEditMask(nullptr);
    if (inspectorPanel) inspectorPanel->clearInspector();
    refreshActiveEffectsList();
    if (statusBar()) {
        const TimelineTrack* track = currentLayer();
        statusBar()->showMessage(layer
            ? QString("Editing layer effects and masks for %1.").arg(track ? QString::fromStdString(track->name) : "the selected track")
            : QString("Editing the selected clip's effects and masks."), 3000);
    }
}

QString MainWindow::effectDisplayNameForId(const QString& effectId) const {
    if (effectId == "vhs") return "VHS Degradation";
    if (effectId == "crt") return "CRT Simulation";
    if (effectId == "bent") return "Circuit Bent Camera";
    if (effectId == "feedback") return "Feedback Loop";
    if (effectId == "xor") return "XOR Blend";
    if (const auto* builtin = BuiltinEffects::find(effectId.toStdString())) {
        return QString::fromUtf8(builtin->name);
    }
    if (effectId == "milkdrop") return "Milkdrop Visualizer";

    if (auto* plugin = PluginManager::instance().findPlugin(effectId.toStdString())) {
        return QString::fromStdString(plugin->name);
    }
    return effectId;
}

AppliedEffect MainWindow::createEffectTemplate(const QString& effectId) const {
    AppliedEffect effect;
    effect.instanceId = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    effect.pluginId = effectId.toStdString();
    // the renderer and saved keyframes rely on this parameter order
    const auto parameter = [](const std::string& name, const std::string& label, double minimum, double maximum,
                              double initial, bool isBool = false) {
        return ShaderParameter{name, label, minimum, maximum, initial, initial, isBool, AnimationCurve(initial)};
    };
    if (effectId == "datamosh") {
        effect.parameters = {
            parameter("iDrop", "Remove I-Frames", 0.0, 1.0, 0.0, true),
            parameter("pDup", "P-Frame Repeat Chance", 0.0, 1.0, 0.0),
            parameter("pDupCount", "P-Frame Repeat Count", 1.0, 20.0, 1.0),
            parameter("pDrop", "P-Frame Drop Chance", 0.0, 1.0, 0.0)
        };
    } else if (effectId == "datamosh_bloom") {
        effect.parameters = {
            parameter("bloomChance", "Bloom Chance", 0.0, 1.0, 0.25),
            parameter("bloomLength", "Bloom Length (frames)", 2.0, 60.0, 8.0),
            parameter("meltThroughKeyframes", "Melt Through Keyframes", 0.0, 1.0, 1.0, true)
        };
    } else if (effectId == "optical_smear") {
        effect.parameters = {
            parameter("frameMerge", "Frame Merge", 0.0, 1.0, 0.25),
            parameter("frameSmear", "Frame Smear", 0.0, 1.0, 0.1),
            parameter("colorBleed", "Color Bleed", 0.0, 1.0, 0.25),
            parameter("lumaBias", "Luma Bias", 0.0, 1.0, 0.2)
        };
    } else if (BuiltinEffects::isTemporalLogic(effect.pluginId)) {
        const auto operation = effectId.mid(4);
        const auto label = operation.toUpper().toStdString();
        const double mask = effectId == "cpu_and" ? 1.0 : 0.5;
        effect.parameters = {
            parameter(operation.toStdString() + "Value", label + " Bitmask", 0.0, 1.0, mask),
            parameter("intensity", label + " Blend", 0.0, 1.0, 1.0)
        };
    } else if (const auto* plugin = PluginManager::instance().findPlugin(effect.pluginId)) {
        effect.pluginId = plugin->id;
        effect.parameters = plugin->parameters;
    }
    return effect;
}

bool MainWindow::addTransitionAtCut(int trackIndex, double time, const QString& pluginId, double maxDistance) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || rejectIfTrackLocked(trackIndex)) return false;
    auto& track = tracks[trackIndex];
    const auto id = pluginId.toStdString();
    const auto* audio = AudioTransitions::find(id);
    if (bool(audio) != (track.type == TimelineTrackType::Audio)) {
        statusBar()->showMessage(audio ? "Select an audio track for a crossfade." : "Select a video track for a transition.", 3500);
        return false;
    }
    const auto cut = TimelineEdit::nearestTransitionCut(track, time);
    if (!cut || (maxDistance >= 0.0 && std::abs(cut.time() - time) > maxDistance)) {
        statusBar()->showMessage(audio ? "Choose a cut where two audio clips touch."
                                       : "Choose a cut where two video clips touch.", 3500);
        return false;
    }
    const auto* codec = BuiltinTransitions::find(id);
    const auto* plugin = PluginManager::instance().findPlugin(id);
    QString name;
    if (audio) name = QString::fromUtf8(audio->name);
    else if (codec) name = QString::fromUtf8(codec->name);
    else if (plugin) name = QString::fromStdString(plugin->name);
    else {
        statusBar()->showMessage("Transition unavailable. Choose another transition in Effects.", 3500);
        return false;
    }
    const auto existing = std::find_if(track.transitions.begin(), track.transitions.end(), [&](const auto& t) {
        return t.leftClipId == cut.left->id && t.rightClipId == cut.right->id;
    });
    if (existing != track.transitions.end() && existing->pluginId == id) {
        statusBar()->showMessage(name + " is already at this cut. Double-click it to adjust the transition.", 3500);
        return false;
    }
    ProjectTransition trans;
    trans.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    trans.pluginId = id;
    trans.leftClipId = cut.left->id;
    trans.rightClipId = cut.right->id;
    if (plugin) trans.parameters = plugin->parameters;
    if (existing != track.transitions.end()) {
        trans.cutTime = existing->cutTime;
        trans.duration = existing->duration;
        trans.alignment = existing->alignment;
    } else {
        trans.cutTime = cut.time();
        const double preset = codec ? codec->defaultDuration : audio ? AudioTransitions::kDefaultDuration : 1.0;
        trans.duration = std::min({preset, cut.left->sourceDuration * 2.0, cut.right->sourceDuration * 2.0});
    }
    const auto outsideSource = [](const ProjectClip& clip, double at) {
        if (!clip.generator.empty()) return false;
        const double source = clip.sourceAtTimeline(at);
        const auto& mediaId = clip.mediaId.empty() ? clip.id : clip.mediaId;
        if (VideoEngine::instance().isStill(mediaId)) return false;
        const double duration = VideoEngine::instance().getDuration(mediaId);
        return source < -1e-6 || (duration > 0 && source > duration + 1e-6);
    };
    const bool shortHandles = outsideSource(*cut.left, trans.cutTime + trans.duration / 2.0) ||
                              outsideSource(*cut.right, trans.cutTime - trans.duration / 2.0);
    QString message = QString("%1 applied at %2 on %3.").arg(name,
        Timecode::format(cut.time(), sequenceFrameRate(), timecodeFormat), QString::fromStdString(track.name));
    if (shortHandles) {
        message = name + ": not enough extra source media. Trim both sides of the cut or shorten the transition.";
    }
    AppState::instance().pushUndoState("Apply " + name);
    if (existing == track.transitions.end()) track.transitions.push_back(std::move(trans));
    else *existing = std::move(trans);
    updateTransitionStatusLabels();
    timelinePanel->update();
    if (audio) syncAudioTimeline();
    else scheduleEditPreview();
    statusBar()->showMessage(message, shortHandles ? 6500 : 3000);
    return true;
}

std::vector<std::pair<std::string, float>> MainWindow::transitionUniformValues(const ProjectTransition& transition) const {
    // use current plugin parameters, not a potentially stale saved list
    std::vector<std::pair<std::string, float>> values;
    const ShaderPlugin* plugin = PluginManager::instance().findPlugin(transition.pluginId);
    if (!plugin) return values;
    for (const auto& param : plugin->parameters) {
        double value = param.defaultVal;
        for (const auto& stored : transition.parameters) {
            if (stored.name == param.name) {
                value = std::clamp(stored.currentVal, std::min(param.minVal, param.maxVal), std::max(param.minVal, param.maxVal));
                break;
            }
        }
        values.emplace_back(param.name, static_cast<float>(value));
    }
    return values;
}

bool MainWindow::codecTransitionRequest(const ProjectTransition& transition, const ProjectClip& left, const ProjectClip& right,
                                        DatamoshTransition::Request& request, double& windowStart) const {
    const auto* info = BuiltinTransitions::find(transition.pluginId);
    if (!info || transition.duration <= 0.05) return false;
    windowStart = transition.cutTime - transition.duration / 2.0;
    const double windowEnd = transition.cutTime + transition.duration / 2.0;
    const std::string leftMedia = left.mediaId.empty() ? left.id : left.mediaId;
    request.style = transition.pluginId == "datamosh_bloom_transition" ? DatamoshTransition::Style::Bloom : DatamoshTransition::Style::Melt;
    request.leftPath = QString::fromStdString(left.filePath);
    request.rightPath = QString::fromStdString(right.filePath);
    // each side's footage comes through its clip's time map: the window's
    // source range, the average speed across it and the direction
    const auto sourceWindow = [](const ProjectClip& clip, double t0, double t1, double& start, double& speed, bool& reverse) {
        const double a = clip.sourceAtTimeline(t0);
        const double b = clip.sourceAtTimeline(t1);
        start = std::max(0.0, std::min(a, b));
        speed = std::clamp(std::abs(b - a) / std::max(1e-6, t1 - t0), kMinClipSpeed, kMaxClipSpeed);
        reverse = clip.speed.reverse;
    };
    sourceWindow(left, windowStart, transition.cutTime, request.leftSourceStart, request.leftSpeed, request.leftReverse);
    request.leftDuration = transition.cutTime - windowStart;
    sourceWindow(right, transition.cutTime, windowEnd, request.rightSourceStart, request.rightSpeed, request.rightReverse);
    request.rightDuration = windowEnd - transition.cutTime;
    const double fps = VideoEngine::instance().getFps(leftMedia);
    request.fps = fps > 1.0 ? fps : 30.0;
    int width = 0;
    int height = 0;
    if (!VideoEngine::instance().getVideoSize(leftMedia, width, height) || width <= 0 || height <= 0) {
        width = 1280;
        height = 720;
    }
    request.width = width;
    request.height = height;
    for (const auto& [name, value] : transitionUniformValues(transition)) {
        if (name == "moshLength") request.moshLength = value;
        else if (name == "bloomLength") request.bloomLength = value;
        else if (name == "holdOutgoing") request.holdOutgoing = static_cast<int>(std::lround(value));
    }
    return !request.leftPath.isEmpty() && !request.rightPath.isEmpty();
}

MainWindow::CodecTransitionState* MainWindow::ensureCodecTransition(const DatamoshTransition::Request& request) {
    const QString key = DatamoshTransition::cacheKey(request);
    const auto found = codecTransitions.find(key);
    if (found != codecTransitions.end()) return &found->second;

    CodecTransitionState& state = codecTransitions[key];
    state.key = key;
    state.path = DatamoshTransition::cachePath(request);
    state.mediaId = "datamosh_transition_" + key.toStdString();
    state.cancel = std::make_shared<std::atomic_bool>(false);
    state.stageText = "Queued";
    updateTransitionStatusLabels();

    const QPointer<MainWindow> window(this);
    const auto cancel = state.cancel;
    const std::string mediaId = state.mediaId;
    codecTransitionPool.start([window, request, key, cancel, mediaId] {
        auto lastReport = std::make_shared<qint64>(0);
        const auto progress = [window, key, lastReport, cancel](double value, const QString& stage) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - *lastReport < 150 && value < 1.0) return;
            *lastReport = now;
            QMetaObject::invokeMethod(qApp, [window, key, value, stage, cancel] {
                if (!window || cancel->load()) return;
                const auto it = window->codecTransitions.find(key);
                if (it == window->codecTransitions.end() || it->second.stage != CodecTransitionState::Stage::Rendering) return;
                it->second.progress = value;
                it->second.stageText = stage;
                window->updateTransitionStatusLabels();
            }, Qt::QueuedConnection);
        };
        DatamoshTransition::Result result = DatamoshTransition::render(request, progress, cancel.get());
        if (cancel->load()) return;
        VideoEngine::PreparedVideo video;
        if (result.ok) {
            video = VideoEngine::prepareVideo(result.path.toStdString());
            if (!video.main) {
                result.ok = false;
                result.error = "The rendered transition could not be opened.";
            }
        }
        if (result.ok) {
            qInfo().noquote() << "[Transitions] Datamosh rendered:" << result.path << result.frames << "frames,"
                              << result.droppedPackets << "dropped," << result.repeatedPackets << "repeated packets";
        } else if (!result.cancelled) {
            qWarning().noquote() << "[Transitions] Datamosh render failed:" << result.error;
        }
        QMetaObject::invokeMethod(qApp, [window, key, result, cancel, mediaId, video = std::move(video)]() mutable {
            if (!window) return;
            const auto it = window->codecTransitions.find(key);
            if (it == window->codecTransitions.end() || it->second.cancel != cancel) return;
            if (result.cancelled || cancel->load()) {
                window->codecTransitions.erase(it);
            } else {
                if (result.ok) VideoEngine::instance().installVideo(mediaId, std::move(video));
                it->second.stage = result.ok ? CodecTransitionState::Stage::Ready : CodecTransitionState::Stage::Failed;
                it->second.progress = result.ok ? 1.0 : it->second.progress;
                it->second.error = result.error;
            }
            window->updateTransitionStatusLabels();
            if (!window->isPlaying) window->onTimelineScrubbed(window->currentPlayhead);
        }, Qt::QueuedConnection);
    });
    return &state;
}

void MainWindow::editTransition(int trackIndex, int transIndex) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) ||
        transIndex < 0 || transIndex >= static_cast<int>(tracks[trackIndex].transitions.size())) return;
    if (rejectIfTrackLocked(trackIndex)) return;
    const ProjectTransition original = tracks[trackIndex].transitions[transIndex];
    const std::string transitionId = original.id;
    const auto current = [&]() -> ProjectTransition* {
        for (auto& t : Project::instance().getTracks()[trackIndex].transitions) {
            if (t.id == transitionId) return &t;
        }
        return nullptr;
    };
    // preview inside the transition while editing
    if (currentPlayhead < original.cutTime - original.duration / 2.0 || currentPlayhead >= original.cutTime + original.duration / 2.0) {
        onTimelineScrubbed(original.cutTime);
    }

    QDialog dialog(this);
    dialog.setWindowTitle("Transition Properties");
    dialog.setMinimumWidth(420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout();
    layout->addLayout(form);
    auto* typeCombo = new FocusWheel<QComboBox>(&dialog);
    const bool audioTransition = AudioTransitions::isAudio(original.pluginId);
    if (audioTransition) {
        for (const auto& info : AudioTransitions::all()) {
            typeCombo->addItem(QString("Crossfade / %1").arg(info.name), QString(info.id));
        }
    } else {
        for (const auto& plugin : PluginManager::instance().getPlugins()) {
            const QString category = QString::fromStdString(plugin.category);
            if (!category.startsWith("Transitions", Qt::CaseInsensitive)) continue;
            typeCombo->addItem(category.section('/', 1) + " / " + QString::fromStdString(plugin.name), QString::fromStdString(plugin.id));
        }
        typeCombo->model()->sort(0);
    }
    typeCombo->setCurrentIndex(std::max(0, typeCombo->findData(QString::fromStdString(original.pluginId))));
    form->addRow("Type:", typeCombo);
    auto* durationSpin = new FocusWheel<QDoubleSpinBox>(&dialog);
    durationSpin->setRange(0.1, 10.0);
    durationSpin->setDecimals(2);
    durationSpin->setSingleStep(0.1);
    durationSpin->setSuffix(" s");
    durationSpin->setValue(original.duration);
    form->addRow("Duration:", durationSpin);
    auto* description = new QLabel(&dialog);
    description->setWordWrap(true);
    description->setProperty("zRole", "hint");
    layout->addWidget(description);
    auto* paramsHost = new QWidget(&dialog);
    auto* paramsForm = new QFormLayout(paramsHost);
    paramsForm->setContentsMargins(0, 6, 0, 0);
    layout->addWidget(paramsHost);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    const auto refreshPreview = [this] {
        updateTransitionStatusLabels();
        if (timelinePanel) timelinePanel->update();
        onTimelineScrubbed(currentPlayhead);
    };
    // builds one control per parameter of the selected transition type
    std::function<void()> rebuildParams;
    rebuildParams = [&, refreshPreview]() {
        while (paramsForm->count() > 0) {
            auto* item = paramsForm->takeAt(0);
            if (QWidget* widget = item->widget()) {
                widget->hide();
                widget->deleteLater();
            }
            delete item;
        }
        ProjectTransition* transition = current();
        if (const auto* audio = transition ? AudioTransitions::find(transition->pluginId) : nullptr) {
            description->setText(QString::fromUtf8(audio->description));
            paramsForm->addRow(new QLabel("Crossfades are set by their type and duration.", paramsHost));
            return;
        }
        const ShaderPlugin* plugin = transition ? PluginManager::instance().findPlugin(transition->pluginId) : nullptr;
        description->setText(plugin ? QString::fromStdString(plugin->description) : QString("This transition type is not installed."));
        if (!plugin) return;
        // stored values by name; parameters the type doesn't have are dropped
        std::vector<ShaderParameter> merged = plugin->parameters;
        for (auto& param : merged) {
            for (const auto& stored : transition->parameters) {
                if (stored.name == param.name) param.currentVal = std::clamp(stored.currentVal, param.minVal, param.maxVal);
            }
        }
        transition->parameters = merged;
        if (merged.empty()) {
            paramsForm->addRow(new QLabel("This transition has no adjustable parameters.", paramsHost));
            return;
        }
        for (const auto& param : merged) {
            const std::string name = param.name;
            const QString label = QString::fromStdString(param.label.empty() ? param.name : param.label);
            if (param.isBool) {
                auto* check = new QCheckBox(paramsHost);
                check->setChecked(param.currentVal >= 0.5);
                connect(check, &QCheckBox::toggled, paramsHost, [current, name, refreshPreview](bool on) {
                    if (ProjectTransition* t = current()) {
                        for (auto& p : t->parameters) if (p.name == name) p.currentVal = on ? 1.0 : 0.0;
                    }
                    refreshPreview();
                });
                paramsForm->addRow(label + ":", check);
            } else {
                auto* spin = new FocusWheel<QDoubleSpinBox>(paramsHost);
                const double span = std::abs(param.maxVal - param.minVal);
                spin->setDecimals(span >= 50.0 ? 0 : (span >= 5.0 ? 1 : 3));
                spin->setRange(param.minVal, param.maxVal);
                spin->setSingleStep(span / 100.0);
                spin->setValue(param.currentVal);
                connect(spin, &QDoubleSpinBox::valueChanged, paramsHost, [current, name, refreshPreview](double value) {
                    if (ProjectTransition* t = current()) {
                        for (auto& p : t->parameters) if (p.name == name) p.currentVal = value;
                    }
                    refreshPreview();
                });
                paramsForm->addRow(label + ":", spin);
            }
        }
    };
    rebuildParams();
    connect(typeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&, refreshPreview](int) {
        if (ProjectTransition* transition = current()) {
            transition->pluginId = typeCombo->currentData().toString().toStdString();
            if (const auto* info = BuiltinTransitions::find(transition->pluginId)) {
                durationSpin->setValue(std::max(durationSpin->value(), info->defaultDuration));
            }
        }
        rebuildParams();
        refreshPreview();
    });
    connect(durationSpin, &QDoubleSpinBox::valueChanged, &dialog, [&, refreshPreview](double value) {
        if (ProjectTransition* transition = current()) transition->duration = value;
        refreshPreview();
    });

    const bool accepted = dialog.exec() == QDialog::Accepted;
    ProjectTransition* transition = current();
    if (!transition) return;
    const ProjectTransition edited = *transition;
    // one undo step holding the state from before the dialog
    *transition = original;
    if (accepted) {
        AppState::instance().pushUndoState();
        if (ProjectTransition* again = current()) *again = edited;
    }
    refreshPreview();
}

void MainWindow::updateTransitionStatusLabels() {
    if (!timelinePanel || updatingTransitionLabels) return;
    std::map<std::string, QString> labels;
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& transition : track.transitions) {
            if (!BuiltinTransitions::isCodecTransition(transition.pluginId)) continue;
            const ProjectClip* left = TimelineEdit::clipById(Project::instance().getTracks(), transition.leftClipId);
            const ProjectClip* right = TimelineEdit::clipById(Project::instance().getTracks(), transition.rightClipId);
            DatamoshTransition::Request request;
            double windowStart = 0.0;
            if (!left || !right || !codecTransitionRequest(transition, *left, *right, request, windowStart)) {
                labels[transition.id] = "needs both clips";
                continue;
            }
            auto it = codecTransitions.find(DatamoshTransition::cacheKey(request));
            if (it == codecTransitions.end()) {
                // render as soon as the transition exists (or changes), not
                // only when the playhead reaches it
                if (!updatingTransitionLabels) {
                    updatingTransitionLabels = true;
                    ensureCodecTransition(request);
                    updatingTransitionLabels = false;
                }
                it = codecTransitions.find(DatamoshTransition::cacheKey(request));
            }
            if (it == codecTransitions.end()) {
                labels[transition.id] = "not rendered";
            } else if (it->second.stage == CodecTransitionState::Stage::Rendering) {
                labels[transition.id] = QString("rendering %1%").arg(qRound(it->second.progress * 100));
            } else if (it->second.stage == CodecTransitionState::Stage::Failed) {
                labels[transition.id] = "failed";
            }
        }
    }
    timelinePanel->setTransitionStatus(labels);
}

bool MainWindow::prepareCodecTransitionsForExport() {
    // every datamosh transition must be rendered before export starts, so
    // the export shows exactly what the preview shows
    std::vector<QString> keys;
    for (const auto& track : Project::instance().getTracks()) {
        if (track.type == TimelineTrackType::Audio || track.hidden) continue;
        for (const auto& transition : track.transitions) {
            if (!BuiltinTransitions::isCodecTransition(transition.pluginId)) continue;
            const ProjectClip* left = TimelineEdit::clipById(Project::instance().getTracks(), transition.leftClipId);
            const ProjectClip* right = TimelineEdit::clipById(Project::instance().getTracks(), transition.rightClipId);
            DatamoshTransition::Request request;
            double windowStart = 0.0;
            if (!left || !right || !codecTransitionRequest(transition, *left, *right, request, windowStart)) continue;
            if (CodecTransitionState* state = ensureCodecTransition(request)) {
                if (state->stage == CodecTransitionState::Stage::Failed) {
                    // retry once for the export (the source may be back)
                    const QString key = state->key;
                    codecTransitions.erase(key);
                    ensureCodecTransition(request);
                }
                keys.push_back(DatamoshTransition::cacheKey(request));
            }
        }
    }
    if (keys.empty()) return true;
    const auto pending = [&] {
        int count = 0;
        for (const QString& key : keys) {
            const auto it = codecTransitions.find(key);
            if (it != codecTransitions.end() && it->second.stage == CodecTransitionState::Stage::Rendering) ++count;
        }
        return count;
    };
    if (pending() > 0) {
        QProgressDialog dialog(stackRendering ? "Rendering datamosh transitions for previews…" : "Rendering datamosh transitions for export…",
                               stackRendering ? "Cancel" : "Cancel Export", 0, static_cast<int>(keys.size()) * 100, this);
        dialog.setWindowModality(Qt::WindowModal);
        dialog.setMinimumDuration(0);
        while (pending() > 0) {
            int value = 0;
            for (const QString& key : keys) {
                const auto it = codecTransitions.find(key);
                value += it == codecTransitions.end() ? 0 : qRound(it->second.progress * 100);
            }
            dialog.setValue(value);
            QApplication::processEvents(QEventLoop::AllEvents, 50);
            if (dialog.wasCanceled()) return false; // renders continue for the preview
            QThread::msleep(20);
        }
    }
    QStringList failures;
    for (const QString& key : keys) {
        const auto it = codecTransitions.find(key);
        if (it != codecTransitions.end() && it->second.stage == CodecTransitionState::Stage::Failed) failures << it->second.error;
    }
    if (failures.isEmpty()) return true;
    if (stackRendering) {
        statusBar()->showMessage("Could not pre-render a datamosh transition: " + failures.front(), 8000);
        return false;
    }
    const auto choice = QMessageBox::warning(this, "Datamosh Transitions",
        QString("%1 datamosh transition(s) could not be rendered:\n\n%2\n\nExport them as plain cuts (as the preview shows), or cancel?")
            .arg(failures.size()).arg(failures.join("\n")),
        QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel);
    return choice == QMessageBox::Ok;
}

bool MainWindow::trackedMaskOn(const ProjectClip& clip) const {
    if (clip.detectionScan.value("effectMask").toObject().value("enabled").toBool(false)) return true;
    return applyMaskCheck && applyMaskCheck->isChecked() &&
        (detectionSourceClipId.isEmpty() || detectionSourceClipId.toStdString() == clip.id);
}

bool MainWindow::trackedMaskInverted(const ProjectClip& clip) const {
    const QJsonObject settings = clip.detectionScan.value("effectMask").toObject();
    if (settings.contains("invert")) return settings.value("invert").toBool();
    return invertMaskCheck && invertMaskCheck->isChecked();
}

bool MainWindow::canUseTrackedSubjects(const AppliedEffect& effect, const MaskOwner& owner) const {
    return !owner.layer && owner.clip && !BuiltinEffects::isDecoderEffect(effect.pluginId);
}

void MainWindow::ensureTrackedSubjectRefs(ProjectClip& clip) {
    const bool anyTracked = std::any_of(clip.effects.begin(), clip.effects.end(), [](const AppliedEffect& effect) {
        return EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) != nullptr;
    });
    if (anyTracked) return;
    // seed shader effects only when no explicit subject references exist
    for (auto& effect : clip.effects) {
        if (BuiltinEffects::isDecoderEffect(effect.pluginId) || !isListedEffect(effect)) continue;
        EffectMasks::setRef(effect, EffectMasks::kTrackedSubjects, true, false);
    }
}

void MainWindow::inheritEffectMasks(AppliedEffect& effect, const std::vector<AppliedEffect>& existing,
    const std::vector<ClipMask>& masks, const ProjectClip* clip) {
    effect.maskRefs = EffectMasks::inheritedRefs(existing, masks);
    if (!clip || BuiltinEffects::isDecoderEffect(effect.pluginId)) return;
    std::vector<const AppliedEffect*> shaderEffects;
    for (const auto& other : existing) {
        if (!BuiltinEffects::isDecoderEffect(other.pluginId) && isListedEffect(other)) shaderEffects.push_back(&other);
    }
    bool outside = false;
    if (EffectMasks::inherits(shaderEffects, EffectMasks::kTrackedSubjects, trackedMaskOn(*clip), false, &outside)) {
        EffectMasks::setRef(effect, EffectMasks::kTrackedSubjects, true, outside);
    }
}

QString MainWindow::effectRegionKey(const AppliedEffect& effect, const MaskOwner& owner) const {
    std::vector<EffectMaskRef> refs;
    for (const auto& mask : *owner.masks) {
        if (!EffectMasks::isEffectMask(mask)) continue;
        if (const EffectMaskRef* ref = EffectMasks::findRef(effect, mask.id)) refs.push_back(*ref);
    }
    const EffectMaskRef* tracked = canUseTrackedSubjects(effect, owner)
        ? EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) : nullptr;
    if (refs.empty()) {
        if (!tracked) return "whole";
        // shown as the subjects the effect actually covers after detect's invert
        const bool outside = tracked->outside != trackedMaskInverted(*owner.clip);
        return outside ? "tracked:out" : "tracked:in";
    }
    if (refs.size() == 1 && !tracked) {
        return QString(refs.front().outside ? "out:" : "in:") + QString::fromStdString(refs.front().maskId);
    }
    return "custom";
}

QString MainWindow::effectRegionSummary(const AppliedEffect& effect, const MaskOwner& owner) const {
    QStringList parts;
    for (const auto& mask : *owner.masks) {
        if (!EffectMasks::isEffectMask(mask)) continue;
        if (const EffectMaskRef* ref = EffectMasks::findRef(effect, mask.id)) {
            parts << QString(ref->outside ? "outside %1" : "inside %1").arg(quotedMaskName(mask)) +
                (mask.enabled ? QString() : QString(" (off)"));
        }
    }
    if (canUseTrackedSubjects(effect, owner) && EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects)) {
        parts << (parts.isEmpty() ? QString("tracked subjects") : QString("tracked subjects when those masks are off"));
    }
    if (parts.isEmpty()) return owner.layer ? QString("the whole layer") : QString("the whole clip");
    return parts.join(", ");
}

void MainWindow::populateEffectRegionCombo(QComboBox* combo, const AppliedEffect& effect, const MaskOwner& owner) {
    if (!combo || !owner) return;
    struct Entry {
        QString text;
        QString key;
        QString tip;
        bool enabled = true;
        bool separator = false;
        QString swatch; // "#RRGGBB": a colour chip (masks)
    };
    std::vector<Entry> entries;
    const auto add = [&entries](const QString& text, const QString& key, const QString& tip, bool enabled = true,
                                const QString& swatch = QString()) {
        entries.push_back({text, key, tip, enabled, false, swatch});
    };
    const auto separator = [&entries] { entries.push_back({QString(), QString(), QString(), true, true, QString()}); };

    const QString key = effectRegionKey(effect, owner);
    const TimelineTrack* layer = currentLayer();
    const QString trackName = layer ? QString::fromStdString(layer->name) : QString("this track");

    if (key == "custom") {
        // several masks: shown as they are; edit them in the masks panel
        add("Masks: " + effectRegionSummary(effect, owner), "custom",
            "Limited by several masks. Choose one option here to replace them, or edit them in the Masks panel.", false);
    }
    add(owner.layer ? "Whole layer" : "Whole clip", "whole",
        owner.layer ? QString("Every clip on %1, not limited by a mask").arg(trackName)
                    : QString("The entire clip, not limited by a mask"));

    if (canUseTrackedSubjects(effect, owner) &&
        (!owner.clip->detectionScan.isEmpty() || trackedMaskOn(*owner.clip) ||
         EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects))) {
        separator();
        const QString off = trackedMaskOn(*owner.clip) ? QString() : QString(" (turns the subject mask on)");
        add("Inside tracked subjects", "tracked:in",
            "Only on the subjects tracked in Detect (its mask shape, feather and hidden subjects apply)" + off);
        add("Outside tracked subjects", "tracked:out", "Everywhere except the subjects tracked in Detect" + off);
    }

    separator();
    int effectMaskCount = 0;
    for (const auto& mask : *owner.masks) {
        if (!EffectMasks::isEffectMask(mask)) continue;
        ++effectMaskCount;
        const QString name = quotedMaskName(mask) + (mask.enabled ? QString() : QString(" (off)"));
        const QString id = QString::fromStdString(mask.id);
        const QString chip = LabelUi::color(mask.color, Labels::kDefaultMask).name();
        add("Inside " + name, "in:" + id, "Runs only inside this mask", true, chip);
        add("Outside " + name, "out:" + id, "Runs everywhere except inside this mask", true, chip);
    }
    if (effectMaskCount == 0) {
        add("Inside a mask… (draw one in Masks)", "none", "Draw a mask in the Masks panel, then choose it here", false);
    }

    separator();
    if (owner.layer) {
        const ProjectClip* clip = currentClip();
        const bool clipOnLayer = clip && layer && std::any_of(layer->clips.begin(), layer->clips.end(),
            [clip](const ProjectClip& c) { return &c == clip; });
        const bool duplicate = clipOnLayer && std::any_of(clip->effects.begin(), clip->effects.end(),
            [&effect](const AppliedEffect& e) { return e.pluginId == effect.pluginId; });
        add(clipOnLayer ? QString("Only the clip “%1”").arg(QString::fromStdString(clip->name))
                        : QString("Only one clip (select a clip first)"),
            "clip", duplicate ? QString("That clip already has this effect")
                              : QString("Move this effect from the layer to the selected clip"),
            clipOnLayer && !duplicate);
    } else {
        add(QString("Everything on %1").arg(trackName), "layer",
            "Move this effect to the layer: it applies to every clip on the track", layer != nullptr);
    }
    const QString tooltip = QString("Applies to %1").arg(effectRegionSummary(effect, owner));

    // rebuild only when something changed, and never under an open popup
    // (mask edits and playback refresh these rows often)
    QString signature = key + QLatin1Char('\n') + tooltip;
    for (const Entry& entry : entries) {
        signature += QString("\n%1|%2|%3|%4|%5").arg(entry.text, entry.key).arg(entry.enabled).arg(entry.separator).arg(entry.swatch);
    }
    if (combo->property("regionSignature").toString() == signature) return;
    if (combo->view() && combo->view()->isVisible()) return;

    const QSignalBlocker blocker(combo);
    combo->clear();
    auto* model = qobject_cast<QStandardItemModel*>(combo->model());
    for (const Entry& entry : entries) {
        if (entry.separator) {
            if (combo->count() > 0) combo->insertSeparator(combo->count());
            continue;
        }
        if (entry.swatch.isEmpty()) {
            combo->addItem(entry.text, entry.key);
        } else {
            combo->addItem(LabelUi::swatch(QColor(entry.swatch)), entry.text, entry.key);
        }
        const int row = combo->count() - 1;
        combo->setItemData(row, entry.tip, Qt::ToolTipRole);
        if (!entry.enabled && model) {
            if (QStandardItem* item = model->item(row)) item->setEnabled(false);
        }
    }
    combo->setCurrentIndex(std::max(0, combo->findData(key)));
    combo->setToolTip(tooltip);
    combo->setProperty("regionSignature", signature);
}

void MainWindow::refreshActiveEffectsList() {
    refreshSelectionControls();
    refreshMotionPanel();
    refreshLibraryTarget();
    if (!activeEffectsList) {
        refreshCustomMaskList();
        return;
    }

    QString selectedInstance;
    if (activeEffectsList->currentItem()) {
        selectedInstance = activeEffectsList->currentItem()->data(Qt::UserRole + 1).toString();
    }

    activeEffectsList->clear();

    const auto* layer = currentLayer();
    const bool editable = layer && !layer->locked;
    activeEffectsList->setDragEnabled(editable);
    const bool validTarget = layer && layer->type == TimelineTrackType::Video &&
                             (layerScope || (!selectedClipId.isEmpty() && !multipleClips));
    const auto* effects = validTarget ? activeEffects() : nullptr;
    const MaskOwner owner = currentMaskOwner();
    activeEffectsList->setAccessibleDescription(!validTarget ? "Select a video clip or choose a video layer."
        : !editable ? "This track is locked. Unlock it on the timeline to add effects."
        : layerScope ? "No layer effects. Choose Add effect to affect this track."
                     : "No clip effects. Choose Add effect to get started.");
    if (!effects || !owner) {
        if (!selectedInstance.isEmpty() && inspectorPanel) inspectorPanel->clearInspector();
        refreshCustomMaskList();
        return;
    }

    int restoreRow = -1;
    for (const auto& eff : *effects) {
        if (!isListedEffect(eff)) continue;
        const QString id = QString::fromStdString(eff.pluginId);
        const QString instanceId = QString::fromStdString(eff.instanceId);
        const QString name = effectLabel(eff);
        auto* item = new QListWidgetItem(activeEffectsList);
        item->setData(Qt::UserRole, id);
        item->setData(Qt::UserRole + 1, instanceId);
        item->setData(Qt::UserRole + 2, name);

        // each row: the effect, and where it applies (the clip, a mask, the
        // tracked subjects or the whole layer) as a dropdown
        auto* row = new QWidget(activeEffectsList);
        row->setObjectName("activeEffectRow");
        row->setAttribute(Qt::WA_TranslucentBackground);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(6, 2, 4, 2);
        layout->setSpacing(6);
        auto* enabled = new QCheckBox(row);
        enabled->setObjectName("effectEnabled");
        enabled->setAccessibleName("Enable " + name);
        enabled->setToolTip(eff.enabled ? "Bypass this effect. Keep its settings and keys." : "Enable this effect");
        enabled->setChecked(eff.enabled);
        enabled->setEnabled(editable);
        connect(enabled, &QCheckBox::clicked, this, [this, instanceId, scope = owner.idBase](bool on) {
            if (currentMaskOwner().idBase == scope) changeStackEffect(instanceId, on ? StackCommand::Enable : StackCommand::Bypass);
        }, Qt::QueuedConnection);
        layout->addWidget(enabled);
        auto* label = new ElidedLabel(name, row);
        label->setObjectName("activeEffectName");
        label->setEnabled(eff.enabled);
        label->setMinimumWidth(40);
        const QString title = eff.name.empty() ? name : QString("%1 (%2)").arg(name, effectDisplayNameForId(id));
        row->setToolTip(title + "\nDrag to reorder. Right-click for effect options.");
        auto* combo = new EffectTargetCombo(row);
        combo->setObjectName("effectAppliesTo");
        combo->setAccessibleName("Apply " + name + " to");
        combo->setEnabled(editable);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(10);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setFocusPolicy(Qt::StrongFocus);
        layout->addWidget(label, 2);
        layout->addWidget(combo, 3);
        populateEffectRegionCombo(combo, eff, owner);
        // apply after the combo's signal returns: the change rebuilds this list
        connect(combo, qOverload<int>(&QComboBox::activated), this, [this, combo, instanceId](int) {
            const QString key = combo->currentData().toString();
            QMetaObject::invokeMethod(this, [this, instanceId, key] { setEffectRegion(instanceId, key); },
                Qt::QueuedConnection);
        });
        item->setSizeHint(QSize(row->minimumSizeHint().width(), std::max(row->sizeHint().height(), 28)));
        activeEffectsList->setItemWidget(item, row);
        if (!selectedInstance.isEmpty() && instanceId == selectedInstance) {
            restoreRow = activeEffectsList->count() - 1;
        }
    }

    if (restoreRow >= 0) {
        activeEffectsList->setCurrentRow(restoreRow);
    } else if (!selectedInstance.isEmpty() && inspectorPanel) {
        inspectorPanel->clearInspector();
        timelinePanel->selectParameter({}, {});
    }
    refreshCustomMaskList();
    refreshDetectionMaskTargets();
}

void MainWindow::setEffectRegion(const QString& instanceId, const QString& key) {
    if (const auto* layer = currentLayer(); !layer || layer->locked) {
        refreshActiveEffectsList();
        return;
    }
    if (key.isEmpty() || key == "custom" || key == "none") {
        refreshActiveEffectsList();
        return;
    }
    if (key == "layer") {
        moveEffectToLayer(instanceId);
        return;
    }
    if (key == "clip") {
        moveEffectToClip(instanceId);
        return;
    }
    MaskOwner owner = currentMaskOwner();
    if (!owner) return;
    const std::string wanted = instanceId.toStdString();
    const auto it = std::find_if(owner.effects->begin(), owner.effects->end(),
        [&wanted](const AppliedEffect& effect) { return effect.instanceId == wanted; });
    if (it == owner.effects->end()) return;

    std::vector<EffectMaskRef> refs;
    bool turnSubjectMaskOn = false;
    if (key.startsWith("in:") || key.startsWith("out:")) {
        refs.push_back({key.section(':', 1).toStdString(), key.startsWith("out:")});
    } else if (key.startsWith("tracked:")) {
        // stored relative to detect's invert so the choice is what is seen
        const bool invert = owner.clip && trackedMaskInverted(*owner.clip);
        refs.push_back({EffectMasks::kTrackedSubjects, (key == "tracked:out") != invert});
        turnSubjectMaskOn = owner.clip && !trackedMaskOn(*owner.clip) && applyMaskCheck;
    }
    if (refs == it->maskRefs && !turnSubjectMaskOn) {
        refreshActiveEffectsList();
        return;
    }
    AppState::instance().pushUndoState();
    it->maskRefs = std::move(refs);
    const QString name = effectLabel(*it);
    const QString summary = effectRegionSummary(*it, owner);
    if (turnSubjectMaskOn) applyMaskCheck->setChecked(true);
    refreshActiveEffectsList();
    onTimelineScrubbed(currentPlayhead);
    if (timelinePanel) timelinePanel->update();
    if (statusBar()) statusBar()->showMessage(QString("%1 now applies to %2.").arg(name, summary), 4000);
}

void MainWindow::moveEffectToLayer(const QString& instanceId) {
    ProjectClip* clip = currentClip();
    TimelineTrack* layer = currentLayer();
    if (!clip || !layer || layerScope) return;
    const std::string wanted = instanceId.toStdString();
    const auto it = std::find_if(clip->effects.begin(), clip->effects.end(),
        [&wanted](const AppliedEffect& effect) { return effect.instanceId == wanted; });
    if (it == clip->effects.end()) return;
    AppState::instance().pushUndoState();
    AppliedEffect effect = std::move(*it);
    clip->effects.erase(it);
    // clip masks do not exist on the layer; the effect covers everything
    effect.maskRefs.clear();
    // clip effects start on the clip's footage, layer effects on the timeline
    effect.startOffset = effect.startOffset > 1e-9 ? clip->timelineAtContent(effect.startOffset) : 0.0;
    effect.startBeforeIn.reset();
    const QString name = effectDisplayNameForId(QString::fromStdString(effect.pluginId));
    layer->layerEffects.push_back(std::move(effect));
    setLayerScope(true);
    selectActiveEffectRow(instanceId);
    onTimelineScrubbed(currentPlayhead);
    if (timelinePanel) timelinePanel->update();
    if (statusBar()) {
        statusBar()->showMessage(QString("%1 moved to the layer: it now applies to every clip on %2.")
            .arg(name, QString::fromStdString(layer->name)), 4500);
    }
}

void MainWindow::moveEffectToClip(const QString& instanceId) {
    TimelineTrack* layer = currentLayer();
    ProjectClip* clip = currentClip();
    if (!layer || !clip || !layerScope) return;
    const bool clipOnLayer = std::any_of(layer->clips.begin(), layer->clips.end(),
        [clip](const ProjectClip& c) { return &c == clip; });
    if (!clipOnLayer) return;
    const std::string wanted = instanceId.toStdString();
    const auto it = std::find_if(layer->layerEffects.begin(), layer->layerEffects.end(),
        [&wanted](const AppliedEffect& effect) { return effect.instanceId == wanted; });
    if (it == layer->layerEffects.end()) return;
    if (std::any_of(clip->effects.begin(), clip->effects.end(),
            [&it](const AppliedEffect& e) { return e.pluginId == it->pluginId; })) {
        if (statusBar()) statusBar()->showMessage("That clip already has this effect.", 3500);
        refreshActiveEffectsList();
        return;
    }
    AppState::instance().pushUndoState();
    AppliedEffect effect = std::move(*it);
    layer->layerEffects.erase(it);
    effect.maskRefs.clear();
    // layer effects start on the timeline; clip effects on the clip's footage
    effect.startBeforeIn.reset();
    effect.startOffset = effect.startOffset > clip->timelineStart + 1e-9
        ? std::clamp(clip->contentAtTimeline(std::min(effect.startOffset, clip->timelineStart + clip->sourceDuration)),
                     0.0, clip->sourceSpan())
        : 0.0;
    clip->useClipEffects = true;
    const QString name = effectDisplayNameForId(QString::fromStdString(effect.pluginId));
    clip->effects.push_back(std::move(effect));
    setLayerScope(false);
    selectActiveEffectRow(instanceId);
    onTimelineScrubbed(currentPlayhead);
    if (timelinePanel) timelinePanel->update();
    if (statusBar()) {
        statusBar()->showMessage(QString("%1 moved to the clip “%2” only.")
            .arg(name, QString::fromStdString(clip->name)), 4500);
    }
}

void MainWindow::selectActiveEffectRow(const QString& instanceId) {
    if (!activeEffectsList) return;
    for (int row = 0; row < activeEffectsList->count(); ++row) {
        if (activeEffectsList->item(row)->data(Qt::UserRole + 1).toString() == instanceId) {
            activeEffectsList->setCurrentRow(row);
            onActiveEffectSelected(activeEffectsList->item(row));
            return;
        }
    }
}

void MainWindow::onParameterChanged(const QString& effectId, const QString& paramName, double value) {
    if (const auto* layer = currentLayer(); !layer || layer->locked) return;
    auto* effect = effectForEdit(effectId);
    if (!effect) return;
    for (auto& param : effect->parameters) {
        if (QString::fromStdString(param.name) != paramName) continue;
        const QString undoKey = QString::fromStdString(effect->instanceId) + QLatin1Char('/') + paramName;
        if (undoKey != lastParameterUndoKey || !lastParameterUndoClock.isValid() || lastParameterUndoClock.elapsed() > 1500) {
            AppState::instance().pushUndoState("Adjust " + effectLabel(*effect));
        }
        lastParameterUndoKey = undoKey;
        lastParameterUndoClock.restart();
        param.currentVal = value;
        param.curve.setDefaultValue(value);
        if (!param.curve.getKeyframes().empty()) {
            param.curve.insertKeyframe(currentPlayhead, value);
            timelinePanel->update();
        }
        AppState::instance().notifyStateChanged();
        if (inspectorPanel) inspectorPanel->syncParameters(effect->parameters);
        onTimelineScrubbed(currentPlayhead);
        return;
    }
}

void MainWindow::exportVideo() {
    if (proxyJob) {
        statusBar()->showMessage("Wait for Datamosh to finish preparing video or cancel it before exporting.", 6000);
        return;
    }
    if (detectionScanInProgress && liveDetectEnabled) {
        statusBar()->showMessage("Finish or cancel the scan before exporting with live detection.", 5000);
        return;
    }
    if (!prepareCodecTransitionsForExport()) return;
    refreshAutoSequenceSize();
    // exports run the gpu and encoder hard; snapshot unsaved work first
    runAutosave(QStringLiteral("export"));
    QString exportMediaId;
    for (const auto& track : Project::instance().getTracks()) {
        if (track.type != TimelineTrackType::Video) continue;
        for (const auto& clip : track.clips) {
            if (exportMediaId.isEmpty() || QString::fromStdString(clip.id) == activeClipId) {
                exportMediaId = QString::fromStdString(clip.mediaId.empty() ? clip.id : clip.mediaId);
            }
        }
    }
    const double returnTime = currentPlayhead;
    MediaExporter::exportVideo(
        this, exportMediaId, currentProjectPath, glWidget,
        [this, returnTime](double) { onTimelineScrubbed(returnTime); },
        [this] { togglePlayback(); },
        isPlaying, markIn, markOut, sequenceFrameSize(), sequenceFrameRate(),
        [this](double time, QSize canvas, const std::function<bool()>& cancelled) {
            return prepareExportFrame(time, cancelled, canvas);
        },
        [this](const QString& path, const QString& details) { showExportResult(path, details); },
        [this] { statusBar()->showMessage("Export canceled. No output was replaced.", 5000); });
}

QString MainWindow::prepareExportFrame(double time, const std::function<bool()>& cancelled, QSize canvas) {
    QScopedValueRollback<bool> preparing(preparingExportFrame, true);
    QScopedValueRollback<QSize> target(exportCanvas, canvas.isEmpty() ? sequenceFrameSize() : canvas);
    latestDetectionFrame.reset();
    exportLayerError.clear();
    // pre-rendering does not move the timeline, inspector or audio clock
    if (stackRendering) presentTimeline(time);
    else onTimelineScrubbed(time);
    if (!exportLayerError.isEmpty()) return exportLayerError;
    if (!latestDetectionFrame) {
        if (!activeClipId.isEmpty()) return "The video frame could not be decoded. Check the source and retry.";
        return {};
    }
    const bool hasPrecomputed = displayingScan && detectionSourceClipId == latestDetectionFrameClipId;
    if (liveDetectEnabled && !hasPrecomputed) {
        if (!detectionWorker) return "Live detection is unavailable. Scan the clip before exporting.";
        const auto error = runExportDetection(cancelled);
        if (!error.isEmpty()) return error;
    }
    if (!glWidget || !applyMaskCheck || !applyMaskCheck->isChecked()) return {};
    ++maskGeneration;
    if (currentDetections.empty() || detectionSourceClipId != latestDetectionFrameClipId) {
        glWidget->setMaskData(1, 1, {0});
    } else {
        if (currentDetectionFrameWidth <= 0 || currentDetectionFrameHeight <= 0) {
            return "The detection mask has invalid dimensions. Rescan the clip and retry.";
        }
        const DetectionShape shape = detectionShapeCombo
            ? static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt())
            : DetectionShape::Rectangle;
        const float scale = trackedMaskScale();
        const float feather = (maskFeatherSlider ? static_cast<float>(maskFeatherSlider->value()) : 6.0f) * scale;
        const float padding = (maskPaddingSlider ? static_cast<float>(maskPaddingSlider->value()) : 0.0f) * scale;
        const float outlineWidth = (maskOutlineWidthSlider ? static_cast<float>(maskOutlineWidthSlider->value()) : 6.0f) * scale;
        glWidget->setMaskData(currentDetectionFrameWidth, currentDetectionFrameHeight,
            Detector::buildMaskFromBoxes(currentDetectionFrameWidth, currentDetectionFrameHeight,
                currentDetections, feather, shape, outlineWidth, padding));
    }
    appliedMaskGeneration = maskGeneration;
    return {};
}
