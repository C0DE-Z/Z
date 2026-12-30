#include "mainwindow.h"
#include "core/appstate.h"
#include "core/premiere.h"
#include "core/timecode.h"
#include "engine/audioengine.h"
#include "engine/thumbnailcache.h"
#include "engine/waveformcache.h"
#include "spatial/mesh.h"
#include "core/shortcutmanager.h"
#include "ui/components/sourcemonitor.h"
#include "ui/preferencesdialog.h"

#include <QDir>
#include <QDebug>
#include <QFile>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonDocument>
#include <QMessageBox>
#include <QProgressDialog>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QStatusBar>
#include <algorithm>
#include <atomic>
#include <exception>
#include <set>
#include <chrono>
#include <future>

bool MainWindow::canSwitchProject() {
    QString message;
    if (importInProgress) message = "Finish or cancel the current import first.";
    else if (selectionDragActive || timelinePanel->clipDragActive()) message = "Finish moving the clips first.";
    if (message.isEmpty()) return true;
    statusBar()->showMessage(message, 4000);
    return false;
}

void MainWindow::newProject() {
    if (canSwitchProject() && maybeSaveProject()) switchProject({});
}

void MainWindow::openProject() {
    if (!canSwitchProject()) return;

    const QString startPath = currentProjectPath.isEmpty()
        ? QDir::homePath()
        : QFileInfo(currentProjectPath).absolutePath();
    QString path = QFileDialog::getOpenFileName(this, "Open Project", startPath,
        "Projects (*.json *.prproj);;Z Projects (*.json);;Premiere Pro Projects (*.prproj)");
    if (path.isEmpty()) return;
    if (Premiere::isProjectPath(path)) {
        importPremiereProject(path);
        return;
    }
    if (!maybeSaveProject()) return;
    openProjectFile(path);
}

bool MainWindow::openProjectFile(const QString& path) {
    if (Premiere::isProjectPath(path)) return importPremiereProject(path);
    return !path.isEmpty() && canSwitchProject() && switchProject(path);
}

bool MainWindow::switchProject(const QString& path, const std::function<void(Project&)>& fill) {
    const bool imported = static_cast<bool>(fill);
    const bool blank = path.isEmpty() && !imported;
    bool opened = false;
    {
        const bool wasPlaying = isPlaying;
        if (wasPlaying) {
            togglePlayback();
        }

        if (blank || imported) Project::instance().clear();
        if (imported) fill(Project::instance());
        if (blank || imported || Project::instance().load(path.toStdString())) {
            clearStackPreviews();
            cancelDatamoshProxy();
            pausedProxies.clear();
            clearPreviewNotice();
            const QSignalBlocker stopChecks(autosaveTimer);
            projectCheckTimer.stop();
            ++projectCheckRevision;
            if (sourceMonitor) sourceMonitor->setMedia({}, {}, 0.0, 30.0, -1.0, -1.0, false);
            editPreviewQueued = false;
            setPreviewPending(false);
            for (const auto& [key, state] : codecTransitions) {
                if (state.cancel) state.cancel->store(true);
            }
            codecTransitions.clear();
            ThumbnailCache::instance().invalidate();
            WaveformCache::instance().invalidate();
            VideoEngine::instance().clear();
            lastParameterUndoClock.invalidate();
            generatorEditClock.invalidate();
            transformEditClock.invalidate();
            markIn = markOut = -1.0;
            timelinePanel->clearInOutPoints();
            timelinePanel->clearSelection();
            timelinePanel->setSelectedMarker({});
            timelinePanel->pruneSelection();
            glWidget->setActiveEditMask(nullptr);
            inspectorPanel->clearInspector();
            if (auto* receipt = statusBar()->findChild<QToolButton*>("lastExport")) receipt->hide();
            clearDetections();
            if (featureStatus) featureStatus->setText(pointTrackingHint);
            restoreClassFilter(QJsonValue::Undefined);
            if (scanStatus) scanStatus->setText("Saved scans load with their clips.");
            if (mediaPool) mediaPool->clearMedia();
            std::set<std::string> mediaIds;
            struct Source {
                std::string id, path, proxy;
            };
            std::vector<Source> mediaToLoad;
            for (const auto& track : Project::instance().getTracks()) {
                for (const auto& clip : track.clips) {
                    if (!clip.generator.empty()) continue; // drawn, not loaded
                    const std::string mediaId = clip.mediaId.empty() ? clip.id : clip.mediaId;
                    if (mediaIds.insert(mediaId).second) {
                        mediaToLoad.push_back({mediaId, clip.filePath, clip.datamoshProxyPath});
                    }
                }
            }
            QStringList failedMedia;
            const int mediaCount = static_cast<int>(mediaToLoad.size());
            if (mediaCount > 0) {
                std::atomic<int> completedMedia{0};
                auto loadFuture = std::async(std::launch::async, [&mediaToLoad, &completedMedia] {
                    // files are independent: load up to four at a time
                    std::vector<char> loadedFlags(mediaToLoad.size(), 0);
                    std::atomic<size_t> nextIndex{0};
                    auto loadWorker = [&] {
                        for (size_t index = nextIndex++; index < mediaToLoad.size(); index = nextIndex++) {
                            const auto& [mediaId, path, proxy] = mediaToLoad[index];
                            bool loaded = false;
                            try {
                                // loadVideo opens and validates the file itself
                                // (a separate probe opened every file once more)
                                loaded = QFileInfo::exists(QString::fromStdString(path)) &&
                                    VideoEngine::instance().loadVideo(mediaId, path, proxy);
                            } catch (const std::exception& error) {
                                qWarning() << "Could not load project media" << QString::fromStdString(path) << error.what();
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
                        if (!loadedFlags[index]) failures.append(QString::fromStdString(mediaToLoad[index].path));
                    }
                    return failures;
                });

                QProgressDialog progress("Loading project media…", QString(), 0, mediaCount, this);
                progress.setWindowTitle("Opening Project");
                progress.setWindowModality(Qt::WindowModal);
                progress.setCancelButton(nullptr);
                progress.setMinimumDuration(250);
                progress.setAutoClose(false);
                progress.setAutoReset(false);
                progress.setValue(0);

                QEventLoop loadingLoop;
                QTimer progressTimer;
                int displayed = 0;
                connect(&progressTimer, &QTimer::timeout, &loadingLoop, [&] {
                    const int completed = completedMedia.load();
                    if (completed != displayed) {
                        progress.setLabelText(QString("Checking media: %1 of %2").arg(completed).arg(mediaCount));
                        progress.setValue(completed);
                        displayed = completed;
                    }
                    if (loadFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) loadingLoop.quit();
                });
                // the project model is switching: do not let gestures run against a half-loaded timeline
                progressTimer.start(16);
                if (loadFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                    loadingLoop.exec(QEventLoop::ExcludeUserInputEvents);
                }
                progressTimer.stop();
                progress.reset();
                failedMedia = loadFuture.get();
            }
            offlineMedia.clear();
            if (!failedMedia.isEmpty()) {
                failedMedia.removeDuplicates();
                for (const auto& file : failedMedia) offlineMedia.insert(file.toStdString());
                QStringList missing;
                QStringList unreadable;
                for (const QString& file : failedMedia) {
                    (QFileInfo::exists(file) ? unreadable : missing) << QDir::toNativeSeparators(file);
                }
                QString message = QStringLiteral("The project opened, but some media could not be loaded. "
                    "Clips that use it show no picture until the file is available again; the project file itself is unchanged.");
                if (!missing.isEmpty()) {
                    message += QStringLiteral("\n\nMissing (moved, renamed or on a disconnected drive):\n") + missing.join("\n") +
                        QStringLiteral("\n\nPut the file back at that location. Double-click it in Project to retry.");
                }
                if (!unreadable.isEmpty()) {
                    message += QStringLiteral("\n\nPresent but unreadable (damaged, incomplete or unsupported):\n") + unreadable.join("\n") +
                        QStringLiteral("\n\nRe-import the original source file and replace the affected clips.");
                }
                qWarning() << "[Open] Media not loaded:" << failedMedia;
                QMessageBox warning(QMessageBox::Warning, "Some Media Is Unavailable",
                    QString("The edit is open. %1 source(s) are offline.\nMissing: %2  ·  Present but unreadable: %3")
                        .arg(failedMedia.size()).arg(missing.size()).arg(unreadable.size()), QMessageBox::Ok, this);
                warning.setInformativeText("Offline clips stay in the timeline. See Details for file locations. "
                                           "Restore the originals, then double-click an offline item in Project to retry.");
                warning.setDetailedText(message);
                warning.exec();
            }
            AppState::instance().clear();
            // the previous project's unsaved changes were saved or discarded
            // before getting here; its recovery snapshot is no longer wanted
            if (recovery && backgroundIo) {
                RecoveryManager* manager = recovery.get();
                const QString previousPath = currentProjectPath;
                backgroundIo->start([manager, previousPath] { manager->removeSnapshot(previousPath); });
            }
            recoveredSuggestedPath.clear();
            currentProjectPath = blank || imported ? QString() : QFileInfo(path).absoluteFilePath();
            Spatial::setAssetFolder(currentProjectPath.isEmpty() ? QString() : QFileInfo(currentProjectPath).absolutePath());
            refreshMediaMetadata();
            savedProjectSnapshot = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
            ++projectCheckRevision;
            projectModified = false;
            // earlier saves can finish after reopening the same path
            autosavedEditCounter = ++editCounter;
            lastSavedAt = {};
            lastAutosavedAt = {};
            lastAutosaveError.clear();
            updateSaveStatusLabel();
            activeClipId.clear();
            selectedClipId.clear();
            activeFilePath.clear();
            refreshTrackList();
            const auto& tracks = Project::instance().getTracks();
            updateTransitionStatusLabels();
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
            onTimelineScrubbed(0.0);
            AudioEngine::instance().invalidateSources();
            updateWindowTitle();
            if (blank || imported) {
                selectionToolAct->trigger();
                setLayerScope(false);
                timelinePanel->fitSequence();
            }
            if (blank) {
                if (auto* first = startSurface->findChild<QPushButton*>("startImport")) {
                    first->setFocus(Qt::ShortcutFocusReason);
                }
            }
            if (!imported) {
                statusBar()->showMessage(blank ? QStringLiteral("New project. Drop videos, pictures or audio to start.")
                                               : QString("Project '%1' opened.").arg(QFileInfo(path).fileName()), 3000);
            }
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
                        // save writes a normal project file, not over the backup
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

        if (wasPlaying && !blank && !imported) togglePlayback();
    }
    return opened;
}

bool MainWindow::importPremiereProject(QString path) {
    if (!canSwitchProject()) return false;
    QSettings settings;
    if (path.isEmpty()) {
        const QString folder = settings.value("Premiere/LastFolder", QDir::homePath()).toString();
        path = QFileDialog::getOpenFileName(this, "Import Premiere Pro Project", folder, "Premiere Pro Projects (*.prproj)");
        if (path.isEmpty()) return false;
    }
    settings.setValue("Premiere/LastFolder", QFileInfo(path).absolutePath());
    const QString fileName = QFileInfo(path).fileName();

    // big projects take a moment to unpack, keep the window painting meanwhile
    auto project = std::make_shared<Premiere::ProjectFile>();
    QString error;
    bool readable = false;
    {
        auto reading = std::async(std::launch::async, [project, path, &error] { return project->open(path, &error); });
        QProgressDialog progress(QString("Reading %1…").arg(fileName), QString(), 0, 0, this);
        progress.setWindowTitle("Import Premiere Pro Project");
        progress.setWindowModality(Qt::WindowModal);
        progress.setCancelButton(nullptr);
        progress.setMinimumDuration(300);
        QEventLoop loop;
        QTimer poll;
        connect(&poll, &QTimer::timeout, &loop, [&] {
            if (reading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) loop.quit();
        });
        poll.start(16);
        if (reading.wait_for(std::chrono::seconds(0)) != std::future_status::ready) loop.exec(QEventLoop::ExcludeUserInputEvents);
        poll.stop();
        readable = reading.get();
    }
    if (!readable) {
        QMessageBox::warning(this, "Import Failed", QString("Z could not read %1.\n\n%2").arg(fileName, error));
        return false;
    }
    const std::vector<Premiere::SequenceInfo> sequences = project->sequences();
    if (sequences.empty()) {
        QMessageBox::information(this, "Import Premiere Pro Project", QString("%1 has no sequences to import.").arg(fileName));
        return false;
    }
    size_t chosen = 0;
    if (sequences.size() > 1) {
        QStringList labels;
        for (size_t i = 0; i < sequences.size(); ++i) {
            const auto& info = sequences[i];
            const QString name = info.name.isEmpty() ? QStringLiteral("Untitled sequence") : info.name;
            const double fps = info.fps > 0.0 ? info.fps : 30.0;
            labels << QString("%1  ·  %2  ·  %3 clip%4").arg(name, Timecode::format(info.duration, fps, timecodeFormat))
                          .arg(info.clips).arg(info.clips == 1 ? "" : "s");
            // the list picks by label, so twins need telling apart
            if (labels.count(labels.back()) > 1) labels.back() += QString("  (%1)").arg(i + 1);
            if (info.clips > sequences[chosen].clips) chosen = i;
        }
        bool ok = false;
        const QString picked = QInputDialog::getItem(this, "Import Premiere Pro Project",
            "Z opens one sequence at a time. Choose the sequence to import:", labels, static_cast<int>(chosen), false, &ok);
        if (!ok) return false;
        chosen = static_cast<size_t>(std::max<qsizetype>(0, labels.indexOf(picked)));
    }

    Premiere::ImportOptions options;
    options.hasTransition = [](const std::string& id) { return PluginManager::instance().findPlugin(id) != nullptr; };
    auto sequence = std::make_shared<Premiere::Sequence>();
    if (!project->importSequence(sequences[chosen].id, *sequence, options) || !maybeSaveProject()) return false;
    const bool opened = switchProject({}, [sequence](Project& target) {
        target.getTracks() = std::move(sequence->tracks);
        target.media() = std::move(sequence->media);
        target.getMarkers() = std::move(sequence->markers);
        target.sortMarkers();
        target.sequence() = sequence->settings;
    });
    if (!opened) return false;

    // a new unsaved project. save offers a name beside the premiere project
    QString base = QFileInfo(path).completeBaseName();
    if (sequences.size() > 1 && !sequence->name.isEmpty()) base += " - " + sequence->name;
    for (const QChar bad : QStringLiteral("\\/:*?\"<>|")) base.replace(bad, QLatin1Char('-'));
    recoveredSuggestedPath = QFileInfo(path).absolutePath() + "/" + base + ".json";
    savedProjectSnapshot.clear();
    // the next autosave covers it until it is saved
    ++editCounter;
    updateWindowTitle();
    setProjectModified(true);
    const QString name = sequence->name.isEmpty() ? fileName : sequence->name;
    const QString clips = QString("%1 clip%2").arg(sequence->clips).arg(sequence->clips == 1 ? "" : "s");
    statusBar()->showMessage(QString("Imported “%1” from Premiere Pro: %2.").arg(name, clips), 6000);
    if (!sequence->notes.isEmpty()) {
        QMessageBox box(QMessageBox::Information, "Premiere Pro Import",
            QString("“%1” is open with %2. Some of it could not come across:").arg(name, clips), QMessageBox::Ok, this);
        box.setInformativeText("• " + sequence->notes.join("\n• "));
        box.exec();
    }
    return true;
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
    if (!path.endsWith(".json", Qt::CaseInsensitive)) {
        path += ".json";
        // a picker confirmation for the typed name does not cover an appended suffix
        if (QFileInfo::exists(path) && QMessageBox::question(this, "Replace Project?",
                QString("Replace %1? A backup of the previous project will be kept.").arg(QFileInfo(path).fileName()),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
    }
    writeProject(path);
}

bool MainWindow::writeProject(const QString& path) {
    const QString absolutePath = QFileInfo(path).absoluteFilePath();
    QString error;
    if (absolutePath.endsWith(".bak", Qt::CaseInsensitive)) {
        error = "This is a recovery backup. Choose a new project name.";
    } else if (!Project::instance().save(absolutePath.toStdString(), &error, true) && error.isEmpty()) {
        error = "The write could not be completed.";
    }
    if (!error.isEmpty()) {
        qWarning() << "[Save] Failed to save" << absolutePath << ":" << error;
        QMessageBox box(QMessageBox::Warning, "Save Failed",
            error.contains("backup", Qt::CaseInsensitive)
                ? "Z could not update the project backup. The original file was not replaced."
                : "The project was not saved. Your edits are still open and the original file was not replaced.",
            QMessageBox::Ok, this);
        box.setInformativeText("Use Save As with a different name or a writable folder. Check free space and backup permissions.");
        box.setDetailedText(QDir::toNativeSeparators(absolutePath) + "\n" + error);
        box.exec();
        return false;
    }
    const QString previousPath = currentProjectPath;
    currentProjectPath = absolutePath;
    Spatial::setAssetFolder(QFileInfo(absolutePath).absolutePath());
    recoveredSuggestedPath.clear();
    savedProjectSnapshot = QJsonDocument(Project::instance().toJson()).toJson(QJsonDocument::Compact);
    ++projectCheckRevision;
    projectModified = false;
    lastSavedAt = QDateTime::currentDateTime();
    lastAutosaveError.clear();
    autosavedEditCounter = editCounter;
    // the saved file now holds these changes: drop the autosave snapshots
    // (queued behind any autosave write still in flight)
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
    if (scheduled && (isPlaying || importInProgress || timelinePanel->clipDragActive())) return;
    if (scheduled && lastAutosaveClock.elapsed() < interval) return;
    QElapsedTimer timer;
    timer.start();
    auto snapshot = Project::instance();
    lastAutosaveCaptureMs = timer.nsecsElapsed() / 1.0e6;
    const quint64 counter = editCounter;
    const quint64 revision = projectCheckRevision;
    const QString originalPath = currentProjectPath;
    RecoveryManager* manager = recovery.get();
    backgroundIo->start([this, manager, snapshot = std::move(snapshot), saved = savedProjectSnapshot,
                         originalPath, counter, revision] {
        QElapsedTimer writeTimer;
        writeTimer.start();
        const auto json = QJsonDocument(snapshot.toJson()).toJson(QJsonDocument::Compact);
        if (json == saved) {
            manager->removeSnapshot(originalPath);
            QMetaObject::invokeMethod(this, [this, counter, revision] {
                if (counter > autosavedEditCounter) autosavedEditCounter = counter;
                if (revision == projectCheckRevision) setProjectModified(false);
            }, Qt::QueuedConnection);
            return;
        }
        QString error;
        const bool ok = manager->writeSnapshot(json, originalPath, &error);
        const double writeMs = writeTimer.nsecsElapsed() / 1.0e6;
        QMetaObject::invokeMethod(this, [this, ok, error, counter, writeMs] {
            onAutosaveFinished(ok, error, counter, writeMs);
        }, Qt::QueuedConnection);
    });
    lastAutosaveClock.restart();
}

void MainWindow::onAutosaveFinished(bool ok, const QString& error, quint64 counter, double writeMs) {
    if (counter <= autosavedEditCounter) {
        if (!ok) qWarning() << "[Autosave] Earlier snapshot failed:" << error;
        return;
    }
    lastAutosaveWriteMs = writeMs;
    if (ok) {
        autosavedEditCounter = std::max(autosavedEditCounter, counter);
        lastAutosavedAt = QDateTime::currentDateTime();
        lastAutosaveError.clear();
    } else {
        if (lastAutosaveError.isEmpty()) {
            const QString save = ShortcutManager::instance().withShortcut("File > Save Project", "file.save_project");
            statusBar()->showMessage(QString("Autosave failed. Use %1 now. Check free space and folder permissions.").arg(save), 10000);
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
    QStringList details;
    if (recovery) details << QString("Autosave snapshots: %1").arg(QDir::toNativeSeparators(recovery->directory()));
    if (projectModified && !lastAutosaveError.isEmpty()) details << "Autosave error: " + lastAutosaveError;
    saveStatusLabel->setToolTip(details.join('\n'));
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
    const auto recoveryFailed = [this, &snapshot](const QString& message, const QString& reason) {
        qWarning() << "[Recovery]" << snapshot.file << reason;
        QMessageBox warning(QMessageBox::Warning, "Recovery Failed", message, QMessageBox::Ok, this);
        warning.setInformativeText("Your snapshot was kept. Check disk space and folder access, then restart Z to retry.");
        warning.setDetailedText(QDir::toNativeSeparators(snapshot.file) + "\n" + reason);
        warning.exec();
        return false;
    };
    if (!RecoveryManager::readSnapshot(snapshot.file, project, &originalPath, nullptr, &error)) {
        return recoveryFailed("Z could not read the recovery snapshot.", error);
    }
    // open through the normal project path (media loading, validation)
    const QString temporary = recovery->directory() + QStringLiteral("/recovered-%1.json").arg(snapshot.sessionId);
    {
        QSaveFile file(temporary);
        const auto data = QJsonDocument(project).toJson(QJsonDocument::Compact);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            return recoveryFailed("Z could not write a working copy of the recovered project.", file.errorString());
        }
    }
    const bool opened = openProjectFile(temporary);
    if (!QFile::remove(temporary)) qWarning() << "[Recovery] Could not remove working copy:" << temporary;
    if (!opened) return false;
    // a recovered project is new and unsaved; save asks where to put it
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
