#include "mainwindow.h"
#include <QAbstractButton>
#include "ui/launchscreen.h"
#include "core/project.h"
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
    glWidget = new GLWidget(centerWidget);
    centerLayout->addWidget(glWidget, 1);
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

    timecodeLabel = new QLabel("00:00:00.00", transportWidget);
    timecodeLabel->setStyleSheet("font-family: 'JetBrains Mono', monospace; font-size: 12px; font-weight: bold; color: #FF72AA; background: #08080A; padding: 3px 8px; border: 1px solid #4E4E58; border-radius: 3px; min-width: 95px;");
    timecodeLabel->setAlignment(Qt::AlignCenter);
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
    connect(stepBackBtn, &QPushButton::clicked, this, [this]() {
        double newTime = std::max(0.0, currentPlayhead - (1.0 / 30.0));
        onTimelineScrubbed(newTime);
    });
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
    connect(stepFwdBtn, &QPushButton::clicked, this, [this]() {
        double newTime = std::min(Project::instance().getDuration(), currentPlayhead + (1.0 / 30.0));
        onTimelineScrubbed(newTime);
    });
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
    if (!timecodeLabel) return;
    int totalMs = static_cast<int>(std::max(0.0, time) * 1000.0);
    int hours = totalMs / 3600000;
    int mins = (totalMs % 3600000) / 60000;
    int secs = (totalMs % 60000) / 1000;
    int frames = static_cast<int>((time - std::floor(time)) * 30.0);
    if (timecodeFormat == 1) {
        timecodeLabel->setText(QString("%1:%2.%3")
            .arg(totalMs / 60000, 2, 10, QChar('0'))
            .arg(secs, 2, 10, QChar('0'))
            .arg(totalMs % 1000, 3, 10, QChar('0')));
    } else if (timecodeFormat == 2) {
        timecodeLabel->setText(QString("%1 s").arg(std::max(0.0, time), 0, 'f', 3));
    } else {
        timecodeLabel->setText(QString("%1:%2:%3:%4")
            .arg(hours, 2, 10, QChar('0'))
            .arg(mins, 2, 10, QChar('0'))
            .arg(secs, 2, 10, QChar('0'))
            .arg(frames, 2, 10, QChar('0')));
    }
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
    connect(undoAct, &QAction::triggered, this, [this]() {
        if (AppState::instance().undo()) {
            syncSelectionAfterModelChange();
            updateTransitionStatusLabels();
            refreshTrackList();
            refreshActiveEffectsList();
            if (timelinePanel) timelinePanel->update();
            onTimelineScrubbed(currentPlayhead);
            statusBar()->showMessage("Undo performed.", 2000);
            updateStatusBar();
        }
    });

    redoAct = new QAction("Redo", this);
    connect(redoAct, &QAction::triggered, this, [this]() {
        if (AppState::instance().redo()) {
            syncSelectionAfterModelChange();
            updateTransitionStatusLabels();
            refreshTrackList();
            refreshActiveEffectsList();
            if (timelinePanel) timelinePanel->update();
            onTimelineScrubbed(currentPlayhead);
            statusBar()->showMessage("Redo performed.", 2000);
            updateStatusBar();
        }
    });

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
    connect(stepFwdAct, &QAction::triggered, this, [this]() {
        double newTime = std::min(Project::instance().getDuration(), currentPlayhead + (1.0 / 30.0));
        onTimelineScrubbed(newTime);
    });

    stepBackAct = new QAction("Step Backward 1 Frame", this);
    connect(stepBackAct, &QAction::triggered, this, [this]() {
        double newTime = std::max(0.0, currentPlayhead - (1.0 / 30.0));
        onTimelineScrubbed(newTime);
    });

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
    for (QAction* action : {cutSelectionAct, copyAct, pasteAct, duplicateAct, selectAllAct, deselectAct,
                            nudgeLeftAct, nudgeRightAct, linkAct, unlinkAct}) {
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
    refreshShortcutHints();
}

void MainWindow::createMenus() {
    QMenu* fileMenu = menuBar()->addMenu("&File");
    fileMenu->addAction(importAct);
    fileMenu->addAction(openAct);
    fileMenu->addAction(saveAct);
    fileMenu->addAction(saveAsAct);
    fileMenu->addAction(exportAct);
    fileMenu->addSeparator();
    fileMenu->addAction("Exit", this, &QWidget::close);

    QMenu* editMenu = menuBar()->addMenu("&Edit");
    editMenu->addAction(undoAct);
    editMenu->addAction(redoAct);
    editMenu->addSeparator();
    editMenu->addAction(cutSelectionAct);
    editMenu->addAction(copyAct);
    editMenu->addAction(pasteAct);
    editMenu->addAction(duplicateAct);
    editMenu->addAction(deleteAct);
    editMenu->addSeparator();
    editMenu->addAction(cutAct);
    editMenu->addAction(nudgeLeftAct);
    editMenu->addAction(nudgeRightAct);
    editMenu->addSeparator();
    editMenu->addAction(linkAct);
    editMenu->addAction(unlinkAct);
    editMenu->addSeparator();
    editMenu->addAction(selectAllAct);
    editMenu->addAction(deselectAct);
    editMenu->addSeparator();
    editMenu->addAction(prefAct);

    QMenu* playbackMenu = menuBar()->addMenu("&Playback");
    playbackMenu->addAction(playPauseAct);
    playbackMenu->addAction(stepBackAct);
    playbackMenu->addAction(stepFwdAct);
    playbackMenu->addAction(jumpStartAct);
    playbackMenu->addAction(jumpEndAct);
    playbackMenu->addSeparator();
    playbackMenu->addAction(markInAct);
    playbackMenu->addAction(markOutAct);
    playbackMenu->addAction(clearInOutAct);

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
        if (mediaPool) mediaPool->clearMedia();
    }
    refreshCustomMaskList();
}

namespace {
// Numbered because list order is the combination order.
QString maskListLabel(const ClipMask& mask, int number) {
    const QString mode = mask.mode == MaskMode::Add ? "Add" :
        mask.mode == MaskMode::Subtract ? "Subtract" :
        mask.mode == MaskMode::Intersect ? "Intersect" : "Difference";
    QString text = QString("%1. %2   %3").arg(number).arg(QString::fromStdString(mask.name), mode);
    if (mask.inverted) text += " · inv";
    if (mask.maskSourceClip) text += mask.excludeRegion ? " · remove" : " · cut out";
    else if (mask.excludeRegion) text += " · fx off";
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
                const QString text = maskListLabel(mask, ++number);
                auto* item = new QListWidgetItem(text, customMaskList);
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
    return std::clamp(currentPlayhead - clip.timelineStart, 0.0, clip.sourceDuration);
}

std::string MainWindow::uniqueMaskId(const MaskOwner& owner) const {
    int number = static_cast<int>(owner.masks->size()) + 1;
    std::string id;
    do {
        id = owner.idBase + "_" + std::to_string(number++);
    } while (std::any_of(owner.masks->begin(), owner.masks->end(), [&id](const ClipMask& mask) { return mask.id == id; }));
    return id;
}

void MainWindow::addMaskToOwner(MaskOwner& owner, ClipMask mask, const QString& message) {
    const QString id = QString::fromStdString(mask.id);
    AppState::instance().pushUndoState();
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
        if (customMaskTargetCombo) {
            customMaskTargetCombo->setCurrentIndex(selectedMask->maskSourceClip
                ? (selectedMask->excludeRegion ? 3 : 2)
                : (selectedMask->targetEffectIds.empty() ? 0 : 1));
        }
        if (customMaskEffectActionCombo) {
            customMaskEffectActionCombo->setCurrentIndex(
                !selectedMask->maskSourceClip && selectedMask->excludeRegion ? 1 : 0);
        }
        // "Inside mask" only applies to effect targets.
        if (customMaskEffectActionRow) customMaskEffectActionRow->setVisible(!selectedMask->maskSourceClip);
        if (customMaskEffectTargets) {
            const QSignalBlocker blocker(customMaskEffectTargets);
            customMaskEffectTargets->clear();
            for (const auto& effect : *owner.effects) {
                auto* item = new QListWidgetItem(customMaskEffectTargets);
                const std::string instanceId = effect.instanceId.empty() ? effect.pluginId : effect.instanceId;
                // Two instances of one effect need telling apart; one does not.
                const auto sameEffect = std::count_if(owner.effects->begin(), owner.effects->end(),
                    [&effect](const AppliedEffect& other) { return other.pluginId == effect.pluginId; });
                QString label = effectDisplayNameForId(QString::fromStdString(effect.pluginId));
                if (sameEffect > 1) {
                    label += QString(" #%1").arg(customMaskEffectTargets->count());
                }
                item->setText(label);
                item->setData(Qt::UserRole, QString::fromStdString(instanceId));
                const auto& targets = selectedMask->targetEffectIds;
                const bool applies = std::find(targets.begin(), targets.end(), instanceId) != targets.end() ||
                    std::find(targets.begin(), targets.end(), effect.pluginId) != targets.end();
                item->setSelected(applies);
            }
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
        latestDetectionFrameSourceTime <= clip->sourceStart + clip->sourceDuration + 0.001;
    const auto tracedPoints = MaskGenerator::traceObjectOutline(
        frameMatches ? *latestDetectionFrame : emptyFrame, selectedBox, &usedComputerVision);
    if (tracedPoints.size() < 3) {
        if (statusBar()) statusBar()->showMessage("Could not trace an outline for this detection.", 3000);
        return;
    }

    std::vector<MaskPoint> localPoints;
    localPoints.reserve(tracedPoints.size());
    const float safeW = std::max(0.0001f, selectedBox.w);
    const float safeH = std::max(0.0001f, selectedBox.h);
    for (const auto& point : tracedPoints) {
        const float localX = std::clamp((point.x - selectedBox.x) / safeW, 0.0f, 1.0f);
        const float localY = std::clamp(1.0f - (point.y - selectedBox.y) / safeH, 0.0f, 1.0f);
        localPoints.push_back({0.25f + localX * 0.5f, 0.25f + localY * 0.5f, 0, 0, 0, 0});
    }

    const int number = static_cast<int>(clip->masks.size()) + 1;
    std::string id = "mask_" + clip->id + "_" + std::to_string(number);
    while (std::any_of(clip->masks.begin(), clip->masks.end(), [&id](const ClipMask& mask) { return mask.id == id; })) {
        id += "_";
    }
    const std::string maskName = "Track " + std::to_string(trackId);
    ClipMask mask = MaskGenerator::createPolygonMask(id, localPoints, maskName);
    mask.posX = selectedBox.x + selectedBox.w * 0.5;
    mask.posY = 1.0 - (selectedBox.y + selectedBox.h * 0.5);
    mask.scaleX = std::max(0.01, selectedBox.w * 2.0);
    mask.scaleY = std::max(0.01, selectedBox.h * 2.0);

    size_t trackKeyCount = 0;
    const auto scanSamples = clip->detectionScan.value("samples").toArray();
    if (!scanSamples.isEmpty()) {
        for (const auto& value : scanSamples) {
            const auto sample = decodeSample(value);
            const auto boxIt = std::find_if(sample.detections.begin(), sample.detections.end(), [trackId](const DetectionBox& box) {
                return box.trackId == trackId;
            });
            if (boxIt == sample.detections.end()) continue;
            const double localTime = sample.sourceTime - clip->sourceStart;
            if (localTime < 0.0 || localTime > clip->sourceDuration) continue;
            mask.posXCurve.insertKeyframe(localTime, boxIt->x + boxIt->w * 0.5);
            mask.posYCurve.insertKeyframe(localTime, 1.0 - (boxIt->y + boxIt->h * 0.5));
            mask.scaleXCurve.insertKeyframe(localTime, std::max(0.01, boxIt->w * 2.0));
            mask.scaleYCurve.insertKeyframe(localTime, std::max(0.01, boxIt->h * 2.0));
            ++trackKeyCount;
        }
    }
    if (trackKeyCount == 0) {
        const double localTime = std::clamp(currentPlayhead - clip->timelineStart, 0.0, clip->sourceDuration);
        mask.posXCurve.insertKeyframe(localTime, mask.posX);
        mask.posYCurve.insertKeyframe(localTime, mask.posY);
        mask.scaleXCurve.insertKeyframe(localTime, mask.scaleX);
        mask.scaleYCurve.insertKeyframe(localTime, mask.scaleY);
        trackKeyCount = 1;
    }

    AppState::instance().pushUndoState();
    clip->masks.push_back(std::move(mask));
    refreshCustomMaskList();
    for (int row = 0; row < customMaskList->count(); ++row) {
        if (customMaskList->item(row)->data(Qt::UserRole).toString() == QString::fromStdString(id)) {
            customMaskList->setCurrentRow(row);
            break;
        }
    }
    if (customMaskEditCheck) customMaskEditCheck->setChecked(true);
    onTimelineScrubbed(currentPlayhead);
    const QString outlineSource = usedComputerVision ? "GrabCut contour" : "detector outline/box fallback";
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
    const auto scanSamples = clip->detectionScan.value("samples").toArray();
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
    for (const auto& value : scanSamples) {
        const auto sample = decodeSample(value);
        const auto boxIt = std::find_if(sample.detections.begin(), sample.detections.end(), [trackId](const DetectionBox& box) {
            return box.trackId == trackId;
        });
        if (boxIt == sample.detections.end()) continue;
        const double localTime = sample.sourceTime - clip->sourceStart;
        if (localTime < 0.0 || localTime > clip->sourceDuration) continue;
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
    const double localTime = std::clamp(currentPlayhead - clip->timelineStart, 0.0, clip->sourceDuration);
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
    if (glWidget) glWidget->setActiveEditMask(nullptr);
    refreshCustomMaskList();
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

    const int target = customMaskTargetCombo ? customMaskTargetCombo->currentIndex() : 0;
    it->maskSourceClip = target >= 2;
    if (it->maskSourceClip) {
        it->excludeRegion = target == 3;
    } else {
        it->excludeRegion = customMaskEffectActionCombo && customMaskEffectActionCombo->currentIndex() == 1;
    }
    if (customMaskEffectActionRow) customMaskEffectActionRow->setVisible(!it->maskSourceClip);
    if (target == 0) {
        it->targetEffectIds.clear();
    } else if (target == 1 && customMaskEffectTargets) {
        it->targetEffectIds.clear();
        for (int row = 0; row < customMaskEffectTargets->count(); ++row) {
            const auto* item = customMaskEffectTargets->item(row);
            if (item->isSelected()) it->targetEffectIds.push_back(item->data(Qt::UserRole).toString().toStdString());
        }
    }
    if (customMaskEffectTargets) {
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
        item->setText(maskListLabel(*it, customMaskList->currentRow() + 1));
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
    const double localTime = owner.localTime;
    double best = direction > 0 ? std::numeric_limits<double>::max() : -std::numeric_limits<double>::max();
    bool found = false;
    for (double t : times) {
        if (direction > 0 && t > localTime + 1e-3 && t < best) { best = t; found = true; }
        if (direction < 0 && t < localTime - 1e-3 && t > best) { best = t; found = true; }
    }
    if (!found) {
        if (statusBar()) statusBar()->showMessage(direction > 0 ? "No later mask keyframe." : "No earlier mask keyframe.", 2000);
        return;
    }
    onTimelineScrubbed(owner.timelineOffset + best);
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
    addMaskToOwner(owner, std::move(copy), "Mask duplicated.");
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
    if (!activeEffectsList) return;
    const MaskOwner owner = currentMaskOwner();
    for (int row = 0; row < activeEffectsList->count(); ++row) {
        QListWidgetItem* item = activeEffectsList->item(row);
        const QString baseName = item->data(Qt::UserRole + 2).toString();
        if (baseName.isEmpty()) continue;
        const std::string instanceId = item->data(Qt::UserRole + 1).toString().toStdString();
        const std::string pluginId = item->data(Qt::UserRole).toString().toStdString();
        QStringList maskNames;
        if (owner) {
            for (const auto& mask : *owner.masks) {
                if (!mask.enabled || mask.maskSourceClip || mask.targetEffectIds.empty()) continue;
                const auto& targets = mask.targetEffectIds;
                if (std::find(targets.begin(), targets.end(), instanceId) != targets.end() ||
                    std::find(targets.begin(), targets.end(), pluginId) != targets.end()) {
                    maskNames << QString::fromStdString(mask.name) + (mask.excludeRegion ? " (off)" : "");
                }
            }
        }
        item->setText(maskNames.isEmpty() ? baseName : QString("%1   ◐ %2").arg(baseName, maskNames.join(", ")));
        item->setToolTip(maskNames.isEmpty() ? QString() : "Masks: " + maskNames.join(", "));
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
    if (mediaPool) mediaPool->addMedia(activeClipId);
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
        std::map<std::string, std::string> effectIds;
        for (auto& effect : clip.effects) {
            const std::string newId = effect.instanceId + suffix;
            effectIds[effect.instanceId] = newId;
            effect.instanceId = newId;
        }
        for (auto& mask : clip.masks) {
            mask.id += suffix;
            for (auto& target : mask.targetEffectIds) {
                const auto found = effectIds.find(target);
                if (found != effectIds.end()) target = found->second;
            }
        }
    }
    for (auto& effect : copy.effects) effect.instanceId += suffix;
    std::map<std::string, std::string> layerEffectIds;
    for (auto& effect : copy.layerEffects) {
        layerEffectIds[effect.instanceId] = effect.instanceId + suffix;
        effect.instanceId += suffix;
    }
    for (auto& mask : copy.layerMasks) {
        mask.id += suffix;
        for (auto& target : mask.targetEffectIds) {
            const auto found = layerEffectIds.find(target);
            if (found != layerEffectIds.end()) target = found->second;
        }
    }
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
        if (mediaPool) mediaPool->clearMedia();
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
    if (command == "volume") {
        setSelectionVolume();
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
    QDialog dialog(this);
    dialog.setWindowTitle(targets.size() == 1 ? QString("Clip Audio") : QString("Clip Audio (%1 clips)").arg(targets.size()));
    auto* form = new QFormLayout(&dialog);
    auto* gainSpin = new QDoubleSpinBox(&dialog);
    gainSpin->setRange(-60.0, 12.0);
    gainSpin->setDecimals(1);
    gainSpin->setSuffix(" dB");
    gainSpin->setSpecialValueText("Silent");
    gainSpin->setValue(first.volume > 0.0 ? std::clamp(20.0 * std::log10(first.volume), -60.0, 12.0) : -60.0);
    form->addRow("Gain:", gainSpin);
    auto* fadeInSpin = new QDoubleSpinBox(&dialog);
    fadeInSpin->setRange(0.0, 30.0);
    fadeInSpin->setDecimals(2);
    fadeInSpin->setSuffix(" s");
    fadeInSpin->setValue(first.fadeIn);
    form->addRow("Fade in:", fadeInSpin);
    auto* fadeOutSpin = new QDoubleSpinBox(&dialog);
    fadeOutSpin->setRange(0.0, 30.0);
    fadeOutSpin->setDecimals(2);
    fadeOutSpin->setSuffix(" s");
    fadeOutSpin->setValue(first.fadeOut);
    form->addRow("Fade out:", fadeOutSpin);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    AppState::instance().pushUndoState();
    const double db = gainSpin->value();
    const double linear = db <= -60.0 ? 0.0 : std::pow(10.0, db / 20.0);
    for (ProjectClip* clip : targets) {
        clip->volume = linear;
        clip->fadeIn = std::min(fadeInSpin->value(), clip->sourceDuration);
        clip->fadeOut = std::min(fadeOutSpin->value(), clip->sourceDuration);
    }
    afterTimelineEdit();
    statusBar()->showMessage(QString("Clip audio: %1 dB, fade in %2 s, fade out %3 s.").arg(db, 0, 'f', 1)
        .arg(fadeInSpin->value(), 0, 'f', 2).arg(fadeOutSpin->value(), 0, 'f', 2), 3000);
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
            if (window->mediaPool) window->mediaPool->addMedia(clipId);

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
                if (mediaPool) mediaPool->addMedia(activeClipId);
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
    isPlaying = !isPlaying;
    if (playPauseBtn) {
        playPauseBtn->setIcon(VectorIcon::create(isPlaying ? VectorIcon::Type::Pause : VectorIcon::Type::Play, QColor(245, 158, 248), QSize(18, 18)));
    }
    if (isPlaying) {
        playbackTimer->start(16);
        syncAudioTimeline();
        AudioEngine::instance().setPlayheadTime(currentPlayhead);
        const bool audioOk = AudioEngine::instance().start();
        playbackWallClock.restart();
        playbackStartPlayhead = currentPlayhead;
        lastAudioPlayhead = currentPlayhead;
        lastAudioAdvanceMs = 0;
        playbackUsesWallClock = !audioOk;
        if (!audioOk) {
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
        qDebug() << "[Playback] STOP at" << currentPlayhead << "s";
    }
}

void MainWindow::syncAudioTimeline() {
    std::vector<AudioTimelineSegment> segments = AudioTimeline::build(Project::instance().getTracks());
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
        currentPlayhead = playbackStartPlayhead + playbackWallClock.nsecsElapsed() / 1.0e9;
    }

    double maxDuration = std::max(10.0, Project::instance().getDuration());
    double loopStart = (markIn >= 0.0 && markOut > markIn) ? markIn : 0.0;
    double loopEnd = (markIn >= 0.0 && markOut > markIn) ? markOut : maxDuration;

    if (currentPlayhead >= loopEnd) {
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

            if (left && right) {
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
            if (time >= c.timelineStart && time < c.timelineStart + c.sourceDuration) {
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
        double localTime1 = std::max(0.0, transLeftClip->sourceStart + (time - transLeftClip->timelineStart));
        double localTime2 = std::max(0.0, transRightClip->sourceStart + (time - transRightClip->timelineStart));

        DecodedVideoFrame frame1, frame2;
        const ProjectClip* effectClip = progress < 0.5 ? transLeftClip : transRightClip;
        applyEffectsToRenderer(time, topTrack, effectClip);
        const std::string mediaId1 = transLeftClip->mediaId.empty() ? transLeftClip->id : transLeftClip->mediaId;
        const std::string mediaId2 = transRightClip->mediaId.empty() ? transRightClip->id : transRightClip->mediaId;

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
            bool gotFrame1 = VideoEngine::instance().getFrame(mediaId1, localTime1, frame1);
            bool gotFrame2 = VideoEngine::instance().getFrame(mediaId2, localTime2, frame2);

            if (gotFrame1 && gotFrame2 && !frame1.rgbData.empty() && !frame2.rgbData.empty()) {
                glWidget->updateTransitionFrames(frame1, frame2, progress, activeTrans->pluginId, transitionUniformValues(*activeTrans));
            } else if (gotFrame1 && !frame1.rgbData.empty()) {
                glWidget->updateFrame(frame1);
            } else if (gotFrame2 && !frame2.rgbData.empty()) {
                glWidget->updateFrame(frame2);
            }
        }
    } else if (topClip) {
        activeClipId = QString::fromStdString(topClip->id);
        activeFilePath = QString::fromStdString(topClip->filePath);

        double localTime = topClip->sourceStart + std::max(0.0, time - topClip->timelineStart);
        if (localTime < 0.0) localTime = 0.0;

        DecodedVideoFrame frame;
        applyEffectsToRenderer(time, topTrack, topClip);
        const std::string clipKey = topClip->mediaId.empty() ? topClip->id : topClip->mediaId;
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
    }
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
    options.style = detectionOverlayStyleCombo
        ? static_cast<DetectionOverlayStyle>(detectionOverlayStyleCombo->currentData().toInt())
        : DetectionOverlayStyle::CornerBrackets;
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
    options.replaceBoxesWithOutline = !replaceBoxesWithOutlineCheck || replaceBoxesWithOutlineCheck->isChecked();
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

void MainWindow::refreshDetectionMask() {
    if (!glWidget) return;

    updateDetectionMaskTargets();
    const bool maskOn = applyMaskCheck && applyMaskCheck->isChecked();
    glWidget->setMaskEnabled(maskOn);
    glWidget->setMaskInverted(invertMaskCheck && invertMaskCheck->isChecked());
    ++maskGeneration;
    const uint64_t generation = maskGeneration;
    if (!maskOn || currentDetections.empty() || currentDetectionFrameWidth <= 0 || currentDetectionFrameHeight <= 0) {
        glWidget->setMaskData(0, 0, {});
        return;
    }

    const DetectionShape shape = detectionShapeCombo
        ? static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt())
        : DetectionShape::Rectangle;
    const float feather = maskFeatherSlider ? static_cast<float>(maskFeatherSlider->value()) : 6.0f;
    const float padding = maskPaddingSlider ? static_cast<float>(maskPaddingSlider->value()) : 0.0f;
    const float outlineWidth = maskOutlineWidthSlider ? static_cast<float>(maskOutlineWidthSlider->value()) : 6.0f;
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
    if (!detectionMaskEffectTargets || !detectionMaskAllEffectsCheck) return;
    const QSignalBlocker blocker(detectionMaskEffectTargets);
    const QSignalBlocker allEffectsBlocker(detectionMaskAllEffectsCheck);
    detectionMaskEffectTargets->clear();

    const ProjectClip* clip = currentClip();
    if (clip) {
        for (const auto& effect : clip->effects) {
            const std::string& id = effect.pluginId;
            if (BuiltinEffects::isDecoderEffect(id) || id == "object_mask") {
                continue;
            }
            if (const auto* plugin = PluginManager::instance().findPlugin(id)) {
                if (QString::fromStdString(plugin->category).startsWith("Transitions", Qt::CaseInsensitive)) continue;
            }
            auto* item = new QListWidgetItem(effectDisplayNameForId(QString::fromStdString(id)), detectionMaskEffectTargets);
            item->setData(Qt::UserRole, QString::fromStdString(id));
            const bool selected = detectionMaskTargetEffectIds.empty() ||
                std::find(detectionMaskTargetEffectIds.begin(), detectionMaskTargetEffectIds.end(), id) !=
                    detectionMaskTargetEffectIds.end();
            item->setSelected(selected);
        }
    }
    detectionMaskAllEffectsCheck->setChecked(detectionMaskTargetEffectIds.empty());
    detectionMaskEffectTargets->setEnabled(!detectionMaskTargetEffectIds.empty());
    updateDetectionMaskTargets();
}

void MainWindow::updateDetectionMaskTargets() {
    if (syncingDetectionMaskTargets) return;
    detectionMaskTargetEffectIds.clear();
    if (!detectionMaskAllEffectsCheck || detectionMaskAllEffectsCheck->isChecked()) {
        if (detectionMaskEffectTargets) {
            const QSignalBlocker blocker(detectionMaskEffectTargets);
            for (int row = 0; row < detectionMaskEffectTargets->count(); ++row) {
                detectionMaskEffectTargets->item(row)->setSelected(true);
            }
            detectionMaskEffectTargets->setEnabled(false);
        }
    } else if (detectionMaskEffectTargets) {
        for (int row = 0; row < detectionMaskEffectTargets->count(); ++row) {
            const auto* item = detectionMaskEffectTargets->item(row);
            if (item->isSelected()) detectionMaskTargetEffectIds.push_back(item->data(Qt::UserRole).toString().toStdString());
        }
        if (detectionMaskTargetEffectIds.empty()) {
            syncingDetectionMaskTargets = true;
            const QSignalBlocker blocker(detectionMaskAllEffectsCheck);
            detectionMaskAllEffectsCheck->setChecked(true);
            syncingDetectionMaskTargets = false;
            if (detectionMaskEffectTargets) {
                const QSignalBlocker listBlocker(detectionMaskEffectTargets);
                for (int row = 0; row < detectionMaskEffectTargets->count(); ++row) {
                    detectionMaskEffectTargets->item(row)->setSelected(true);
                }
            }
        } else {
            detectionMaskEffectTargets->setEnabled(true);
        }
    }
    if (glWidget) glWidget->setDetectionMaskEffectIds(detectionMaskTargetEffectIds);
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
    const auto samples = scan.value("samples").toArray();
    if (samples.isEmpty() || scan.value("path").toString() != QString::fromStdString(clip.filePath) ||
        sourceTime < scan.value("start").toDouble() - 0.0001 || sourceTime >= scan.value("end").toDouble()) {
        if (displayingScan) applyDetectionResults({}, {}, -1, 0, 0);
        return false;
    }
    auto& hidden = rejectedDetectionTracks[clip.id];
    hidden.clear();
    for (const auto& id : scan.value("hidden").toArray()) hidden.insert(id.toInt());
    const auto after = std::upper_bound(samples.constBegin(), samples.constEnd(), sourceTime,
        [](double time, const QJsonValue& value) { return time < value.toArray().at(0).toDouble(); });
    const auto before = after == samples.constBegin() ? after : std::prev(after);
    const auto previous = decodeSample(*before);
    const auto next = after != samples.constEnd() ? decodeSample(*after) : CachedDetectionSample{};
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
        } else {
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
        return;

    case DetectionWorkerResultType::ScanStarted:
        if (result->generation != detectionScanGeneration) return;
        scanClock.restart();
        scanProgress->setRange(0, result->sampleCount);
        scanProgress->setValue(0);
        scanStatus->setText("Scanning first sample…");
        return;
    case DetectionWorkerResultType::ScanSample: {
        if (result->generation != detectionScanGeneration) return;
        pendingSamples.append(encodeSample(*result));
        scanProgress->setValue(result->sampleIndex);
        const double seconds = scanClock.elapsed() / 1000.0;
        QString eta;
        if (result->sampleIndex >= 3 && seconds > 1.0) {
            const auto remaining = qRound(seconds * (result->sampleCount - result->sampleIndex) / result->sampleIndex);
            eta = QString(" · about %1 s left").arg(remaining);
        }
        scanStatus->setText(QString("%1 s into clip · %2%3")
            .arg(result->sourceTime - pendingScan.value("start").toDouble(), 0, 'f', 2)
            .arg(QString::fromStdString(result->status), eta));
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
        if (result->success && !result->cancelled) {
            if (!clip || QString::fromStdString(clip->filePath) != pendingScan.value("path").toString() ||
                clip->sourceStart != pendingScan.value("start").toDouble() ||
                clip->sourceStart + clip->sourceDuration != pendingScan.value("end").toDouble() ||
                pendingSamples.size() != result->sampleCount || pendingSamples.isEmpty()) {
                message = "Scan not applied. Clip changed or samples were incomplete. Scan again.";
            } else {
                pendingScan["samples"] = pendingSamples;
                AppState::instance().pushUndoState();
                clip->detectionScan = pendingScan;
                rejectedDetectionTracks.erase(clip->id);
                if (latestDetectionFrameClipId == pendingClipId) {
                    applyPrecomputedDetectionsForClip(*clip, latestDetectionFrameSourceTime);
                }
                message = QString("Scan complete · %1 samples in %2 s. Save the project to keep it.")
                    .arg(result->sampleCount).arg(scanClock.elapsed() / 1000.0, 0, 'f', 1);
            }
        }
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
    const double sourceTime = clip->sourceStart + std::max(0.0, currentPlayhead - clip->timelineStart);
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

void MainWindow::detectEntireActiveClip() {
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
    const double interval = std::max(10, detectionScanIntervalSlider->value()) / 1000.0;
    pendingClipId = QString::fromStdString(clipId);
    pendingSamples = {};
    pendingScan = {{"start", targetClip->sourceStart}, {"end", targetClip->sourceStart + targetClip->sourceDuration},
                   {"interval", interval}, {"path", QString::fromStdString(targetClip->filePath)},
                   {"model", QFileInfo(loadedYoloModelPath).fileName()}, {"revision", QUuid::createUuid().toString()}};
    ++detectionGeneration;
    scanProgress->setRange(0, 0);
    scanStatus->setText("Queued · opening video…");
    detectionScanInProgress = true;
    if (detectEntireClipButton) detectEntireClipButton->setEnabled(false);
    if (cancelDetectionScanButton) cancelDetectionScanButton->setEnabled(true);
    if (detectionStatusLabel) detectionStatusLabel->setText("Queued whole-clip detection on the background worker…");

    const QPointer<MainWindow> window(this);
    detectionWorker->requestClipScan(targetClip->filePath, clipId, targetClip->sourceStart,
        targetClip->sourceDuration, interval, currentDetectionSettings(), generation,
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
    pendingScan = {};
    pendingSamples = {};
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
            } else {
                entry.classNames = info.classNames;
                entry.classSource = QString::fromStdString(info.classSource);
                entry.detail = !entry.classNames.empty()
                    ? QString("%1 classes listed in %2.").arg(entry.classNames.size()).arg(entry.classSource)
                    : QString("No class names stored in this model; classes will be numbered after loading.");
                if (!info.task.empty()) entry.detail += QString(" Task: %1.").arg(QString::fromStdString(info.task));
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
        glWidget->setDecoderEffectIds({});
        glWidget->setActiveEffects({});
        glWidget->setClipMasks({}, 0.0);
        glWidget->setLayerMasks({}, 0.0);
        return;
    }
    auto evalParam = [time](const ShaderParameter& p) {
        return p.curve.getKeyframes().empty() ? p.currentVal : p.curve.evaluate(time);
    };
    if (!activeClip) {
        glWidget->setDecoderEffectIds({});
        glWidget->setActiveEffects({});
        glWidget->setClipMasks({}, 0.0);
        glWidget->setLayerMasks({}, 0.0);
        return;
    }

    activeClipId = QString::fromStdString(activeClip->id);
    activeFilePath = QString::fromStdString(activeClip->filePath);
    const std::string mediaId = activeClip->mediaId.empty() ? activeClip->id : activeClip->mediaId;
    const double clipTime = std::clamp(time - activeClip->timelineStart, 0.0, activeClip->sourceDuration);
    const double sourceTime = activeClip->sourceStart + clipTime;
    glWidget->setPlaybackTime(clipTime);
    glWidget->setClipMasks(activeClip->masks, clipTime);
    // Layer masks are keyed in timeline time.
    glWidget->setLayerMasks(activeTrack->layerMasks, time);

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

    // Clip effects first, then the layer's effects (applied to every clip
    // on the track). Decoder-side effects from either list go to the decoder.
    const auto processEffect = [&](const AppliedEffect& eff, bool layerEffect) {
        // Clip effects start relative to the clip, layer effects to the timeline.
        if ((layerEffect ? time : clipTime) + 1e-5 < eff.startOffset) return;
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
        }
        };
    for (const auto& eff : activeClip->effects) processEffect(eff, false);
    const size_t layerEffectStart = shaderEffects.size();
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
    // untouched frame to let clip masks restrict them.
    std::vector<std::string> decoderEffectIds;
    if (datamoshEnabled && datamoshRequested) decoderEffectIds.push_back("datamosh");
    if (datamoshEnabled && datamoshBloomRequested) decoderEffectIds.push_back("datamosh_bloom");
    if (smearEnabled) decoderEffectIds.push_back("optical_smear");
    if (xorEnabled) decoderEffectIds.push_back("cpu_xor");
    if (orEnabled) decoderEffectIds.push_back("cpu_or");
    if (andEnabled) decoderEffectIds.push_back("cpu_and");
    if (xnorEnabled) decoderEffectIds.push_back("cpu_xnor");
    if (nandEnabled) decoderEffectIds.push_back("cpu_nand");
    const bool hasEnabledMask = std::any_of(activeClip->masks.begin(), activeClip->masks.end(),
        [](const ClipMask& m) { return m.enabled && !m.maskSourceClip; });
    VideoEngine::instance().setCaptureBase(mediaId, hasEnabledMask && !decoderEffectIds.empty());
    glWidget->setDecoderEffectIds(hasEnabledMask ? decoderEffectIds : std::vector<std::string>{});
    glWidget->setActiveEffects(shaderEffects, layerEffectStart);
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
    if (!effectExists || !clip->useClipEffects) {
        AppState::instance().pushUndoState();
        clip->useClipEffects = true;
        if (!effectExists) {
            AppliedEffect effect = createEffectTemplate(targetId);
            effect.startOffset = 0.0;
            effects->push_back(std::move(effect));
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
}

void MainWindow::onActiveEffectSelected(QListWidgetItem* item) {
    if (!item || Project::instance().getTracks().empty()) return;

    QString effectId = item->data(Qt::UserRole).toString();
    auto* effects = activeEffects();
    if (!effects) return;
    for (auto& eff : *effects) {
        if (QString::fromStdString(eff.pluginId) == effectId) {
            inspectorPanel->loadEffect(effectId, eff.parameters, currentPlayhead);
            syncEffectStackToRenderer();
            return;
        }
    }
}

void MainWindow::removeSelectedEffect() {
    if (!activeEffectsList || !activeEffectsList->currentItem()) return;
    if (Project::instance().getTracks().empty()) return;

    QString effectId = activeEffectsList->currentItem()->data(Qt::UserRole).toString();
    auto* effects = activeEffects();
    if (!effects) return;
    AppState::instance().pushUndoState();
    auto it = std::remove_if(effects->begin(), effects->end(), [&](const AppliedEffect& eff) {
        return QString::fromStdString(eff.pluginId) == effectId;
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
            if (gap > 0.35) continue;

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
    trans.duration = codecInfo ? codecInfo->defaultDuration : 1.0;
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
    request.leftSourceStart = std::max(0.0, left.sourceStart + (windowStart - left.timelineStart));
    request.leftDuration = transition.cutTime - windowStart;
    request.rightSourceStart = std::max(0.0, right.sourceStart + (transition.cutTime - right.timelineStart));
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
    for (const auto& plugin : PluginManager::instance().getPlugins()) {
        const QString category = QString::fromStdString(plugin.category);
        if (!category.startsWith("Transitions", Qt::CaseInsensitive)) continue;
        typeCombo->addItem(category.section('/', 1) + " / " + QString::fromStdString(plugin.name), QString::fromStdString(plugin.id));
    }
    typeCombo->model()->sort(0);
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

void MainWindow::refreshActiveEffectsList() {
    if (!activeEffectsList) {
        refreshCustomMaskList();
        return;
    }

    QString selectedId;
    if (activeEffectsList->currentItem()) {
        selectedId = activeEffectsList->currentItem()->data(Qt::UserRole).toString();
    }

    activeEffectsList->clear();

    const auto* effects = activeEffects();
    if (!effects) {
        refreshCustomMaskList();
        return;
    }

    int restoreRow = -1;
    for (const auto& eff : *effects) {
        QString id = QString::fromStdString(eff.pluginId);
        if (id == "object_mask") {
            continue;
        }
        if (auto* pluginMeta = PluginManager::instance().findPlugin(eff.pluginId)) {
            const QString cat = QString::fromStdString(pluginMeta->category);
            if (cat.startsWith("Transitions", Qt::CaseInsensitive)) {
                continue;
            }
        }
        auto* item = new QListWidgetItem(effectDisplayNameForId(id), activeEffectsList);
        item->setData(Qt::UserRole, id);
        item->setData(Qt::UserRole + 1, QString::fromStdString(eff.instanceId));
        item->setData(Qt::UserRole + 2, effectDisplayNameForId(id));
        if (!selectedId.isEmpty() && id == selectedId) {
            restoreRow = activeEffectsList->count() - 1;
        }
    }

    if (restoreRow >= 0) {
        activeEffectsList->setCurrentRow(restoreRow);
    }
    refreshCustomMaskList();
    refreshDetectionMaskTargets();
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
        markOut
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
    if (currentDetections.empty() || currentDetectionFrameWidth <= 0 || currentDetectionFrameHeight <= 0) {
        glWidget->setMaskData(0, 0, {});
        return;
    }
    const DetectionShape shape = detectionShapeCombo
        ? static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt())
        : DetectionShape::Rectangle;
    const float feather = maskFeatherSlider ? static_cast<float>(maskFeatherSlider->value()) : 6.0f;
    const float padding = maskPaddingSlider ? static_cast<float>(maskPaddingSlider->value()) : 0.0f;
    const float outlineWidth = maskOutlineWidthSlider ? static_cast<float>(maskOutlineWidthSlider->value()) : 6.0f;
    glWidget->setMaskData(currentDetectionFrameWidth, currentDetectionFrameHeight,
        Detector::buildMaskFromBoxes(currentDetectionFrameWidth, currentDetectionFrameHeight,
            currentDetections, feather, shape, outlineWidth, padding));
}
