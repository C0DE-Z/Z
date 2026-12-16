#include "mainwindow.h"
#include <QAbstractButton>
#include <QAbstractItemView>
#include "ui/launchscreen.h"
#include "core/project.h"
#include "core/effectmasks.h"
#include "core/labels.h"
#include "core/timecode.h"
#include "core/audiotransitions.h"
#include "engine/generators.h"
#include "ui/components/audiomixerpanel.h"
#include "ui/components/sourcemonitor.h"
#include "ui/labelui.h"
#include "engine/audioengine.h"
#include "engine/builtineffects.h"
#include "engine/pluginmanager.h"
#include <QFileDialog>
#include <QMenuBar>
#include <QActionGroup>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QTreeWidgetItemIterator>
#include <QComboBox>
#include <QToolBar>
#include <QPushButton>
#include <QHeaderView>
#include <QShortcut>
#include <QThread>
#include <QDoubleSpinBox>
#include <QDialog>
#include <QPlainTextEdit>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QScrollArea>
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
#include <QProcess>
#include <QDir>
#include <QLineEdit>
#include <QMessageBox>
#include <QStatusBar>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDesktopServices>
#include <QSettings>
#include "engine/thumbnailcache.h"
#include <QStandardItemModel>
#include <QInputDialog>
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
#include <future>
#include <chrono>
#include <optional>
#include <tuple>
#include <atomic>
#include "utils/logging.h"
#include "engine/videoengine.h"
#include "engine/maskgenerator.h"
#include "media/mediaexporter.h"
#include "core/appstate.h"
#include "core/shortcutmanager.h"
#include "engine/yolomodel.h"
#include "engine/builtintransitions.h"
#include "ui/vector_icons.h"
#include "media/mediaimporter.h"

namespace {
constexpr auto kLatestReleaseApi = "https://api.github.com/repos/C0DE-Z/Z/releases/latest";
constexpr auto kRecommendedYoloModelName = "YOLO26x-seg";
constexpr auto kRecommendedYoloModelFileName = "yolo26x-seg.onnx";
constexpr auto kRecommendedYoloModelUrl = "https://huggingface.co/zwh20081/yolo26-onnx/resolve/main/yolo26x-seg.onnx";
constexpr qsizetype kMinimumRecommendedYoloModelBytes = 230 * 1024 * 1024;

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

bool isNewerVersion(const std::array<int, 3>& candidate, const std::array<int, 3>& current) {
    return candidate > current;
}

bool isDeveloperBuild(const std::array<int, 3>& version) {
    return version[0] == 999;
}

// Effects shown in Active Effects (object masks and transitions are not).
bool isListedEffect(const AppliedEffect& effect) {
    if (effect.pluginId == "object_mask") return false;
    if (const auto* plugin = PluginManager::instance().findPlugin(effect.pluginId)) {
        if (QString::fromStdString(plugin->category).startsWith("Transitions", Qt::CaseInsensitive)) return false;
    }
    return true;
}

QString quotedMaskName(const ClipMask& mask) {
    return QString("“%1”").arg(QString::fromStdString(mask.name));
}

}

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setAttribute(Qt::WA_TranslucentBackground, false);
    setAttribute(Qt::WA_NoSystemBackground, false);
    setMinimumSize(1100, 700);
    timecodeFormat = PreferencesDialog::getTimecodeFormat();
    savedProjectSnapshot = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
    updateWindowTitle();

    StartupProgress::report("Starting audio…", 20);
    AudioEngine::instance().setOutputDevice(PreferencesDialog::getAudioOutputDevice().toStdString());
    if (!AudioEngine::instance().init() || !AudioEngine::instance().status().streamOpen) {
        // Not fatal: editing and export work; playback runs on the wall clock.
        const QString reason = QString::fromStdString(AudioEngine::instance().status().error);
        QTimer::singleShot(0, this, [this, reason] {
            if (statusBar()) statusBar()->showMessage("No audio output: " + reason + " Playback will be silent.", 10000);
        });
    }
    StartupProgress::report("Loading effects…", 35);
    QString pluginsPath = QCoreApplication::applicationDirPath() + "/plugins";
    if (!QDir(pluginsPath).exists() && QDir(QDir::currentPath() + "/plugins").exists()) {
        pluginsPath = QDir::currentPath() + "/plugins";
    }
    PluginManager::instance().createDefaultPlugins(pluginsPath.toStdString());
    PluginManager::instance().scanPluginsDir(pluginsPath.toStdString());

    QWidget* centerWidget = new QWidget(this);
    centerWidget->setAttribute(Qt::WA_TranslucentBackground, false);
    centerWidget->setAttribute(Qt::WA_NoSystemBackground, false);
    QVBoxLayout* centerLayout = new QVBoxLayout(centerWidget);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(0);

    StartupProgress::report("Preparing preview…", 55);
    // The Program monitor letterboxes the preview at the footage's aspect.
    programMonitor = new ProgramMonitor(centerWidget);
    glWidget = programMonitor->view();
    centerLayout->addWidget(programMonitor, 1);
    modelDownloadManager = new QNetworkAccessManager(this);
    updateCheckManager = new QNetworkAccessManager(this);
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
    StartupProgress::report("Finishing up…", 90);
    onPlaybackQualityChanged(playbackQualityControl->currentIndex());
    applyShortcuts();
    installNavigationKeyGuard();
    watchHistoryNames();

    connect(&ShortcutManager::instance(), &ShortcutManager::shortcutsChanged, this, &MainWindow::applyShortcuts);
    connect(&AppState::instance(), &AppState::stateChanged, this, [this] {
        if (projectStateCheckScheduled) return;
        projectStateCheckScheduled = true;
        QTimer::singleShot(0, this, [this] {
            projectStateCheckScheduled = false;
            updateProjectModifiedState();
        });
    });

    // Frames decoded in the background for a paused seek come back here.
    VideoEngine::instance().setFrameReadyListener([this](const std::string& clipKey, double timestamp) {
        if (!previewPending.load(std::memory_order_acquire)) return;
        QMetaObject::invokeMethod(this, [this, clipKey, timestamp] {
            onPreviewFrameReady(clipKey, timestamp);
        }, Qt::QueuedConnection);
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

    // Autosave and crash recovery.
    recovery = std::make_unique<RecoveryManager>();
    recoveryAvailable = recovery->beginSession();
    if (!recoveryAvailable) {
        qWarning() << "[Recovery] Cannot write to" << recovery->directory() << "- autosave is unavailable.";
    }
    backgroundIo = new QThreadPool(this);
    backgroundIo->setMaxThreadCount(1);
    connect(&AppState::instance(), &AppState::stateChanged, this, [this] { ++editCounter; });
    autosaveTimer = new QTimer(this);
    autosaveTimer->setObjectName("autosaveTimer");
    autosaveTimer->setInterval(5000);
    connect(autosaveTimer, &QTimer::timeout, this, [this] { runAutosave(QStringLiteral("timer")); });
    autosaveTimer->start();
    lastAutosaveClock.start();

    statusBar()->showMessage("Ready", 3000);
    updateStatusBar();
    updateSaveStatusLabel();
    updateEffectsState();
    QTimer::singleShot(0, this, &MainWindow::checkForRecovery);
    QTimer::singleShot(1500, this, [this] { checkForUpdates(false); });
}

MainWindow::~MainWindow() {
    // Stop worker callbacks before members go away (blocks until a callback
    // in progress has returned).
    VideoEngine::instance().setFrameReadyListener({});
    ThumbnailCache::instance().cancelPending();
    // Finish any autosave write before the recovery manager goes away.
    if (backgroundIo) backgroundIo->waitForDone();
    if (modelDownloadReply) modelDownloadReply->abort();
    modelDownloadFile.reset();
    if (detectionWorker) {
        detectionWorker->cancelScan();
        detectionWorker->stop();
    }
    if (importThread.joinable()) {
        importThread.join();
    }
    if (datamoshProxyThread.joinable()) {
        datamoshProxyThread.join();
    }
    for (auto& [key, state] : codecTransitions) {
        if (state.cancel) state.cancel->store(true);
    }
    codecTransitionPool.waitForDone();
    AudioEngine::instance().shutdown();
}

void MainWindow::createTransportToolbar() {
    QWidget* transportWidget = new QWidget(this);
    transportWidget->setObjectName("transportBar");
    transportWidget->setFixedHeight(38);
    transportWidget->setStyleSheet("QWidget#transportBar { background: #111116; border-top: 1px solid #303036; border-bottom: 1px solid #303036; }");

    QHBoxLayout* layout = new QHBoxLayout(transportWidget);
    layout->setContentsMargins(8, 3, 8, 3);
    layout->setSpacing(5);

    timecodeLabel = new QLineEdit("00:00:00:00", transportWidget);
    timecodeLabel->setObjectName("timecodeField");
    timecodeLabel->setStyleSheet("QLineEdit { font-family: 'JetBrains Mono', monospace; font-size: 12px; font-weight: bold; color: #FF72AA; background: #08080A; padding: 3px 8px; border: 1px solid #4E4E58; border-radius: 3px; min-width: 95px; }"
                                 "QLineEdit:focus { border-color: #FF4F91; color: #FFFFFF; }");
    timecodeLabel->setAlignment(Qt::AlignCenter);
    timecodeLabel->setFixedWidth(118);
    setupTimecodeField();
    layout->addWidget(timecodeLabel);

    layout->addSpacing(8);

    // Tooltips name the action's active shortcut (if any) and follow
    // changes in Preferences > Shortcuts (see bindShortcutTooltip).
    auto makeBtn = [this, transportWidget](VectorIcon::Type iconType, const QString& tooltip, const QString& shortcutId, int width = 30) {
        QPushButton* btn = new QPushButton(transportWidget);
        btn->setIcon(VectorIcon::create(iconType, QColor(220, 215, 235), QSize(16, 16)));
        btn->setIconSize(QSize(16, 16));
        bindShortcutTooltip(btn, tooltip, shortcutId);
        btn->setFixedSize(width, 26);
        btn->setStyleSheet("QPushButton { background: #19191F; border: 1px solid #4E4E58; border-radius: 3px; } QPushButton:hover { background: #24242C; border-color: #FF4F91; } QPushButton:pressed { background: #FF4F91; }");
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
    playPauseBtn->setIcon(VectorIcon::create(isPlaying ? VectorIcon::Type::Pause : VectorIcon::Type::Play, QColor(245, 158, 248), QSize(18, 18)));
    playPauseBtn->setIconSize(QSize(18, 18));
    bindShortcutTooltip(playPauseBtn, "Play / Pause", "playback.toggle");
    playPauseBtn->setFixedSize(44, 26);
    playPauseBtn->setStyleSheet("QPushButton { background: #FF4F91; border: 1px solid #FF72AA; border-radius: 3px; } QPushButton:hover { background: #FF72AA; }");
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

    layout->addSpacing(8);

    loopBtn = makeBtn(VectorIcon::Type::Loop, "Toggle Loop Playback", QString(), 32);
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
        if (timelinePanel) timelinePanel->zoomFit(timelinePanel->width());
    });
    layout->addWidget(zoomFitBtn);

    centralWidget()->layout()->addWidget(transportWidget);
}

void MainWindow::updateTimecodeDisplay(double time) {
    // While the user types a time, the field is theirs.
    if (!timecodeLabel || timecodeLabel->hasFocus()) return;
    // Frames at the frame rate of the picture at the playhead.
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
        projectInfoStatusLabel->setStyleSheet("color: #888898; font-size: 10px; padding-right: 12px;");
        statusBar()->addPermanentWidget(projectInfoStatusLabel);
    }
    projectInfoStatusLabel->setText(QString("Project: %1 tracks, %2 clips | Duration: %3:%4 | Undo: %5")
        .arg(Project::instance().getTracks().size())
        .arg(clipCount)
        .arg(mins, 2, 10, QChar('0'))
        .arg(secs, 2, 10, QChar('0'))
        .arg(AppState::instance().undoStackSize()));

    updateRenderStats();
}

void MainWindow::updateProjectModifiedState() {
    const QByteArray currentSnapshot = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
    const bool modified = currentSnapshot != savedProjectSnapshot;
    if (modified == projectModified) return;
    projectModified = modified;
    updateWindowTitle();
    updateSaveStatusLabel();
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
        renderStatsStatusLabel->setStyleSheet(
            "QLabel { "
            "  color: #d8b4fe; "
            "  background: #14121d; "
            "  border: 1px solid #37294e; "
            "  border-radius: 4px; "
            "  padding: 1px 10px; "
            "  font-family: 'Consolas', 'Segoe UI Mono', monospace; "
            "  font-size: 10px; "
            "  margin-right: 8px; "
            "}"
        );
        statusBar()->addPermanentWidget(renderStatsStatusLabel);
    }

    if (!glWidget) return;

    double lastMs = glWidget->getLastRenderTimeMs();
    double avgMs = glWidget->getAvgRenderTimeMs();
    double fps = glWidget->getCurrentFps();
    int w = glWidget->getLastFrameWidth();
    int h = glWidget->getLastFrameHeight();

    size_t cacheCount = VideoEngine::instance().getCacheFrameCount();
    size_t cacheBytes = VideoEngine::instance().getCacheByteSize();
    double cacheMb = cacheBytes / (1024.0 * 1024.0);

    QString fpsText;
    if (isPlaying) {
        const bool isRealtime = (fps >= 23.0 && fps >= (30.0 * 0.9));
        QString color = isRealtime ? "#4ade80" : "#fbbf24";
        fpsText = QString("<span style='color:%1;'>%2 fps (%3)</span>")
            .arg(color)
            .arg(fps, 0, 'f', 1)
            .arg(isRealtime ? "Realtime" : "Slow");
    } else {
        fpsText = "<span style='color:#a78bfa;'>Paused</span>";
    }

    QString resText = (w > 0 && h > 0) ? QString("%1×%2").arg(w).arg(h) : "--";

    renderStatsStatusLabel->setText(
        QString("Render: <b>%1 ms</b> (Avg: <b>%2 ms</b>)  |  %3  |  %4  |  RAM Cache: <b>%5 f</b> (%6 MB)")
            .arg(lastMs, 0, 'f', 1)
            .arg(avgMs, 0, 'f', 1)
            .arg(fpsText)
            .arg(resText)
            .arg(cacheCount)
            .arg(cacheMb, 0, 'f', 0)
    );
}

void MainWindow::openPreferences(const QString& initialTab) {
    PreferencesDialog dlg(this);
    if (!initialTab.isEmpty()) dlg.showTab(initialTab);
    if (dlg.exec() == QDialog::Accepted) {
        timecodeFormat = PreferencesDialog::getTimecodeFormat();
        if (sourceMonitor) sourceMonitor->setTimecodeStyle(timecodeFormat);
        refreshProjectPanel();
        if (playbackQualityControl) {
            const int scale = PreferencesDialog::getDefaultPlaybackQuality();
            const int index = scale == 2 ? 1 : (scale == 4 ? 2 : 0);
            playbackQualityControl->setCurrentIndex(index);
        }
        if (fpsOverlayAction) {
            fpsOverlayAction->setChecked(PreferencesDialog::getDefaultFpsOverlay());
        }
        if (timelinePanel) {
            timelinePanel->setSnapDistancePx(PreferencesDialog::getSnappingDistancePx());
        }
        updateTimecodeDisplay(currentPlayhead);
        statusBar()->showMessage("Preferences updated.", 3000);
    }
}

void MainWindow::createActions() {
    importAct = new QAction("&Import Video Clip...", this);
    importAct->setIcon(VectorIcon::create(VectorIcon::Type::Import, QColor(220, 220, 235), QSize(16, 16)));
    connect(importAct, &QAction::triggered, this, &MainWindow::importVideo);

    openAct = new QAction("&Open Project...", this);
    connect(openAct, &QAction::triggered, this, &MainWindow::openProject);

    saveAct = new QAction("&Save Project", this);
    connect(saveAct, &QAction::triggered, this, &MainWindow::saveProject);

    saveAsAct = new QAction("Save Project &As...", this);
    connect(saveAsAct, &QAction::triggered, this, &MainWindow::saveProjectAs);

    exportAct = new QAction("&Export Video...", this);
    connect(exportAct, &QAction::triggered, this, &MainWindow::exportVideo);

    cutAct = new QAction("Cut Clip at Playhead", this);
    cutAct->setIcon(VectorIcon::create(VectorIcon::Type::Cut, QColor(220, 220, 235), QSize(16, 16)));
    connect(cutAct, &QAction::triggered, this, &MainWindow::cutClipAtPlayhead);

    deleteAct = new QAction("Delete Selected", this);
    deleteAct->setIcon(VectorIcon::create(VectorIcon::Type::Trash, QColor(220, 220, 235), QSize(16, 16)));
    connect(deleteAct, &QAction::triggered, this, &MainWindow::deleteSelectedClip);

    undoAct = new QAction("Undo", this);
    connect(undoAct, &QAction::triggered, this, [this]() { stepHistory(-1); });

    redoAct = new QAction("Redo", this);
    connect(redoAct, &QAction::triggered, this, [this]() { stepHistory(1); });

    prefAct = new QAction("Preferences...", this);
    prefAct->setIcon(VectorIcon::create(VectorIcon::Type::Settings, QColor(220, 220, 235), QSize(16, 16)));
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
    connect(zoomFitAct, &QAction::triggered, this, [this]() { if (timelinePanel) timelinePanel->zoomFit(timelinePanel->width()); });

    // Selection editing (multi-clip, link aware). Window-wide shortcuts:
    // text fields still get their own Ctrl+C/V/A because Qt lets the focus
    // widget claim standard editing keys first.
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
    speedAct = new QAction("Speed/Duration...", this);
    connect(speedAct, &QAction::triggered, this, [this] { runEditCommand("speed"); });
    clipAudioAct = new QAction("Clip Volume && Fades...", this);
    connect(clipAudioAct, &QAction::triggered, this, [this] { runEditCommand("volume"); });
    // Premiere's editing basics.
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
    audioGainAct = new QAction("Audio Gain...", this);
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
    pasteAttributesAct = new QAction("Paste Attributes...", this);
    connect(pasteAttributesAct, &QAction::triggered, this, [this] { pasteAttributesToSelection(); });
    removeAttributesAct = new QAction("Remove Attributes...", this);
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
    exportFrameAct = new QAction("Export Frame...", this);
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
        {selectionToolAct, "Selection tool: select, move and trim clips", "tool.selection"},
        {razorToolAct, "Razor tool: click a clip to cut it (Shift: every track, Alt: not its linked clips)", "tool.razor"},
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
        if (action) action->setToolTip(sm.withShortcut(text, id));
    }
    if (trackControl) trackControl->setShortcutHints(sm.displayText("edit.cut_clip"), sm.displayText("edit.delete_clip"));
    if (mediaPool) mediaPool->setImportShortcutHint(sm.displayText("file.import"));
    if (timelinePanel) timelinePanel->update(); // empty-timeline hint names the import key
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
    refreshShortcutHints();
}

void MainWindow::createMenus() {
    QMenu* fileMenu = menuBar()->addMenu("&File");
    fileMenu->addAction(importAct);
    fileMenu->addAction(openAct);
    fileMenu->addAction(saveAct);
    fileMenu->addAction(saveAsAct);
    fileMenu->addAction(exportAct);
    fileMenu->addAction(exportFrameAct);
    fileMenu->addSeparator();
    QMenu* newItemMenu = fileMenu->addMenu("New");
    newItemMenu->setObjectName("newItemMenu");
    newTextAct = newItemMenu->addAction("Text", this, [this] { addGeneratorClip(Generators::kText, {}); });
    newTextAct->setObjectName("newTextAction");
    newItemMenu->addAction("Color Matte...", this, [this] { addColorMatte(); })->setObjectName("newColorMatteAction");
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
    newItemMenu->addSeparator();
    newItemMenu->addAction("Adjustment Layer", this, [this] { addGeneratorClip(Generators::kAdjustment, {}); })
        ->setObjectName("newAdjustmentAction");
    fileMenu->addSeparator();
    fileMenu->addAction("Import Captions (SRT)...", this, [this] { importCaptions(); })->setObjectName("importCaptionsAction");
    fileMenu->addAction("Export Captions (SRT)...", this, [this] { exportCaptions(); })->setObjectName("exportCaptionsAction");
    fileMenu->addAction("Export EDL (CMX 3600)...", this, [this] { exportEdl(); })->setObjectName("exportEdlAction");
    fileMenu->addAction("Export Markers (CSV)...", this, [this] { exportMarkers(); })->setObjectName("exportMarkersAction");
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
    editMenu->addAction(extendEditAct);
    editMenu->addAction(moveUpAct);
    editMenu->addAction(moveDownAct);
    editMenu->addAction(pasteAttributesAct);
    editMenu->addAction(removeAttributesAct);
    editMenu->addAction(duplicateAct);
    editMenu->addAction(deleteAct);
    editMenu->addAction(rippleDeleteAct);
    editMenu->addSeparator();
    editMenu->addAction(cutAct);
    editMenu->addAction(addEditAllAct);
    editMenu->addAction(rippleTrimPrevAct);
    editMenu->addAction(rippleTrimNextAct);
    editMenu->addAction(liftAct);
    editMenu->addAction(extractAct);
    editMenu->addAction(nudgeLeftAct);
    editMenu->addAction(nudgeRightAct);
    editMenu->addSeparator();
    editMenu->addAction(enableClipAct);
    editMenu->addAction(linkAct);
    editMenu->addAction(unlinkAct);
    editMenu->addAction(groupAct);
    editMenu->addAction(ungroupAct);
    editMenu->addAction(frameHoldAct);
    editMenu->addAction(insertFrameHoldAct);
    editMenu->addAction(audioGainAct);
    editMenu->addSeparator();
    editMenu->addAction(speedAct);
    editMenu->addAction(clipAudioAct);
    editMenu->addSeparator();
    editMenu->addAction(selectAllAct);
    editMenu->addAction(deselectAct);
    editMenu->addSeparator();
    editMenu->addAction(prefAct);

    QMenu* playbackMenu = menuBar()->addMenu("&Playback");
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
    QAction* sequenceSettingsAct = sequenceMenu->addAction("Sequence Settings...", this, &MainWindow::openSequenceSettings);
    sequenceSettingsAct->setObjectName("sequenceSettingsAction");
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
    matchFrameAct = sequenceMenu->addAction("Match Frame", this, [this] { matchFrame(); });
    matchFrameAct->setObjectName("matchFrameAction");
    sequenceMenu->addAction(addEditAllAct);
    sequenceMenu->addAction(liftAct);
    sequenceMenu->addAction(extractAct);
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
    effectsMenu->addAction("Reload Plugins", this, [this]() {
        QString pluginsPath = QApplication::applicationDirPath() + "/plugins";
        PluginManager::instance().scanPluginsDir(pluginsPath.toStdString());
        updateEffectsState();
        statusBar()->showMessage("Plugins reloaded.", 2000);
    });

    QMenu* viewMenu = menuBar()->addMenu("&View");
    QAction* verboseLogsAct = viewMenu->addAction("Verbose Logs");
    verboseLogsAct->setCheckable(true);
    verboseLogsAct->setChecked(AppLogging::enabled());
    connect(verboseLogsAct, &QAction::toggled, this, [](bool enabled) {
        AppLogging::setEnabled(enabled);
    });

    QAction* asyncDecodeAct = viewMenu->addAction("Async Video Decode");
    asyncDecodeAct->setCheckable(true);
    asyncDecodeAct->setChecked(true);
    connect(asyncDecodeAct, &QAction::toggled, this, [](bool enabled) {
        VideoEngine::instance().setAsyncDecodeEnabled(enabled);
    });

    QMenu* rendererMenu = viewMenu->addMenu("Rendering Engine");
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

    createWindowMenu();

    QMenu* helpMenu = menuBar()->addMenu("&Help");
    helpMenu->addAction("Check for Updates...", this, [this] { checkForUpdates(true); });
    helpMenu->addAction("&About Z...", this, [this]() {
#ifdef Z_BUILD_LABEL
        const QString version = QApplication::applicationVersion() + QStringLiteral(" (" Z_BUILD_LABEL ")");
#else
        const QString version = QApplication::applicationVersion();
#endif
        QMessageBox::about(this, "About Z",
            "<h2>Z - A Video Editor</h2>"
            "<p><b>Version " + version + "</b></p>"
            "<p>Made for experimental video art.</p>"
            "<p>Website: <a href='https://z.codezey.dev'>https://z.codezey.dev</a></p>"
        );
    });

    VideoEngine::instance().setAsyncDecodeEnabled(true);
    QToolBar* mainToolBar = addToolBar("Main Toolbar");
    mainToolBar->setObjectName("mainToolBar");
    mainToolBar->addWidget(new QLabel(" Zoom: ", this));
    monitorZoomCombo = new QComboBox(this);
    monitorZoomCombo->setObjectName("monitorZoomCombo");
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
    mainToolBar->addWidget(new QLabel(" Playback Quality: ", this));
    playbackQualityControl = new QComboBox(this);
    playbackQualityControl->addItem("100% (Full)");
    playbackQualityControl->addItem("50% (Half)");
    playbackQualityControl->addItem("25% (Quarter)");
    const int playbackScale = PreferencesDialog::getDefaultPlaybackQuality();
    playbackQualityControl->setCurrentIndex(playbackScale == 2 ? 1 : (playbackScale == 4 ? 2 : 0));
    connect(playbackQualityControl, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &MainWindow::onPlaybackQualityChanged);
    mainToolBar->addWidget(playbackQualityControl);
    mainToolBar->addSeparator();
    fpsOverlayAction = mainToolBar->addAction("Show FPS Overlay");
    fpsOverlayAction->setCheckable(true);
    fpsOverlayAction->setChecked(PreferencesDialog::getDefaultFpsOverlay());
    connect(fpsOverlayAction, &QAction::toggled, this, &MainWindow::onToggleFpsOverlay);
    onToggleFpsOverlay(fpsOverlayAction->isChecked());
}

void MainWindow::refreshTrackList() {
    if (trackControl) {
        trackControl->populateTracks(Project::instance().getTracks());
    }
    if (audioMixerPanel) audioMixerPanel->refresh();
    // Which media the sequence uses may have changed.
    refreshProjectPanel();
    refreshCustomMaskList();
}

namespace {
// Numbered because list order is the combination order. Effect masks say
// how many effects use them and how ("fx off" = effects run outside).
QString maskListLabel(const ClipMask& mask, int number, const std::vector<AppliedEffect>* effects) {
    const QString mode = mask.mode == MaskMode::Add ? "Add" :
        mask.mode == MaskMode::Subtract ? "Subtract" :
        mask.mode == MaskMode::Intersect ? "Intersect" : "Difference";
    QString text = QString("%1. %2   %3").arg(number).arg(QString::fromStdString(mask.name), mode);
    if (mask.inverted) text += " · inv";
    if (mask.maskSourceClip) {
        text += mask.excludeRegion ? " · remove" : " · cut out";
    } else if (effects) {
        int users = 0;
        const auto use = EffectMasks::usage(*effects, mask.id, &users);
        if (use == EffectMasks::Usage::None) text += " · unused";
        else if (use == EffectMasks::Usage::Outside) text += QString(" · fx off ×%1").arg(users);
        else if (use == EffectMasks::Usage::Mixed) text += QString(" · fx in/out ×%1").arg(users);
        else text += QString(" · fx ×%1").arg(users);
    }
    if (mask.hasAnyKeyframes()) text += " ◆";
    if (!mask.enabled) text += "  (off)";
    return text;
}
} // namespace

void MainWindow::refreshCustomMaskList() {
    if (!customMaskList) return;
    const QString previousId = customMaskList->currentItem()
        ? customMaskList->currentItem()->data(Qt::UserRole).toString() : QString();
    const MaskOwner owner = currentMaskOwner();
    {
        const QSignalBlocker blocker(customMaskList);
        customMaskList->clear();
        if (owner) {
            int selectedRow = -1;
            int number = 0;
            for (const auto& mask : *owner.masks) {
                const QString id = QString::fromStdString(mask.id);
                const QString shape = mask.shapeType == MaskShapeType::Rectangle ? "Rectangle" :
                    mask.shapeType == MaskShapeType::Ellipse ? "Ellipse" :
                    mask.shapeType == MaskShapeType::Bezier ? "Bézier" : "Polygon";
                const QString text = maskListLabel(mask, ++number, owner.effects);
                auto* item = new QListWidgetItem(text, customMaskList);
                item->setIcon(LabelUi::swatch(LabelUi::color(mask.color, Labels::kDefaultMask), !mask.enabled));
                item->setData(Qt::UserRole, id);
                item->setToolTip(QString("%1 mask. Double-click to rename.").arg(shape));
                if (!mask.enabled) item->setForeground(QColor("#6E6870"));
                if (!previousId.isEmpty() && id == previousId) selectedRow = customMaskList->count() - 1;
            }
            if (selectedRow < 0 && customMaskList->count() > 0) selectedRow = 0;
            customMaskList->setCurrentRow(selectedRow);
        }
    }
    selectCustomMask();
    updateEffectMaskBadges();
}

MainWindow::MaskOwner MainWindow::currentMaskOwner() {
    MaskOwner owner;
    if (layerScope) {
        TimelineTrack* layer = currentLayer();
        if (!layer) return owner;
        owner.masks = &layer->layerMasks;
        owner.effects = &layer->layerEffects;
        owner.localTime = std::max(0.0, currentPlayhead); // layer masks use timeline time
        owner.idBase = "layer_mask_" + std::to_string(layer->id);
        owner.layer = true;
        return owner;
    }
    ProjectClip* clip = currentClip();
    if (!clip) return owner;
    owner.masks = &clip->masks;
    owner.effects = &clip->effects;
    owner.localTime = clipLocalPlayhead(*clip);
    owner.timelineOffset = clip->timelineStart;
    owner.clip = clip;
    owner.idBase = "mask_" + clip->id;
    return owner;
}

ClipMask* MainWindow::selectedCustomMask(MaskOwner* ownerOut) {
    MaskOwner owner = currentMaskOwner();
    if (ownerOut) *ownerOut = owner;
    if (!owner || !customMaskList || !customMaskList->currentItem()) return nullptr;
    const std::string id = customMaskList->currentItem()->data(Qt::UserRole).toString().toStdString();
    const auto it = std::find_if(owner.masks->begin(), owner.masks->end(), [&id](const ClipMask& mask) { return mask.id == id; });
    return it != owner.masks->end() ? &*it : nullptr;
}

double MainWindow::clipLocalPlayhead(const ProjectClip& clip) const {
    // Content time (footage seconds from the in-point): the clock of masks,
    // scans and effect offsets, so they stay on the same footage at any speed
    // or direction. Equals the timeline offset at 1x.
    const double local = std::clamp(currentPlayhead - clip.timelineStart, 0.0, clip.sourceDuration);
    return std::clamp(clip.timeMap().sourceAt(local) - clip.sourceStart, 0.0, clip.sourceSpan());
}

std::string MainWindow::uniqueMaskId(const MaskOwner& owner) const {
    int number = static_cast<int>(owner.masks->size()) + 1;
    std::string id;
    do {
        id = owner.idBase + "_" + std::to_string(number++);
    } while (std::any_of(owner.masks->begin(), owner.masks->end(), [&id](const ClipMask& mask) { return mask.id == id; }));
    return id;
}

void MainWindow::addMaskToOwner(MaskOwner& owner, ClipMask mask, const QString& message, const std::string& copiedFromId) {
    const QString id = QString::fromStdString(mask.id);
    // Each new mask (and each copy) gets its own colour, as in After Effects.
    mask.color = nextMaskColor(owner);
    AppState::instance().pushUndoState();
    if (copiedFromId.empty()) {
        EffectMasks::useInAll(*owner.effects, mask);
    } else {
        EffectMasks::copyMask(*owner.effects, copiedFromId, mask.id);
    }
    owner.masks->push_back(std::move(mask));
    refreshCustomMaskList();
    for (int row = 0; row < customMaskList->count(); ++row) {
        if (customMaskList->item(row)->data(Qt::UserRole).toString() == id) {
            customMaskList->setCurrentRow(row);
            break;
        }
    }
    if (customMaskEditCheck) customMaskEditCheck->setChecked(true);
    selectCustomMask();
    onTimelineScrubbed(currentPlayhead);
    if (timelinePanel) timelinePanel->update();
    if (statusBar() && !message.isEmpty()) statusBar()->showMessage(message, 4500);
}

void MainWindow::syncMaskToPreview(const MaskOwner& owner) {
    if (!glWidget || !owner) return;
    glWidget->setEditMaskClipTime(owner.localTime);
    if (owner.layer) {
        glWidget->setLayerMasks(*owner.masks, owner.localTime);
    } else {
        glWidget->setClipMasks(*owner.masks, owner.localTime);
    }
    if (timelinePanel) timelinePanel->update();
}

void MainWindow::selectCustomMask() {
    MaskOwner owner;
    ClipMask* selectedMask = selectedCustomMask(&owner);
    const bool hasSelection = selectedMask != nullptr;
    syncingCustomMaskControls = true;
    const std::array<QWidget*, 10> maskControls = {
        customMaskEditCheck, customMaskEnabledCheck, customMaskInvertCheck,
        customMaskFeatherSlider, customMaskOpacitySlider, customMaskExpansionSlider,
        customMaskModeCombo, customMaskTargetCombo, customMaskEffectTargets, customMaskEffectActionCombo
    };
    for (QWidget* control : maskControls) {
        if (control) control->setEnabled(hasSelection);
    }
    if (customMaskClosedCheck) customMaskClosedCheck->setEnabled(hasSelection && selectedMask->hasEditablePath());
    if (hasSelection) {
        // Controls show the value at the playhead, which is what an edit changes.
        const double localTime = owner.localTime;
        const MaskGenerator::Sample sample = MaskGenerator::sample(*selectedMask, localTime);
        if (customMaskEnabledCheck) customMaskEnabledCheck->setChecked(selectedMask->enabled);
        if (customMaskInvertCheck) customMaskInvertCheck->setChecked(selectedMask->inverted);
        if (customMaskClosedCheck) customMaskClosedCheck->setChecked(selectedMask->closed);
        if (customMaskFeatherSlider) customMaskFeatherSlider->setValue(static_cast<int>(std::round(sample.feather)));
        if (customMaskOpacitySlider) customMaskOpacitySlider->setValue(static_cast<int>(std::round(sample.opacity * 100.0)));
        if (customMaskExpansionSlider) customMaskExpansionSlider->setValue(static_cast<int>(std::round(sample.expansion)));
        if (customMaskModeCombo) {
            const int row = customMaskModeCombo->findData(static_cast<int>(selectedMask->mode));
            if (row >= 0) customMaskModeCombo->setCurrentIndex(row);
        }
        // Effect masks show which effects use them (the same data as each
        // effect's "Applies to" in Active Effects); clip masks cut the clip.
        const auto use = EffectMasks::usage(*owner.effects, selectedMask->id);
        if (customMaskTargetCombo) {
            customMaskTargetCombo->setCurrentIndex(selectedMask->maskSourceClip
                ? (selectedMask->excludeRegion ? 3 : 2)
                : (EffectMasks::usedByAll(*owner.effects, selectedMask->id) ? 0 : 1));
        }
        if (customMaskEffectActionCombo) {
            const int action = use == EffectMasks::Usage::Mixed ? 2
                : use == EffectMasks::Usage::Outside ? 1
                : use == EffectMasks::Usage::Inside ? 0
                : (selectedMask->excludeRegion ? 1 : 0);
            customMaskEffectActionCombo->setCurrentIndex(selectedMask->maskSourceClip ? 0 : action);
        }
        // "Inside mask" only applies to effect masks.
        if (customMaskEffectActionRow) customMaskEffectActionRow->setVisible(!selectedMask->maskSourceClip);
        if (customMaskEffectTargets) {
            const QSignalBlocker blocker(customMaskEffectTargets);
            customMaskEffectTargets->clear();
            customMaskEffectTargets->setVisible(!selectedMask->maskSourceClip);
            for (const auto& effect : *owner.effects) {
                auto* item = new QListWidgetItem(customMaskEffectTargets);
                item->setData(Qt::UserRole, QString::fromStdString(effect.instanceId));
                item->setSelected(EffectMasks::findRef(effect, selectedMask->id) != nullptr);
            }
            refreshMaskEffectTargetLabels(owner, *selectedMask);
            customMaskEffectTargets->setEnabled(selectedMask->enabled && !selectedMask->maskSourceClip &&
                customMaskTargetCombo && customMaskTargetCombo->currentIndex() == 1);
        }
        // Detection tracking is per clip.
        if (customMaskTrackButton) customMaskTrackButton->setEnabled(!owner.layer);
    } else if (customMaskEditCheck) {
        customMaskEditCheck->setChecked(false);
    }
    if (customMaskFeatherSlider && customMaskValueLabels[0]) {
        customMaskValueLabels[0]->setText(QString("%1 px").arg(customMaskFeatherSlider->value()));
        customMaskValueLabels[1]->setText(QString("%1%").arg(customMaskOpacitySlider->value()));
        customMaskValueLabels[2]->setText(QString("%1 px").arg(customMaskExpansionSlider->value()));
    }
    syncingCustomMaskControls = false;

    if (glWidget) {
        glWidget->setActiveEditMask(hasSelection && customMaskEditCheck && customMaskEditCheck->isChecked()
            ? selectedMask : nullptr);
        glWidget->setEditMaskClipTime(hasSelection ? owner.localTime : 0.0);
        updateTransformOverlay(); // mask editing takes the Program Monitor's input
    }
}

std::string MainWindow::nextMaskColor(const MaskOwner& owner) const {
    if (!owner) return Labels::kMaskCycle[0];
    const auto& masks = *owner.masks;
    return Labels::nextMaskColor(masks.size(), [&masks](const std::string& hex) {
        return std::any_of(masks.begin(), masks.end(), [&hex](const ClipMask& m) { return Labels::normalized(m.color) == hex; });
    });
}

void MainWindow::setSelectedMaskColor(const std::string& hex) {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask || mask->color == hex) return;
    AppState::instance().pushUndoState();
    mask->color = hex;
    refreshCustomMaskList();
    syncMaskToPreview(owner);
    if (glWidget) glWidget->update();
    if (timelinePanel) timelinePanel->update();
}

void MainWindow::showMaskColorMenu(const QPoint& globalPos) {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask) return;
    const std::string current = mask->color;
    QMenu menu(this);
    const auto actions = LabelUi::addColorActions(&menu, current, "Default (Purple)",
        LabelUi::color(std::string(), Labels::kDefaultMask));
    QAction* chosen = menu.exec(globalPos);
    if (const auto hex = LabelUi::resolve(this, chosen, actions, current, "Mask Color")) setSelectedMaskColor(*hex);
}

void MainWindow::showMaskListMenu(const QPoint& pos) {
    if (!customMaskList) return;
    QListWidgetItem* item = customMaskList->itemAt(pos);
    if (!item) return;
    customMaskList->setCurrentItem(item);
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask) return;
    const std::string current = mask->color;
    QMenu menu(this);
    QAction* rename = menu.addAction("Rename…");
    QMenu* colorMenu = menu.addMenu(LabelUi::swatch(LabelUi::color(current, Labels::kDefaultMask)), "Mask Color");
    const auto colors = LabelUi::addColorActions(colorMenu, current, "Default (Purple)",
        LabelUi::color(std::string(), Labels::kDefaultMask));
    QAction* enabled = menu.addAction("Enabled");
    enabled->setCheckable(true);
    enabled->setChecked(mask->enabled);
    QAction* duplicate = menu.addAction("Duplicate");
    menu.addSeparator();
    QAction* remove = menu.addAction("Delete");
    QAction* chosen = menu.exec(customMaskList->viewport()->mapToGlobal(pos));
    if (!chosen) return;
    if (chosen == rename) {
        renameSelectedCustomMask();
    } else if (chosen == enabled) {
        if (customMaskEnabledCheck) customMaskEnabledCheck->setChecked(enabled->isChecked());
    } else if (chosen == duplicate) {
        duplicateSelectedCustomMask();
    } else if (chosen == remove) {
        removeSelectedCustomMask();
    } else if (const auto hex = LabelUi::resolve(this, chosen, colors, current, "Mask Color")) {
        setSelectedMaskColor(*hex);
    }
}

void MainWindow::refreshMaskEffectTargetLabels(const MaskOwner& owner, const ClipMask& mask) {
    if (!customMaskEffectTargets || !owner) return;
    for (int row = 0; row < customMaskEffectTargets->count(); ++row) {
        QListWidgetItem* item = customMaskEffectTargets->item(row);
        const std::string instanceId = item->data(Qt::UserRole).toString().toStdString();
        const auto effect = std::find_if(owner.effects->begin(), owner.effects->end(),
            [&instanceId](const AppliedEffect& e) { return e.instanceId == instanceId; });
        if (effect == owner.effects->end()) continue;
        // Two instances of one effect need telling apart; one does not.
        const auto sameEffect = std::count_if(owner.effects->begin(), owner.effects->end(),
            [&effect](const AppliedEffect& other) { return other.pluginId == effect->pluginId; });
        QString label = effectLabel(*effect);
        if (sameEffect > 1 && effect->name.empty()) label += QString(" #%1").arg(row + 1);
        const EffectMaskRef* ref = EffectMasks::findRef(*effect, mask.id);
        if (ref) label += ref->outside ? "  · outside" : "  · inside";
        item->setText(label);
        item->setToolTip(ref ? (ref->outside ? "Runs everywhere except inside this mask" : "Runs only inside this mask")
                             : "Not limited by this mask");
    }
}

void MainWindow::createCustomMask() {
    MaskOwner owner = currentMaskOwner();
    if (!owner) {
        if (statusBar()) statusBar()->showMessage(layerScope ? "Select a video track first." : "Select a video clip first.", 3000);
        return;
    }
    if (!glWidget) return;
    // Tool data: shape enum, or -1 for freehand.
    const int tool = customMaskShapeCombo ? customMaskShapeCombo->currentData().toInt() : 0;
    const bool freehand = tool < 0;
    const auto shape = freehand ? MaskShapeType::Polygon : static_cast<MaskShapeType>(tool);
    glWidget->beginMaskDrawing(shape, freehand);
    updateTransformOverlay();
    if (!statusBar()) return;
    QString message;
    if (freehand) {
        message = "Freehand: drag in Preview to draw the outline.";
    } else if (shape == MaskShapeType::Polygon) {
        message = "Polygon: click to place corners. Click the first point or press Enter to close.";
    } else if (shape == MaskShapeType::Bezier) {
        message = "Pen: click for corners, drag for curves. Click the first point or press Enter to close.";
    } else {
        message = "Drag in Preview to draw the mask.";
    }
    statusBar()->showMessage(message + " Esc cancels.", 8000);
}

void MainWindow::createCustomMaskFromPreview(
    MaskShapeType shape,
    double posX,
    double posY,
    double scaleX,
    double scaleY) {
    MaskOwner owner = currentMaskOwner();
    if (!owner) return;
    const std::string id = uniqueMaskId(owner);
    const std::string name = (shape == MaskShapeType::Ellipse ? "Ellipse " : "Rectangle ") +
        std::to_string(owner.masks->size() + 1);
    ClipMask mask = shape == MaskShapeType::Ellipse
        ? MaskGenerator::createEllipseMask(id, name)
        : MaskGenerator::createRectangleMask(id, name);
    mask.posX = std::clamp(posX, 0.0, 1.0);
    mask.posY = std::clamp(posY, 0.0, 1.0);
    mask.scaleX = std::clamp(scaleX, 0.01, 2.0);
    mask.scaleY = std::clamp(scaleY, 0.01, 2.0);
    addMaskToOwner(owner, std::move(mask),
        "Mask added. Drag to move; double-click it to edit points.");
}

void MainWindow::createCustomMaskFromPreviewPath(const std::vector<MaskPoint>& points, MaskShapeType shape) {
    MaskOwner owner = currentMaskOwner();
    if (!owner || points.size() < 3) return;
    const std::string prefix = shape == MaskShapeType::Bezier ? "Pen " : "Path ";
    ClipMask mask = MaskGenerator::createPolygonMask(
        uniqueMaskId(owner), points, prefix + std::to_string(owner.masks->size() + 1));
    mask.shapeType = shape == MaskShapeType::Bezier ? MaskShapeType::Bezier : MaskShapeType::Polygon;
    addMaskToOwner(owner, std::move(mask),
        "Mask added. Ctrl-click the outline to add points, Alt-click a point for curve/corner, Delete removes it.");
}

void MainWindow::createCustomMaskFromDetection() {
    ProjectClip* clip = currentClip();
    if (!clip || !detectionList || !detectionList->currentItem()) {
        if (statusBar()) statusBar()->showMessage("Select a tracked detection first.", 3000);
        return;
    }
    if (detectionSourceClipId.toStdString() != clip->id) {
        if (statusBar()) statusBar()->showMessage("Run detection on the selected clip before creating its mask.", 3500);
        return;
    }

    bool validTrackId = false;
    const int trackId = detectionList->currentItem()->data(Qt::UserRole).toInt(&validTrackId);
    if (!validTrackId || trackId <= 0) {
        if (statusBar()) statusBar()->showMessage("This detection has no tracking ID. Scan the clip or run detection again.", 3500);
        return;
    }
    const auto currentIt = std::find_if(rawCurrentDetections.begin(), rawCurrentDetections.end(), [trackId](const DetectionBox& box) {
        return box.trackId == trackId;
    });
    if (currentIt == rawCurrentDetections.end()) return;
    const DetectionBox selectedBox = *currentIt;

    bool usedComputerVision = false;
    const DecodedVideoFrame emptyFrame;
    const bool frameMatches = latestDetectionFrame && latestDetectionFrameClipId.toStdString() == clip->id &&
        latestDetectionFrameSourceTime + 0.001 >= clip->sourceStart &&
        latestDetectionFrameSourceTime <= clip->sourceStart + clip->sourceSpan() + 0.001;
    const auto shape = static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt());
    if (shape == DetectionShape::Outline || shape == DetectionShape::EspLine) {
        statusBar()->showMessage("Borders and tracers are automatic masks only. Choose Auto, Box or Ellipse for editable paths.", 5500);
        return;
    }
    auto localPoints = MaskGenerator::subjectPath(selectedBox);
    const bool semantic = shape == DetectionShape::Segmentation && !localPoints.empty();
    if (shape == DetectionShape::Rectangle) localPoints = MaskPath::rectanglePoints();
    else if (shape == DetectionShape::Ellipse) localPoints = MaskPath::ellipsePoints();
    else if (!semantic) {
        // A box-only detector may use the existing GrabCut trace, but this
        // is not per-frame segmentation. Keep the distinction visible.
        const auto traced = MaskGenerator::traceObjectOutline(
            frameMatches ? *latestDetectionFrame : emptyFrame, selectedBox, &usedComputerVision);
        if (traced.size() < 3) {
            statusBar()->showMessage("Could not trace a contour for this detection.", 3500);
            return;
        }
        for (const auto& point : traced) {
            const float x = (point.x - selectedBox.x) / std::max(0.0001f, selectedBox.w);
            const float y = (point.y - selectedBox.y) / std::max(0.0001f, selectedBox.h);
            localPoints.push_back({0.25f + x * 0.5f, 0.75f - y * 0.5f});
        }
    }

    const int number = static_cast<int>(clip->masks.size()) + 1;
    std::string id = "mask_" + clip->id + "_" + std::to_string(number);
    while (std::any_of(clip->masks.begin(), clip->masks.end(), [&id](const ClipMask& mask) { return mask.id == id; })) {
        id += "_";
    }
    const auto alias = clip->detectionScan.value("names").toObject().value(QString::number(trackId));
    const std::string maskName = alias.toString(QString::fromStdString(selectedBox.label)).toStdString() +
        " #" + std::to_string(trackId) + (semantic ? " · silhouette" : (usedComputerVision ? " · trace" : " · box"));
    ClipMask mask = MaskGenerator::createPolygonMask(id, localPoints, maskName);
    if (shape == DetectionShape::Ellipse) {
        mask.shapeType = MaskShapeType::Bezier;
        mask.name = "Ellipse · #" + std::to_string(trackId);
    }
    mask.posX = selectedBox.x + selectedBox.w * 0.5;
    mask.posY = 1.0 - (selectedBox.y + selectedBox.h * 0.5);
    mask.scaleX = std::max(0.01, selectedBox.w * 2.0);
    mask.scaleY = std::max(0.01, selectedBox.h * 2.0);

    size_t trackKeyCount = 0;
    const ScanPages::View scanSamples(clip->detectionScan);
    // Live frame IDs and baked scan IDs are independent namespaces.
    if (displayingScan && !scanSamples.isEmpty()) {
        bool visible = false;
        MaskPath::setKeyframe(mask.pathKeyframes, 0, {}, InterpolationMode::Step);
        for (qsizetype index = 0; index < scanSamples.size(); ++index) {
            const auto sample = decodeSample(scanSamples.at(index));
            const double localTime = std::max(0.0, sample.sourceTime - clip->sourceStart);
            if (localTime >= clip->sourceSpan()) break;
            if (index + 1 < scanSamples.size() && scanSamples.at(index+1).toArray().at(0).toDouble() <= clip->sourceStart) continue;
            const auto found = std::find_if(sample.detections.begin(), sample.detections.end(), [trackId](const auto& box) {
                return box.trackId == trackId;
            });
            const bool present = found != sample.detections.end();
            auto path = !present ? std::vector<MaskPoint>{} : (semantic ? MaskGenerator::subjectPath(*found) : localPoints);
            if (path.empty()) {
                if (visible) MaskPath::setKeyframe(mask.pathKeyframes, localTime, {}, InterpolationMode::Step);
                visible = false;
                continue;
            }
            // Contour vertices do not correspond between frames, even at equal
            // counts. Hold shape between samples, interpolate its transform.
            if (semantic || !visible) MaskPath::setKeyframe(mask.pathKeyframes, localTime, path, InterpolationMode::Step);
            visible = true;
            mask.posXCurve.insertKeyframe(localTime, found->x + found->w * 0.5);
            mask.posYCurve.insertKeyframe(localTime, 1.0 - (found->y + found->h * 0.5));
            mask.scaleXCurve.insertKeyframe(localTime, std::max(0.01, found->w * 2.0));
            mask.scaleYCurve.insertKeyframe(localTime, std::max(0.01, found->h * 2.0));
            ++trackKeyCount;
        }
        const double end = clip->detectionScan.value("end").toDouble() - clip->sourceStart;
        if (end > 0 && end < clip->sourceSpan()) MaskPath::setKeyframe(mask.pathKeyframes, end, {}, InterpolationMode::Step);
        if (!trackKeyCount) {
            statusBar()->showMessage("No usable samples for this subject inside the trim.", 4000);
            return;
        }
    }
    if (trackKeyCount == 0) {
        const double localTime = clipLocalPlayhead(*clip);
        mask.posXCurve.insertKeyframe(localTime, mask.posX);
        mask.posYCurve.insertKeyframe(localTime, mask.posY);
        mask.scaleXCurve.insertKeyframe(localTime, mask.scaleX);
        mask.scaleYCurve.insertKeyframe(localTime, mask.scaleY);
        trackKeyCount = 1;
    }

    {
        MaskOwner detectionOwner;
        detectionOwner.masks = &clip->masks;
        detectionOwner.effects = &clip->effects;
        mask.color = nextMaskColor(detectionOwner);
    }
    AppState::instance().pushUndoState();
    EffectMasks::useInAll(clip->effects, mask);
    clip->masks.push_back(std::move(mask));
    refreshActiveEffectsList();
    for (int row = 0; row < customMaskList->count(); ++row) {
        if (customMaskList->item(row)->data(Qt::UserRole).toString() == QString::fromStdString(id)) {
            customMaskList->setCurrentRow(row);
            break;
        }
    }
    if (customMaskEditCheck) customMaskEditCheck->setChecked(true);
    onTimelineScrubbed(currentPlayhead);
    const QString outlineSource = semantic ? "instance silhouette" : (usedComputerVision ? "GrabCut trace" : "shape");
    if (statusBar()) statusBar()->showMessage(QString("Editable %1 mask created with %2 tracking keyframe(s). Refine its points in Preview.")
        .arg(outlineSource).arg(trackKeyCount), 6000);
}

void MainWindow::trackSelectedCustomMaskFromDetection() {
    ProjectClip* clip = currentClip();
    if (!clip || !customMaskList || !customMaskList->currentItem() || !detectionList || !detectionList->currentItem()) {
        if (statusBar()) statusBar()->showMessage("Select a mask and a tracked detection first.", 3500);
        return;
    }
    if (detectionSourceClipId.toStdString() != clip->id) {
        if (statusBar()) statusBar()->showMessage("Select the same clip in Detect and Masks, then scan the clip.", 4000);
        return;
    }

    bool validTrackId = false;
    const int trackId = detectionList->currentItem()->data(Qt::UserRole).toInt(&validTrackId);
    if (!validTrackId || trackId <= 0) {
        if (statusBar()) statusBar()->showMessage("The selected detection has no track ID. Scan the clip first.", 3500);
        return;
    }
    const ScanPages::View scanSamples(clip->detectionScan);
    if (scanSamples.isEmpty()) {
        if (statusBar()) statusBar()->showMessage("No clip-scan track is cached. Use Detect → Scan Entire Clip first.", 4500);
        return;
    }

    const std::string maskId = customMaskList->currentItem()->data(Qt::UserRole).toString().toStdString();
    auto maskIt = std::find_if(clip->masks.begin(), clip->masks.end(), [&maskId](const ClipMask& mask) {
        return mask.id == maskId;
    });
    if (maskIt == clip->masks.end()) return;

    struct TransformSample { double time; double x; double y; double sx; double sy; };
    std::vector<TransformSample> keys;
    for (qsizetype i = 0; i < scanSamples.size(); ++i) {
        const auto sample = decodeSample(scanSamples.at(i));
        const auto boxIt = std::find_if(sample.detections.begin(), sample.detections.end(), [trackId](const DetectionBox& box) {
            return box.trackId == trackId;
        });
        if (boxIt == sample.detections.end()) continue;
        const double localTime = sample.sourceTime - clip->sourceStart;
        if (localTime < 0.0 || localTime > clip->sourceSpan()) continue;
        keys.push_back({localTime, boxIt->x + boxIt->w * 0.5, 1.0 - (boxIt->y + boxIt->h * 0.5),
            std::max(0.01, boxIt->w * 2.0), std::max(0.01, boxIt->h * 2.0)});
    }
    if (keys.empty()) {
        if (statusBar()) statusBar()->showMessage("The selected track has no samples inside this clip.", 3500);
        return;
    }

    // Where the detector lost the object (a gap much longer than the scan
    // interval), hold the last tracked position instead of inventing motion.
    std::sort(keys.begin(), keys.end(), [](const TransformSample& a, const TransformSample& b) { return a.time < b.time; });
    std::vector<double> intervals;
    for (size_t i = 1; i < keys.size(); ++i) intervals.push_back(keys[i].time - keys[i - 1].time);
    double typicalInterval = 0.0;
    if (!intervals.empty()) {
        std::nth_element(intervals.begin(), intervals.begin() + intervals.size() / 2, intervals.end());
        typicalInterval = intervals[intervals.size() / 2];
    }
    int lostSpans = 0;
    AppState::instance().pushUndoState();
    for (size_t i = 0; i < keys.size(); ++i) {
        const auto& key = keys[i];
        const bool gapFollows = typicalInterval > 0.0 && i + 1 < keys.size() &&
            keys[i + 1].time - key.time > typicalInterval * 2.5;
        if (gapFollows) ++lostSpans;
        const InterpolationMode mode = gapFollows ? InterpolationMode::Step : InterpolationMode::Linear;
        maskIt->posXCurve.insertKeyframe(key.time, key.x, mode);
        maskIt->posYCurve.insertKeyframe(key.time, key.y, mode);
        maskIt->scaleXCurve.insertKeyframe(key.time, key.sx, mode);
        maskIt->scaleYCurve.insertKeyframe(key.time, key.sy, mode);
    }
    const double localTime = clipLocalPlayhead(*clip);
    if (glWidget) {
        glWidget->setClipMasks(clip->masks, localTime);
        glWidget->setEditMaskClipTime(localTime);
    }
    if (timelinePanel) timelinePanel->update();
    refreshCustomMaskList();
    QString message = QString("Tracked '%1': %2 keys.").arg(QString::fromStdString(maskIt->name)).arg(keys.size());
    if (lostSpans > 0) {
        message += QString(" Object lost in %1 span(s); the mask holds there — check and correct by hand.").arg(lostSpans);
    }
    if (statusBar()) statusBar()->showMessage(message, 7000);
}

void MainWindow::removeSelectedCustomMask() {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask) return;
    const std::string id = mask->id;
    AppState::instance().pushUndoState();
    owner.masks->erase(std::remove_if(owner.masks->begin(), owner.masks->end(),
        [&id](const ClipMask& m) { return m.id == id; }), owner.masks->end());
    EffectMasks::removeMask(*owner.effects, id);
    if (glWidget) glWidget->setActiveEditMask(nullptr);
    refreshActiveEffectsList();
    onTimelineScrubbed(currentPlayhead);
}

namespace {
// Edits a possibly animated value: with keys, it keys the playhead (auto-key,
// as in the preview); otherwise it changes the static value.
void setAnimatedValue(AnimationCurve& curve, double& base, double value, double localTime) {
    if (curve.getKeyframes().empty()) {
        base = value;
    } else {
        curve.insertKeyframe(localTime, value);
    }
}
} // namespace

void MainWindow::updateSelectedCustomMask() {
    if (syncingCustomMaskControls) return;
    MaskOwner owner;
    ClipMask* it = selectedCustomMask(&owner);
    if (!it) return;
    const double localTime = owner.localTime;

    if (customMaskEnabledCheck) it->enabled = customMaskEnabledCheck->isChecked();
    if (customMaskInvertCheck) it->inverted = customMaskInvertCheck->isChecked();
    if (customMaskClosedCheck && it->hasEditablePath()) it->closed = customMaskClosedCheck->isChecked();
    const MaskGenerator::Sample current = MaskGenerator::sample(*it, localTime);
    // Only write values the user changed so untouched animated properties
    // do not gain keys.
    if (customMaskFeatherSlider && customMaskFeatherSlider->value() != static_cast<int>(std::round(current.feather))) {
        setAnimatedValue(it->featherCurve, it->feather, customMaskFeatherSlider->value(), localTime);
    }
    if (customMaskOpacitySlider && customMaskOpacitySlider->value() != static_cast<int>(std::round(current.opacity * 100.0))) {
        setAnimatedValue(it->opacityCurve, it->opacity, customMaskOpacitySlider->value() / 100.0, localTime);
    }
    if (customMaskExpansionSlider && customMaskExpansionSlider->value() != static_cast<int>(std::round(current.expansion))) {
        setAnimatedValue(it->expansionCurve, it->expansion, customMaskExpansionSlider->value(), localTime);
    }
    if (customMaskModeCombo) it->mode = static_cast<MaskMode>(customMaskModeCombo->currentData().toInt());

    // Which effects use the mask lives on the effects (AppliedEffect::maskRefs);
    // these controls edit it from the mask's side.
    const int target = customMaskTargetCombo ? customMaskTargetCombo->currentIndex() : 0;
    const bool wasClipMask = it->maskSourceClip;
    it->maskSourceClip = target >= 2;
    if (it->maskSourceClip) {
        it->excludeRegion = target == 3;
        // A clip mask cuts the clip; it no longer limits effects.
        EffectMasks::removeMask(*owner.effects, it->id);
    } else {
        // 0 effects on inside, 1 effects off inside, 2 mixed (kept per effect).
        int action = customMaskEffectActionCombo ? customMaskEffectActionCombo->currentIndex() : 0;
        if (wasClipMask) action = 0;
        if (action < 2) it->excludeRegion = action == 1;
        const auto outsideFor = [&](const AppliedEffect& effect) {
            const EffectMaskRef* ref = EffectMasks::findRef(effect, it->id);
            return action == 2 && ref ? ref->outside : it->excludeRegion;
        };
        if (target == 0 || wasClipMask) {
            for (auto& effect : *owner.effects) EffectMasks::setRef(effect, it->id, true, outsideFor(effect));
        } else if (customMaskEffectTargets) {
            for (int row = 0; row < customMaskEffectTargets->count(); ++row) {
                const auto* item = customMaskEffectTargets->item(row);
                const std::string instanceId = item->data(Qt::UserRole).toString().toStdString();
                for (auto& effect : *owner.effects) {
                    if (effect.instanceId != instanceId) continue;
                    EffectMasks::setRef(effect, it->id, item->isSelected(), outsideFor(effect));
                }
            }
        }
        if (action < 2) EffectMasks::setPolarity(*owner.effects, it->id, it->excludeRegion);
    }
    if (customMaskEffectActionRow) customMaskEffectActionRow->setVisible(!it->maskSourceClip);
    if (customMaskEffectTargets) {
        const QSignalBlocker blocker(customMaskEffectTargets);
        customMaskEffectTargets->setVisible(!it->maskSourceClip);
        for (int row = 0; row < customMaskEffectTargets->count(); ++row) {
            QListWidgetItem* item = customMaskEffectTargets->item(row);
            const std::string instanceId = item->data(Qt::UserRole).toString().toStdString();
            const auto effect = std::find_if(owner.effects->begin(), owner.effects->end(),
                [&instanceId](const AppliedEffect& e) { return e.instanceId == instanceId; });
            if (effect != owner.effects->end()) item->setSelected(EffectMasks::findRef(*effect, it->id) != nullptr);
        }
        refreshMaskEffectTargetLabels(owner, *it);
        customMaskEffectTargets->setEnabled(it->enabled && target == 1);
    }
    if (customMaskValueLabels[0]) {
        customMaskValueLabels[0]->setText(QString("%1 px").arg(customMaskFeatherSlider->value()));
        customMaskValueLabels[1]->setText(QString("%1%").arg(customMaskOpacitySlider->value()));
        customMaskValueLabels[2]->setText(QString("%1 px").arg(customMaskExpansionSlider->value()));
    }
    if (glWidget) {
        glWidget->setActiveEditMask(customMaskEditCheck && customMaskEditCheck->isChecked() ? it : nullptr);
    }
    syncMaskToPreview(owner);

    // Update this row's label only; rebuilding lists here would re-enter the
    // signal handlers that called us.
    if (customMaskList && customMaskList->currentItem()) {
        QListWidgetItem* item = customMaskList->currentItem();
        item->setText(maskListLabel(*it, customMaskList->currentRow() + 1, owner.effects));
        item->setIcon(LabelUi::swatch(LabelUi::color(it->color, Labels::kDefaultMask), !it->enabled));
        item->setForeground(it->enabled ? customMaskList->palette().color(QPalette::Text) : QColor("#6E6870"));
    }
    updateEffectMaskBadges();
}

void MainWindow::keyframeSelectedMaskTransform() {
    MaskOwner owner;
    ClipMask* it = selectedCustomMask(&owner);
    if (!it) return;
    AppState::instance().pushUndoState();
    const double localTime = owner.localTime;
    const MaskGenerator::Sample sample = MaskGenerator::sample(*it, localTime);
    it->posXCurve.insertKeyframe(localTime, sample.posX);
    it->posYCurve.insertKeyframe(localTime, sample.posY);
    it->scaleXCurve.insertKeyframe(localTime, sample.scaleX);
    it->scaleYCurve.insertKeyframe(localTime, sample.scaleY);
    it->rotationCurve.insertKeyframe(localTime, sample.rotation);
    it->featherCurve.insertKeyframe(localTime, sample.feather);
    it->opacityCurve.insertKeyframe(localTime, sample.opacity);
    it->expansionCurve.insertKeyframe(localTime, sample.expansion);
    if (it->hasEditablePath()) MaskPath::setKeyframe(it->pathKeyframes, localTime, sample.points);
    syncMaskToPreview(owner);
    refreshCustomMaskList();
    if (statusBar()) statusBar()->showMessage(it->hasEditablePath()
        ? "Mask keyframe set (path, transform, feather, opacity, expansion)."
        : "Mask keyframe set (transform, feather, opacity, expansion).", 2500);
}

void MainWindow::removeMaskKeyframesAtPlayhead() {
    MaskOwner owner;
    ClipMask* it = selectedCustomMask(&owner);
    if (!it) return;
    const double localTime = owner.localTime;
    constexpr double tolerance = 0.02;
    std::vector<AnimationCurve*> curves = { &it->posXCurve, &it->posYCurve, &it->scaleXCurve, &it->scaleYCurve,
        &it->rotationCurve, &it->featherCurve, &it->opacityCurve, &it->expansionCurve };
    const bool any = MaskPath::hasKeyframeAt(it->pathKeyframes, localTime, tolerance) ||
        std::any_of(curves.begin(), curves.end(), [=](AnimationCurve* c) { return c->hasKeyframeAt(localTime, tolerance); });
    if (!any) {
        if (statusBar()) statusBar()->showMessage("No mask keyframe at the playhead.", 2500);
        return;
    }
    AppState::instance().pushUndoState();
    // Removing the last key of a property keeps its current value as the
    // static value, so the mask does not jump back to an old setting.
    const MaskGenerator::Sample sample = MaskGenerator::sample(*it, localTime);
    const std::array<double*, 8> bases = { &it->posX, &it->posY, &it->scaleX, &it->scaleY,
        &it->rotation, &it->feather, &it->opacity, &it->expansion };
    const std::array<double, 8> values = { sample.posX, sample.posY, sample.scaleX, sample.scaleY,
        sample.rotation, sample.feather, sample.opacity, sample.expansion };
    for (size_t i = 0; i < curves.size(); ++i) {
        curves[i]->removeKeyframeAt(localTime, tolerance);
        if (curves[i]->getKeyframes().empty()) *bases[i] = values[i];
    }
    MaskPath::removeKeyframe(it->pathKeyframes, localTime, tolerance);
    if (it->pathKeyframes.empty() && it->hasEditablePath()) it->points = sample.points;
    syncMaskToPreview(owner);
    refreshCustomMaskList();
    if (statusBar()) statusBar()->showMessage("Mask keyframe removed.", 2000);
}

void MainWindow::jumpToMaskKeyframe(int direction) {
    MaskOwner owner;
    ClipMask* it = selectedCustomMask(&owner);
    if (!it) return;
    std::vector<double> times;
    for (const AnimationCurve* curve : { &it->posXCurve, &it->posYCurve, &it->scaleXCurve, &it->scaleYCurve,
             &it->rotationCurve, &it->featherCurve, &it->opacityCurve, &it->expansionCurve }) {
        for (const auto& key : curve->getKeyframes()) times.push_back(key.time);
    }
    for (const auto& key : it->pathKeyframes) times.push_back(key.time);
    // Keys are in content time; compare where they sit on the timeline so a
    // retimed or reversed clip still steps left/right in timeline order.
    const auto toTimeline = [&owner](double t) {
        return owner.clip ? owner.clip->timelineAtContent(t) : owner.timelineOffset + t;
    };
    const double now = currentPlayhead;
    double best = direction > 0 ? std::numeric_limits<double>::max() : -std::numeric_limits<double>::max();
    bool found = false;
    for (double key : times) {
        const double t = toTimeline(key);
        if (direction > 0 && t > now + 1e-3 && t < best) { best = t; found = true; }
        if (direction < 0 && t < now - 1e-3 && t > best) { best = t; found = true; }
    }
    if (!found) {
        if (statusBar()) statusBar()->showMessage(direction > 0 ? "No later mask keyframe." : "No earlier mask keyframe.", 2000);
        return;
    }
    onTimelineScrubbed(best);
    selectCustomMask();
}

void MainWindow::applyMaskPathEdit(const std::vector<MaskPoint>& points, bool closed, bool curved) {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask || !mask->hasEditablePath() || points.size() < 2) return;
    if (curved && mask->shapeType == MaskShapeType::Polygon &&
        std::any_of(points.begin(), points.end(), [](const MaskPoint& p) { return MaskPath::isSmooth(p); })) {
        mask->shapeType = MaskShapeType::Bezier;
    }
    mask->closed = closed;
    if (mask->pathKeyframes.empty()) {
        mask->points = points;
    } else {
        MaskPath::setKeyframe(mask->pathKeyframes, owner.localTime, points);
    }
    syncMaskToPreview(owner);
}

void MainWindow::insertMaskVertex(int segment, float t) {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask || !mask->hasEditablePath()) return;
    // Insert into the base path and every key with the same topology so the
    // path stays interpolable.
    const size_t count = mask->evalPoints(owner.localTime).size();
    if (mask->points.size() == count) MaskPath::insertPoint(mask->points, mask->closed, segment, t);
    for (auto& key : mask->pathKeyframes) {
        if (key.points.size() == count) MaskPath::insertPoint(key.points, mask->closed, segment, t);
    }
    syncMaskToPreview(owner);
}

void MainWindow::removeMaskVertex(int index) {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask || !mask->hasEditablePath()) return;
    const size_t count = mask->evalPoints(owner.localTime).size();
    if (mask->points.size() == count) MaskPath::removePoint(mask->points, index);
    for (auto& key : mask->pathKeyframes) {
        if (key.points.size() == count) MaskPath::removePoint(key.points, index);
    }
    syncMaskToPreview(owner);
}

void MainWindow::setSelectedMaskFeather(double feather) {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask) return;
    setAnimatedValue(mask->featherCurve, mask->feather, std::clamp(feather, 0.0, 400.0), owner.localTime);
    if (customMaskFeatherSlider) {
        const QSignalBlocker blocker(customMaskFeatherSlider);
        customMaskFeatherSlider->setValue(static_cast<int>(std::round(feather)));
        if (customMaskValueLabels[0]) customMaskValueLabels[0]->setText(QString("%1 px").arg(customMaskFeatherSlider->value()));
    }
    syncMaskToPreview(owner);
}

void MainWindow::convertSelectedMaskToPath() {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask || mask->hasEditablePath()) return;
    AppState::instance().pushUndoState();
    MaskGenerator::convertToPath(*mask);
    if (glWidget && customMaskEditCheck && customMaskEditCheck->isChecked()) glWidget->setActiveEditMask(mask);
    syncMaskToPreview(owner);
    refreshCustomMaskList();
    if (statusBar()) statusBar()->showMessage("Converted to an editable path.", 2500);
}

void MainWindow::renameSelectedCustomMask() {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, "Rename Mask", "Name:", QLineEdit::Normal,
        QString::fromStdString(mask->name), &ok).trimmed();
    if (!ok || name.isEmpty() || name.toStdString() == mask->name) return;
    AppState::instance().pushUndoState();
    mask->name = name.toStdString();
    refreshCustomMaskList();
}

void MainWindow::duplicateSelectedCustomMask() {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask) return;
    ClipMask copy = *mask;
    copy.id = uniqueMaskId(owner);
    copy.name += " copy";
    const std::string originalId = mask->id;
    addMaskToOwner(owner, std::move(copy), "Mask duplicated.", originalId);
}

void MainWindow::moveSelectedCustomMask(int direction) {
    MaskOwner owner;
    ClipMask* mask = selectedCustomMask(&owner);
    if (!mask) return;
    const auto index = static_cast<int>(mask - owner.masks->data());
    const int target = index + direction;
    if (target < 0 || target >= static_cast<int>(owner.masks->size())) return;
    AppState::instance().pushUndoState();
    std::swap((*owner.masks)[static_cast<size_t>(index)], (*owner.masks)[static_cast<size_t>(target)]);
    refreshCustomMaskList();
    syncMaskToPreview(owner);
}

void MainWindow::updateEffectMaskBadges() {
    // Mask names, states and usage changed: refresh each effect's
    // "applies to" dropdown in place (rows and selection stay).
    if (!activeEffectsList) return;
    const MaskOwner owner = currentMaskOwner();
    if (!owner) return;
    for (int row = 0; row < activeEffectsList->count(); ++row) {
        QListWidgetItem* item = activeEffectsList->item(row);
        QWidget* rowWidget = activeEffectsList->itemWidget(item);
        auto* combo = rowWidget ? rowWidget->findChild<QComboBox*>("effectAppliesTo") : nullptr;
        if (!combo) continue;
        const std::string instanceId = item->data(Qt::UserRole + 1).toString().toStdString();
        const auto effect = std::find_if(owner.effects->begin(), owner.effects->end(),
            [&instanceId](const AppliedEffect& e) { return e.instanceId == instanceId; });
        if (effect != owner.effects->end()) populateEffectRegionCombo(combo, *effect, owner);
    }
}

void MainWindow::sortTrackClips(TimelineTrack& track) {
    std::sort(track.clips.begin(), track.clips.end(), [](const ProjectClip& a, const ProjectClip& b) {
        if (a.timelineStart == b.timelineStart) {
            return a.id < b.id;
        }
        return a.timelineStart < b.timelineStart;
    });
}

void MainWindow::selectTrackIndex(int index) {
    const auto& tracks = Project::instance().getTracks();
    if (tracks.empty()) {
        refreshActiveEffectsList();
        inspectorPanel->clearInspector();
        syncEffectStackToRenderer();
        timelinePanel->update();
        return;
    }

    if (index < 0 || index >= static_cast<int>(tracks.size())) {
        index = 0;
    }

    if (trackControl) trackControl->selectTrack(index);
    timelinePanel->setSelectedTrack(index);

    refreshActiveEffectsList();
    syncEffectStackToRenderer();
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
    selectedClipId = QString::fromStdString(clip.id);
    activeClipId = QString::fromStdString(clip.id);
    activeFilePath = QString::fromStdString(clip.filePath);
    refreshCustomMaskList();
    if (mediaPool) mediaPool->selectMedia(QString::fromStdString(clip.mediaId.empty() ? clip.id : clip.mediaId));
    refreshActiveEffectsList();
    syncEffectStackToRenderer();
    onTimelineScrubbed(currentPlayhead);


}

void MainWindow::refreshInspectorForSelectedEffect() {
    if (activeEffectsList && activeEffectsList->currentItem()) {
        onActiveEffectSelected(activeEffectsList->currentItem());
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

    int index = trackControl->getSelectedTrack();
    int target = index + direction;
    if (index < 0 || target < 0 || target >= static_cast<int>(tracks.size())) return;

    AppState::instance().pushUndoState();
    std::swap(tracks[index], tracks[target]);
    refreshTrackList();
    selectTrackIndex(target);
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
    AppState::instance().pushUndoState();
    tracks[index].locked = !tracks[index].locked;
    refreshTrackList();
    trackControl->selectTrack(index);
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
    // Pressing M on an existing marker opens it, as a second M does in Premiere.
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
    auto* timeSpin = new QDoubleSpinBox(&dialog);
    timeSpin->setObjectName("markerTime");
    timeSpin->setDecimals(3);
    timeSpin->setRange(0.0, std::max(36000.0, original.time + 1.0));
    timeSpin->setSuffix(" s");
    timeSpin->setValue(original.time);
    auto* durationSpin = new QDoubleSpinBox(&dialog);
    durationSpin->setObjectName("markerDuration");
    durationSpin->setDecimals(3);
    durationSpin->setRange(0.0, 36000.0);
    durationSpin->setSuffix(" s");
    durationSpin->setSpecialValueText("None (point marker)");
    durationSpin->setToolTip("A duration makes this a range marker: a band on the ruler from its time to its out point.");
    durationSpin->setValue(original.duration);
    auto* colorCombo = new QComboBox(&dialog);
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

    // The marker list may have changed while the dialog was open.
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

void MainWindow::showActiveEffectMenu(const QPoint& pos) {
    if (!activeEffectsList) return;
    QListWidgetItem* item = activeEffectsList->itemAt(pos);
    if (!item) return;
    activeEffectsList->setCurrentItem(item);
    const QString instanceId = item->data(Qt::UserRole + 1).toString();
    auto* effects = activeEffects();
    if (!effects) return;
    const std::string id = instanceId.toStdString();
    const auto it = std::find_if(effects->begin(), effects->end(), [&id](const AppliedEffect& e) { return e.instanceId == id; });
    if (it == effects->end()) return;
    QMenu menu(this);
    QAction* rename = menu.addAction("Rename…");
    QAction* resetName = it->name.empty() ? nullptr : menu.addAction("Reset Name");
    QAction* lutFile = nullptr;
    if (const ShaderPlugin* plugin = PluginManager::instance().findPlugin(it->pluginId); plugin && plugin->usesLut) {
        lutFile = menu.addAction(it->resource.empty() ? QString("Choose LUT File…")
                                                      : QString("Choose LUT File… (%1)").arg(QFileInfo(QString::fromStdString(it->resource)).fileName()));
    }
    menu.addSeparator();
    QAction* remove = menu.addAction("Remove Effect");
    QAction* chosen = menu.exec(activeEffectsList->viewport()->mapToGlobal(pos));
    if (!chosen) return;
    if (chosen && chosen == lutFile) {
        chooseLutFile(id);
    } else if (chosen == rename) {
        renameEffect(instanceId);
    } else if (chosen == resetName) {
        AppState::instance().pushUndoState();
        it->name.clear();
        refreshActiveEffectsList();
    } else if (chosen == remove) {
        removeSelectedEffect();
    }
}

void MainWindow::duplicateSelectedTrack() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    TimelineTrack copy = tracks[index];
    int nextId = 1;
    for (const auto& track : tracks) nextId = std::max(nextId, track.id + 1);
    copy.id = nextId;
    copy.name += " copy";
    copy.locked = false;
    // New identities for clips and effect instances. Media stays shared
    // (mediaId), links are dropped so the copy edits independently, and mask
    // targets/transitions are remapped to the new ids.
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

void MainWindow::deleteSelectedTrack() {
    auto& tracks = Project::instance().getTracks();
    if (!trackControl || tracks.empty()) return;

    int index = trackControl->getSelectedTrack();
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    if (rejectIfTrackLocked(index)) return;
    AppState::instance().pushUndoState();

    tracks.erase(tracks.begin() + index);
    if (tracks.empty()) {
        activeClipId.clear();
        activeFilePath.clear();
        inspectorPanel->clearInspector();
        glWidget->setActiveEffects({});
        timelinePanel->update();
    }

    refreshTrackList();
    selectTrackIndex(std::min(index, static_cast<int>(tracks.size()) - 1));
}

std::set<std::string> MainWindow::currentSelection() const {
    const auto& tracks = Project::instance().getTracks();
    if (timelinePanel && !timelinePanel->selectedClips().empty()) {
        return TimelineEdit::existingOnly(tracks, timelinePanel->selectedClips());
    }
    // Selection made outside the timeline (media pool, tests): the clip and its link partners.
    if (!selectedClipId.isEmpty()) return TimelineEdit::expandLinked(tracks, {selectedClipId.toStdString()});
    return {};
}

void MainWindow::applySelection(const std::set<std::string>& ids, const std::string& primary) {
    if (timelinePanel) timelinePanel->setSelection(ids, primary);
    const std::string chosen = timelinePanel ? timelinePanel->primaryClip() : primary;
    const auto at = TimelineEdit::findClip(Project::instance().getTracks(), chosen);
    if (at) {
        selectTrackIndex(at.track);
        selectClip(at.track, at.clip);
    } else {
        selectedClipId.clear();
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

void MainWindow::afterTimelineEdit() {
    for (auto& track : Project::instance().getTracks()) sortTrackClips(track);
    updateTransitionStatusLabels();
    syncSelectionAfterModelChange();
    refreshTrackList();
    refreshActiveEffectsList();
    if (timelinePanel) {
        timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
        timelinePanel->setPasteAvailable(!clipClipboard.empty());
        timelinePanel->update();
    }
    onTimelineScrubbed(currentPlayhead);
    updateStatusBar();
}

void MainWindow::runEditCommand(const QString& command) {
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
    if (command == "paste_insert") {
        if (clipClipboard.empty()) {
            statusBar()->showMessage("Nothing to paste: copy clips first.", 2500);
            return;
        }
        AppState::instance().pushUndoState("Paste Insert");
        const auto pasted = TimelineEdit::pasteInsertClips(tracks, clipClipboard, currentPlayhead);
        afterTimelineEdit();
        applySelection(pasted, pasted.empty() ? std::string() : *pasted.begin());
        statusBar()->showMessage(QString("Inserted %1 at the playhead; later clips moved right.").arg(plural(pasted.size())), 2500);
        return;
    }
    if (command == "paste") {
        if (clipClipboard.empty()) {
            statusBar()->showMessage("Nothing to paste: copy clips first.", 2500);
            return;
        }
        AppState::instance().pushUndoState();
        const auto pasted = TimelineEdit::pasteClips(tracks, clipClipboard, currentPlayhead);
        afterTimelineEdit();
        applySelection(pasted, pasted.empty() ? std::string() : *pasted.begin());
        statusBar()->showMessage(QString("Pasted %1 at the playhead.").arg(plural(pasted.size())), 2500);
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
        AppState::instance().pushUndoState();
        TimelineEdit::deleteClips(tracks, selection);
        applySelection({}, {});
        afterTimelineEdit();
        statusBar()->showMessage(QString("Cut %1.").arg(plural(clipClipboard.clips.size())), 2000);
        return;
    }
    if (command == "delete") {
        if (rejectLocked()) return;
        AppState::instance().pushUndoState();
        const int removed = TimelineEdit::deleteClips(tracks, selection);
        if (selection.count(activeClipId.toStdString())) {
            activeClipId.clear();
            activeFilePath.clear();
        }
        applySelection({}, {});
        if (mediaPool) mediaPool->clearSelection();
        if (inspectorPanel) inspectorPanel->clearInspector();
        afterTimelineEdit();
        statusBar()->showMessage(QString("Deleted %1.").arg(plural(static_cast<size_t>(removed))), 2000);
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
    if (command == "link") {
        if (rejectLocked()) return;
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
        if (rejectLocked()) return;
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
    double fps = 30.0;
    if (const ProjectClip* primary = TimelineEdit::clipById(tracks, timelinePanel ? timelinePanel->primaryClip() : selectedClipId.toStdString())) {
        const double clipFps = VideoEngine::instance().getFps(primary->mediaId.empty() ? primary->id : primary->mediaId);
        if (clipFps > 1.0) fps = clipFps;
    }
    const double delta = TimelineEdit::clampMoveDelta(tracks, selection, frames / fps);
    if (std::abs(delta) < 1e-9) return;
    AppState::instance().pushUndoState();
    const auto result = TimelineEdit::moveClips(tracks, selection, delta, 0);
    if (!result.ok) statusBar()->showMessage(QString::fromStdString(result.error), 2500);
    afterTimelineEdit();
}

void MainWindow::setSelectionVolume() {
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    if (selection.empty()) return;
    const bool dedicatedAudio = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& t) { return t.type == TimelineTrackType::Audio; });
    std::vector<ProjectClip*> targets;
    for (auto& track : tracks) {
        if (dedicatedAudio && track.type != TimelineTrackType::Audio) continue;
        for (auto& clip : track.clips) {
            if (selection.count(clip.id)) targets.push_back(&clip);
        }
    }
    if (targets.empty()) {
        statusBar()->showMessage("Select an audio clip to change its volume.", 2500);
        return;
    }
    const ProjectClip& first = *targets.front();
    const bool anyKeys = std::any_of(targets.begin(), targets.end(), [](const ProjectClip* c) { return !c->gainKeys.empty(); });
    QDialog dialog(this);
    dialog.setWindowTitle(targets.size() == 1 ? QString("Clip Volume & Fades") : QString("Clip Volume & Fades (%1 clips)").arg(targets.size()));
    auto* form = new QFormLayout(&dialog);
    auto* scope = new QLabel("Clip gain applies to this clip only. Track volume (track header) and master volume "
                             "(timeline corner) apply on top.", &dialog);
    scope->setWordWrap(true);
    form->addRow(scope);
    auto* gainSpin = new QDoubleSpinBox(&dialog);
    gainSpin->setRange(-60.0, 12.0);
    gainSpin->setDecimals(1);
    gainSpin->setSuffix(" dB");
    gainSpin->setSpecialValueText("Silent");
    gainSpin->setValue(first.volume > 0.0 ? std::clamp(20.0 * std::log10(first.volume), -60.0, 12.0) : -60.0);
    QDoubleSpinBox* keyOffsetSpin = nullptr;
    QCheckBox* clearKeys = nullptr;
    if (anyKeys) {
        // Keyframed clips: the keys set the level; offer an offset instead.
        gainSpin->setEnabled(false);
        form->addRow("Clip gain:", gainSpin);
        keyOffsetSpin = new QDoubleSpinBox(&dialog);
        keyOffsetSpin->setRange(-48.0, 24.0);
        keyOffsetSpin->setDecimals(1);
        keyOffsetSpin->setSuffix(" dB");
        keyOffsetSpin->setValue(0.0);
        form->addRow("Shift all keyframes by:", keyOffsetSpin);
        clearKeys = new QCheckBox("Remove volume keyframes (use the clip gain above)", &dialog);
        form->addRow("", clearKeys);
        connect(clearKeys, &QCheckBox::toggled, gainSpin, &QWidget::setEnabled);
        connect(clearKeys, &QCheckBox::toggled, keyOffsetSpin, [keyOffsetSpin](bool on) { keyOffsetSpin->setEnabled(!on); });
    } else {
        form->addRow("Clip gain:", gainSpin);
    }
    const auto makeShape = [&](FadeShape shape) {
        auto* combo = new QComboBox(&dialog);
        combo->addItem("Linear", static_cast<int>(FadeShape::Linear));
        combo->addItem("Equal power", static_cast<int>(FadeShape::EqualPower));
        combo->setCurrentIndex(shape == FadeShape::EqualPower ? 1 : 0);
        return combo;
    };
    auto* fadeInSpin = new QDoubleSpinBox(&dialog);
    fadeInSpin->setRange(0.0, 600.0);
    fadeInSpin->setDecimals(2);
    fadeInSpin->setSuffix(" s");
    fadeInSpin->setValue(std::max(0.0, first.fadeIn - first.fadeInOutside));
    auto* fadeInShape = makeShape(first.fadeInShape);
    auto* fadeInRow = new QHBoxLayout();
    fadeInRow->addWidget(fadeInSpin);
    fadeInRow->addWidget(fadeInShape);
    form->addRow("Fade in:", fadeInRow);
    auto* fadeOutSpin = new QDoubleSpinBox(&dialog);
    fadeOutSpin->setRange(0.0, 600.0);
    fadeOutSpin->setDecimals(2);
    fadeOutSpin->setSuffix(" s");
    fadeOutSpin->setValue(std::max(0.0, first.fadeOut - first.fadeOutOutside));
    auto* fadeOutShape = makeShape(first.fadeOutShape);
    auto* fadeOutRow = new QHBoxLayout();
    fadeOutRow->addWidget(fadeOutSpin);
    fadeOutRow->addWidget(fadeOutShape);
    form->addRow("Fade out:", fadeOutRow);
    auto* hint = new QLabel("Fades are also drawn and dragged with the handles at the top corners of an audio clip; "
                            "volume keyframes are added by double-clicking the clip's volume line.", &dialog);
    hint->setWordWrap(true);
    form->addRow(hint);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    AppState::instance().pushUndoState();
    const double db = gainSpin->value();
    const double linear = db <= -60.0 ? 0.0 : std::pow(10.0, db / 20.0);
    const bool removeKeys = clearKeys && clearKeys->isChecked();
    const double keyOffset = keyOffsetSpin ? keyOffsetSpin->value() : 0.0;
    for (ProjectClip* clip : targets) {
        if (clip->gainKeys.empty() || removeKeys) {
            clip->volume = linear;
            clip->gainKeys.clear();
        } else if (std::abs(keyOffset) > 1e-9) {
            for (GainKey& key : clip->gainKeys) key.gainDb = ClipGain::clampDb(key.gainDb + keyOffset);
        }
        // The two fades may meet but not overlap; a changed fade starts at the edge.
        const double fadeIn = std::min(fadeInSpin->value(), clip->sourceDuration);
        const double fadeOut = std::min(fadeOutSpin->value(), std::max(0.0, clip->sourceDuration - fadeIn));
        if (std::abs(fadeIn - std::max(0.0, clip->fadeIn - clip->fadeInOutside)) > 1e-9) {
            clip->fadeIn = fadeIn;
            clip->fadeInOutside = 0.0;
        }
        if (std::abs(fadeOut - std::max(0.0, clip->fadeOut - clip->fadeOutOutside)) > 1e-9) {
            clip->fadeOut = fadeOut;
            clip->fadeOutOutside = 0.0;
        }
        clip->fadeInShape = static_cast<FadeShape>(fadeInShape->currentData().toInt());
        clip->fadeOutShape = static_cast<FadeShape>(fadeOutShape->currentData().toInt());
    }
    afterTimelineEdit();
    statusBar()->showMessage(QString("Clip audio: %1, fade in %2 s, fade out %3 s.")
        .arg(anyKeys && !removeKeys ? QString("keyframes %1%2 dB").arg(keyOffset >= 0 ? "+" : "").arg(keyOffset, 0, 'f', 1)
                                    : QString("%1 dB").arg(db, 0, 'f', 1))
        .arg(fadeInSpin->value(), 0, 'f', 2).arg(fadeOutSpin->value(), 0, 'f', 2), 3000);
}

namespace {
// Speed ramp presets, as speed points across a clip's source range,
// multiplied by the dialog's base speed.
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
    const bool dedicatedAudio = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& t) { return t.type == TimelineTrackType::Audio; });
    std::set<std::string> videoIds;
    std::set<std::string> audioIds;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!selection.count(clip.id)) continue;
            (track.type == TimelineTrackType::Audio ? audioIds : videoIds).insert(clip.id);
        }
    }
    // Audio partners of the selected video clips (even when selected alone with Alt).
    std::set<std::string> partnerAudio;
    for (const auto& id : TimelineEdit::expandLinked(tracks, videoIds)) {
        const auto at = TimelineEdit::findClip(tracks, id);
        if (at && tracks[at.track].type == TimelineTrackType::Audio && !audioIds.count(id)) partnerAudio.insert(id);
    }
    const bool audioOnly = videoIds.empty();
    const bool hasLinkedAudio = !partnerAudio.empty() || (!videoIds.empty() && !audioIds.empty());
    const double primarySpan = primary->sourceSpan();
    const double primaryDuration = primary->sourceDuration;

    QDialog dialog(this);
    dialog.setWindowTitle(selection.size() == 1 ? QString("Clip Speed / Duration") : QString("Clip Speed / Duration (%1 clips)").arg(selection.size()));
    auto* form = new QFormLayout(&dialog);
    auto* speedSpin = new QDoubleSpinBox(&dialog);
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
    auto* rampCombo = new QComboBox(&dialog);
    rampCombo->addItem("Constant speed", 0);
    if (primary->speed.isRamp()) rampCombo->addItem(QString("Keep the current ramp (%1 points)").arg(primary->speed.points.size()), 1);
    rampCombo->addItem(QString::fromUtf8("Ramp: smooth slow motion (1\xC3\x97 \xE2\x86\x92 0.3\xC3\x97 \xE2\x86\x92 1\xC3\x97)"), 2);
    rampCombo->addItem(QString::fromUtf8("Ramp: slow down (1\xC3\x97 \xE2\x86\x92 0.25\xC3\x97)"), 3);
    rampCombo->addItem(QString::fromUtf8("Ramp: speed up (1\xC3\x97 \xE2\x86\x92 3\xC3\x97)"), 4);
    rampCombo->addItem(QString::fromUtf8("Ramp: ease into slow motion and hold (1\xC3\x97 \xE2\x86\x92 0.4\xC3\x97)"), 5);
    if (primary->speed.isRamp()) rampCombo->setCurrentIndex(1);
    form->addRow("Curve:", rampCombo);
    auto* durationSpin = new QDoubleSpinBox(&dialog);
    durationSpin->setRange(0.01, 1e6);
    durationSpin->setDecimals(3);
    durationSpin->setSuffix(" s");
    form->addRow("Duration:", durationSpin);
    auto* reverseCheck = new QCheckBox("Reverse (play the footage backwards)", &dialog);
    reverseCheck->setChecked(primary->speed.reverse);
    form->addRow("", reverseCheck);

    QComboBox* audioMode = nullptr;
    const bool legacySound = !dedicatedAudio; // video clips carry the sound
    if (audioOnly || legacySound) {
        audioMode = new QComboBox(&dialog);
        audioMode->addItem("Pitch changes with speed (varispeed)", 0);
        audioMode->addItem("Keep the pitch (time-stretch)", 1);
        audioMode->setCurrentIndex(primary->preservePitch ? 1 : 0);
        form->addRow("Audio pitch:", audioMode);
    } else if (hasLinkedAudio) {
        audioMode = new QComboBox(&dialog);
        audioMode->addItem("Follow the video, pitch changes (varispeed)", 0);
        audioMode->addItem("Follow the video, keep the pitch (time-stretch)", 1);
        audioMode->addItem("Keep the audio at its original speed (lengths will differ)", 2);
        audioMode->addItem("Unlink the audio and leave it unchanged", 3);
        bool preserve = false;
        for (const auto& id : TimelineEdit::expandLinked(tracks, videoIds)) {
            if (const ProjectClip* c = TimelineEdit::clipById(tracks, id); c && audioIds.count(id) + partnerAudio.count(id)) preserve = preserve || c->preservePitch;
        }
        audioMode->setCurrentIndex(preserve ? 1 : 0);
        form->addRow("Linked audio:", audioMode);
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
    note->setStyleSheet("color: #918B92;");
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
        if (audioMode && !audioOnly && audioMode->currentData().toInt() == 2) {
            text += QString(" The linked audio keeps its length, so it ends %1 s %2 the video.")
                .arg(std::abs(primaryDuration - newDuration), 0, 'f', 2).arg(newDuration < primaryDuration ? "after" : "before");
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

    // Apply to a copy; the project changes only when the edit is valid.
    std::vector<TimelineTrack> edited = tracks;
    const int mode = audioMode ? audioMode->currentData().toInt() : 0;
    std::map<std::string, ClipSpeed> speeds;
    std::set<std::string> audioTargets;
    if (audioOnly || legacySound) {
        audioTargets = audioIds;
    } else if (mode == 0 || mode == 1) {
        audioTargets = audioIds;
        audioTargets.insert(partnerAudio.begin(), partnerAudio.end());
    } else if (mode == 3) {
        TimelineEdit::unlinkClips(edited, videoIds);
    }
    for (const auto& id : videoIds) {
        if (const ProjectClip* clip = TimelineEdit::clipById(edited, id)) speeds[id] = speedFor(*clip);
    }
    for (const auto& id : audioTargets) {
        const auto at = TimelineEdit::findClip(edited, id);
        if (!at) continue;
        ProjectClip& clip = edited[at.track].clips[at.clip];
        speeds[id] = speedFor(clip);
        clip.preservePitch = mode == 1;
    }
    if (legacySound) {
        // Projects without audio tracks: the video clips are what is heard.
        for (const auto& id : videoIds) {
            const auto at = TimelineEdit::findClip(edited, id);
            if (at) edited[at.track].clips[at.clip].preservePitch = mode == 1;
        }
    }
    const auto result = TimelineEdit::setClipSpeeds(edited, speeds, rippleCheck->isChecked());
    if (!result.ok) {
        QMessageBox::information(this, "Clip Speed", QString::fromStdString(result.error) +
            "\n\nTurn on Ripple to move the later clips, or make room after the clip.");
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
    AppState::instance().pushUndoState("Speed ramp");
    speedEditSnapshot = Project::instance().getTracks();
    speedEditActive = true;
}

void MainWindow::applySpeedEdit(const QString& clipId, const ClipSpeed& speed) {
    if (!speedEditActive) beginSpeedEdit(clipId);
    std::vector<TimelineTrack> edited = speedEditSnapshot;
    const std::string id = clipId.toStdString();
    if (TimelineEdit::anyOnLockedTrack(edited, TimelineEdit::expandLinked(edited, {id}))) return;
    // Linked partners follow: they play the same media, so the same speed
    // points (pinned to source time) keep them in sync.
    std::map<std::string, ClipSpeed> speeds;
    for (const auto& member : TimelineEdit::expandLinked(edited, {id})) speeds[member] = speed;
    const auto result = TimelineEdit::setClipSpeeds(edited, speeds, true);
    if (!result.ok) {
        statusBar()->showMessage(QString::fromStdString(result.error), 2500);
        return;
    }
    Project::instance().getTracks() = std::move(edited);
    for (auto& track : Project::instance().getTracks()) sortTrackClips(track);
    if (timelinePanel) {
        timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
        timelinePanel->update();
    }
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::finishSpeedEdit() {
    speedEditSnapshot.clear();
    speedEditActive = false;
    afterTimelineEdit();
}

void MainWindow::setSelectedTrackVolume() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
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

void MainWindow::deleteSelectedClip() {
    if (timelinePanel) {
        int tTrack = timelinePanel->getSelectedTransTrackIndex();
        int tIdx = timelinePanel->getSelectedTransIndex();
        if (tTrack >= 0 && tIdx >= 0) {
            auto& tracks = Project::instance().getTracks();
            if (tTrack < static_cast<int>(tracks.size())) {
                auto& transitions = tracks[tTrack].transitions;
                if (tIdx < static_cast<int>(transitions.size())) {
                    if (rejectIfTrackLocked(tTrack)) return;
                    AppState::instance().pushUndoState();
                    transitions.erase(transitions.begin() + tIdx);
                    timelinePanel->clearSelection();
                    timelinePanel->update();
                    onTimelineScrubbed(currentPlayhead);
                    return;
                }
            }
        }
    }
    runEditCommand("delete");
}

void MainWindow::cutClipAtPlayhead() {
    const bool wasPlaying = isPlaying;
    if (wasPlaying) {
        togglePlayback();
    }

    auto& tracks = Project::instance().getTracks();
    if (tracks.empty()) {
        if (wasPlaying) togglePlayback();
        return;
    }

    // Selected clips under the playhead are cut (with their linked
    // partners); without a selection, the clip on the current track.
    ProjectClip* clip = nullptr;
    const std::set<std::string> selection = currentSelection();
    std::vector<std::string> selectedUnderPlayhead;
    for (auto& track : tracks) {
        for (auto& c : track.clips) {
            if (selection.count(c.id) && currentPlayhead > c.timelineStart && currentPlayhead < c.timelineStart + c.sourceDuration) {
                selectedUnderPlayhead.push_back(c.id);
            }
        }
    }
    if (!selectedUnderPlayhead.empty()) {
        if (TimelineEdit::anyOnLockedTrack(tracks, {selectedUnderPlayhead.begin(), selectedUnderPlayhead.end()})) {
            statusBar()->showMessage("A selected clip is on a locked track.", 2500);
            if (wasPlaying) togglePlayback();
            return;
        }
        clip = const_cast<ProjectClip*>(TimelineEdit::clipById(tracks, selectedUnderPlayhead.front()));
    } else {
        int index = trackControl ? trackControl->getSelectedTrack() : 0;
        if (index < 0 || index >= static_cast<int>(tracks.size())) index = 0;
        if (rejectIfTrackLocked(index)) {
            if (wasPlaying) togglePlayback();
            return;
        }
        clip = clipAtTime(tracks[index], currentPlayhead);
    }
    if (!clip) {
        if (wasPlaying) togglePlayback();
        return;
    }
    AppState::instance().pushUndoState();

    const std::string mediaId = clip->mediaId.empty() ? clip->id : clip->mediaId;
    const double fps = std::max(1.0, VideoEngine::instance().getFps(mediaId));
    const double relTime = std::max(0.0, currentPlayhead - clip->timelineStart);
    const int totalFrames = std::max(2, static_cast<int>(std::round(clip->sourceDuration * fps)));
    // Snap to the frame boundary currently on screen; that frame becomes the start of the right clip.
    int cutFrame = static_cast<int>(std::floor((relTime + 1e-5) * fps));
    cutFrame = std::clamp(cutFrame, 1, totalFrames - 1);
    const double leftDuration = static_cast<double>(cutFrame) / fps;
    const double cutTime = clip->timelineStart + leftDuration;
    const double rightDuration = clip->sourceDuration - leftDuration;
    if (leftDuration <= 0.001 || rightDuration <= 0.001) {
        if (wasPlaying) togglePlayback();
        return;
    }

    // Splits the clip and any linked audio/video partner at the same timeline
    // position, then every other selected clip under the playhead.
    const std::string primaryCutId = clip->id;
    if (!splitLinkedClips(tracks, primaryCutId, cutTime)) {
        if (wasPlaying) togglePlayback();
        return;
    }
    for (const std::string& id : selectedUnderPlayhead) {
        if (id == primaryCutId) continue;
        const ProjectClip* other = TimelineEdit::clipById(tracks, id);
        if (other && cutTime > other->timelineStart + 0.001 && cutTime < other->timelineStart + other->sourceDuration - 0.001) {
            splitLinkedClips(tracks, id, cutTime);
        }
    }

    currentPlayhead = cutTime;

    for (auto& t : tracks) sortTrackClips(t);
    refreshTrackList();
    refreshActiveEffectsList();
    timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);

    if (wasPlaying) {
        togglePlayback();
    }
}

void MainWindow::updateEffectsState() {
    if (effectsBrowser) {
        effectsBrowser->populateEffects();
    }
    refreshActiveEffectsList();
}

void MainWindow::importVideo() {
    QString filePath = QFileDialog::getOpenFileName(
        this,
        "Import Video Clip",
        activeFilePath.isEmpty() ? QDir::homePath() : QFileInfo(activeFilePath).absolutePath(),
        "Video Files (*.mp4 *.mov *.mkv *.avi *.webm *.flv *.ts);;All Files (*)"
    );
    if (filePath.isEmpty()) return;
    importMediaFile(filePath);
}

void MainWindow::importMediaFile(const QString& filePath, int targetTrack, double targetTime) {
    if (filePath.isEmpty() || !QFile::exists(filePath) || importInProgress) return;

    const bool wasPlaying = isPlaying;
    if (wasPlaying) {
        togglePlayback();
    }
    importInProgress = true;

    auto* loaderDialog = new QProgressDialog("Preparing media for editing...", QString(), 0, 0, this);
    loaderDialog->setWindowTitle("Importing Media");
    loaderDialog->setWindowModality(Qt::WindowModal);
    loaderDialog->setCancelButton(nullptr);
    loaderDialog->setMinimumDuration(0);
    loaderDialog->setAutoClose(false);
    loaderDialog->setAutoReset(false);
    loaderDialog->show();

    // Media id: the file's base name, made unique when a different file with
    // the same name is already in the project (both share one decoder key otherwise).
    QString uniqueMediaId = QFileInfo(filePath).baseName();
    {
        const QString absolute = QFileInfo(filePath).absoluteFilePath();
        const auto usedBy = [&](const QString& id) -> QString {
            for (const auto& track : Project::instance().getTracks()) {
                for (const auto& clip : track.clips) {
                    const std::string media = clip.mediaId.empty() ? clip.id : clip.mediaId;
                    if (QString::fromStdString(media) == id) return QFileInfo(QString::fromStdString(clip.filePath)).absoluteFilePath();
                }
            }
            return QString();
        };
        const QString base = uniqueMediaId;
        for (int n = 2; !usedBy(uniqueMediaId).isEmpty() && usedBy(uniqueMediaId).compare(absolute, Qt::CaseInsensitive) != 0; ++n) {
            uniqueMediaId = QString("%1_%2").arg(base).arg(n);
        }
    }

    const QPointer<MainWindow> window(this);
    const QPointer<QProgressDialog> loader(loaderDialog);
    if (importThread.joinable()) importThread.join();
    importThread = std::thread([window, loader, filePath, targetTrack, targetTime, wasPlaying, uniqueMediaId]() {
        auto updateLoader = [window, loader](const QString& text, int percent = -1) {
            if (!window) return;
            QMetaObject::invokeMethod(window.data(), [window, loader, text, percent] {
                if (!window || !loader) return;
                loader->setLabelText(text);
                if (percent < 0) {
                    loader->setRange(0, 0);
                } else {
                    loader->setRange(0, 100);
                    loader->setValue(percent);
                }
            }, Qt::QueuedConnection);
        };

        auto makeProgressReporter = [updateLoader](const QString& stage) {
            const qint64 startedAt = QDateTime::currentMSecsSinceEpoch();
            return [updateLoader, stage, startedAt](double progress) {
                const int percent = std::clamp(static_cast<int>(std::round(progress * 100.0)), 0, 100);
                QString label = QString("%1 %2%").arg(stage).arg(percent);
                const qint64 elapsedSeconds = (QDateTime::currentMSecsSinceEpoch() - startedAt) / 1000;
                if (progress >= 0.01 && elapsedSeconds > 0) {
                    const qint64 remainingSeconds = static_cast<qint64>(
                        (static_cast<double>(elapsedSeconds) * (1.0 - progress)) / progress);
                    label += QString(" — about %1:%2 remaining")
                        .arg(remainingSeconds / 60)
                        .arg(remainingSeconds % 60, 2, 10, QChar('0'));
                }
                updateLoader(label, percent);
            };
        };

        auto failImport = [window, loader, wasPlaying](const QString& message) {
            if (!window) return;
            QMetaObject::invokeMethod(window.data(), [window, loader, wasPlaying, message] {
                if (!window) return;
                window->importInProgress = false;
                // A deferred delete alone leaves this modal dialog visible
                // while QMessageBox starts its own nested event loop.
                if (loader) {
                    loader->hide();
                    loader->close();
                    loader->deleteLater();
                }
                QMessageBox::warning(window, "Import Failed", message);
                if (wasPlaying) window->togglePlayback();
            }, Qt::QueuedConnection);
        };

        updateLoader("Checking media file...");
        if (!MediaImporter::isUsableVideoFile(filePath)) {
            failImport(
                QString("'%1' is incomplete or unreadable. If this is a previous Z cache file, re-import the original source media instead.")
                    .arg(QFileInfo(filePath).fileName()));
            return;
        }

        updateLoader("Opening source media...");
        QString standardizedPath = MediaImporter::transcodeToStandardMov(
            filePath);
        if (standardizedPath.isEmpty()) {
            // The source has already passed validation. Preserve direct
            // decoding as a fallback if optional proxy conversion fails.
            standardizedPath = filePath;
        }

        const QString clipId = uniqueMediaId;
        updateLoader("Loading video and audio streams...");
        const bool loaded = VideoEngine::instance().loadVideo(
            clipId.toStdString(), standardizedPath.toStdString());

        if (!window) return;
        QMetaObject::invokeMethod(window.data(), [window, loader, filePath, targetTrack, targetTime, wasPlaying, standardizedPath, clipId, loaded] {
            if (!window) return;
            window->importInProgress = false;
            if (loader) {
                loader->hide();
                loader->close();
                loader->deleteLater();
            }

            if (!loaded) {
                QMessageBox::warning(window, "Import Failed", QString("Could not decode '%1'. Unsupported codec or file error.").arg(QFileInfo(filePath).fileName()));
                if (wasPlaying) window->togglePlayback();
                return;
            }

            AppState::instance().pushUndoState();
            window->registerImportedMedia(clipId.toStdString(), filePath, standardizedPath);

            ProjectClip videoClip;
            videoClip.id = clipId.toStdString();
            videoClip.mediaId = videoClip.id;
            videoClip.name = videoClip.id;
            videoClip.filePath = standardizedPath.toStdString();
            videoClip.sourceStart = 0.0;
            videoClip.sourceDuration = VideoEngine::instance().getDuration(videoClip.mediaId);
            if (videoClip.sourceDuration <= 0.0) videoClip.sourceDuration = 30.0;

            auto& tracks = Project::instance().getTracks();
            int trackIdx = targetTrack;
            const bool droppingOnExistingTrack = trackIdx >= 0 && trackIdx < static_cast<int>(tracks.size());
            const bool droppedOnAudioTrack = droppingOnExistingTrack && tracks[trackIdx].type == TimelineTrackType::Audio;
            const bool hasAudio = VideoEngine::instance().hasAudioStream(videoClip.mediaId);
            videoClip.timelineStart = targetTime >= 0.0 ? targetTime : Project::instance().getDuration();
            videoClip.id = TimelineEdit::uniqueClipId(tracks, videoClip.id);

            // Video component: on the target video track, or a new one.
            bool placedVideo = false;
            if (!droppedOnAudioTrack) {
                if (!droppingOnExistingTrack) {
                    TimelineTrack videoTrack;
                    videoTrack.id = static_cast<int>(tracks.size()) + 1;
                    videoTrack.name = "Video " + std::to_string(videoTrack.id);
                    videoTrack.type = TimelineTrackType::Video;
                    tracks.push_back(videoTrack);
                    trackIdx = static_cast<int>(tracks.size()) - 1;
                }
                placedVideo = true;
            }

            // Audio component (only when the file really has an audio stream):
            // on the dropped-on audio track, else the first unlocked audio
            // track with room at that time, else a new audio track.
            int audioTrackIndex = -1;
            if (hasAudio) {
                if (droppedOnAudioTrack) {
                    audioTrackIndex = trackIdx;
                } else if (droppingOnExistingTrack) {
                    const double start = videoClip.timelineStart;
                    const double end = start + videoClip.sourceDuration;
                    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
                        if (tracks[t].type != TimelineTrackType::Audio || tracks[t].locked) continue;
                        const bool free = std::none_of(tracks[t].clips.begin(), tracks[t].clips.end(), [&](const ProjectClip& c) {
                            return c.timelineStart < end - 1e-6 && c.timelineStart + c.sourceDuration > start + 1e-6;
                        });
                        if (free) {
                            audioTrackIndex = t;
                            break;
                        }
                    }
                }
                if (audioTrackIndex < 0) {
                    TimelineTrack audioTrack;
                    int nextId = 1;
                    for (const auto& track : tracks) nextId = std::max(nextId, track.id + 1);
                    audioTrack.id = nextId;
                    audioTrack.name = "Audio " + std::to_string(audioTrack.id);
                    audioTrack.type = TimelineTrackType::Audio;
                    tracks.push_back(audioTrack);
                    audioTrackIndex = static_cast<int>(tracks.size()) - 1;
                }
            } else if (droppedOnAudioTrack) {
                QMessageBox::information(window, "No Audio", QString("'%1' has no audio stream to place on an audio track.").arg(QFileInfo(filePath).fileName()));
                return;
            }

            // A video+audio pair from one import is linked by default: a
            // fresh link group id, never derived from file names, so other
            // clips of the same media stay independent.
            const bool linkPair = placedVideo && audioTrackIndex >= 0;
            if (linkPair) videoClip.linkId = "link_" + videoClip.id + "_" + QString::number(QDateTime::currentMSecsSinceEpoch(), 36).toStdString();
            if (placedVideo) {
                tracks[trackIdx].clips.push_back(videoClip);
                window->sortTrackClips(tracks[trackIdx]);
            }
            if (audioTrackIndex >= 0) {
                ProjectClip audioClip = videoClip;
                audioClip.id = TimelineEdit::uniqueClipId(tracks, videoClip.id + "_audio");
                audioClip.name += " (Audio)";
                audioClip.effects.clear();
                audioClip.masks.clear();
                tracks[audioTrackIndex].clips.push_back(audioClip);
                window->sortTrackClips(tracks[audioTrackIndex]);
            }
            if (!placedVideo) trackIdx = audioTrackIndex;

            window->refreshTrackList();
            window->selectTrackIndex(trackIdx);
            window->activeClipId = QString::fromStdString(videoClip.id);
            window->selectedClipId = QString::fromStdString(videoClip.id);
            if (window->timelinePanel) {
                window->timelinePanel->setSelection(TimelineEdit::expandLinked(tracks, {videoClip.id}), videoClip.id);
            }
            window->activeFilePath = standardizedPath;

            if (window->timelinePanel) {
                window->timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
                window->timelinePanel->update();
            }
            window->onTimelineScrubbed(videoClip.timelineStart);

            if (window->statusBar()) {
                QString message = QString("Imported: %1 (%2s)").arg(QFileInfo(filePath).fileName()).arg(videoClip.sourceDuration, 0, 'f', 1);
                window->statusBar()->showMessage(message, 7000);
            }
            window->updateStatusBar();
            window->refreshActiveEffectsList();
            window->syncEffectStackToRenderer();
            if (wasPlaying) window->togglePlayback();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::openProject() {
    if (importInProgress) {
        statusBar()->showMessage("Wait for the current media import to finish before opening a project.", 5000);
        return;
    }

    const QString startPath = currentProjectPath.isEmpty()
        ? QDir::homePath()
        : QFileInfo(currentProjectPath).absolutePath();
    QString path = QFileDialog::getOpenFileName(this, "Open Project", startPath, "Project Files (*.json)");
    if (path.isEmpty()) return;
    if (!maybeSaveProject()) return;
    openProjectFile(path);
}

bool MainWindow::openProjectFile(const QString& path) {
    bool opened = false;
    {
        const bool wasPlaying = isPlaying;
        if (wasPlaying) {
            togglePlayback();
        }

        if (Project::instance().load(path.toStdString())) {
            clearDetections();
            if (scanStatus) scanStatus->setText("Saved scans load with their clips.");
            if (mediaPool) mediaPool->clearMedia();
            std::set<std::string> mediaIds;
            std::vector<std::pair<std::string, ProjectClip>> mediaToLoad;
            for (const auto& track : Project::instance().getTracks()) {
                for (const auto& clip : track.clips) {
                    if (!clip.generator.empty()) continue; // drawn, not loaded
                    const std::string mediaId = clip.mediaId.empty() ? clip.id : clip.mediaId;
                    if (mediaIds.insert(mediaId).second) {
                        mediaToLoad.emplace_back(mediaId, clip);
                    }
                }
            }
            QStringList failedMedia;
            const int mediaCount = static_cast<int>(mediaToLoad.size());
            if (mediaCount > 0) {
                std::atomic<int> completedMedia{0};
                auto loadFuture = std::async(std::launch::async, [&mediaToLoad, &completedMedia] {
                    // Files are independent: load up to four at a time.
                    std::vector<char> loadedFlags(mediaToLoad.size(), 0);
                    std::atomic<size_t> nextIndex{0};
                    auto loadWorker = [&] {
                        for (size_t index = nextIndex++; index < mediaToLoad.size(); index = nextIndex++) {
                            const auto& [mediaId, clip] = mediaToLoad[index];
                            bool loaded = false;
                            try {
                                // loadVideo opens and validates the file itself
                                // (a separate probe opened every file once more).
                                int videoWidth = 0;
                                int videoHeight = 0;
                                loaded = QFileInfo::exists(QString::fromStdString(clip.filePath)) &&
                                    VideoEngine::instance().loadVideo(mediaId, clip.filePath, clip.datamoshProxyPath) &&
                                    VideoEngine::instance().getVideoSize(mediaId, videoWidth, videoHeight);
                            } catch (const std::exception& error) {
                                qWarning() << "Could not load project media" << QString::fromStdString(clip.filePath) << error.what();
                            }
                            loadedFlags[index] = loaded ? 1 : 0;
                            ++completedMedia;
                        }
                    };
                    std::vector<std::future<void>> workers;
                    const size_t workerCount = std::min<size_t>(4, mediaToLoad.size());
                    for (size_t w = 1; w < workerCount; ++w) workers.push_back(std::async(std::launch::async, loadWorker));
                    loadWorker();
                    for (auto& worker : workers) worker.get();
                    QStringList failures;
                    for (size_t index = 0; index < mediaToLoad.size(); ++index) {
                        if (!loadedFlags[index]) failures.append(QString::fromStdString(mediaToLoad[index].second.filePath));
                    }
                    return failures;
                });

                QProgressDialog progress("Loading project media...", QString(), 0, mediaCount, this);
                progress.setWindowTitle("Opening Project");
                progress.setWindowModality(Qt::WindowModal);
                progress.setCancelButton(nullptr);
                progress.setMinimumDuration(0);
                progress.setAutoClose(false);
                progress.setAutoReset(false);

                QEventLoop loadingLoop;
                QTimer progressTimer;
                connect(&progressTimer, &QTimer::timeout, &loadingLoop, [&] {
                    const int completed = completedMedia.load();
                    progress.setValue(completed);
                    if (completed < mediaCount) {
                        const QString fileName = QFileInfo(QString::fromStdString(mediaToLoad[completed].second.filePath)).fileName();
                        progress.setLabelText(QString("Loading project media (%1/%2): %3")
                            .arg(completed + 1).arg(mediaCount).arg(fileName));
                    }
                    if (loadFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                        loadingLoop.quit();
                    }
                });
                progress.show();
                progressTimer.start(100);
                loadingLoop.exec();
                progressTimer.stop();
                progress.setValue(mediaCount);
                failedMedia = loadFuture.get();
            }
            if (!failedMedia.isEmpty()) {
                QStringList missing;
                QStringList unreadable;
                for (const QString& file : failedMedia) {
                    (QFileInfo::exists(file) ? unreadable : missing) << QDir::toNativeSeparators(file);
                }
                QString message = QStringLiteral("The project opened, but some media could not be loaded. "
                    "Clips that use it show no picture until the file is available again; the project file itself is unchanged.");
                if (!missing.isEmpty()) {
                    message += QStringLiteral("\n\nMissing (moved, renamed or on a disconnected drive):\n") + missing.join("\n") +
                        QStringLiteral("\n\nPut the file back at that location and reopen the project.");
                }
                if (!unreadable.isEmpty()) {
                    message += QStringLiteral("\n\nPresent but unreadable (damaged, incomplete or unsupported):\n") + unreadable.join("\n") +
                        QStringLiteral("\n\nRe-import the original source file and replace the affected clips.");
                }
                qWarning() << "[Open] Media not loaded:" << failedMedia;
                QMessageBox::warning(this, "Some Media Is Unavailable", message);
            }
            AppState::instance().clear();
            // The previous project's unsaved changes were saved or discarded
            // before getting here; its recovery snapshot is no longer wanted.
            if (recovery && backgroundIo) {
                RecoveryManager* manager = recovery.get();
                const QString previousPath = currentProjectPath;
                backgroundIo->start([manager, previousPath] { manager->removeSnapshot(previousPath); });
            }
            recoveredSuggestedPath.clear();
            currentProjectPath = QFileInfo(path).absoluteFilePath();
            // What the decoders know about the media, before the saved state
            // is taken (filling it in is not an edit).
            refreshMediaMetadata();
            refreshProjectPanel();
            if (sourceMonitor) sourceMonitor->setMedia(std::string(), QString(), 0.0, 30.0, -1.0, -1.0, false);
            savedProjectSnapshot = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
            projectModified = false;
            activeClipId.clear();
            selectedClipId.clear();
            activeFilePath.clear();
            refreshTrackList();
            const auto& tracks = Project::instance().getTracks();
            timelinePanel->clearSelection();
            updateTransitionStatusLabels(); // starts datamosh renders in the background
            timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
            int initialTrackIndex = -1;
            for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
                if (tracks[i].type == TimelineTrackType::Video && !tracks[i].clips.empty()) {
                    initialTrackIndex = i;
                    break;
                }
            }
            if (initialTrackIndex >= 0) {
                const auto& clip = tracks[initialTrackIndex].clips.front();
                activeClipId = QString::fromStdString(clip.id);
                selectedClipId = activeClipId;
                activeFilePath = QString::fromStdString(clip.filePath);
                selectTrackIndex(initialTrackIndex);
            } else if (inspectorPanel) {
                inspectorPanel->clearInspector();
            }
            refreshActiveEffectsList();
            syncEffectStackToRenderer();
            onTimelineScrubbed(0.0);
            updateWindowTitle();
            statusBar()->showMessage(QString("Project '%1' opened.").arg(QFileInfo(path).fileName()), 3000);
            updateStatusBar();
            opened = true;
        } else {
            const QString backupPath = QFileInfo(path).absoluteFilePath() + QStringLiteral(".bak");
            const bool hasBackup = QFileInfo::exists(backupPath) &&
                QFileInfo(backupPath).absoluteFilePath() != QFileInfo(path).absoluteFilePath();
            QString message = QString("Z could not read the project file:\n%1\n\n"
                "It is missing, unreadable, or not a Z project (the file may be damaged). "
                "Nothing was changed: the project that was open before is still open.")
                .arg(QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()));
            if (hasBackup) {
                message += QString("\n\nA backup of the previously saved version exists (%1, saved %2). Open the backup instead?")
                    .arg(QFileInfo(backupPath).fileName(), QFileInfo(backupPath).lastModified().toString("yyyy-MM-dd HH:mm"));
                const auto choice = QMessageBox::warning(this, "Open Failed", message, QMessageBox::Open | QMessageBox::Cancel, QMessageBox::Open);
                if (choice == QMessageBox::Open) {
                    if (wasPlaying) togglePlayback();
                    if (openProjectFile(backupPath)) {
                        // Save writes a normal project file, not over the backup.
                        currentProjectPath.clear();
                        recoveredSuggestedPath = QFileInfo(path).absolutePath() + "/" + QFileInfo(path).completeBaseName() + " (from backup).json";
                        savedProjectSnapshot.clear();
                        projectModified = true;
                        updateWindowTitle();
                        updateSaveStatusLabel();
                        return true;
                    }
                    return false;
                }
            } else {
                QMessageBox::warning(this, "Open Failed", message);
            }
            qWarning() << "[Open] Could not read project" << path;
        }

        if (wasPlaying) {
            togglePlayback();
        }
    }
    return opened;
}

void MainWindow::saveProject() {
    if (currentProjectPath.isEmpty()) {
        saveProjectAs();
        return;
    }
    writeProject(currentProjectPath);
}

void MainWindow::saveProjectAs() {
    const QString startPath = !currentProjectPath.isEmpty() ? currentProjectPath
        : (!recoveredSuggestedPath.isEmpty() ? recoveredSuggestedPath : QDir::homePath());
    QString path = QFileDialog::getSaveFileName(this, "Save Project As", startPath, "Project Files (*.json)");
    if (path.isEmpty()) return;
    if (!path.endsWith(".json", Qt::CaseInsensitive)) path += ".json";
    writeProject(path);
}

bool MainWindow::writeProject(const QString& path) {
    const QString absolutePath = QFileInfo(path).absoluteFilePath();
    // Keep the last saved version as <name>.bak (the "last known good" copy).
    // The new file itself is written atomically (temporary file + rename), so
    // an interrupted save leaves the previous version intact either way.
    const QString backupPath = absolutePath + QStringLiteral(".bak");
    if (QFileInfo::exists(absolutePath)) {
        QFile::remove(backupPath);
        if (!QFile::copy(absolutePath, backupPath)) {
            qWarning() << "[Save] Could not refresh backup" << backupPath;
        }
    }
    QString error;
    if (!Project::instance().save(absolutePath.toStdString(), &error)) {
        qWarning() << "[Save] Failed to save" << absolutePath << ":" << error;
        QMessageBox::warning(this, "Save Failed",
            QString("Z could not save the project to:\n%1\n\nReason: %2\n\n"
                    "Your project is still open and unchanged in Z, and any previous version of the file "
                    "was left as it was. Try Save As to a different folder.")
                .arg(QDir::toNativeSeparators(absolutePath), error.isEmpty() ? QStringLiteral("unknown error") : error));
        return false;
    }
    const QString previousPath = currentProjectPath;
    currentProjectPath = absolutePath;
    recoveredSuggestedPath.clear();
    savedProjectSnapshot = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
    projectModified = false;
    lastSavedAt = QDateTime::currentDateTime();
    autosavedEditCounter = editCounter;
    // The saved file now holds these changes: drop the autosave snapshots
    // (queued behind any autosave write still in flight).
    if (recovery && backgroundIo) {
        RecoveryManager* manager = recovery.get();
        backgroundIo->start([manager, previousPath, absolutePath] {
            manager->removeSnapshot(previousPath);
            manager->removeSnapshot(absolutePath);
        });
    }
    updateWindowTitle();
    statusBar()->showMessage("Project saved.", 3000);
    updateStatusBar();
    updateSaveStatusLabel();
    return true;
}

int MainWindow::autosaveIntervalMs() const {
    const int overrideMs = qEnvironmentVariableIntValue("Z_AUTOSAVE_INTERVAL_MS");
    if (overrideMs > 0) return overrideMs;
    return PreferencesDialog::getAutosaveMinutes() * 60 * 1000;
}

void MainWindow::runAutosave(const QString& reason) {
    if (!recoveryAvailable || !recovery || !backgroundIo) return;
    const bool scheduled = reason == QLatin1String("timer");
    const int interval = autosaveIntervalMs();
    if (scheduled && interval <= 0) return; // autosave turned off
    if (editCounter == autosavedEditCounter) return; // nothing new since the last snapshot
    if (scheduled && (isPlaying || importInProgress)) return; // never interrupt playback or import
    if (scheduled && lastAutosaveClock.elapsed() < interval) return;
    updateProjectModifiedState();
    if (!projectModified) {
        autosavedEditCounter = editCounter;
        return;
    }
    // Serialising reads the project, so it runs here on the UI thread; the
    // file write happens on the background I/O thread.
    QElapsedTimer serializeTimer;
    serializeTimer.start();
    const QByteArray json = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
    lastAutosaveSerializeMs = serializeTimer.nsecsElapsed() / 1.0e6;
    const quint64 counter = editCounter;
    const QString originalPath = currentProjectPath;
    RecoveryManager* manager = recovery.get();
    const QPointer<MainWindow> self(this);
    backgroundIo->start([manager, json, originalPath, counter, self] {
        QString error;
        QElapsedTimer writeTimer;
        writeTimer.start();
        const bool ok = manager->writeSnapshot(json, originalPath, &error);
        const double writeMs = writeTimer.nsecsElapsed() / 1.0e6;
        QMetaObject::invokeMethod(qApp, [self, ok, error, counter, writeMs] {
            if (self) self->onAutosaveFinished(ok, error, counter, writeMs);
        }, Qt::QueuedConnection);
    });
    lastAutosaveClock.restart();
}

void MainWindow::onAutosaveFinished(bool ok, const QString& error, quint64 counter, double writeMs) {
    lastAutosaveWriteMs = writeMs;
    if (ok) {
        autosavedEditCounter = std::max(autosavedEditCounter, counter);
        lastAutosavedAt = QDateTime::currentDateTime();
        lastAutosaveError.clear();
    } else {
        // Not modal: the project is still open; the user can save manually.
        if (lastAutosaveError.isEmpty()) {
            statusBar()->showMessage(QString("Autosave failed: %1. Your project is still open - save it with Ctrl+S.").arg(error), 10000);
        }
        lastAutosaveError = error.isEmpty() ? QStringLiteral("unknown error") : error;
        qWarning() << "[Autosave] Failed:" << lastAutosaveError;
    }
    updateSaveStatusLabel();
}

void MainWindow::updateSaveStatusLabel() {
    if (!statusBar()) return;
    if (!saveStatusLabel) {
        saveStatusLabel = new QLabel(this);
        saveStatusLabel->setObjectName("saveStatusLabel");
        saveStatusLabel->setStyleSheet("color: #888898; font-size: 10px; padding-right: 12px;");
        statusBar()->addPermanentWidget(saveStatusLabel);
    }
    QString text;
    if (!projectModified) {
        text = lastSavedAt.isValid() ? QString("Saved %1").arg(lastSavedAt.toString("HH:mm")) : QStringLiteral("No unsaved changes");
    } else {
        text = QStringLiteral("Unsaved changes");
        if (!lastAutosaveError.isEmpty()) {
            text += QStringLiteral(" - autosave failed");
        } else if (lastAutosavedAt.isValid() && autosavedEditCounter == editCounter) {
            text += QString(" - recoverable (autosaved %1)").arg(lastAutosavedAt.toString("HH:mm"));
        } else if (!recoveryAvailable || autosaveIntervalMs() <= 0) {
            text += QStringLiteral(" - autosave off");
        }
    }
    saveStatusLabel->setText(text);
    saveStatusLabel->setToolTip(recovery ? QString("Autosave snapshots: %1").arg(QDir::toNativeSeparators(recovery->directory())) : QString());
}

void MainWindow::checkForRecovery() {
    if (!recovery) return;
    const auto snapshots = recovery->orphanedSnapshots();
    for (const auto& snapshot : snapshots) {
        const QString name = snapshot.originalPath.isEmpty()
            ? QStringLiteral("an untitled project") : QFileInfo(snapshot.originalPath).fileName();
        QMessageBox box(QMessageBox::Warning, "Recover Unsaved Work",
            QString("Z did not close properly last time.\n\n"
                    "Unsaved changes to %1 from %2 can be recovered.\n\n"
                    "Recover opens them as a new, unsaved project. Your original project file is not changed.")
                .arg(name, snapshot.savedAt.toLocalTime().toString("yyyy-MM-dd HH:mm")),
            QMessageBox::NoButton, this);
        QAbstractButton* recoverButton = box.addButton("Recover", QMessageBox::AcceptRole);
        box.addButton("Not Now", QMessageBox::RejectRole);
        QAbstractButton* discardButton = box.addButton("Discard", QMessageBox::DestructiveRole);
        box.setDefaultButton(qobject_cast<QPushButton*>(recoverButton));
        box.exec();
        if (box.clickedButton() == recoverButton) {
            if (recoverSnapshot(snapshot)) {
                recovery->discard(snapshot);
                break; // one project at a time; others are offered next start
            }
        } else if (box.clickedButton() == discardButton) {
            recovery->discard(snapshot);
        }
    }
}

bool MainWindow::recoverSnapshot(const RecoveryManager::Snapshot& snapshot) {
    QJsonObject project;
    QString originalPath;
    QString error;
    if (!RecoveryManager::readSnapshot(snapshot.file, project, &originalPath, nullptr, &error)) {
        QMessageBox::warning(this, "Recovery Failed",
            QString("The recovery snapshot could not be read (%1). It has been kept in:\n%2")
                .arg(error, QDir::toNativeSeparators(snapshot.file)));
        return false;
    }
    // Open through the normal project path (media loading, validation).
    const QString temporary = recovery->directory() + QStringLiteral("/recovered-%1.json").arg(snapshot.sessionId);
    {
        QSaveFile file(temporary);
        if (!file.open(QIODevice::WriteOnly) ||
            file.write(QJsonDocument(project).toJson(QJsonDocument::Compact)) < 0 || !file.commit()) {
            QMessageBox::warning(this, "Recovery Failed", QString("Could not prepare the recovered project: %1").arg(file.errorString()));
            return false;
        }
    }
    const bool opened = openProjectFile(temporary);
    QFile::remove(temporary);
    if (!opened) return false;
    // A recovered project is new and unsaved; Save asks where to put it.
    currentProjectPath.clear();
    recoveredSuggestedPath = originalPath.isEmpty() ? QString()
        : QFileInfo(originalPath).absolutePath() + "/" + QFileInfo(originalPath).completeBaseName() + " (Recovered).json";
    savedProjectSnapshot.clear();
    projectModified = true;
    ++editCounter;
    updateWindowTitle();
    updateSaveStatusLabel();
    statusBar()->showMessage(QString("Recovered unsaved changes from %1. Save the project to keep them.")
        .arg(snapshot.savedAt.toLocalTime().toString("HH:mm")), 10000);
    runAutosave(QStringLiteral("recovered"));
    return true;
}

void MainWindow::endRecoverySession() {
    if (backgroundIo) backgroundIo->waitForDone();
    if (recovery) recovery->endSession();
}

bool MainWindow::maybeSaveProject() {
    updateProjectModifiedState();
    if (!projectModified) return true;

    QMessageBox dialog(QMessageBox::Warning, "Unsaved Changes",
        "This project has unsaved changes. Save them before continuing?",
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
    dialog.setDefaultButton(QMessageBox::Save);
    const QMessageBox::StandardButton choice = static_cast<QMessageBox::StandardButton>(dialog.exec());
    if (choice == QMessageBox::Save) {
        saveProject();
        updateProjectModifiedState();
        return !projectModified;
    }
    return choice == QMessageBox::Discard;
}

void MainWindow::togglePlayback() {
    // One monitor plays at a time: the sequence stops the Source Monitor.
    if (!isPlaying && sourceMonitor && sourceMonitor->isPlaying()) sourceMonitor->togglePlayback();
    isPlaying = !isPlaying;
    if (playPauseBtn) {
        playPauseBtn->setIcon(VectorIcon::create(isPlaying ? VectorIcon::Type::Pause : VectorIcon::Type::Play, QColor(245, 158, 248), QSize(18, 18)));
    }
    if (isPlaying) {
        playbackTimer->start(16);
        syncAudioTimeline();
        AudioEngine::instance().setPlayheadTime(currentPlayhead);
        // Shuttle rates (J/L) other than normal forward play run on the wall
        // clock without sound.
        const bool normalRate = std::abs(shuttleRate - 1.0) < 1e-9;
        const bool audioOk = normalRate && AudioEngine::instance().start();
        playbackWallClock.restart();
        playbackStartPlayhead = currentPlayhead;
        lastAudioPlayhead = currentPlayhead;
        lastAudioAdvanceMs = 0;
        playbackUsesWallClock = !audioOk;
        if (!audioOk && normalRate) {
            const auto audioStatus = AudioEngine::instance().status();
            const QString reason = audioStatus.error.empty() ? QStringLiteral("no audio output device")
                                                             : QString::fromStdString(audioStatus.error);
            statusBar()->showMessage("Playing without sound: " + reason, 8000);
        }
        qDebug() << "[Playback] START at" << currentPlayhead << "s. Audio output active:" << audioOk;
    } else {
        playbackTimer->stop();
        AudioEngine::instance().stop();
        AudioEngine::instance().setPlayheadTime(currentPlayhead);
        shuttleRate = 1.0;
        qDebug() << "[Playback] STOP at" << currentPlayhead << "s";
    }
}

void MainWindow::syncAudioTimeline() {
    // The master gain is applied in the device callback: cheap, immediate.
    AudioEngine::instance().setMasterGain(static_cast<float>(Project::instance().getMasterVolume()));
    // Track and master effect chains.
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
    // Audio is the master clock: the playhead follows the samples the device
    // is playing. Before the first buffer is audible (output latency) the
    // clock holds at the start position. If the audio clock stops advancing
    // for longer than any device latency (no device, device lost) playback
    // continues on the wall clock from the last audio position instead.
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

    double maxDuration = std::max(10.0, Project::instance().getDuration());
    double loopStart = (markIn >= 0.0 && markOut > markIn) ? markIn : 0.0;
    double loopEnd = (markIn >= 0.0 && markOut > markIn) ? markOut : maxDuration;

    if (shuttleRate < 0.0 && currentPlayhead <= loopStart) {
        // Playing backward (J) reached the start (or the In point).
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

    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::onTimelineScrubbed(double time) {
    if (isPlaying && std::abs(time - currentPlayhead) > 1e-6) {
        // A seek while playing (timeline click, jump, frame step): restart
        // the audio there and re-anchor both clocks.
        AudioEngine::instance().setPlayheadTime(time);
        playbackWallClock.restart();
        playbackStartPlayhead = time;
        lastAudioPlayhead = time;
        lastAudioAdvanceMs = 0;
    }
    currentPlayhead = time;
    updateTimecodeDisplay(time);
    timelinePanel->setPlayhead(time);
    inspectorPanel->setCurrentTime(time);
    glWidget->setPlaybackTime(time);

    // Preview audio: every audible clip is mixed by the audio engine (see
    // AudioTimeline::build). Rebuilt here because every edit ends with a
    // refresh through this function; the engine is only updated on change.
    syncAudioTimeline();
    if (!isPlaying) {
        AudioEngine::instance().setPlayheadTime(time);
    }

    const ProjectClip* topClip = nullptr;
    const TimelineTrack* topTrack = nullptr;
    const ProjectTransition* activeTrans = nullptr;
    const ProjectClip* transLeftClip = nullptr;
    const ProjectClip* transRightClip = nullptr;
    const auto& tracks = Project::instance().getTracks();
    // Stacking: the last video track in the list is in front. The front-most
    // visible clip at the playhead is shown; hidden tracks never contribute.
    for (auto it = tracks.rbegin(); it != tracks.rend(); ++it) {
        if (it->type == TimelineTrackType::Audio || it->hidden) continue;
            for (const auto& trans : it->transitions) {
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

            // A transition into or out of a disabled clip is not shown.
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
            // Adjustment layers have no picture: they apply to what is below.
            if (c.enabled && c.generator != Generators::kAdjustment &&
                time >= c.timelineStart && time < c.timelineStart + c.sourceDuration) {
                topClip = &c;
                topTrack = &(*it);
                break;
            }
        }
        if (topClip) break;
    }

    if (activeTrans) {
        double cutPoint = activeTrans->cutTime;
        double transStart = cutPoint - activeTrans->duration / 2.0;
        double progress = (time - transStart) / activeTrans->duration;
        progress = std::clamp(progress, 0.0, 1.0);

        // Source times use the clips' handles: the media past the left
        // clip's out point and before the right clip's in point. Where the
        // media has no more frames the decoder holds its first/last frame.
        // The time map extrapolates past the clip edges at the edge speed.
        double localTime1 = std::max(0.0, transLeftClip->sourceAtTimeline(time));
        double localTime2 = std::max(0.0, transRightClip->sourceAtTimeline(time));

        DecodedVideoFrame frame1, frame2;
        const ProjectClip* effectClip = progress < 0.5 ? transLeftClip : transRightClip;
        applyEffectsToRenderer(time, topTrack, effectClip);
        const std::string mediaId1 = transLeftClip->mediaId.empty() ? transLeftClip->id : transLeftClip->mediaId;
        const std::string mediaId2 = transRightClip->mediaId.empty() ? transRightClip->id : transRightClip->mediaId;
        updateMonitorSourceSize(progress < 0.5 ? mediaId1 : mediaId2);
        updateCompositeLayers(time, topTrack, effectClip, true);

        if (BuiltinTransitions::isCodecTransition(activeTrans->pluginId)) {
            // Genuine datamosh: frames come from the rendered cache clip, in
            // preview and export alike. Until it exists, a plain cut is shown
            // (never a shader imitation) and the status bar says why.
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
                glWidget->updateFrame(std::move(moshFrame));
            } else {
                const bool beforeCut = time < cutPoint;
                DecodedVideoFrame cutFrame;
                if (VideoEngine::instance().getFrame(beforeCut ? mediaId1 : mediaId2, beforeCut ? localTime1 : localTime2, cutFrame) &&
                    !cutFrame.rgbData.empty()) {
                    glWidget->updateFrame(std::move(cutFrame));
                }
                if (state && statusBar() && !isPlaying) {
                    statusBar()->showMessage(state->stage == CodecTransitionState::Stage::Failed
                        ? "Datamosh transition could not be rendered (" + state->error + "); showing a plain cut."
                        : QString("Rendering datamosh transition… %1% (showing a plain cut until it is ready)").arg(qRound(state->progress * 100)),
                        4000);
                }
            }
        } else {
            bool gotFrame1 = clipFrameAt(*transLeftClip, time, localTime1, frame1);
            bool gotFrame2 = clipFrameAt(*transRightClip, time, localTime2, frame2);

            if (gotFrame1 && gotFrame2 && !frame1.rgbData.empty() && !frame2.rgbData.empty()) {
                glWidget->updateTransitionFrames(frame1, frame2, progress, activeTrans->pluginId, transitionUniformValues(*activeTrans));
            } else if (gotFrame1 && !frame1.rgbData.empty()) {
                glWidget->updateFrame(frame1);
            } else if (gotFrame2 && !frame2.rgbData.empty()) {
                glWidget->updateFrame(frame2);
            }
        }
    } else if (topClip && !topClip->generator.empty()) {
        // A generated picture (text, color matte, bars, counting leader):
        // drawn at the sequence frame size, never decoded.
        activeClipId = QString::fromStdString(topClip->id);
        activeFilePath.clear();
        applyEffectsToRenderer(time, topTrack, topClip);
        const std::string clipKey = topClip->mediaId.empty() ? topClip->id : topClip->mediaId;
        updateMonitorSourceSize(clipKey);
        updateCompositeLayers(time, topTrack, topClip, false);
        setPreviewPending(false);
        if (auto generated = layerFrame(*topClip, time)) {
            knownAlpha[clipKey] = generated->hasAlpha;
            latestDetectionFrame = generated;
            latestDetectionFrameClipId = activeClipId;
            latestDetectionFrameSourceTime = topClip->contentAtTimeline(time);
            glWidget->updateFrame(std::move(generated));
        }
    } else if (topClip) {
        activeClipId = QString::fromStdString(topClip->id);
        activeFilePath = QString::fromStdString(topClip->filePath);

        // Source frame from the clip's time map (speed, ramps, reverse). Slow
        // motion repeats source frames and fast motion skips them: frames are
        // never interpolated.
        double localTime = std::max(0.0, topClip->timeMap().sourceAt(
            std::clamp(time - topClip->timelineStart, 0.0, topClip->sourceDuration)));

        DecodedVideoFrame frame;
        applyEffectsToRenderer(time, topTrack, topClip);
        const std::string clipKey = topClip->mediaId.empty() ? topClip->id : topClip->mediaId;
        updateMonitorSourceSize(clipKey);
        updateCompositeLayers(time, topTrack, topClip, false);
        bool gotFrame = false;
        const bool asyncPlayback = isPlaying && VideoEngine::instance().isAsyncDecodeEnabled();
        // Export: the async worker decodes ahead; only exact frames are used.
        const bool exportPrefetch = !isPlaying && VideoEngine::instance().isExportPrefetchEnabled() &&
            VideoEngine::instance().isAsyncDecodeEnabled();
        const bool clipCacheable = VideoEngine::instance().isClipCacheable(clipKey);
        std::shared_ptr<const DecodedVideoFrame> cachedFrame;
        QElapsedTimer syncDecodeTimer;
        auto decodeSynchronously = [&] {
            syncDecodeTimer.start();
            gotFrame = VideoEngine::instance().getFrame(clipKey, localTime, frame);
            const double ms = syncDecodeTimer.nsecsElapsed() / 1.0e6;
            ++previewFrameStats.synchronous;
            previewFrameStats.synchronousMsTotal += ms;
            previewFrameStats.synchronousMsMax = std::max(previewFrameStats.synchronousMsMax, ms);
        };
        // Paused preview (not export): a seek that needs a keyframe search
        // goes to the async worker instead of freezing the UI thread.
        const bool pausedPreview = !isPlaying && !exportPrefetch && VideoEngine::instance().isAsyncDecodeEnabled();
        bool deferred = false;
        if (pausedPreview && clipCacheable) {
            cachedFrame = VideoEngine::instance().tryGetCachedFramePtr(clipKey, localTime);
            if (cachedFrame) {
                ++previewFrameStats.exact;
            } else if (VideoEngine::instance().canDecodeWithoutSeek(clipKey, localTime)) {
                decodeSynchronously();
            } else {
                setPreviewPending(true, clipKey, localTime);
                // The worker may have cached the frame between the miss above
                // and the pending flag; its notification would have been lost.
                cachedFrame = VideoEngine::instance().tryGetCachedFramePtr(clipKey, localTime);
                if (cachedFrame) {
                    ++previewFrameStats.exact;
                } else {
                    deferred = true;
                    ++previewFrameStats.deferred;
                }
            }
            if (deferred) {
                // Must be delivered: restart the worker at this frame.
                VideoEngine::instance().requestFrameDecode(clipKey, localTime);
            } else {
                // Primes decode-ahead for stepping or pressing play.
                VideoEngine::instance().requestFrameAsync(clipKey, localTime);
            }
        } else if ((asyncPlayback || exportPrefetch) && clipCacheable) {
            cachedFrame = VideoEngine::instance().tryGetCachedFramePtr(clipKey, localTime);
            if (cachedFrame) ++previewFrameStats.exact;
            if (!cachedFrame && asyncPlayback) {
                // The exact frame is still decoding. Hold the latest earlier
                // frame (up to ~3 frames old) rather than block the UI thread;
                // never show a frame before its time. Counted as a late frame.
                const double fps = std::max(1.0, VideoEngine::instance().getFps(clipKey));
                cachedFrame = VideoEngine::instance().tryGetCachedFrameAtOrBefore(clipKey, localTime, 3.0 / fps);
                if (cachedFrame) ++previewFrameStats.nearest;
            }
            if (!cachedFrame) decodeSynchronously();
            VideoEngine::instance().requestFrameAsync(clipKey, localTime);
        } else {
            decodeSynchronously();
        }
        if (!cachedFrame && !gotFrame && !deferred) ++previewFrameStats.missing;
        if (cachedFrame || gotFrame) setPreviewPending(false);

        std::shared_ptr<const DecodedVideoFrame> sharedFrame;
        if (cachedFrame) {
            sharedFrame = cachedFrame;
        } else if (gotFrame) {
            sharedFrame = std::make_shared<DecodedVideoFrame>(std::move(frame));
        }

        if (sharedFrame && sharedFrame->width > 0 && sharedFrame->height > 0 && !sharedFrame->rgbData.empty()) {
            knownAlpha[clipKey] = sharedFrame->hasAlpha;
            latestDetectionFrame = sharedFrame;
            latestDetectionFrameClipId = QString::fromStdString(topClip->id);
            latestDetectionFrameSourceTime = localTime;
            glWidget->updateFrame(std::move(sharedFrame));

            const bool usingPrecomputedDetections = applyPrecomputedDetectionsForClip(*topClip, localTime);
            const int detectionIntervalMs = liveDetectionIntervalSlider
                ? liveDetectionIntervalSlider->value() : 750;
            if (!usingPrecomputedDetections && liveDetectEnabled && liveDetectionTimer.elapsed() >= detectionIntervalMs) {
                liveDetectionTimer.restart();
                runDetectionOnCurrentFrame();
            }
        } else {
            // Keep the last valid frame while async decoding catches up.
        }
    } else {
        setPreviewPending(false);
        glWidget->clearFrame();
        activeClipId.clear();
        activeFilePath.clear();
        glWidget->setActiveEffects({});
        glWidget->setUnderlays({});
        glWidget->setOverlays({});
        glWidget->setTopComposite({});
    }
    refreshMotionPanel();
}

void MainWindow::setPreviewPending(bool pending, const std::string& clipKey, double sourceTime) {
    if (pending) {
        pendingPreviewClipKey = clipKey;
        pendingPreviewSourceTime = sourceTime;
        // Safety net: if the background decode has not delivered the frame
        // within 1.5 s (e.g. it was evicted or skipped), decode it here so the
        // preview never stays on a stale frame.
        if (!pendingPreviewWatchdog) {
            pendingPreviewWatchdog = new QTimer(this);
            pendingPreviewWatchdog->setSingleShot(true);
            pendingPreviewWatchdog->setInterval(1500);
            connect(pendingPreviewWatchdog, &QTimer::timeout, this, [this] {
                if (!previewPending.load(std::memory_order_acquire) || isPlaying) return;
                qWarning() << "[Preview] Background decode did not deliver the frame for"
                           << pendingPreviewSourceTime << "s; decoding it on the UI thread.";
                ++previewFrameStats.watchdogDecodes;
                DecodedVideoFrame frame;
                if (VideoEngine::instance().getFrame(pendingPreviewClipKey, pendingPreviewSourceTime, frame)) {
                    onTimelineScrubbed(currentPlayhead);
                }
            });
        }
        pendingPreviewWatchdog->start();
    } else if (pendingPreviewWatchdog) {
        pendingPreviewWatchdog->stop();
    }
    previewPending.store(pending, std::memory_order_release);
    if (glWidget) glWidget->setFrameLoading(pending);
}

void MainWindow::onPreviewFrameReady(const std::string& clipKey, double timestamp) {
    if (!previewPending.load(std::memory_order_acquire) || isPlaying) return;
    if (clipKey != pendingPreviewClipKey) return;
    const double fps = std::max(1.0, VideoEngine::instance().getFps(clipKey));
    const bool covers = pendingPreviewSourceTime >= timestamp - 0.0005 &&
        pendingPreviewSourceTime < timestamp + 1.0 / fps - 0.0005;
    // Any later frame also means the target has been handled (or skipped):
    // re-check the cache either way.
    if (!covers && timestamp < pendingPreviewSourceTime) return;
    if (!covers && !VideoEngine::instance().tryGetCachedFramePtr(clipKey, pendingPreviewSourceTime)) return;
    // The exact frame is cached now; re-render the current playhead.
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::onPlaybackQualityChanged(int index) {
    int scale = 1;
    if (index == 1) scale = 2; 
    else if (index == 2) scale = 4; 
    VideoEngine::instance().setPlaybackQuality(scale);
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::onToggleFpsOverlay(bool checked) {
    glWidget->setShowOverlay(checked);
}

void MainWindow::onDetectionSettingsChanged() {
    if (!detectSensitivitySlider || !detectMinAreaSlider) return;
    detectionWorkerSettings.sensitivity = detectSensitivitySlider->value() / 100.0f;
    detectionWorkerSettings.minArea = detectMinAreaSlider->value() / 1000.0f;
    scheduleDetectionSettingsRefresh();
}

DetectionWorkerSettings MainWindow::currentDetectionSettings() const {
    DetectionWorkerSettings settings = detectionWorkerSettings;
    // The GUI owns class filtering so existing manual and whole-clip results
    // can be toggled instantly without another heavyweight model pass.
    settings.classFilterEnabled = false;
    settings.allowedClasses.clear();
    return settings;
}

void MainWindow::scheduleDetectionSettingsRefresh() {
    if (!detectionSettingsTimer) return;
    detectionSettingsTimer->start();
}

void MainWindow::applyDetectionOverlayOptions() {
    if (!glWidget) return;

    DetectionOverlayOptions options;
    const int style = detectionOverlayStyleCombo ? detectionOverlayStyleCombo->currentData().toInt() : -1;
    const auto shape = detectionShapeCombo ? static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt())
                                          : DetectionShape::Segmentation;
    if (style >= 0) options.style = static_cast<DetectionOverlayStyle>(style);
    else if (shape == DetectionShape::Segmentation) options.style = DetectionOverlayStyle::Silhouette;
    else if (shape == DetectionShape::Ellipse) options.style = DetectionOverlayStyle::Ellipse;
    else options.style = DetectionOverlayStyle::Rectangle;
    // "Match mask" draws boxes where the padded effect mask is.
    if (style < 0 && maskPaddingSlider && currentDetectionFrameWidth > 0 && currentDetectionFrameHeight > 0) {
        const float padding = static_cast<float>(maskPaddingSlider->value()) * trackedMaskScale();
        options.padX = padding / static_cast<float>(currentDetectionFrameWidth);
        options.padY = padding / static_cast<float>(currentDetectionFrameHeight);
    }
    options.colorMode = detectionColorModeCombo
        ? static_cast<DetectionColorMode>(detectionColorModeCombo->currentData().toInt())
        : DetectionColorMode::ByTrack;
    options.showLabels = !showDetectionLabelsCheck || showDetectionLabelsCheck->isChecked();
    options.showConfidence = !showDetectionConfidenceCheck || showDetectionConfidenceCheck->isChecked();
    options.showTrackIds = showDetectionTrackIdsCheck && showDetectionTrackIdsCheck->isChecked();
    options.showTrails = !showDetectionTrailsCheck || showDetectionTrailsCheck->isChecked();
    options.showLinks = showDetectionLinksCheck && showDetectionLinksCheck->isChecked();
    options.showCenters = showDetectionCentersCheck && showDetectionCentersCheck->isChecked();
    options.showEspLines = showEspLinesCheck && showEspLinesCheck->isChecked();
    if (style < 0 && shape == DetectionShape::EspLine) options.showEspLines = true;
    options.lineWidth = detectionLineWidthSlider ? detectionLineWidthSlider->value() : 2;
    options.fillOpacity = detectionFillOpacitySlider ? detectionFillOpacitySlider->value() : 0;
    options.labelPointSize = detectionLabelSizeSlider ? detectionLabelSizeSlider->value() : 15;
    options.trailLength = detectionTrailLengthSlider ? detectionTrailLengthSlider->value() : 30;
    options.trailWidth = detectionTrailWidthSlider ? detectionTrailWidthSlider->value() : 2;
    options.trailOpacity = detectionTrailOpacitySlider ? detectionTrailOpacitySlider->value() : 180;
    options.linkDistance = detectionLinkDistanceSlider
        ? detectionLinkDistanceSlider->value() / 100.0f : 0.25f;

    glWidget->setDetectionOverlayOptions(options);
    glWidget->setShowDetections(!showBoxesCheck || showBoxesCheck->isChecked());
}

QJsonObject MainWindow::automaticMaskSettings() const {
    return {{"enabled", applyMaskCheck->isChecked()}, {"shape", detectionShapeCombo->currentData().toInt()},
            {"invert", invertMaskCheck->isChecked()}, {"feather", maskFeatherSlider->value()},
            {"padding", maskPaddingSlider->value()}, {"width", maskOutlineWidthSlider->value()}};
}

void MainWindow::saveAutomaticMask() {
    if (!displayingScan || !applyMaskCheck) return;
    auto* clip = detectionClip(detectionSourceClipId);
    if (!clip || clip->detectionScan.isEmpty()) return;
    const auto settings = automaticMaskSettings();
    if (settings == clip->detectionScan.value("effectMask").toObject()) return;
    AppState::instance().pushUndoState();
    clip->detectionScan["effectMask"] = settings;
}

void MainWindow::restoreAutomaticMask(const ProjectClip& clip) {
    if (!applyMaskCheck) return;
    const auto settings = clip.detectionScan.value("effectMask").toObject();
    const QSignalBlocker a(applyMaskCheck), b(detectionShapeCombo), c(invertMaskCheck),
        d(maskFeatherSlider), e(maskPaddingSlider), f(maskOutlineWidthSlider);
    applyMaskCheck->setChecked(settings.value("enabled").toBool(false));
    const int shape = settings.value("shape").toInt(int(DetectionShape::Segmentation));
    detectionShapeCombo->setCurrentIndex(std::max(0, detectionShapeCombo->findData(shape)));
    invertMaskCheck->setChecked(settings.value("invert").toBool());
    maskFeatherSlider->setValue(settings.value("feather").toInt(6));
    maskPaddingSlider->setValue(settings.value("padding").toInt());
    maskOutlineWidthSlider->setValue(settings.value("width").toInt(6));
    applyDetectionOverlayOptions();
}

void MainWindow::refreshDetectionMask() {
    if (!glWidget) return;

    updateTrackedMaskControls();
    const bool maskOn = applyMaskCheck && applyMaskCheck->isChecked();
    glWidget->setMaskEnabled(maskOn);
    glWidget->setMaskInverted(invertMaskCheck && invertMaskCheck->isChecked());
    ++maskGeneration;
    const uint64_t generation = maskGeneration;
    if (maskOn && displayingScan && currentDetections.empty()) {
        glWidget->setMaskData(1, 1, std::vector<uint8_t>{0});
        appliedMaskGeneration = generation;
        return;
    }
    if (!maskOn || currentDetections.empty() || currentDetectionFrameWidth <= 0 || currentDetectionFrameHeight <= 0) {
        glWidget->setMaskData(0, 0, {});
        appliedMaskGeneration = generation;
        return;
    }

    const DetectionShape shape = detectionShapeCombo
        ? static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt())
        : DetectionShape::Rectangle;
    const float scale = trackedMaskScale();
    const float feather = (maskFeatherSlider ? static_cast<float>(maskFeatherSlider->value()) : 6.0f) * scale;
    const float padding = (maskPaddingSlider ? static_cast<float>(maskPaddingSlider->value()) : 0.0f) * scale;
    const float outlineWidth = (maskOutlineWidthSlider ? static_cast<float>(maskOutlineWidthSlider->value()) : 6.0f) * scale;
    if (!detectionWorker) return;
    const QPointer<MainWindow> window(this);
    detectionWorker->requestMaskBuild(
        currentDetectionFrameWidth, currentDetectionFrameHeight, currentDetections,
        feather, shape, outlineWidth, padding, generation,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
}

void MainWindow::refreshDetectionMaskTargets() {
    // Which shader effects of the selected clip the tracked-subject mask
    // limits: the same references as their "applies to" in Active Effects.
    if (!detectionMaskEffectTargets || !detectionMaskAllEffectsCheck) return;
    syncingDetectionMaskTargets = true;
    const QSignalBlocker blocker(detectionMaskEffectTargets);
    const QSignalBlocker allEffectsBlocker(detectionMaskAllEffectsCheck);
    detectionMaskEffectTargets->clear();

    bool all = true;
    int count = 0;
    if (const ProjectClip* clip = currentClip()) {
        for (const auto& effect : clip->effects) {
            if (BuiltinEffects::isDecoderEffect(effect.pluginId) || !isListedEffect(effect)) continue;
            auto* item = new QListWidgetItem(effectLabel(effect), detectionMaskEffectTargets);
            item->setData(Qt::UserRole, QString::fromStdString(effect.instanceId));
            const bool tracked = EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) != nullptr;
            item->setSelected(tracked);
            all = all && tracked;
            ++count;
        }
    }
    detectionMaskAllEffectsCheck->setChecked(count == 0 || all);
    detectionMaskEffectTargets->setEnabled(count > 0 && !all);
    syncingDetectionMaskTargets = false;
}

void MainWindow::updateDetectionMaskTargets() {
    if (syncingDetectionMaskTargets || !detectionMaskEffectTargets || !detectionMaskAllEffectsCheck) return;
    ProjectClip* clip = currentClip();
    if (!clip) return;
    const bool all = detectionMaskAllEffectsCheck->isChecked();
    std::set<std::string> wanted;
    for (int row = 0; row < detectionMaskEffectTargets->count(); ++row) {
        const auto* item = detectionMaskEffectTargets->item(row);
        if (all || item->isSelected()) wanted.insert(item->data(Qt::UserRole).toString().toStdString());
    }
    bool changed = false;
    for (const auto& effect : clip->effects) {
        if (BuiltinEffects::isDecoderEffect(effect.pluginId) || !isListedEffect(effect)) continue;
        const bool tracked = EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) != nullptr;
        changed = changed || tracked != (wanted.count(effect.instanceId) > 0);
    }
    if (changed) {
        AppState::instance().pushUndoState();
        for (auto& effect : clip->effects) {
            if (BuiltinEffects::isDecoderEffect(effect.pluginId) || !isListedEffect(effect)) continue;
            const EffectMaskRef* ref = EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects);
            const bool outside = ref && ref->outside;
            EffectMasks::setRef(effect, EffectMasks::kTrackedSubjects, wanted.count(effect.instanceId) > 0, outside);
        }
    }
    {
        const QSignalBlocker blocker(detectionMaskEffectTargets);
        if (all) {
            for (int row = 0; row < detectionMaskEffectTargets->count(); ++row) {
                detectionMaskEffectTargets->item(row)->setSelected(true);
            }
        }
        detectionMaskEffectTargets->setEnabled(!all && detectionMaskEffectTargets->count() > 0);
    }
    if (changed) {
        updateEffectMaskBadges();
        onTimelineScrubbed(currentPlayhead);
    }
}

ProjectClip* MainWindow::detectionClip(const QString& id) {
    if (id.isEmpty()) return nullptr;
    const auto key = id.toStdString();
    for (auto& track : Project::instance().getTracks()) {
        if (track.type != TimelineTrackType::Video) continue;
        for (auto& clip : track.clips) if (clip.id == key) return &clip;
    }
    return nullptr;
}

// Store each sample independently. Undo snapshots share unchanged values;
// playback only needs to read the two samples bracketing the playhead.
QJsonArray MainWindow::encodeSample(const DetectionWorkerResult& result) {
    const auto points = [](const auto& path) {
        QJsonArray data;
        for (const auto& point : path) {
            data.append(point.x);
            data.append(point.y);
        }
        return data;
    };
    QJsonArray boxes;
    for (const auto& box : result.detections) {
        boxes.append(QJsonArray{box.trackId, QString::fromStdString(box.label), box.confidence,
            box.x, box.y, box.w, box.h, points(box.trail), points(box.outline), box.outlineIsSemantic});
    }
    return {result.sourceTime, result.width, result.height, boxes};
}

MainWindow::CachedDetectionSample MainWindow::decodeSample(const QJsonValue& value) {
    const auto row = value.toArray();
    if (row.size() != 4) return {};
    CachedDetectionSample sample{row.at(0).toDouble(), row.at(1).toInt(), row.at(2).toInt(), {}};
    const auto readPoints = [](const QJsonArray& coords, auto& path) {
        for (qsizetype i = 1; i < coords.size(); i += 2) {
            path.push_back({float(coords.at(i-1).toDouble()), float(coords.at(i).toDouble())});
        }
    };
    for (const auto& entry : row.at(3).toArray()) {
        const auto fields = entry.toArray();
        if (fields.size() != 10) continue;
        DetectionBox box;
        box.trackId = fields.at(0).toInt();
        box.label = fields.at(1).toString().toStdString();
        box.confidence = fields.at(2).toDouble();
        box.x = fields.at(3).toDouble();
        box.y = fields.at(4).toDouble();
        box.w = fields.at(5).toDouble();
        box.h = fields.at(6).toDouble();
        readPoints(fields.at(7).toArray(), box.trail);
        readPoints(fields.at(8).toArray(), box.outline);
        box.outlineIsSemantic = fields.at(9).toBool();
        sample.detections.push_back(std::move(box));
    }
    return sample;
}

void MainWindow::saveTrackVisibility() {
    auto* clip = detectionClip(detectionSourceClipId);
    if (!displayingScan || !clip) return;
    QJsonArray hidden;
    for (int id : rejectedDetectionTracks[clip->id]) hidden.append(id);
    if (hidden == clip->detectionScan.value("hidden").toArray()) return;
    AppState::instance().pushUndoState();
    clip->detectionScan["hidden"] = hidden;
}

void MainWindow::renameDetectionTrack() {
    const QString clipId = detectionSourceClipId;
    auto* clip = detectionClip(clipId);
    auto* item = detectionList->currentItem();
    if (!displayingScan || !clip || !item || clip->detectionScan.isEmpty()) {
        scanStatus->setText("Select a tracked object from a completed scan to rename it.");
        return;
    }
    const QString id = item->data(Qt::UserRole).toString();
    const auto revision = clip->detectionScan.value("revision");
    auto names = clip->detectionScan.value("names").toObject();
    bool ok = false;
    const auto name = QInputDialog::getText(this, "Rename Track", "Name tag (blank restores the model label):",
        QLineEdit::Normal, names.value(id).toString(), &ok).trimmed().left(96);
    clip = detectionClip(clipId);
    if (!ok || !clip || clip->detectionScan.value("revision") != revision || name == names.value(id).toString()) return;
    AppState::instance().pushUndoState();
    if (name.isEmpty()) names.remove(id);
    else names.insert(id, name);
    clip->detectionScan["names"] = names;
    applyCurrentDetectionFilters();
}

void MainWindow::clearSelectedScan() {
    if (detectionScanInProgress) cancelDetectionScan();
    if (auto* clip = detectionClip(detectionSourceClipId); clip && !clip->detectionScan.isEmpty()) {
        AppState::instance().pushUndoState();
        clip->detectionScan = {};
    }
    clearDetections();
    scanStatus->setText("Cleared current detections.");
}

void MainWindow::clearDetections() {
    ++detectionGeneration;
    ++maskGeneration;
    ++detectionScanGeneration;
    if (detectionWorker) detectionWorker->cancelScan();
    detectionScanInProgress = false;
    if (detectEntireClipButton) detectEntireClipButton->setEnabled(true);
    if (cancelDetectionScanButton) cancelDetectionScanButton->setEnabled(false);
    if (pauseScanButton) {
        pauseScanButton->setChecked(false);
        pauseScanButton->setEnabled(false);
    }
    if (featureStatus && pendingScan.contains("pointMask")) featureStatus->setText("Tracking cancelled. No keys applied.");
    currentDetections.clear();
    rawCurrentDetections.clear();
    detectionSourceClipId.clear();
    lastDetectionPlayhead = -1.0;
    currentDetectionFrameWidth = 0;
    currentDetectionFrameHeight = 0;
    detectionWorkerTrackClipId.clear();
    detectionWorkerTrackSourceTime = -1.0;
    rejectedDetectionTracks.clear();
    displayingScan = false;
    pendingScan = {};
    pendingSamples = {};
    pendingPages = {};
    pendingClipId.clear();
    if (scanProgress) { scanProgress->setRange(0, 1); scanProgress->setValue(0); }
    if (detectionList) detectionList->clear();
    if (glWidget) {
        glWidget->setDetections({});
        glWidget->setMaskData(0, 0, {});
        glWidget->setMaskEnabled(false);
    }
    if (applyMaskCheck) applyMaskCheck->setChecked(false);
    if (statusBar()) statusBar()->showMessage("Detections cleared", 2000);
}

void MainWindow::updateClassFilterFromUi() {
    allowedDetectionClasses.clear();
    if (!detectionClassList) return;

    int checkedCount = 0;
    for (int row = 0; row < detectionClassList->count(); ++row) {
        const auto* item = detectionClassList->item(row);
        if (item->checkState() == Qt::Checked) {
            ++checkedCount;
            allowedDetectionClasses.insert(item->data(Qt::UserRole).toString().toStdString());
        }
    }
    detectionClassFilterEnabled = checkedCount != detectionClassList->count();
    // Raw results stay cached, so restoring a class is instant and never
    // causes expensive inference simply to undo a UI filter choice.
    applyCurrentDetectionFilters();
}

void MainWindow::refreshDetectionList() {
    if (!detectionList) return;
    const QSignalBlocker blocker(detectionList);
    const int selectedId = detectionList->currentItem() ? detectionList->currentItem()->data(Qt::UserRole).toInt() : -1;
    const auto* clip = displayingScan ? detectionClip(detectionSourceClipId) : nullptr;
    const auto names = clip ? clip->detectionScan.value("names").toObject() : QJsonObject{};
    detectionList->clear();

    const auto rejectedIt = rejectedDetectionTracks.find(detectionSourceClipId.toStdString());
    for (const auto& box : rawCurrentDetections) {
        if (detectionClassFilterEnabled && !allowedDetectionClasses.contains(box.label)) continue;
        const QString track = box.trackId > 0 ? QString("#%1  ").arg(box.trackId) : QString();
        auto* item = new QListWidgetItem(QString("%1%2  (%3%)  [%4x%5]")
            .arg(track)
            .arg(names.value(QString::number(box.trackId)).toString(QString::fromStdString(box.label.empty() ? "object" : box.label)))
            .arg(box.confidence * 100.0f, 0, 'f', 0)
            .arg(box.w * currentDetectionFrameWidth, 0, 'f', 0)
            .arg(box.h * currentDetectionFrameHeight, 0, 'f', 0), detectionList);
        if (box.trackId > 0) {
            item->setData(Qt::UserRole, box.trackId);
            if (selectedId == box.trackId) detectionList->setCurrentItem(item);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            const bool rejected = rejectedIt != rejectedDetectionTracks.end() &&
                rejectedIt->second.contains(box.trackId);
            item->setCheckState(rejected ? Qt::Unchecked : Qt::Checked);
        }
    }
}

void MainWindow::applyCurrentDetectionFilters() {
    currentDetections.clear();
    const auto* clip = displayingScan ? detectionClip(detectionSourceClipId) : nullptr;
    const auto names = clip ? clip->detectionScan.value("names").toObject() : QJsonObject{};
    const auto rejectedIt = rejectedDetectionTracks.find(detectionSourceClipId.toStdString());
    for (const auto& box : rawCurrentDetections) {
        if (detectionClassFilterEnabled && !allowedDetectionClasses.contains(box.label)) continue;
        if (box.trackId > 0 && rejectedIt != rejectedDetectionTracks.end() &&
            rejectedIt->second.contains(box.trackId)) {
            continue;
        }
        currentDetections.push_back(box);
        const auto alias = names.value(QString::number(box.trackId)).toString();
        if (!alias.isEmpty()) currentDetections.back().label = alias.toStdString();
    }
    refreshDetectionList();
    if (glWidget) {
        glWidget->setDetections(currentDetections);
        applyDetectionOverlayOptions();
    }
    refreshDetectionMask();
}

void MainWindow::applyDetectionResults(
    std::vector<DetectionBox> detections,
    const QString& sourceClipId,
    double sourceTime,
    int width,
    int height,
    bool fromPrecomputedScan) {
    displayingScan = fromPrecomputedScan;
    rawCurrentDetections = std::move(detections);
    detectionSourceClipId = sourceClipId;
    lastDetectionPlayhead = sourceTime;
    currentDetectionFrameWidth = width;
    currentDetectionFrameHeight = height;
    applyCurrentDetectionFilters();
}

bool MainWindow::applyPrecomputedDetectionsForClip(const ProjectClip& clip, double sourceTime) {
    const auto& scan = clip.detectionScan;
    const ScanPages::View samples(scan);
    if (samples.isEmpty() || scan.value("path").toString() != QString::fromStdString(clip.filePath) ||
        sourceTime < scan.value("start").toDouble() - 0.0001 || sourceTime >= scan.value("end").toDouble()) {
        if (displayingScan) {
            const QSignalBlocker blocker(applyMaskCheck);
            applyMaskCheck->setChecked(false);
            applyDetectionResults({}, {}, -1, 0, 0);
        }
        return false;
    }
    restoreAutomaticMask(clip);
    auto& hidden = rejectedDetectionTracks[clip.id];
    hidden.clear();
    for (const auto& id : scan.value("hidden").toArray()) hidden.insert(id.toInt());
    const auto after = samples.lower(sourceTime + 1e-8);
    const auto previous = decodeSample(samples.at(std::max<qsizetype>(0, after - 1)));
    const auto next = after < samples.size() ? decodeSample(samples.at(after)) : CachedDetectionSample{};
    const CachedDetectionSample* first = &previous;
    const CachedDetectionSample* second = next.sourceTime > first->sourceTime ? &next : nullptr;
    auto trackedDetections = first->detections;
    const auto motion = detectionTrackMotionCombo
        ? static_cast<DetectionTrackMotion>(detectionTrackMotionCombo->currentData().toInt())
        : DetectionTrackMotion::Stepped;
    const CachedDetectionSample* geometrySample = first;
    if (second && motion == DetectionTrackMotion::NearestSample &&
        sourceTime - first->sourceTime > second->sourceTime - sourceTime) {
        trackedDetections = second->detections;
        geometrySample = second;
    } else if (second && motion == DetectionTrackMotion::Smooth) {
        const float progress = std::clamp(static_cast<float>((sourceTime - first->sourceTime) /
            (second->sourceTime - first->sourceTime)), 0.0f, 1.0f);
        for (auto& box : trackedDetections) {
            if (box.trackId <= 0) continue;
            const auto match = std::find_if(second->detections.begin(), second->detections.end(),
                [&box](const DetectionBox& candidate) { return candidate.trackId == box.trackId; });
            if (match == second->detections.end()) continue;
            const auto original = box;
            box.x += (match->x - box.x) * progress;
            box.y += (match->y - box.y) * progress;
            box.w += (match->w - box.w) * progress;
            box.h += (match->h - box.h) * progress;
            box.confidence += (match->confidence - box.confidence) * progress;
            // Keep the semantic outline attached to the interpolated bounds.
            for (auto& point : box.outline) {
                point.x = box.x + (point.x - original.x) * box.w / std::max(original.w, 0.00001f);
                point.y = box.y + (point.y - original.y) * box.h / std::max(original.h, 0.00001f);
            }
        }
    }

    applyDetectionResults(std::move(trackedDetections), QString::fromStdString(clip.id), sourceTime,
        geometrySample->width, geometrySample->height, true);
    return true;
}

void MainWindow::postDetectionWorkerResult(DetectionWorkerResult&& result) {
    const QPointer<MainWindow> window(this);
    if (!window) return;
    const auto payload = std::make_shared<DetectionWorkerResult>(std::move(result));
    QMetaObject::invokeMethod(window.data(), [window, payload] {
        if (window) window->handleDetectionWorkerResult(payload);
    }, Qt::QueuedConnection);
}

void MainWindow::handleDetectionWorkerResult(const std::shared_ptr<DetectionWorkerResult>& result) {
    if (!result) return;

    switch (result->type) {
    case DetectionWorkerResultType::ModelLoaded: {
        if (result->generation != modelLoadGeneration) return;
        yoloModelReady = result->modelReady;
        const QString path = QString::fromStdString(result->modelPath);
        loadingYoloModelPath.clear();
        // Only a successful load is shown as loaded; the previous model is
        // unloaded by the worker either way.
        for (auto& entry : yoloModels) {
            if (entry.state == YoloModelEntry::State::Loaded || entry.state == YoloModelEntry::State::Loading) {
                entry.state = YoloModelEntry::State::Available;
            }
        }
        if (YoloModelEntry* entry = yoloModelEntry(path)) {
            entry->state = result->success ? YoloModelEntry::State::Loaded : YoloModelEntry::State::Failed;
            entry->detail = QString::fromStdString(result->status);
            if (result->success) {
                entry->classNames = result->classNames;
                entry->classSource = QString::fromStdString(result->classSource);
            }
        }
        loadedYoloModelPath = result->success ? path : QString();
        if (result->success) {
            rememberYoloModel(path);
            setDetectionClasses(result->classNames, QString::fromStdString(result->classSource), QString());
            updateYoloInputSizeOptions(result->inputSize, result->inputFixed);
        } else {
            updateYoloInputSizeOptions(0, false);
            const auto* entry = yoloModelEntry(path);
            if (entry) setDetectionClasses(entry->classNames, entry->classSource, "Load failed. Filtering is unavailable.");
            else setDetectionClasses({}, QString(), "Load failed. Choose another model.");
        }
        populateYoloModelCombo(path);
        if (detectionStatusLabel) detectionStatusLabel->setText(QString::fromStdString(result->status));
        if (statusBar()) statusBar()->showMessage(QString::fromStdString(result->status), result->success ? 5000 : 10000);
        if (result->success) queueDetectionForCurrentFrame(true);
        return;
    }

    case DetectionWorkerResultType::FrameDetected:
        if (result->generation != detectionGeneration) return;
        if (!result->success) {
            if (detectionStatusLabel) detectionStatusLabel->setText(QString::fromStdString(result->status));
            if (statusBar()) statusBar()->showMessage(QString::fromStdString(result->status), 5000);
            return;
        }
        applyDetectionResults(std::move(result->detections), QString::fromStdString(result->sourceClipId),
            result->sourceTime, result->width, result->height);
        if (detectionStatusLabel) detectionStatusLabel->setText(QString::fromStdString(result->status));
        if (statusBar()) statusBar()->showMessage(
                QString("Detected %1 object(s)").arg(currentDetections.size()), 2500);
        return;

    case DetectionWorkerResultType::MaskBuilt:
        if (result->generation != maskGeneration || !applyMaskCheck || !applyMaskCheck->isChecked()) return;
        if (glWidget) glWidget->setMaskData(result->width, result->height, std::move(result->mask));
        appliedMaskGeneration = result->generation;
        return;

    case DetectionWorkerResultType::ScanStarted:
        if (result->generation != detectionScanGeneration) return;
        scanClock.restart();
        scanProgress->setRange(0, result->sampleCount);
        scanProgress->setValue(0);
        scanStatus->setText(QString::fromStdString(result->status));
        return;
    case DetectionWorkerResultType::ScanSample: {
        if (result->generation != detectionScanGeneration) return;
        if (pendingScan.contains("pointMask")) pendingSamples.append(encodeSample(*result));
        else pendingPages.append(encodeSample(*result));
        if (pendingScan.contains("pointMask") && featureStatus) {
            featureStatus->setText(QString("%1 / %2 · %3 · pause/cancel in Detect → Tracks")
                .arg(result->sampleIndex).arg(result->sampleCount).arg(QString::fromStdString(result->status)));
        }
        scanProgress->setValue(result->sampleIndex);
        const double seconds = scanClock.elapsed() / 1000.0;
        QString eta;
        if (result->sampleIndex >= 3 && seconds > 1.0) {
            const auto remaining = qRound(seconds * (result->sampleCount - result->sampleIndex) / result->sampleIndex);
            eta = QString(" · about %1 s left").arg(remaining);
        }
        scanStatus->setText(QString("%1 · %2 samples/s · %3 s elapsed%4")
            .arg(QString::fromStdString(result->status))
            .arg(result->sampleIndex / std::max(0.001, seconds), 0, 'f', 1)
            .arg(seconds, 0, 'f', 1).arg(eta));
        return;
    }
    case DetectionWorkerResultType::ScanFinished: {
        if (result->generation != detectionScanGeneration) return;
        if (scanProgress->maximum() == 0) scanProgress->setRange(0, 1);
        detectionScanInProgress = false;
        detectEntireClipButton->setEnabled(true);
        cancelDetectionScanButton->setEnabled(false);
        auto* clip = detectionClip(pendingClipId);
        QString message = QString::fromStdString(result->status);
        pauseScanButton->setChecked(false);
        pauseScanButton->setEnabled(false);
        if (pendingScan.contains("pointMask")) {
            message = commitPointTrack(*result);
            if (featureStatus) featureStatus->setText(message);
        } else if (result->success && !result->cancelled) {
            if (!clip || QString::fromStdString(clip->filePath) != pendingScan.value("path").toString() ||
                clip->sourceStart != pendingScan.value("trim").toDouble() ||
                clip->sourceDuration != pendingScan.value("duration").toDouble() ||
                clip->detectionScan.value("revision").toString() != pendingScan.value("baseRevision").toString() ||
                pendingPages.size() != result->sampleCount || !pendingPages.size()) {
                message = "Scan not applied. Clip changed or samples were incomplete. Scan again.";
            } else {
                const bool marked = pendingScan.take("marked").toBool();
                pendingScan.remove("baseRevision");
                pendingScan.remove("trim");
                pendingScan.remove("duration");
                pendingScan["pages"] = pendingPages.finish();
                auto maskOptions = automaticMaskSettings();
                maskOptions["enabled"] = autoMaskOnBake->isChecked();
                pendingScan["effectMask"] = maskOptions;
                int detached = 0;
                const auto completed = marked ? ScanPages::replace(clip->detectionScan, ScanPages::View(pendingScan),
                    pendingScan.value("start").toDouble(), pendingScan.value("end").toDouble(), detached) : pendingScan;
                if (completed.isEmpty()) message = "Range could not be reconciled. Original scan kept.";
                else {
                    AppState::instance().pushUndoState();
                    clip->detectionScan = completed;
                    if (maskOptions.value("enabled").toBool()) ensureTrackedSubjectRefs(*clip);
                    rejectedDetectionTracks.erase(clip->id);
                    subjectBrowser->clear();
                    if (detectPanelVisible && detectionPages->currentIndex() == 0) {
                        detectionPages->setCurrentIndex(1);
                        browseSubjects();
                    }
                    if (latestDetectionFrameClipId == pendingClipId) {
                        applyPrecomputedDetectionsForClip(*clip, latestDetectionFrameSourceTime);
                    }
                    message = QString("Scan complete · %1 samples in %2 s. Save the project to keep it.")
                        .arg(result->sampleCount).arg(scanClock.elapsed() / 1000.0, 0, 'f', 1);
                    if (marked) message += QString(" %1 new or ambiguous IDs. Check both boundaries.").arg(detached);
                }
            }
        }
        pendingPages = {};
        pendingSamples = {};
        pendingClipId.clear();
        pendingScan = {};
        scanStatus->setText(message);
        detectionStatusLabel->setText(message);
        statusBar()->showMessage(message, 6000);
        return;
    }
    }
}

void MainWindow::queueDetectionForCurrentFrame(bool forceTrackingReset) {
    if (!detectionWorker || detectionScanInProgress) return;
    if (latestDetectionFrame && !latestDetectionFrameClipId.isEmpty()) {
        const QString sourceClipId = latestDetectionFrameClipId;
        const double sourceTime = latestDetectionFrameSourceTime;
        const bool resetTracking = forceTrackingReset || sourceClipId != detectionWorkerTrackClipId ||
            (detectionWorkerTrackSourceTime >= 0.0 &&
                (sourceTime + 0.001 < detectionWorkerTrackSourceTime || sourceTime - detectionWorkerTrackSourceTime > 1.0));
        detectionWorkerTrackClipId = sourceClipId;
        detectionWorkerTrackSourceTime = sourceTime;
        const uint64_t generation = ++detectionGeneration;
        const QPointer<MainWindow> window(this);
        detectionWorker->requestFrameDetection(latestDetectionFrame, sourceClipId.toStdString(), sourceTime,
            currentDetectionSettings(), resetTracking, generation,
            [window](DetectionWorkerResult&& result) {
                if (window) window->postDetectionWorkerResult(std::move(result));
            });
        if (detectionStatusLabel) detectionStatusLabel->setText("Detecting current frame on the background worker…");
        return;
    }

    const ProjectClip* clip = currentClip();
    if (!clip) {
        if (statusBar()) statusBar()->showMessage("No clip under playhead to detect", 2500);
        return;
    }
    const double sourceTime = clip->sourceStart + clipLocalPlayhead(*clip);
    queueDetectionForSource(QString::fromStdString(clip->filePath), QString::fromStdString(clip->id),
        sourceTime, forceTrackingReset);
}

void MainWindow::queueDetectionForSource(
    const QString& sourcePath,
    const QString& sourceClipId,
    double sourceTime,
    bool forceTrackingReset) {
    if (!detectionWorker || sourcePath.isEmpty() || sourceClipId.isEmpty()) return;
    const bool resetTracking = forceTrackingReset || sourceClipId != detectionWorkerTrackClipId ||
        (detectionWorkerTrackSourceTime >= 0.0 &&
            (sourceTime + 0.001 < detectionWorkerTrackSourceTime || sourceTime - detectionWorkerTrackSourceTime > 1.0));
    detectionWorkerTrackClipId = sourceClipId;
    detectionWorkerTrackSourceTime = sourceTime;
    const uint64_t generation = ++detectionGeneration;
    const QPointer<MainWindow> window(this);
    detectionWorker->requestSourceFrameDetection(sourcePath.toStdString(), sourceClipId.toStdString(), sourceTime,
        currentDetectionSettings(), resetTracking, generation,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
    if (detectionStatusLabel) detectionStatusLabel->setText("Decoding and detecting on the background worker…");
}

void MainWindow::runDetectionOnCurrentFrame() {
    queueDetectionForCurrentFrame();
}

void MainWindow::followMaskPoint(bool backwards) {
    if (!detectionWorker || detectionScanInProgress || !loadingYoloModelPath.isEmpty()) {
        featureStatus->setText("Finish or cancel the current analysis first.");
        return;
    }
    MaskOwner owner;
    auto* mask = selectedCustomMask(&owner);
    auto* clip = currentClip();
    if (!mask || !clip || owner.layer || !detectionClip(QString::fromStdString(clip->id)) ||
        currentPlayhead < clip->timelineStart || currentPlayhead >= clip->timelineStart + clip->sourceDuration) {
        featureStatus->setText("Select a video clip mask and place the playhead inside it.");
        return;
    }
    // Content time (footage seconds): backwards = towards earlier footage.
    double duration = backwards ? owner.localTime : clip->sourceSpan() - owner.localTime;
    // In/Out marks limit the solve to the footage on their side of the playhead.
    for (const double mark : {markIn, markOut}) {
        if (mark < 0.0) continue;
        const double content = clip->contentAtTimeline(mark);
        if (backwards ? content < owner.localTime : content > owner.localTime) {
            duration = std::min(duration, std::abs(content - owner.localTime));
        }
    }
    if (duration < 0.001) {
        featureStatus->setText("No frames in that direction.");
        return;
    }
    auto settings = currentDetectionSettings();
    settings.followPoint = true;
    settings.backwards = backwards;
    settings.seedX = mask->evalProp(mask->posXCurve, mask->posX, owner.localTime);
    settings.seedY = 1.0 - mask->evalProp(mask->posYCurve, mask->posY, owner.localTime);
    pendingClipId = QString::fromStdString(clip->id);
    pendingSamples = {};
    const double seed = clip->sourceStart + owner.localTime;
    pendingScan = {{"pointMask", QString::fromStdString(mask->id)}, {"path", QString::fromStdString(clip->filePath)},
        {"trim", clip->sourceStart}, {"duration", clip->sourceDuration}, {"start", seed}, {"backwards", backwards}};
    detectionScanInProgress = true;
    detectEntireClipButton->setEnabled(false);
    cancelDetectionScanButton->setEnabled(true);
    pauseScanButton->setEnabled(true);
    scanProgress->setRange(0, 0);
    featureStatus->setText("Tracking center… Pause or cancel in Detect → Tracks.");
    const QPointer<MainWindow> window(this);
    detectionWorker->requestClipScan(clip->filePath, clip->id, seed, duration, 0.01, settings, ++detectionScanGeneration,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
}

QString MainWindow::commitPointTrack(const DetectionWorkerResult& result) {
    const auto reason = QString::fromStdString(result.status);
    if (!result.success || pendingSamples.size() < 2) return reason + " No keys applied.";
    auto* clip = detectionClip(pendingClipId);
    if (!clip || clip->filePath != pendingScan.value("path").toString().toStdString() ||
        clip->sourceStart != pendingScan.value("trim").toDouble() || clip->sourceDuration != pendingScan.value("duration").toDouble())
        return "Clip changed. Run point tracking again.";
    const auto id = pendingScan.value("pointMask").toString().toStdString();
    const auto it = std::find_if(clip->masks.begin(), clip->masks.end(), [&](const auto& m) { return m.id == id; });
    if (it == clip->masks.end()) return "Mask removed. No keys applied.";
    ClipMask copy = *it;
    copy.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    copy.name += " · point track";
    const auto start = pendingSamples.first().toArray().at(0).toDouble() - clip->sourceStart;
    const auto stop = pendingSamples.last().toArray().at(0).toDouble() - clip->sourceStart;
    const double left = std::min(start, stop), right = std::max(start, stop);
    const double guard = 0.0011; // outside the key editor's 1 ms merge tolerance
    // Replace only the solved interval on the new copy, keeping original keys outside it.
    for (auto* curve : {&copy.posXCurve, &copy.posYCurve}) {
        const double base = curve == &copy.posXCurve ? copy.posX : copy.posY;
        const double before = copy.evalProp(*curve, base, left - guard);
        const double after = copy.evalProp(*curve, base, right + guard);
        const auto original = curve->getKeyframes();
        curve->clear();
        for (const auto& key : original) {
            if (key.time < left - 1e-8) curve->getKeyframes().push_back(key);
        }
        if (left >= guard && (curve->getKeyframes().empty() || curve->getKeyframes().back().time < left - guard))
            curve->getKeyframes().push_back({left - guard, before, InterpolationMode::Step});
        for (qsizetype n = 0; n < pendingSamples.size(); ++n) {
            const auto i = start > stop ? pendingSamples.size() - n - 1 : n;
            const auto sample = decodeSample(pendingSamples.at(i));
            if (sample.detections.empty()) return "Missing point sample. No keys applied.";
            const auto& point = sample.detections.front();
            curve->getKeyframes().push_back({sample.sourceTime - clip->sourceStart,
                curve == &copy.posXCurve ? point.x : 1.0 - point.y});
        }
        // Do not extrapolate a failed track over the rest of the shot.
        curve->getKeyframes().back().mode = InterpolationMode::Step;
        if (right + guard < clip->sourceSpan() && std::none_of(original.begin(), original.end(), [&](const auto& k) {
            return k.time > right && k.time <= right + guard;
        })) curve->getKeyframes().push_back({right + guard, after});
        for (const auto& key : original) {
            if (key.time > right + 1e-8) curve->getKeyframes().push_back(key);
        }
    }
    AppState::instance().pushUndoState();
    it->enabled = false;
    copy.enabled = true;
    // The tracked copy replaces the original for the effects that used it.
    EffectMasks::copyMask(clip->effects, it->id, copy.id);
    clip->masks.push_back(std::move(copy));
    refreshActiveEffectsList();
    if (currentClip() == clip && customMaskList) customMaskList->setCurrentRow(customMaskList->count() - 1);
    onTimelineScrubbed(currentPlayhead);
    return QString("%1 position keys · stopped at %2 s. %3").arg(pendingSamples.size()).arg(stop, 0, 'f', 2).arg(reason);
}

void MainWindow::browseSubjects() {
    subjectBrowser->clear();
    auto* clip = detectionClip(selectedClipId);
    if (!clip) clip = detectionClip(activeClipId);
    if (!clip || clip->detectionScan.isEmpty()) {
        scanStatus->setText("Select a scanned video clip.");
        return;
    }
    const auto& scan = clip->detectionScan;
    const bool marked = markIn >= 0 && markOut > markIn;
    double start = clip->sourceStart;
    double end = clip->sourceStart + clip->sourceSpan();
    if (marked) {
        const double a = clip->sourceAtTimeline(markIn);
        const double b = clip->sourceAtTimeline(markOut);
        start = std::max(start, std::min(a, b));
        end = std::min(end, std::max(a, b));
    }
    // Source seconds -> where that footage plays on the timeline.
    const auto toTimeline = [clip](double sourceTime) { return clip->timelineAtContent(sourceTime - clip->sourceStart); };
    const auto rows = ScanPages::subjects(ScanPages::View(scan), start, end);
    const auto names = scan.value("names").toObject();
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        const auto& subject = it.value();
        const auto label = names.value(QString::number(it.key())).toString(subject.label);
        const double firstOnTimeline = toTimeline(subject.first);
        const double lastOnTimeline = toTimeline(subject.last);
        auto* item = new QListWidgetItem(QString("#%1 %2 · %3–%4 s · %5%")
            .arg(it.key()).arg(label).arg(std::min(firstOnTimeline, lastOnTimeline), 0, 'f', 2)
            .arg(std::max(firstOnTimeline, lastOnTimeline), 0, 'f', 2)
            .arg(100 * subject.sum/subject.count, 0, 'f', 0), subjectBrowser);
        item->setData(Qt::UserRole, it.key());
        item->setData(Qt::UserRole+1, firstOnTimeline);
        item->setData(Qt::UserRole+2, QString::fromStdString(clip->id));
        item->setData(Qt::UserRole+3, scan.value("revision").toString());
        item->setToolTip(QString("%1 observations · mean confidence · double-click to seek").arg(subject.count));
    }
    if (!detectionScanInProgress) scanStatus->setText(QString("%1 subjects in %2. Double-click to seek.")
        .arg(rows.size()).arg(marked ? "In–Out" : "clip"));
}

void MainWindow::detectEntireActiveClip() { startDetectionScan(false); }

void MainWindow::startDetectionScan(bool marked) {
    if (!detectionWorker) return;

    if (detectionScanInProgress || !loadingYoloModelPath.isEmpty()) {
        scanStatus->setText("Wait for the current operation to finish before scanning.");
        return;
    }
    const ProjectClip* targetClip = detectionClip(selectedClipId);
    if (!targetClip) targetClip = detectionClip(activeClipId);
    if (!targetClip || targetClip->filePath.empty() || targetClip->sourceDuration <= 0.0) {
        scanStatus->setText("Select a video clip before scanning.");
        if (statusBar()) statusBar()->showMessage(scanStatus->text(), 3500);
        return;
    }

    detectionWorker->cancelScan();
    const uint64_t generation = ++detectionScanGeneration;
    const std::string clipId = targetClip->id;
    // The scan covers the footage the clip plays (its source span), or the
    // footage between the In and Out marks, whatever the clip's speed.
    double start = targetClip->sourceStart;
    double end = targetClip->sourceStart + targetClip->sourceSpan();
    if (marked) {
        const double a = targetClip->sourceAtTimeline(markIn);
        const double b = targetClip->sourceAtTimeline(markOut);
        start = std::max(start, std::min(a, b));
        end = std::min(end, std::max(a, b));
    }
    const auto& base = targetClip->detectionScan;
    const auto modelFile = QFileInfo(loadedYoloModelPath).fileName();
    if (marked && (markIn < 0 || markOut <= markIn || start >= end || base.isEmpty() ||
        base.value("path").toString() != QString::fromStdString(targetClip->filePath) ||
        base.value("model").toString() != modelFile || start < base.value("start").toDouble() || end > base.value("end").toDouble())) {
        scanStatus->setText("Use In and Out inside an existing scan of this clip and load the same model.");
        return;
    }
    const double interval = std::max(10, detectionScanIntervalSlider->value()) / 1000.0;
    pendingPages = {};
    pendingClipId = QString::fromStdString(clipId);
    pendingSamples = {};
    pendingScan = {{"start", start}, {"end", end}, {"trim", targetClip->sourceStart}, {"duration", targetClip->sourceDuration},
                   {"marked", marked}, {"baseRevision", base.value("revision").toString()}, {"perFrame", everySourceFrame->isChecked()},
                   {"interval", interval}, {"path", QString::fromStdString(targetClip->filePath)},
                   {"model", QFileInfo(loadedYoloModelPath).fileName()}, {"revision", QUuid::createUuid().toString()}};
    ++detectionGeneration;
    scanProgress->setRange(0, 0);
    pauseScanButton->setEnabled(true);
    scanStatus->setText("Queued · opening video…");
    detectionScanInProgress = true;
    if (detectEntireClipButton) detectEntireClipButton->setEnabled(false);
    if (cancelDetectionScanButton) cancelDetectionScanButton->setEnabled(true);
    if (detectionStatusLabel) detectionStatusLabel->setText("Queued whole-clip detection on the background worker…");

    const QPointer<MainWindow> window(this);
    auto settings = currentDetectionSettings();
    settings.everySourceFrame = everySourceFrame->isChecked();
    detectionWorker->requestClipScan(targetClip->filePath, clipId, start,
        end - start, interval, settings, generation,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
}

void MainWindow::cancelDetectionScan() {
    if (detectionWorker) detectionWorker->cancelScan();
    ++detectionScanGeneration;
    detectionScanInProgress = false;
    if (detectEntireClipButton) detectEntireClipButton->setEnabled(true);
    if (cancelDetectionScanButton) cancelDetectionScanButton->setEnabled(false);
    if (pauseScanButton) {
        pauseScanButton->setChecked(false);
        pauseScanButton->setEnabled(false);
    }
    if (featureStatus && pendingScan.contains("pointMask")) featureStatus->setText("Tracking cancelled. No keys applied.");
    pendingScan = {};
    pendingSamples = {};
    pendingPages = {};
    pendingClipId.clear();
    if (scanProgress->maximum() == 0) scanProgress->setRange(0, 1);
    scanStatus->setText("Cancelled. Previous completed scan kept.");
    detectionStatusLabel->setText(scanStatus->text());
}

void MainWindow::beginYoloModelLoad(const QString& path) {
    if (!detectionWorker || path.isEmpty()) return;
    // Results and track IDs belong to one network. Invalidate old work
    // before a new set of class IDs can become active.
    if (!rawCurrentDetections.empty() || detectionScanInProgress) {
        clearDetections();
    } else {
        ++detectionGeneration;
        ++maskGeneration;
    }
    const uint64_t generation = ++modelLoadGeneration;
    yoloModelReady = false;
    loadingYoloModelPath = path;
    loadedYoloModelPath.clear();
    if (!yoloModelEntry(path)) {
        YoloModelEntry entry;
        entry.path = path;
        entry.name = QFileInfo(path).completeBaseName();
        yoloModels.push_back(entry);
    }
    for (auto& entry : yoloModels) {
        if (entry.state == YoloModelEntry::State::Loaded || entry.state == YoloModelEntry::State::Loading) {
            entry.state = YoloModelEntry::State::Available;
            entry.detail = entry.classNames.empty() ? QString() : QString("%1 classes.").arg(entry.classNames.size());
        }
    }
    if (YoloModelEntry* entry = yoloModelEntry(path)) entry->state = YoloModelEntry::State::Loading;
    populateYoloModelCombo(path);
    // Preview the selected file's metadata, but only enable filtering once
    // the detection worker confirms this exact generation loaded.
    if (const auto* entry = yoloModelEntry(path)) {
        setDetectionClasses(entry->classNames, entry->classSource,
            QString("Loading %1…").arg(QFileInfo(path).fileName()));
    }
    if (detectionStatusLabel) detectionStatusLabel->setText(
        QString("Loading %1 on the background worker…").arg(QFileInfo(path).fileName()));
    const QPointer<MainWindow> window(this);
    detectionWorker->requestModelLoad(path.toStdString(), currentDetectionSettings(), generation,
        [window](DetectionWorkerResult&& result) {
            if (window) window->postDetectionWorkerResult(std::move(result));
        });
}

void MainWindow::drainModelDownload(QNetworkReply* reply) {
    if (!reply || reply != modelDownloadReply.data() || !modelDownloadFile) return;
    constexpr qint64 chunkSize = 1024 * 1024;
    while (reply->bytesAvailable() > 0) {
        const QByteArray bytes = reply->read(std::min(chunkSize, reply->bytesAvailable()));
        if (bytes.isEmpty()) break;
        if (modelDownloadFile->write(bytes) != bytes.size()) {
            reply->abort();
            return;
        }
        modelDownloadBytes += bytes.size();
    }
}

void MainWindow::chooseYoloModel() {
    const QString start = loadedYoloModelPath.isEmpty() ? QString() : QFileInfo(loadedYoloModelPath).absolutePath();
    const QString path = QFileDialog::getOpenFileName(this, "Load YOLO ONNX model", start, "ONNX model (*.onnx)");
    if (path.isEmpty()) return;
    QSettings settings;
    QStringList known = settings.value("Detection/KnownModels").toStringList();
    if (!known.contains(path)) known << path;
    settings.setValue("Detection/KnownModels", known);
    beginYoloModelLoad(path);
}

QStringList MainWindow::yoloModelSearchFolders() const {
    QStringList folders;
    folders << QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/models"  // downloads
            << QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/models"
            << QCoreApplication::applicationDirPath() + "/models";
    folders << QSettings().value("Detection/ModelFolders").toStringList();
    folders.removeDuplicates();
    return folders;
}

MainWindow::YoloModelEntry* MainWindow::yoloModelEntry(const QString& path) {
    const QString wanted = QFileInfo(path).absoluteFilePath();
    for (auto& entry : yoloModels) {
        if (QFileInfo(entry.path).absoluteFilePath().compare(wanted, Qt::CaseInsensitive) == 0) return &entry;
    }
    return nullptr;
}

void MainWindow::rememberYoloModel(const QString& path) {
    QSettings settings;
    settings.setValue("Detection/LastModel", path);
}

void MainWindow::refreshYoloModels() {
    if (yoloDiscoveryRunning) return;
    yoloDiscoveryRunning = true;
    if (yoloModelInfoLabel && yoloModels.empty()) yoloModelInfoLabel->setText("Looking for installed models...");
    QSettings settings;
    const QStringList folders = yoloModelSearchFolders();
    QStringList remembered = settings.value("Detection/KnownModels").toStringList();
    const QString last = settings.value("Detection/LastModel").toString();
    if (!last.isEmpty() && !remembered.contains(last)) remembered << last;
    const QPointer<MainWindow> window(this);
    // Listing folders and reading model headers touches the disk: keep it
    // off the UI thread. Folders are not searched recursively.
    QThreadPool::globalInstance()->start([window, folders, remembered] {
        std::vector<YoloModelEntry> found;
        QStringList seen;
        const auto add = [&](const QString& file, bool rememberedFile) {
            const QString absolute = QFileInfo(file).absoluteFilePath();
            if (seen.contains(absolute, Qt::CaseInsensitive)) return;
            seen << absolute;
            YoloModelEntry entry;
            entry.path = absolute;
            entry.name = QFileInfo(file).completeBaseName();
            // Same file names in different folders (best.onnx): show the folder too.
            if (entry.name.compare("best", Qt::CaseInsensitive) == 0 || entry.name.compare("last", Qt::CaseInsensitive) == 0) {
                entry.name = QFileInfo(file).dir().dirName() + "/" + entry.name;
            }
            if (!QFileInfo::exists(file)) {
                if (!rememberedFile) return;
                entry.state = YoloModelEntry::State::Missing;
                entry.detail = "This model was moved or deleted: " + absolute;
                found.push_back(entry);
                return;
            }
            const YoloModelInfo info = YoloModel::inspect(absolute.toStdString());
            if (!info.validOnnx) {
                entry.state = YoloModelEntry::State::Unsupported;
                entry.detail = "Not a readable ONNX model (" + QString::fromStdString(info.error) + ").";
            } else if (!info.incompatibility().empty()) {
                entry.state = YoloModelEntry::State::Unsupported;
                entry.detail = QString::fromStdString(info.incompatibility() + info.tensorSummary());
            } else {
                entry.classNames = info.classNames;
                entry.classSource = QString::fromStdString(info.classSource);
                entry.detail = !entry.classNames.empty()
                    ? QString("%1 classes listed in %2.").arg(entry.classNames.size()).arg(entry.classSource)
                    : QString("No class names stored in this model; classes will be numbered after loading.");
                if (!info.task.empty()) entry.detail += QString(" Task: %1.").arg(QString::fromStdString(info.task));
                entry.detail += QString::fromStdString(info.tensorSummary());
            }
            found.push_back(entry);
        };
        for (const QString& folder : folders) {
            const QDir dir(folder);
            if (!dir.exists()) continue;
            for (const QFileInfo& file : dir.entryInfoList({"*.onnx"}, QDir::Files | QDir::Readable, QDir::Name)) add(file.absoluteFilePath(), false);
            // One level of sub-folders (e.g. models/<name>/best.onnx), never deeper.
            for (const QFileInfo& sub : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable, QDir::Name)) {
                for (const QFileInfo& file : QDir(sub.absoluteFilePath()).entryInfoList({"*.onnx"}, QDir::Files | QDir::Readable, QDir::Name)) {
                    add(file.absoluteFilePath(), false);
                }
            }
        }
        for (const QString& file : remembered) add(file, true);
        QMetaObject::invokeMethod(qApp, [window, found = std::move(found)]() mutable {
            if (!window) return;
            window->yoloDiscoveryRunning = false;
            // Keep the live loading/loaded/failed state of models we already know.
            for (auto& entry : found) {
                if (const YoloModelEntry* old = window->yoloModelEntry(entry.path)) {
                    if (old->state == YoloModelEntry::State::Loaded || old->state == YoloModelEntry::State::Loading ||
                        old->state == YoloModelEntry::State::Failed) {
                        if (entry.state != YoloModelEntry::State::Missing) {
                            entry.state = old->state;
                            entry.detail = old->detail;
                            if (old->state == YoloModelEntry::State::Loaded) {
                                entry.classNames = old->classNames;
                                entry.classSource = old->classSource;
                            }
                        }
                    }
                }
            }
            // Browse may have started a load after this scan took its snapshot.
            for (const auto& old : window->yoloModels) {
                if ((old.state == YoloModelEntry::State::Loaded || old.state == YoloModelEntry::State::Loading) &&
                    std::none_of(found.begin(), found.end(), [&](const auto& entry) {
                        return entry.path.compare(old.path, Qt::CaseInsensitive) == 0;
                    })) found.push_back(old);
            }
            window->yoloModels = std::move(found);
            const QString last = QSettings().value("Detection/LastModel").toString();
            const QString select = !window->loadedYoloModelPath.isEmpty() ? window->loadedYoloModelPath
                : (!window->loadingYoloModelPath.isEmpty() ? window->loadingYoloModelPath : last);
            window->populateYoloModelCombo(select);
            if (window->detectionClassSourceLabel && window->loadedYoloModelPath.isEmpty() && window->loadingYoloModelPath.isEmpty()) {
                const auto* entry = window->yoloModelEntry(window->yoloModelCombo->currentData().toString());
                if (entry) window->setDetectionClasses(entry->classNames, entry->classSource, "Model not loaded.");
                else window->setDetectionClasses({}, QString(), "Download a model or use Browse.");
                window->autoLoadSelectedYoloModel();
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::populateYoloModelCombo(const QString& select) {
    if (!yoloModelCombo) return;
    const QSignalBlocker blocker(yoloModelCombo);
    yoloModelCombo->clear();
    int selectIndex = -1;
    for (const auto& entry : yoloModels) {
        QString suffix;
        switch (entry.state) {
        case YoloModelEntry::State::Loaded: suffix = "  · loaded"; break;
        case YoloModelEntry::State::Loading: suffix = "  · loading…"; break;
        case YoloModelEntry::State::Missing: suffix = "  · missing"; break;
        case YoloModelEntry::State::Unsupported: suffix = "  · unsupported"; break;
        case YoloModelEntry::State::Failed: suffix = "  · failed to load"; break;
        case YoloModelEntry::State::Available: break;
        }
        if (!entry.classNames.empty()) suffix += QString(" · %1 classes").arg(entry.classNames.size());
        yoloModelCombo->addItem(entry.name + suffix, entry.path);
        if (entry.state == YoloModelEntry::State::Unsupported || entry.state == YoloModelEntry::State::Missing) {
            if (auto* items = qobject_cast<QStandardItemModel*>(yoloModelCombo->model())) {
                items->item(yoloModelCombo->count() - 1)->setEnabled(false);
            }
        }
        yoloModelCombo->setItemData(yoloModelCombo->count() - 1, entry.path + "\n" + entry.detail, Qt::ToolTipRole);
        if (!select.isEmpty() && QFileInfo(entry.path).absoluteFilePath().compare(QFileInfo(select).absoluteFilePath(), Qt::CaseInsensitive) == 0) {
            selectIndex = yoloModelCombo->count() - 1;
        }
    }
    if (yoloModels.empty()) yoloModelCombo->addItem("No models found", QString());
    if (selectIndex < 0) {
        for (int i = 0; i < static_cast<int>(yoloModels.size()); ++i) {
            if (yoloModels[i].state == YoloModelEntry::State::Available) {
                selectIndex = i;
                break;
            }
        }
    }
    yoloModelCombo->setCurrentIndex(std::max(0, selectIndex));
    updateYoloModelInfo();
}

void MainWindow::updateYoloModelInfo() {
    if (!yoloModelCombo || !yoloModelInfoLabel) return;
    const QString path = yoloModelCombo->currentData().toString();
    const YoloModelEntry* entry = path.isEmpty() ? nullptr : yoloModelEntry(path);
    if (yoloLoadModelButton) {
        const bool loadable = entry && (entry->state == YoloModelEntry::State::Available || entry->state == YoloModelEntry::State::Failed);
        yoloLoadModelButton->setEnabled(loadable);
        yoloLoadModelButton->setText(entry && entry->state == YoloModelEntry::State::Failed ? "Retry" : "Load");
    }
    if (!entry) {
        yoloModelInfoLabel->setText(yoloModels.empty()
            ? QString("No YOLO models found in:\n%1").arg(yoloModelSearchFolders().join("\n"))
            : QString());
        return;
    }
    QString state;
    switch (entry->state) {
    case YoloModelEntry::State::Loaded: state = "Loaded."; break;
    case YoloModelEntry::State::Loading: state = "Loading on the background worker…"; break;
    case YoloModelEntry::State::Missing: state = "Missing: choose another model or Browse to its new location."; break;
    case YoloModelEntry::State::Unsupported: state = "Unsupported."; break;
    case YoloModelEntry::State::Failed: state = "Failed to load."; break;
    case YoloModelEntry::State::Available: state = "Installed, not loaded."; break;
    }
    yoloModelInfoLabel->setText(state + " " + entry->detail);
}

void MainWindow::loadSelectedYoloModel() {
    if (!yoloModelCombo) return;
    const QString path = yoloModelCombo->currentData().toString();
    const YoloModelEntry* entry = path.isEmpty() ? nullptr : yoloModelEntry(path);
    if (!entry || (entry->state != YoloModelEntry::State::Available && entry->state != YoloModelEntry::State::Failed)) return;
    beginYoloModelLoad(path);
}

void MainWindow::autoLoadSelectedYoloModel() {
    if (!detectPanelVisible || yoloModelReady || !loadingYoloModelPath.isEmpty() || !yoloModelCombo) return;
    const auto* entry = yoloModelEntry(yoloModelCombo->currentData().toString());
    if (entry && entry->state == YoloModelEntry::State::Available) loadSelectedYoloModel();
}

void MainWindow::updateYoloInputSizeOptions(int modelInputSize, bool fixedInput) {
    if (!yoloInputSizeCombo) return;
    auto* model = qobject_cast<QStandardItemModel*>(yoloInputSizeCombo->model());
    const QSignalBlocker blocker(yoloInputSizeCombo);
    if (modelInputSize <= 0) {
        yoloInputSizeCombo->setItemText(0, "Automatic (model input)");
    } else {
        yoloInputSizeCombo->setItemText(0, fixedInput
            ? QString("Automatic — fixed %1 px model").arg(modelInputSize)
            : QString("Automatic (%1 px)").arg(modelInputSize));
    }
    for (int index = 1; index < yoloInputSizeCombo->count(); ++index) {
        const int size = yoloInputSizeCombo->itemData(index).toInt();
        const bool usable = !fixedInput || size == modelInputSize;
        if (QStandardItem* item = model ? model->item(index) : nullptr) {
            item->setEnabled(usable);
            item->setToolTip(usable ? QString()
                : QString("This model was exported with a fixed %1×%1 input, so it cannot run at %2 px. "
                          "Re-export it with dynamic=True or imgsz=%2 to use this size.")
                      .arg(modelInputSize).arg(size));
        }
    }
    yoloInputSizeCombo->setToolTip(fixedInput
        ? QString("This model only runs at its exported %1×%1 input size.").arg(modelInputSize)
        : QString("Higher resolutions find smaller objects but run slower. Automatic uses the model's own input size; "
                  "if a model fails at a larger size, Z falls back to Automatic and says so in the status."));
    const int current = yoloInputSizeCombo->currentIndex();
    if (current > 0 && model && model->item(current) && !model->item(current)->isEnabled()) {
        yoloInputSizeCombo->setCurrentIndex(0);
        detectionWorkerSettings.yoloInputSize = 0;
    }
}

void MainWindow::setDetectionClasses(const std::vector<std::string>& names, const QString& source, const QString& state) {
    if (!detectionClassList) return;
    {
        const QSignalBlocker blocker(detectionClassList);
        detectionClassList->clear();
        for (size_t id = 0; id < names.size(); ++id) {
            const QString name = QString::fromStdString(names[id]);
            auto* item = new QListWidgetItem(name, detectionClassList);
            item->setData(Qt::UserRole, name);
            item->setToolTip(QString("Class id %1").arg(id));
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Checked);
        }
    }
    const bool canFilter = state.isEmpty() && !names.empty() && yoloModelReady;
    detectionClassList->setEnabled(canFilter);
    detectionClassAll->setEnabled(canFilter);
    detectionClassNone->setEnabled(canFilter);
    if (detectionClassFilterEdit) {
        detectionClassFilterEdit->clear();
        detectionClassFilterEdit->setEnabled(!names.empty());
    }
    if (detectionClassSourceLabel) {
        if (!state.isEmpty()) {
            detectionClassSourceLabel->setText(names.empty() ? state
                : QString("%1 classes (preview). %2").arg(names.size()).arg(state));
        } else if (names.empty()) {
            detectionClassSourceLabel->setText("This model's class count could not be determined; detections are labelled by class number.");
        } else if (source.isEmpty()) {
            detectionClassSourceLabel->setText(QString("%1 classes. This model has no class-name metadata, so they are numbered by class id.").arg(names.size()));
        } else {
            detectionClassSourceLabel->setText(QString("%1 classes, read from %2.").arg(names.size()).arg(source));
        }
    }
    updateClassFilterFromUi();
}

void MainWindow::downloadRecommendedYoloModel() {
    if (!modelDownloadManager || modelDownloadInProgress) return;

    const QUrl modelUrl(QString::fromLatin1(kRecommendedYoloModelUrl));
    const QString modelDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/models";
    QDir().mkpath(modelDir);
    const QString modelPath = modelDir + "/" + QString::fromLatin1(kRecommendedYoloModelFileName);

    modelDownloadFile = std::make_unique<QSaveFile>(modelPath);
    if (!modelDownloadFile->open(QIODevice::WriteOnly)) {
        modelDownloadFile.reset();
        const QString message = "Could not create the downloaded YOLO model file.";
        if (detectionStatusLabel) detectionStatusLabel->setText(message);
        if (statusBar()) statusBar()->showMessage(message, 5000);
        return;
    }
    modelDownloadBytes = 0;
    modelDownloadInProgress = true;

    auto* progress = new QProgressDialog(
        QString("Downloading recommended %1 object model...").arg(QString::fromLatin1(kRecommendedYoloModelName)),
        "Cancel", 0, 100, this);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    progress->setAutoClose(true);
    progress->show();

    QNetworkRequest request(modelUrl);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply* reply = modelDownloadManager->get(request);
    modelDownloadReply = reply;
    modelDownloadProgress = progress;
    connect(progress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
    connect(reply, &QNetworkReply::downloadProgress, progress, [progress](qint64 received, qint64 total) {
        if (total > 0) progress->setValue(static_cast<int>(received * 100 / total));
    });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        drainModelDownload(reply);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, progress, modelPath] {
        progress->deleteLater();
        if (reply != modelDownloadReply.data()) {
            reply->deleteLater();
            return;
        }
        drainModelDownload(reply);
        modelDownloadReply.clear();
        modelDownloadProgress.clear();
        modelDownloadInProgress = false;
        auto downloadedFile = std::move(modelDownloadFile);
        if (reply->error() != QNetworkReply::NoError) {
            const QString message = "Model download failed: " + reply->errorString();
            if (detectionStatusLabel) detectionStatusLabel->setText(message);
            if (statusBar()) statusBar()->showMessage(message, 5000);
            reply->deleteLater();
            return;
        }

        if (!downloadedFile || modelDownloadBytes < kMinimumRecommendedYoloModelBytes) {
            const QString message = QString("The downloaded %1 model was incomplete; the existing model was left unchanged.")
                .arg(QString::fromLatin1(kRecommendedYoloModelName));
            if (detectionStatusLabel) detectionStatusLabel->setText(message);
            if (statusBar()) statusBar()->showMessage(message, 7000);
            reply->deleteLater();
            return;
        }

        if (!downloadedFile->commit()) {
            const QString message = "Could not save the downloaded YOLO model.";
            if (detectionStatusLabel) detectionStatusLabel->setText(message);
            if (statusBar()) statusBar()->showMessage(message, 5000);
            reply->deleteLater();
            return;
        }

        if (detectionStatusLabel) detectionStatusLabel->setText(
                QString("%1 downloaded; loading on the background worker…")
                    .arg(QString::fromLatin1(kRecommendedYoloModelName)));
        beginYoloModelLoad(modelPath);
        reply->deleteLater();
    });
}

void MainWindow::checkForUpdates() {
    checkForUpdates(true);
}

void MainWindow::checkForUpdates(bool interactive) {
    if (!updateCheckManager) return;

    QNetworkRequest request(QUrl(QString::fromLatin1(kLatestReleaseApi)));
    request.setHeader(QNetworkRequest::UserAgentHeader, "Z-VideoEditor/" + QApplication::applicationVersion());
    request.setRawHeader("Accept", "application/vnd.github+json");
    QNetworkReply* reply = updateCheckManager->get(request);

    connect(reply, &QNetworkReply::finished, this, [this, reply, interactive] {
        const auto finish = [reply] { reply->deleteLater(); };
        if (reply->error() != QNetworkReply::NoError) {
            if (interactive) {
                QMessageBox::information(this, "Z Updates", "Could not check for updates right now.\n\n" + reply->errorString());
            }
            finish();
            return;
        }

        const QJsonObject release = QJsonDocument::fromJson(reply->readAll()).object();
        const QString tag = release.value("tag_name").toString();
        const QString releaseUrl = release.value("html_url").toString();
        const auto current = parseSemanticVersion(QApplication::applicationVersion());
        const auto available = parseSemanticVersion(tag);
        if (!current || !available ) {
            if (interactive) {
                QMessageBox::information(this, "Z Updates", "The latest release does not use a supported integer version number.");
            }
            finish();
            return;
        }

        if (!isNewerVersion(*available, *current) ) {

            if (interactive) {
                QMessageBox::information(this, "Z Updates", "Z is up to date (version " + QApplication::applicationVersion() + ").");
            }
            finish();
            return;
        }

        QSettings settings;
        const QString ignoredVersion = settings.value("updates/ignoredVersion").toString();
        if (!interactive && ignoredVersion == tag) {
            finish();
            return;
        }

        if  (isDeveloperBuild(*current)) {
            QMessageBox::information(this, "Z Updates", "You are using a developer build of Z. Updates are not available for developer builds.");
            return;
        }
        
        QMessageBox dialog(this);
        dialog.setWindowTitle("Update Available");
        dialog.setIcon(QMessageBox::Information);
        dialog.setText("Z " + tag + " is available. You are using " + QApplication::applicationVersion() + ".");
        dialog.setInformativeText("Download the new installer from the Z GitHub release page?");
        QPushButton* downloadButton = dialog.addButton("Open Download Page", QMessageBox::AcceptRole);
        QPushButton* laterButton = dialog.addButton("Not Now", QMessageBox::RejectRole);
        Q_UNUSED(laterButton);
        dialog.exec();
        if (dialog.clickedButton() == downloadButton) {
            QDesktopServices::openUrl(QUrl(releaseUrl));
        } else {
            settings.setValue("updates/ignoredVersion", tag);
        }
        finish();
    });
}

void MainWindow::applyEffectsToRenderer(double time, const TimelineTrack* activeTrack, const ProjectClip* activeClip) {
    if (!activeTrack) {
        glWidget->clearFrame();
        glWidget->setDecoderEffects({});
        glWidget->setActiveEffects({});
        glWidget->setClipMasks({}, 0.0);
        glWidget->setLayerMasks({}, 0.0);
        return;
    }
    if (!activeClip) {
        glWidget->setDecoderEffects({});
        glWidget->setActiveEffects({});
        glWidget->setClipMasks({}, 0.0);
        glWidget->setLayerMasks({}, 0.0);
        return;
    }

    activeClipId = QString::fromStdString(activeClip->id);
    activeFilePath = QString::fromStdString(activeClip->filePath);
    const LayerEffectSetup setup = computeLayerEffects(time, *activeTrack, *activeClip);
    glWidget->setPlaybackTime(setup.clipTime);
    glWidget->setClipMasks(activeClip->masks, setup.contentTime);
    // Layer masks are keyed in timeline time.
    glWidget->setLayerMasks(activeTrack->layerMasks, time);
    glWidget->setDecoderEffects(setup.decoderEffects, setup.decoderLayerEffectStart);
    glWidget->setActiveEffects(setup.shaderEffects, setup.layerEffectStart);
}

// The effects of one layer at `time`: the clip's shader effects then its
// track's (from layerEffectStart on), and the decoder-side effects with
// their masks. Decoder settings are applied to the clip's media here.
MainWindow::LayerEffectSetup MainWindow::computeLayerEffects(double time, const TimelineTrack& track, const ProjectClip& clip) {
    LayerEffectSetup setup;
    const TimelineTrack* activeTrack = &track;
    const ProjectClip* activeClip = &clip;
    auto evalParam = [time](const ShaderParameter& p) {
        return p.curve.getKeyframes().empty() ? p.currentVal : p.curve.evaluate(time);
    };
    const std::string mediaId = activeClip->mediaId.empty() ? activeClip->id : activeClip->mediaId;
    // clipTime: seconds into the clip on the timeline (shader animation clock).
    // contentTime: footage seconds from the in-point (masks, effect offsets),
    // so masks stay on the subject when the clip is retimed or reversed.
    const double clipTime = std::clamp(time - activeClip->timelineStart, 0.0, activeClip->sourceDuration);
    const double contentTime = std::clamp(activeClip->timeMap().sourceAt(clipTime) - activeClip->sourceStart, 0.0,
                                          activeClip->sourceSpan());
    const double sourceTime = activeClip->sourceStart + contentTime;
    setup.clipTime = clipTime;
    setup.contentTime = contentTime;

    // "Datamoshing" and "Datamosh Bloom" drive the same per-clip packet
    // engine; when both are present their settings combine (the stronger
    // value of each wins).
    bool datamoshRequested = false;
    bool datamoshBloomRequested = false;
    double iDrop = 0.0, pDup = 0.0, pDrop = 0.0;
    int pDupCount = 1;
    bool smearEnabled = false;
    double frameMerge = 0.0, frameSmear = 0.0, colorBleed = 0.0, lumaBias = 0.0;
    bool xorEnabled = false, orEnabled = false, andEnabled = false, xnorEnabled = false, nandEnabled = false;
    double xorValue = 0.5, xorIntensity = 1.0, orValue = 0.5, orIntensity = 1.0;
    double andValue = 1.0, andIntensity = 1.0, xnorValue = 0.5, xnorIntensity = 1.0;
    double nandValue = 0.5, nandIntensity = 1.0;
    std::vector<AppliedEffect> shaderEffects;
    // Decoder-side effects with their mask references, clip ones first.
    std::vector<AppliedEffect> decoderEffects;
    size_t decoderLayerEffectStart = SIZE_MAX;

    // Clip effects first, then the layer's effects (applied to every clip
    // on the track). Decoder-side effects from either list go to the decoder.
    const auto processEffect = [&](const AppliedEffect& eff, bool layerEffect) {
        // Clip effects start relative to the clip, layer effects to the timeline.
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
            // The GPU receives the evaluated value. Keeping project curves out
            // of this transient copy prevents stale global-time evaluation.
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
        } else if (eff.pluginId == "optical_smear") {
            frameMerge = readParam(0, 0.25);
            frameSmear = readParam(1, 0.1);
            colorBleed = readParam(2, 0.25);
            lumaBias = readParam(3, 0.2);
            smearEnabled = frameMerge > 0.0 || frameSmear > 0.0 || colorBleed > 0.0 || lumaBias > 0.0;
        } else if (eff.pluginId == "cpu_xor") {
            xorValue = readParam(0, 0.5);
            xorIntensity = readParam(1, 1.0);
            xorEnabled = true;
        } else if (eff.pluginId == "cpu_or") {
            orValue = readParam(0, 0.5);
            orIntensity = readParam(1, 1.0);
            orEnabled = true;
        } else if (eff.pluginId == "cpu_and") {
            andValue = readParam(0, 1.0);
            andIntensity = readParam(1, 1.0);
            andEnabled = true;
        } else if (eff.pluginId == "cpu_xnor") {
            xnorValue = readParam(0, 0.5);
            xnorIntensity = readParam(1, 1.0);
            xnorEnabled = true;
        } else if (eff.pluginId == "cpu_nand") {
            nandValue = readParam(0, 0.5);
            nandIntensity = readParam(1, 1.0);
            nandEnabled = true;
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
        // Begin a rolling look-ahead decode immediately, not just after Play
        // is pressed. Packet manipulation is CPU-intensive; warming the
        // bounded frame cache while the clip is paused prevents the first
        // playback seconds from stalling.
        VideoEngine::instance().requestFrameAsync(mediaId, sourceTime);
    }
    if (datamoshEnabled && !VideoEngine::instance().hasDatamoshPacketSource(mediaId)) {
        createDatamoshProxyAsync(*activeClip);
    }
    VideoEngine::instance().setOpticalSmear(mediaId, smearEnabled, frameMerge, frameSmear, colorBleed, lumaBias);
    VideoEngine::instance().setCpuXor(mediaId, xorEnabled, xorValue, xorIntensity);
    VideoEngine::instance().setCpuOr(mediaId, orEnabled, orValue, orIntensity);
    VideoEngine::instance().setCpuAnd(mediaId, andEnabled, andValue, andIntensity);
    VideoEngine::instance().setCpuXnor(mediaId, xnorEnabled, xnorValue, xnorIntensity);
    VideoEngine::instance().setCpuNand(mediaId, nandEnabled, nandValue, nandIntensity);

    // Decoder-side effects are baked into the frame, so the renderer needs the
    // untouched frame to let their masks restrict them.
    const auto decoderEffectActive = [&](const std::string& id) {
        return (id == "datamosh" && datamoshEnabled) || (id == "datamosh_bloom" && datamoshEnabled) ||
            (id == "optical_smear" && smearEnabled) || (id == "cpu_xor" && xorEnabled) ||
            (id == "cpu_or" && orEnabled) || (id == "cpu_and" && andEnabled) ||
            (id == "cpu_xnor" && xnorEnabled) || (id == "cpu_nand" && nandEnabled);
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

void MainWindow::createDatamoshProxyAsync(const ProjectClip& clip) {
    const std::string mediaId = clip.mediaId.empty() ? clip.id : clip.mediaId;
    const QString sourcePath = QString::fromStdString(clip.filePath);
    if (sourcePath.isEmpty() || datamoshProxyInProgress.contains(mediaId)) {
        return;
    }

    // Keep a single encoder job running so a second proxy cannot steal CPU
    // from the current one or make interactive editing unresponsive.
    if (datamoshProxyThread.joinable()) {
        return;
    }

    datamoshProxyInProgress.insert(mediaId);
    auto* progressDialog = new QProgressDialog(
        "Preparing H.264 P-frame Datamosh proxy...", QString(), 0, 100, this);
    progressDialog->setWindowTitle("Preparing Datamosh");
    progressDialog->setWindowModality(Qt::NonModal);
    progressDialog->setCancelButton(nullptr);
    progressDialog->setMinimumDuration(0);
    progressDialog->setAutoClose(false);
    progressDialog->setAutoReset(false);
    progressDialog->setValue(0);
    progressDialog->show();

    const QPointer<MainWindow> window(this);
    const QPointer<QProgressDialog> progress(progressDialog);
    datamoshProxyThread = std::thread([window, progress, mediaId, sourcePath] {
        const QString proxyPath = MediaImporter::transcodeToDatamoshProxy(sourcePath,
            [window, progress](double value) {
                if (!window) return;
                const int percent = std::clamp(static_cast<int>(std::round(value * 100.0)), 0, 100);
                QMetaObject::invokeMethod(window.data(), [window, progress, percent] {
                    if (!window || !progress) return;
                    progress->setLabelText(QString("Preparing H.264 P-frame Datamosh proxy... %1%").arg(percent));
                    progress->setValue(percent);
                }, Qt::QueuedConnection);
            });

        if (!window) return;
        QMetaObject::invokeMethod(window.data(), [window, progress, mediaId, sourcePath, proxyPath] {
            if (!window) return;
            window->datamoshProxyInProgress.erase(mediaId);
            if (progress) {
                progress->hide();
                progress->close();
                progress->deleteLater();
            }

            if (proxyPath.isEmpty() || !VideoEngine::instance().loadVideo(
                    mediaId, sourcePath.toStdString(), proxyPath.toStdString())) {
                if (window->statusBar()) {
                    window->statusBar()->showMessage("Datamosh proxy could not be created; original video is unchanged.", 6000);
                }
            } else {
                bool projectChanged = false;
                for (auto& track : Project::instance().getTracks()) {
                    for (auto& projectClip : track.clips) {
                        const std::string projectMediaId = projectClip.mediaId.empty() ? projectClip.id : projectClip.mediaId;
                        if (projectMediaId == mediaId) {
                            if (!projectChanged) {
                                AppState::instance().pushUndoState();
                                projectChanged = true;
                            }
                            projectClip.datamoshProxyPath = proxyPath.toStdString();
                        }
                    }
                }
                if (window->statusBar()) {
                    window->statusBar()->showMessage("Datamosh proxy ready.", 4000);
                }
                window->onTimelineScrubbed(window->currentPlayhead);
            }

            if (window->datamoshProxyThread.joinable()) {
                window->datamoshProxyThread.join();
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onClipSelected(const QString& clipId) {
    if (clipId.isEmpty()) return;

    const std::string wanted = clipId.toStdString();
    auto& tracks = Project::instance().getTracks();
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        for (int c = 0; c < static_cast<int>(tracks[t].clips.size()); ++c) {
            if (tracks[t].clips[c].id == wanted) {
                selectTrackIndex(t);
                selectClip(t, c);
                return;
            }
        }
    }
}

void MainWindow::onEffectSelected(const QString& targetId) {
    if (AudioTransitions::isAudio(targetId.toStdString())) {
        applyAudioTransitionNearPlayhead(targetId.toStdString());
        return;
    }
    auto* track = currentTrack();
    if (!track) return;
    if (track->type == TimelineTrackType::Audio) return;

    if (auto* plugin = PluginManager::instance().findPlugin(targetId.toStdString())) {
        const QString cat = QString::fromStdString(plugin->category);
        if (cat.startsWith("Transitions", Qt::CaseInsensitive)) {
            int trackIndex = trackControl ? trackControl->getSelectedTrack() : 0;
            if (addTransitionAtCut(trackIndex, currentPlayhead, targetId)) {
                refreshActiveEffectsList();
                syncEffectStackToRenderer();
            }
            return;
        }
    }

    if (layerScope) {
        TimelineTrack* layer = currentLayer();
        if (!layer) {
            if (statusBar()) statusBar()->showMessage("Select a video track first.", 3000);
            return;
        }
        AppState::instance().pushUndoState();
        AppliedEffect effect = createEffectTemplate(targetId);
        effect.startOffset = 0.0;
        inheritEffectMasks(effect, layer->layerEffects, layer->layerMasks, nullptr);
        layer->layerEffects.push_back(std::move(effect));
        refreshActiveEffectsList();
        syncEffectStackToRenderer();
        onTimelineScrubbed(currentPlayhead);
        if (timelinePanel) timelinePanel->update();
        if (activeEffectsList && activeEffectsList->count() > 0) {
            activeEffectsList->setCurrentRow(activeEffectsList->count() - 1);
            onActiveEffectSelected(activeEffectsList->currentItem());
        }
        return;
    }

    ProjectClip* clip = nullptr;
    auto& tracks = Project::instance().getTracks();
    for (auto it = tracks.rbegin(); it != tracks.rend() && !clip; ++it) {
        if (it->type == TimelineTrackType::Audio) continue;
        clip = clipAtTime(*it, currentPlayhead);
    }
    if (!clip) clip = currentClip();
    if (!clip) return;
    selectedClipId = QString::fromStdString(clip->id);

    auto* effects = &clip->effects;
    const bool effectExists = std::any_of(effects->begin(), effects->end(), [&](const AppliedEffect& eff) {
        return QString::fromStdString(eff.pluginId) == targetId;
    });
    std::string addedInstance;
    if (!effectExists || !clip->useClipEffects) {
        AppState::instance().pushUndoState();
        clip->useClipEffects = true;
        if (!effectExists) {
            AppliedEffect effect = createEffectTemplate(targetId);
            effect.startOffset = 0.0;
            inheritEffectMasks(effect, *effects, clip->masks, clip);
            effects->push_back(std::move(effect));
            addedInstance = effects->back().instanceId;
        }
    }

    refreshActiveEffectsList();
    syncEffectStackToRenderer();
    onTimelineScrubbed(currentPlayhead);

    for (int i = 0; i < activeEffectsList->count(); ++i) {
        if (activeEffectsList->item(i)->data(Qt::UserRole).toString() == targetId) {
            activeEffectsList->setCurrentRow(i);
            onActiveEffectSelected(activeEffectsList->item(i));
            break;
        }
    }
    // Apply LUT asks for its .cube right away (as Lumetri's Browse...).
    const ShaderPlugin* added = addedInstance.empty() ? nullptr : PluginManager::instance().findPlugin(targetId.toStdString());
    if (added && added->usesLut) {
        statusBar()->showMessage("Choose a .cube LUT for Apply LUT (later: right-click it in Active Effects > Choose LUT File).", 5000);
        QTimer::singleShot(0, this, [this, addedInstance] { chooseLutFile(addedInstance); });
    }
}

void MainWindow::onActiveEffectSelected(QListWidgetItem* item) {
    if (!item || Project::instance().getTracks().empty()) return;

    const QString effectId = item->data(Qt::UserRole).toString();
    const std::string instanceId = item->data(Qt::UserRole + 1).toString().toStdString();
    auto* effects = activeEffects();
    if (!effects) return;
    for (auto& eff : *effects) {
        const bool match = instanceId.empty() ? QString::fromStdString(eff.pluginId) == effectId
                                              : eff.instanceId == instanceId;
        if (match) {
            inspectorPanel->loadEffect(effectId, eff.parameters, currentPlayhead);
            syncEffectStackToRenderer();
            return;
        }
    }
}

void MainWindow::removeSelectedEffect() {
    if (!activeEffectsList || !activeEffectsList->currentItem()) return;
    if (Project::instance().getTracks().empty()) return;

    const QString effectId = activeEffectsList->currentItem()->data(Qt::UserRole).toString();
    const std::string instanceId = activeEffectsList->currentItem()->data(Qt::UserRole + 1).toString().toStdString();
    auto* effects = activeEffects();
    if (!effects) return;
    AppState::instance().pushUndoState();
    auto it = std::remove_if(effects->begin(), effects->end(), [&](const AppliedEffect& eff) {
        return instanceId.empty() ? QString::fromStdString(eff.pluginId) == effectId : eff.instanceId == instanceId;
    });
    if (it != effects->end()) {
        effects->erase(it, effects->end());
        inspectorPanel->clearInspector();
        refreshActiveEffectsList();
        syncEffectStackToRenderer();
        timelinePanel->update();
        onTimelineScrubbed(currentPlayhead);
    }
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

// The layer being edited: the track of the selected clip, else the selected
// video track.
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

QString MainWindow::effectIdForDisplayName(const QString& displayName) const {
    if (displayName == "VHS Degradation") return "vhs";
    if (displayName == "CRT Simulation") return "crt";
    if (displayName == "Circuit Bent Camera") return "bent";
    if (displayName == "Feedback Loop") return "feedback";
    if (displayName == "XOR Blend") return "xor";
    for (const auto& builtin : BuiltinEffects::all()) {
        if (displayName == QString::fromUtf8(builtin.name)) return QString::fromUtf8(builtin.id);
    }
    // Names used by earlier versions.
    if (displayName == "Legacy CPU XOR") return "cpu_xor";
    if (displayName == "Legacy CPU OR") return "cpu_or";
    if (displayName == "Legacy CPU AND") return "cpu_and";
    if (displayName == "Legacy CPU XNOR") return "cpu_xnor";
    if (displayName == "Legacy CPU NAND") return "cpu_nand";
    if (displayName == "Datamosh (CPU)") return "datamosh";
    if (displayName == "Milkdrop Visualizer") return "milkdrop";

    const auto& plugins = PluginManager::instance().getPlugins();
    for (const auto& plugin : plugins) {
        if (QString::fromStdString(plugin.name) == displayName) {
            return QString::fromStdString(plugin.id);
        }
    }
    return displayName;
}

bool MainWindow::trackHasEffect(const TimelineTrack& track, const QString& effectId) const {
    for (const auto& eff : track.effects) {
        if (QString::fromStdString(eff.pluginId) == effectId) {
            return true;
        }
    }
    return false;
}

AppliedEffect MainWindow::createEffectTemplate(const QString& effectId) const {
    AppliedEffect effect;
    effect.instanceId = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    effect.pluginId = effectId.toStdString();
    if (effectId == "datamosh") {
        auto make = [](const std::string& name, const std::string& label, double minV, double maxV, double defV, bool isBool = false) {
            return ShaderParameter{name, label, minV, maxV, defV, defV, isBool, AnimationCurve(defV)};
        };
        effect.parameters = {
            make("iDrop", "Remove I-Frames", 0.0, 1.0, 0.0, true),
            make("pDup", "P-Frame Repeat Chance", 0.0, 1.0, 0.0),
            make("pDupCount", "P-Frame Repeat Count", 1.0, 20.0, 1.0),
            make("pDrop", "P-Frame Drop Chance", 0.0, 1.0, 0.0)
        };
    } else if (effectId == "datamosh_bloom") {
        auto make = [](const std::string& name, const std::string& label, double minV, double maxV, double defV, bool isBool = false) {
            return ShaderParameter{name, label, minV, maxV, defV, defV, isBool, AnimationCurve(defV)};
        };
        // Order matters: applyEffectsToRenderer reads these by index.
        effect.parameters = {
            make("bloomChance", "Bloom Chance", 0.0, 1.0, 0.25),
            make("bloomLength", "Bloom Length (frames)", 2.0, 60.0, 8.0),
            make("meltThroughKeyframes", "Melt Through Keyframes", 0.0, 1.0, 1.0, true)
        };
    } else if (effectId == "optical_smear") {
        auto make = [](const std::string& name, const std::string& label, double minV, double maxV, double defV, bool isBool = false) {
            return ShaderParameter{name, label, minV, maxV, defV, defV, isBool, AnimationCurve(defV)};
        };
        effect.parameters = {
            make("frameMerge", "Frame Merge", 0.0, 1.0, 0.25),
            make("frameSmear", "Frame Smear", 0.0, 1.0, 0.1),
            make("colorBleed", "Color Bleed", 0.0, 1.0, 0.25),
            make("lumaBias", "Luma Bias", 0.0, 1.0, 0.2)
        };
    } else if (effectId == "cpu_xor") {
        auto make = [](const std::string& name, const std::string& label, double minV, double maxV, double defV, bool isBool = false) {
            return ShaderParameter{name, label, minV, maxV, defV, defV, isBool, AnimationCurve(defV)};
        };
        effect.parameters = {
            make("xorValue", "XOR Bitmask", 0.0, 1.0, 0.5),
            make("intensity", "XOR Blend", 0.0, 1.0, 1.0)
        };
    } else if (effectId == "cpu_or") {
        auto make = [](const std::string& name, const std::string& label, double minV, double maxV, double defV, bool isBool = false) {
            return ShaderParameter{name, label, minV, maxV, defV, defV, isBool, AnimationCurve(defV)};
        };
        effect.parameters = {
            make("orValue", "OR Bitmask", 0.0, 1.0, 0.5),
            make("intensity", "OR Blend", 0.0, 1.0, 1.0)
        };
    } else if (effectId == "cpu_and") {
        auto make = [](const std::string& name, const std::string& label, double minV, double maxV, double defV, bool isBool = false) {
            return ShaderParameter{name, label, minV, maxV, defV, defV, isBool, AnimationCurve(defV)};
        };
        effect.parameters = {
            make("andValue", "AND Bitmask", 0.0, 1.0, 1.0),
            make("intensity", "AND Blend", 0.0, 1.0, 1.0)
        };
    } else if (effectId == "cpu_xnor") {
        auto make = [](const std::string& name, const std::string& label, double minV, double maxV, double defV, bool isBool = false) {
            return ShaderParameter{name, label, minV, maxV, defV, defV, isBool, AnimationCurve(defV)};
        };
        effect.parameters = {
            make("xnorValue", "XNOR Bitmask", 0.0, 1.0, 0.5),
            make("intensity", "XNOR Blend", 0.0, 1.0, 1.0)
        };
    } else if (effectId == "cpu_nand") {
        auto make = [](const std::string& name, const std::string& label, double minV, double maxV, double defV, bool isBool = false) {
            return ShaderParameter{name, label, minV, maxV, defV, defV, isBool, AnimationCurve(defV)};
        };
        effect.parameters = {
            make("nandValue", "NAND Bitmask", 0.0, 1.0, 0.5),
            make("intensity", "NAND Blend", 0.0, 1.0, 1.0)
        };
    } else {
        auto* plugin = PluginManager::instance().findPlugin(effectId.toStdString());
        if (plugin) {
            effect.pluginId = plugin->id;
            effect.parameters = plugin->parameters;
        } else {
        }
    }
    return effect;
}

bool MainWindow::addTransitionAtCut(int trackIndex, double dropTime, const QString& pluginId) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return false;
    auto& track = tracks[trackIndex];
    if (track.clips.size() < 2) return false;
    // Audio transitions (crossfades) go on audio tracks, video transitions on video tracks.
    const bool audioTransition = AudioTransitions::isAudio(pluginId.toStdString());
    if (audioTransition != (track.type == TimelineTrackType::Audio)) return false;
    // A crossfade needs the two clips to touch (it plays their handles).
    const double pairTolerance = audioTransition ? 1e-3 : 0.35;

    double bestDist = 0.6;
    double cutPoint = dropTime;

    for (const auto& c : track.clips) {
        const double clipStart = c.timelineStart;
        const double clipEnd = c.timelineStart + c.sourceDuration;
        double distStart = std::abs(clipStart - dropTime);
        if (distStart < bestDist) {
            bestDist = distStart;
            cutPoint = clipStart;
        }
        double distEnd = std::abs(clipEnd - dropTime);
        if (distEnd < bestDist) {
            bestDist = distEnd;
            cutPoint = clipEnd;
        }
    }

    const ProjectClip* leftClip = nullptr;
    const ProjectClip* rightClip = nullptr;
    double bestPairDist = std::numeric_limits<double>::max();

    for (const auto& l : track.clips) {
        const double lEnd = l.timelineStart + l.sourceDuration;
        for (const auto& r : track.clips) {
            if (l.id == r.id) continue;
            const double gap = std::abs(lEnd - r.timelineStart);
            if (gap > pairTolerance) continue;

            const double pairCut = r.timelineStart;
            const double pairDist = std::abs(pairCut - cutPoint);
            if (pairDist < bestPairDist) {
                bestPairDist = pairDist;
                leftClip = &l;
                rightClip = &r;
                cutPoint = pairCut;
            }
        }
    }

    if (!leftClip || !rightClip) {
        return false;
    }

    AppState::instance().pushUndoState();
    ProjectTransition trans;
    trans.id = "trans_" + std::to_string(QDateTime::currentMSecsSinceEpoch()) + "_" + std::to_string(rand());
    trans.pluginId = pluginId.toStdString();
    trans.leftClipId = leftClip->id;
    trans.rightClipId = rightClip->id;
    const auto* codecInfo = BuiltinTransitions::find(trans.pluginId);
    trans.duration = codecInfo ? codecInfo->defaultDuration : (audioTransition ? AudioTransitions::kDefaultDuration : 1.0);
    // Never longer than the clips allow on either side of the cut.
    trans.duration = std::max(0.1, std::min({trans.duration, leftClip->sourceDuration * 2.0, rightClip->sourceDuration * 2.0}));
    trans.cutTime = cutPoint;
    trans.alignment = "center";

    auto* plugin = PluginManager::instance().findPlugin(trans.pluginId);
    if (plugin) {
        trans.parameters = plugin->parameters;
    }

    track.transitions.erase(std::remove_if(track.transitions.begin(), track.transitions.end(),
        [&](const ProjectTransition& t) { return std::abs(t.cutTime - cutPoint) < 0.3; }), track.transitions.end());

    track.transitions.push_back(trans);
    updateTransitionStatusLabels();
    timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
    return true;
}

std::vector<std::pair<std::string, float>> MainWindow::transitionUniformValues(const ProjectTransition& transition) const {
    // The plugin's current parameter list is authoritative (shaders may have
    // gained or renamed parameters since the project was saved); stored
    // values are used where the names match, defaults otherwise.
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
    // Each side's footage comes through its clip's time map: the window's
    // source range, the average speed across it and the direction.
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

    codecTransitionPool.setMaxThreadCount(1); // one FFmpeg render at a time
    const QPointer<MainWindow> window(this);
    const auto cancel = state.cancel;
    const std::string mediaId = state.mediaId;
    codecTransitionPool.start([window, request, key, cancel, mediaId] {
        auto lastReport = std::make_shared<qint64>(0);
        const auto progress = [window, key, lastReport](double value, const QString& stage) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - *lastReport < 150 && value < 1.0) return;
            *lastReport = now;
            QMetaObject::invokeMethod(qApp, [window, key, value, stage] {
                if (!window) return;
                const auto it = window->codecTransitions.find(key);
                if (it == window->codecTransitions.end() || it->second.stage != CodecTransitionState::Stage::Rendering) return;
                it->second.progress = value;
                it->second.stageText = stage;
                window->updateTransitionStatusLabels();
            }, Qt::QueuedConnection);
        };
        DatamoshTransition::Result result = DatamoshTransition::render(request, progress, cancel.get());
        if (result.ok && !VideoEngine::instance().loadVideo(mediaId, result.path.toStdString())) {
            result.ok = false;
            result.error = "The rendered transition could not be opened.";
        }
        if (result.ok) {
            qInfo().noquote() << "[Transitions] Datamosh rendered:" << result.path << result.frames << "frames,"
                              << result.droppedPackets << "dropped," << result.repeatedPackets << "repeated packets";
        } else if (!result.cancelled) {
            qWarning().noquote() << "[Transitions] Datamosh render failed:" << result.error;
        }
        QMetaObject::invokeMethod(qApp, [window, key, result] {
            if (!window) return;
            const auto it = window->codecTransitions.find(key);
            if (it == window->codecTransitions.end()) return;
            if (result.cancelled) {
                window->codecTransitions.erase(it);
            } else {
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
    // Preview inside the transition while editing.
    if (currentPlayhead < original.cutTime - original.duration / 2.0 || currentPlayhead >= original.cutTime + original.duration / 2.0) {
        onTimelineScrubbed(original.cutTime);
    }

    QDialog dialog(this);
    dialog.setWindowTitle("Transition Properties");
    dialog.setMinimumWidth(420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout();
    layout->addLayout(form);
    auto* typeCombo = new QComboBox(&dialog);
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
    auto* durationSpin = new QDoubleSpinBox(&dialog);
    durationSpin->setRange(0.1, 10.0);
    durationSpin->setDecimals(2);
    durationSpin->setSingleStep(0.1);
    durationSpin->setSuffix(" s");
    durationSpin->setValue(original.duration);
    form->addRow("Duration:", durationSpin);
    auto* description = new QLabel(&dialog);
    description->setWordWrap(true);
    description->setStyleSheet("color: #918B92; font-size: 10px;");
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
    // Builds one control per parameter of the selected transition type.
    std::function<void()> rebuildParams;
    rebuildParams = [&, refreshPreview]() {
        while (QLayoutItem* item = paramsForm->takeAt(0)) {
            if (QWidget* widget = item->widget()) widget->deleteLater();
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
        // Stored values by name; parameters the type doesn't have are dropped.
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
                auto* spin = new QDoubleSpinBox(paramsHost);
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
    // One undo step holding the state from before the dialog.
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
                // Render as soon as the transition exists (or changes), not
                // only when the playhead reaches it.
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
    // Every datamosh transition must be rendered before export starts, so
    // the export shows exactly what the preview shows.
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
                    // Retry once for the export (the source may be back).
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
        QProgressDialog dialog("Rendering datamosh transitions for export…", "Cancel Export", 0, static_cast<int>(keys.size()) * 100, this);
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
    // The tracked-subject mask is the clip's own and is applied by the shader
    // pass, so it limits shader effects of a clip, not decoder or layer effects.
    return !owner.layer && owner.clip && !BuiltinEffects::isDecoderEffect(effect.pluginId);
}

void MainWindow::ensureTrackedSubjectRefs(ProjectClip& clip) {
    const bool anyTracked = std::any_of(clip.effects.begin(), clip.effects.end(), [](const AppliedEffect& effect) {
        return EffectMasks::findRef(effect, EffectMasks::kTrackedSubjects) != nullptr;
    });
    if (anyTracked) return;
    // As before references existed: turning the subject mask on limits every
    // shader effect of the clip. Each one can be changed in Active Effects.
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
        // Shown as the subjects the effect actually covers after Detect's Invert.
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
        // Several masks: shown as they are; edit them in the Masks panel.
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

    // Rebuild only when something changed, and never under an open popup
    // (mask edits and playback refresh these rows often).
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
    refreshMotionPanel();
    if (!activeEffectsList) {
        refreshCustomMaskList();
        return;
    }

    QString selectedInstance;
    if (activeEffectsList->currentItem()) {
        selectedInstance = activeEffectsList->currentItem()->data(Qt::UserRole + 1).toString();
    }

    activeEffectsList->clear();

    const auto* effects = activeEffects();
    const MaskOwner owner = currentMaskOwner();
    if (!effects || !owner) {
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

        // Each row: the effect, and where it applies (the clip, a mask, the
        // tracked subjects or the whole layer) as a dropdown.
        auto* row = new QWidget(activeEffectsList);
        row->setObjectName("activeEffectRow");
        row->setAttribute(Qt::WA_TranslucentBackground);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(6, 2, 4, 2);
        layout->setSpacing(6);
        auto* label = new QLabel(name, row);
        label->setObjectName("activeEffectName");
        // Transparent so the selected row's highlight shows behind the name.
        label->setStyleSheet("background: transparent;");
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        label->setMinimumWidth(40);
        label->setToolTip(eff.name.empty() ? name + "\nRight-click to rename"
                                           : QString("%1 (%2)\nRight-click to rename").arg(name, effectDisplayNameForId(id)));
        auto* combo = new QComboBox(row);
        combo->setObjectName("effectAppliesTo");
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(10);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setFocusPolicy(Qt::StrongFocus);
        layout->addWidget(label, 2);
        layout->addWidget(combo, 3);
        populateEffectRegionCombo(combo, eff, owner);
        // Apply after the combo's signal returns: the change rebuilds this list.
        connect(combo, qOverload<int>(&QComboBox::activated), this, [this, combo, instanceId](int) {
            const QString key = combo->currentData().toString();
            QMetaObject::invokeMethod(this, [this, instanceId, key] { setEffectRegion(instanceId, key); },
                Qt::QueuedConnection);
        });
        item->setSizeHint(QSize(row->sizeHint().width(), std::max(row->sizeHint().height(), 28)));
        activeEffectsList->setItemWidget(item, row);
        if (!selectedInstance.isEmpty() && instanceId == selectedInstance) {
            restoreRow = activeEffectsList->count() - 1;
        }
    }

    if (restoreRow >= 0) {
        activeEffectsList->setCurrentRow(restoreRow);
    }
    refreshCustomMaskList();
    refreshDetectionMaskTargets();
}

void MainWindow::setEffectRegion(const QString& instanceId, const QString& key) {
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
        // Stored relative to Detect's Invert so the choice is what is seen.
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
    // Clip masks do not exist on the layer; the effect covers everything.
    effect.maskRefs.clear();
    // Clip effects start on the clip's footage, layer effects on the timeline.
    effect.startOffset = effect.startOffset > 1e-9 ? clip->timelineAtContent(effect.startOffset) : 0.0;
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
    // Layer effects start on the timeline; clip effects on the clip's footage.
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

void MainWindow::syncEffectStackToRenderer() {
    std::vector<AppliedEffect> customPlugins;
    const ProjectClip* clip = currentClip();
    if (!clip) {
        glWidget->setActiveEffects(customPlugins);
        return;
    }
    const auto& effects = clip->effects;
    for (const auto& eff : effects) {
        if (eff.pluginId == "object_mask") {
            continue;
        }
        if (auto* pluginMeta = PluginManager::instance().findPlugin(eff.pluginId)) {
            const QString cat = QString::fromStdString(pluginMeta->category);
            if (cat.startsWith("Transitions", Qt::CaseInsensitive)) {
                continue;
            }
        }

        if (!BuiltinEffects::isDecoderEffect(eff.pluginId)) {
            customPlugins.push_back(eff);
        }
    }
    glWidget->setActiveEffects(customPlugins);
}

void MainWindow::onParameterChanged(const QString& effectId, const QString& paramName, double value) {
    auto* effects = activeEffects();
    if (!effects) return;

    for (auto& eff : *effects) {
        if (QString::fromStdString(eff.pluginId) == effectId) {
            for (auto& param : eff.parameters) {
                if (QString::fromStdString(param.name) == paramName) {
                    // Parameter edits were not recorded, so Undo skipped back
                    // past them (and past anything else since the last step).
                    // A slider drag sends many changes: one undo step per
                    // parameter until it rests for 1.5 s.
                    const QString undoKey = effectId + QLatin1Char('/') + paramName;
                    if (undoKey != lastParameterUndoKey || !lastParameterUndoClock.isValid() ||
                        lastParameterUndoClock.elapsed() > 1500) {
                        AppState::instance().pushUndoState();
                    }
                    lastParameterUndoKey = undoKey;
                    lastParameterUndoClock.restart();
                    param.currentVal = value;
                    param.curve.setDefaultValue(value);
                    if (!param.curve.getKeyframes().empty()) {
                        param.curve.insertKeyframe(currentPlayhead, value);
                        if (timelinePanel) timelinePanel->update(); 
                    }
                    AppState::instance().notifyStateChanged();
                    if (inspectorPanel) {
                        inspectorPanel->syncParameters(eff.parameters);
                    }
                    syncEffectStackToRenderer();
                    onTimelineScrubbed(currentPlayhead);
                    return;
                }
            }
        }
    }
}

void MainWindow::exportVideo() {
    if (detectionScanInProgress && liveDetectEnabled) {
        statusBar()->showMessage("Finish or cancel the scan before exporting with live detection.", 5000);
        return;
    }
    if (!prepareCodecTransitionsForExport()) return;
    // Exports run the GPU and encoder hard; snapshot unsaved work first.
    runAutosave(QStringLiteral("export"));
    // The exporter looks the clip up in the decoder (fps, native size): pass
    // its media id. Clip ids differ from media ids after a split or in
    // projects with several clips of one file, and the lookup used to fail
    // (falling back to 30 fps and the preview's last frame size).
    QString exportMediaId = activeClipId;
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& clip : track.clips) {
            if (QString::fromStdString(clip.id) == activeClipId && !clip.mediaId.empty()) {
                exportMediaId = QString::fromStdString(clip.mediaId);
            }
        }
    }
    MediaExporter::exportVideo(
        this,
        exportMediaId,
        activeFilePath,
        glWidget,
        [this](double time) { this->prepareExportFrame(time); },
        [this]() { this->togglePlayback(); },
        isPlaying,
        markIn,
        markOut,
        sequenceFrameSize(),
        sequenceFrameRate()
    );
}

void MainWindow::runExportDetection() {
    const QString clipId = latestDetectionFrameClipId;
    const double sourceTime = latestDetectionFrameSourceTime;
    const bool resetTracking = clipId != detectionWorkerTrackClipId ||
        detectionWorkerTrackSourceTime < 0.0 ||
        sourceTime + 0.001 < detectionWorkerTrackSourceTime ||
        sourceTime - detectionWorkerTrackSourceTime > 3.0;
    detectionWorkerTrackClipId = clipId;
    detectionWorkerTrackSourceTime = sourceTime;
    auto promise = std::make_shared<std::promise<DetectionWorkerResult>>();
    auto future = promise->get_future();
    detectionWorker->requestFrameDetection(latestDetectionFrame, clipId.toStdString(), sourceTime,
        currentDetectionSettings(), resetTracking, ++detectionGeneration,
        [promise](DetectionWorkerResult&& result) { promise->set_value(std::move(result)); });
    if (future.wait_for(std::chrono::seconds(30)) == std::future_status::ready) {
        try {
            DetectionWorkerResult result = future.get();
            if (result.success) {
                applyDetectionResults(std::move(result.detections), clipId, sourceTime, result.width, result.height);
            }
        } catch (const std::future_error&) {
            // Job was dropped (worker stopping); keep the previous detections.
        }
    }
}

void MainWindow::prepareExportFrame(double time) {
    onTimelineScrubbed(time);

    // Live detection is throttled and asynchronous for preview. An export must
    // instead detect every rendered frame and wait for the answer, otherwise the
    // mask lags behind or skips frames.
    const bool hasPrecomputed = displayingScan && detectionSourceClipId == latestDetectionFrameClipId;
    if (detectionWorker && liveDetectEnabled && !hasPrecomputed &&
        latestDetectionFrame && !latestDetectionFrameClipId.isEmpty()) {
        // Adaptive stride: when detection is slower than ~40 ms, run it every Nth
        // frame and hold the previous boxes in between instead of stalling export.
        static double lastExportTime = -1.0;
        static int framesSinceDetect = 1 << 20;
        static double avgDetectMs = 0.0;
        if (time <= lastExportTime) {
            framesSinceDetect = 1 << 20;
            avgDetectMs = 0.0;
        }
        lastExportTime = time;
        const int stride = std::clamp(static_cast<int>(std::ceil(avgDetectMs / 40.0)), 1, 30);
        ++framesSinceDetect;
        if (framesSinceDetect >= stride) {
            framesSinceDetect = 0;
            QElapsedTimer detectTimer;
            detectTimer.start();
            runExportDetection();
            const double ms = detectTimer.nsecsElapsed() / 1.0e6;
            avgDetectMs = avgDetectMs <= 0.0 ? ms : avgDetectMs * 0.7 + ms * 0.3;
        }
    }

    // Mask construction is normally offloaded to keep preview playback fluid.
    // Export instead builds it deterministically for the just-selected tracked
    // objects, ensuring no stale asynchronous mask reaches the output frame.
    if (!glWidget || !applyMaskCheck || !applyMaskCheck->isChecked()) return;
    if (displayingScan && currentDetections.empty()) {
        glWidget->setMaskData(1, 1, std::vector<uint8_t>{0});
        return;
    }
    if (currentDetections.empty() || currentDetectionFrameWidth <= 0 || currentDetectionFrameHeight <= 0) {
        glWidget->setMaskData(0, 0, {});
        return;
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

// Feather, padding and border width are source pixels. Live detection can run
// on a reduced preview frame, so scale them to the frame the detections (and
// the mask) use: preview and export then draw the same geometry.
float MainWindow::trackedMaskScale() {
    const ProjectClip* clip = detectionClip(detectionSourceClipId);
    if (!clip || currentDetectionFrameHeight <= 0) return 1.0f;
    int sourceWidth = 0;
    int sourceHeight = 0;
    const std::string mediaId = clip->mediaId.empty() ? clip->id : clip->mediaId;
    if (!VideoEngine::instance().getVideoSize(mediaId, sourceWidth, sourceHeight) || sourceHeight <= 0) return 1.0f;
    return static_cast<float>(currentDetectionFrameHeight) / static_cast<float>(sourceHeight);
}

// Border width only shapes the two border styles.
void MainWindow::updateTrackedMaskControls() {
    if (!detectionShapeCombo || !maskOutlineWidthSlider) return;
    const auto shape = static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt());
    const bool border = shape == DetectionShape::Outline || shape == DetectionShape::EspLine;
    maskOutlineWidthSlider->setEnabled(border);
    maskOutlineWidthSlider->setToolTip(border
        ? QStringLiteral("Width of the solid border, in source pixels. Feather softens both sides of it.")
        : QStringLiteral("Only used by Box border and Box border + tracer."));
}
