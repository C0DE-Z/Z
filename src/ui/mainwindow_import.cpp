#include "mainwindow.h"
#include "ui/thememanager.h"
#include "core/appstate.h"
#include "engine/audioengine.h"
#include "engine/thumbnailcache.h"
#include "engine/waveformcache.h"
#include "media/mediatypes.h"
#include "ui/preferencesdialog.h"

#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMap>
#include <QMessageBox>
#include <QSettings>
#include <QStatusBar>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <optional>

namespace {
struct ImportItem {
    QString path;
    VideoEngine::PreparedVideo source;
    std::string proxy;
    double length = 0;
    bool video = false;
    bool audio = false;
    bool still = false;
    std::string id;
};

struct ImportBatch {
    std::vector<ImportItem> items;
    std::vector<size_t> order;
    std::shared_ptr<TimelineEdit::Clipboard> paste;
    bool insert = false;
    std::optional<int> destination;
    bool audioOnly = false;
    // how long a picture runs when it lands on the timeline (preferences)
    double stillSeconds = 5.0;
    double position = -1;
    double initialPlayhead = 0;
    quint64 revision = 0;
    std::string selection;
    QString failure;
    std::atomic_bool cancelled{false};
};

void prepare(ImportBatch& batch, const QStringList& paths, const std::function<void(int, const QString&)>& progress) {
    QMap<QString, size_t> pending;
    for (int i = 0; i < paths.size(); ++i) {
        if (batch.cancelled) return;
        const QFileInfo file(paths[i]);
        const auto path = file.absoluteFilePath();
        progress(i, file.fileName());
        if (pending.contains(path)) {
            batch.order.push_back(pending.value(path));
            continue;
        }
        if (!file.isFile()) {
            batch.failure = QString("Cannot read “%1”. Check that the file is still there.").arg(file.fileName());
            return;
        }
        ImportItem item;
        item.path = path;
        if (batch.paste) {
            for (const auto& entry : batch.paste->clips) {
                if (QString::fromStdString(entry.clip.filePath) == paths[i]) {
                    item.proxy = entry.clip.datamoshProxyPath;
                    break;
                }
            }
        }
        item.source = VideoEngine::prepareVideo(path.toStdString(), item.proxy);
        if (!item.source.main) {
            batch.failure = QString("Cannot open “%1”. Z reads most videos, pictures, GIFs and audio files; "
                                    "this one may be damaged or in a format FFmpeg does not know.").arg(file.fileName());
            return;
        }
        item.video = item.source.main->hasVideoStream();
        item.audio = item.source.main->hasAudioStream();
        if (!item.video && !item.audio) {
            batch.failure = QString("“%1” has no picture or sound in it.").arg(file.fileName());
            return;
        }
        if (batch.audioOnly && !item.audio) {
            batch.failure = QString("“%1” has no sound. Drop it on a video track instead.").arg(file.fileName());
            return;
        }
        item.still = item.source.main->isStill();
        item.length = item.still ? batch.stillSeconds : item.source.main->getDuration();
        if (!std::isfinite(item.length) || item.length <= 0) {
            batch.failure = QString("“%1” has no readable duration. Check that the download finished.").arg(file.fileName());
            return;
        }
        pending.insert(path, batch.items.size());
        batch.order.push_back(batch.items.size());
        batch.items.push_back(std::move(item));
    }
}

void registerItems(Project& project, std::vector<ImportItem>& items, std::set<std::string>& offline) {
    std::set<std::string> used;
    for (const auto& row : project.getTracks()) {
        for (const auto& clip : row.clips) {
            used.insert(clip.mediaId.empty() ? clip.id : clip.mediaId);
        }
    }
    for (const auto& media : project.media()) used.insert(media.id);
    auto& engine = VideoEngine::instance();
    bool restored = false;
    for (auto& item : items) {
        const auto name = QFileInfo(item.path).completeBaseName().toStdString();
        const std::string base = name.empty() ? "video" : name;
        const auto reuse = std::find_if(project.media().begin(), project.media().end(), [&](const MediaItem& m) {
            return QString::fromStdString(m.filePath) == item.path && m.datamoshProxyPath == item.proxy;
        });
        if (reuse != project.media().end()) {
            item.id = reuse->id;
        } else {
            item.id = base;
            for (int n = 2; used.count(item.id); ++n) item.id = base + "_" + std::to_string(n);
        }
        const auto sourcePath = item.path.toStdString();
        if (!used.count(item.id) || offline.contains(sourcePath) || !engine.isLoaded(item.id)) {
            engine.installVideo(item.id, std::move(item.source));
            if (offline.erase(sourcePath)) {
                ThumbnailCache::instance().invalidate(item.path);
                WaveformCache::instance().invalidate(sourcePath);
                restored = true;
            }
        }
        used.insert(item.id);
        if (!project.findMedia(item.id)) {
            auto& media = project.media().emplace_back();
            media.id = item.id;
            media.name = base;
            media.filePath = sourcePath;
            media.datamoshProxyPath = item.proxy;
            media.hasVideo = item.video;
            media.hasAudio = item.audio;
            media.still = item.still;
            if (item.still) media.duration = item.length;
        }
    }
    if (restored) AudioEngine::instance().invalidateSources();
}

int freeAudioRow(const std::vector<TimelineTrack>& tracks, double start, double end) {
    for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
        const auto& row = tracks[i];
        if (row.locked || row.type != TimelineTrackType::Audio) continue;
        if (std::none_of(row.clips.begin(), row.clips.end(), [&](const ProjectClip& c) {
            return c.timelineStart < end - 1e-6 && c.timelineStart + c.sourceDuration > start + 1e-6;
        })) return i;
    }
    return -1;
}

struct Placement {
    int video = -1;
    int audio = -1;
    std::string first;
};

bool anyVideo(const ImportBatch& batch) {
    return std::any_of(batch.items.begin(), batch.items.end(), [](const ImportItem& item) { return item.video; });
}

Placement placeItems(ImportBatch& batch, int row, double start) {
    auto& tracks = Project::instance().getTracks();
    Placement placed;
    if (batch.audioOnly) {
        placed.audio = row;
    } else {
        // a drop of sound files on a video track still lands on an audio track
if (anyVideo(batch)) {
            placed.video = row >= 0 && row < static_cast<int>(tracks.size()) &&
                                   tracks[static_cast<size_t>(row)].type == TimelineTrackType::Video
                               ? row
                               : TrackLayout::add(tracks, TimelineTrackType::Video);
        }
        double end = start;
        for (const auto index : batch.order) end += batch.items[index].length;
        if (std::any_of(batch.items.begin(), batch.items.end(), [](const auto& item) { return item.audio; })) {
            if (row >= 0) placed.audio = freeAudioRow(tracks, start, end);
            if (placed.audio < 0) placed.audio = TrackLayout::add(tracks, TimelineTrackType::Audio);
        }
    }
    for (const auto index : batch.order) {
        const auto& item = batch.items[index];
        ProjectClip clip;
        clip.mediaId = item.id;
        clip.id = TimelineEdit::uniqueClipId(tracks, item.id);
        clip.name = item.id;
        clip.filePath = item.path.toStdString();
        clip.timelineStart = start;
        clip.sourceDuration = item.length;
        const bool picture = placed.video >= 0 && item.video;
        if (picture) {
            if (item.audio) clip.linkId = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
            tracks[placed.video].clips.push_back(clip);
            if (placed.first.empty()) placed.first = clip.id;
        }
        if (item.audio && placed.audio >= 0) {
            if (picture) {
                clip.id = TimelineEdit::uniqueClipId(tracks, clip.id + "_audio");
                clip.name += " (Audio)";
            }
            if (placed.first.empty()) placed.first = clip.id;
            tracks[placed.audio].clips.push_back(std::move(clip));
        }
        start += item.length;
    }
    return placed;
}
} // namespace

void MainWindow::importVideo() {
    if (importInProgress) {
        statusBar()->showMessage("An import is already running. Wait for it or cancel before adding more.", 4000);
        return;
    }
    const QString folder = activeFilePath.isEmpty() ? QSettings().value("Media/LastFolder", QDir::homePath()).toString()
                                                   : QFileInfo(activeFilePath).absolutePath();
    const auto paths = QFileDialog::getOpenFileNames(this, "Import Media", folder, MediaTypes::dialogFilter());
    if (!paths.isEmpty()) importMediaFiles(paths);
}

void MainWindow::pasteClipboard(bool insert) {
    if (clipClipboard.empty()) {
        statusBar()->showMessage("Nothing to paste: copy clips first.", 2500);
        return;
    }
    auto& project = Project::instance();
    QStringList sources;
    for (const auto& entry : clipClipboard.clips) {
        const auto& clip = entry.clip;
        if (!clip.generator.empty()) continue;
        const auto* media = project.findMedia(clip.mediaId);
        if (media && media->filePath == clip.filePath && media->datamoshProxyPath == clip.datamoshProxyPath &&
            VideoEngine::instance().isLoaded(clip.mediaId)) continue;
        if (clip.filePath.empty()) {
            statusBar()->showMessage("A copied clip has no source. Relink it before copying.", 4500);
            return;
        }
        const auto path = QString::fromStdString(clip.filePath);
        if (!sources.contains(path)) sources << path;
    }
    const bool target = TimelineEdit::hasTargets(project.getTracks());
    std::shared_ptr<TimelineEdit::Clipboard> routed;
    if (target || !sources.isEmpty()) routed = std::make_shared<TimelineEdit::Clipboard>(clipClipboard);
    std::string reason;
    if (target && !TimelineEdit::routeClipboard(project.getTracks(), *routed, reason)) {
        statusBar()->showMessage(QString::fromStdString(reason), 4000);
        return;
    }
    if (sources.isEmpty()) {
        AppState::instance().pushUndoState(insert ? "Paste Insert" : "Paste");
        commitPaste(routed ? *routed : clipClipboard, insert, currentPlayhead);
        return;
    }
    // copied media IDs are local to a project. prepare missing sources before adding any clips
    startMediaBatch(sources, -1, currentPlayhead, std::move(routed), insert);
}

void MainWindow::commitPaste(const TimelineEdit::Clipboard& source, bool insert, double atTime) {
    auto& tracks = Project::instance().getTracks();
    const auto pasted = insert ? TimelineEdit::pasteInsertClips(tracks, source, atTime)
                               : TimelineEdit::pasteClips(tracks, source, atTime);
    afterTimelineEdit();
    applySelection(pasted, pasted.empty() ? std::string() : *pasted.begin());
    const auto count = pasted.size() == 1 ? QString("1 clip") : QString("%1 clips").arg(pasted.size());
    statusBar()->showMessage(insert ? QString("Inserted %1. Later clips moved right.").arg(count)
                                    : QString("Pasted %1.").arg(count), 2500);
}

void MainWindow::importMediaFiles(const QStringList& paths, int targetTrack, double targetTime) {
    startMediaBatch(paths, targetTrack, targetTime, {}, false);
}

void MainWindow::startMediaBatch(const QStringList& paths, int targetTrack, double targetTime,
                                std::shared_ptr<TimelineEdit::Clipboard> paste, bool insert) {
    if (paths.isEmpty()) return;
    if (importInProgress) {
        statusBar()->showMessage("Wait for the current import or cancel it, then try again.", 4000);
        return;
    }
    auto batch = std::make_shared<ImportBatch>();
    batch->paste = std::move(paste);
    batch->insert = insert;
    const auto& tracks = Project::instance().getTracks();
    if (targetTrack >= 0 && targetTrack < static_cast<int>(tracks.size())) {
        if (rejectIfTrackLocked(targetTrack)) return;
        batch->destination = tracks[targetTrack].id;
        batch->audioOnly = tracks[targetTrack].type == TimelineTrackType::Audio;
    }
    batch->position = targetTime;
    batch->stillSeconds = PreferencesDialog::getStillImageSeconds();
    batch->initialPlayhead = currentPlayhead;
    batch->revision = editCounter;
    batch->selection = timelinePanel->primaryClip();
    importInProgress = true;
    importAct->setEnabled(false);
    auto* progress = new QToolButton(this);
    progress->setObjectName("importProgress");
    progress->setText("Preparing media…  Cancel");
    progress->setAccessibleName("Cancel import");
    progress->setToolTip("Cancel import. No clips will be added.");
    // short probes finish without shifting the status bar
    progress->hide();
    QTimer::singleShot(UiMetrics::feedbackMs, progress, [this, progress] {
        if (!importInProgress || !progress->isEnabled()) return;
        statusBar()->insertPermanentWidget(0, progress);
        progress->show();
    });
    connect(progress, &QToolButton::clicked, this, [batch, progress] {
        batch->cancelled = true;
        progress->setText("Cancelling import…");
        progress->setEnabled(false);
    });
    if (importThread.joinable()) importThread.join();
    importThread = WorkerThread([this, batch, paths, progress] {
        try {
            prepare(*batch, paths, [this, progress, count = paths.size()](int i, const QString& name) {
                QMetaObject::invokeMethod(this, [progress, i, count, name] {
                    if (!progress->isEnabled()) return;
                    progress->setText(QString("Importing %1 of %2  ·  Cancel").arg(i + 1).arg(count));
                    progress->setToolTip(name + "\nCancel the whole import");
                }, Qt::QueuedConnection);
            });
        } catch (const std::exception& error) {
            qWarning() << "Import failed:" << error.what();
            batch->failure = "Could not open the selected files. Check them or try a smaller batch.";
        }
        QMetaObject::invokeMethod(this, [this, batch, progress] {
            auto* ready = new QTimer(this);
            connect(ready, &QTimer::timeout, this, [this, ready, batch, progress] {
                // nested dialog loops and in-progress gestures may still hold references into tracks
                if (QApplication::activeModalWidget() || QApplication::activePopupWidget() ||
                    QApplication::mouseButtons() != Qt::NoButton || timelinePanel->clipDragActive()) return;
                ready->stop();
                ready->deleteLater();
                statusBar()->removeWidget(progress);
                progress->deleteLater();
                importInProgress = false;
                importAct->setEnabled(true);
                auto& project = Project::instance();
                auto& tracks = project.getTracks();
                if (batch->cancelled) {
                    statusBar()->showMessage("Import cancelled. No clips added.", 3500);
                    return;
                }
                if (!batch->failure.isEmpty()) {
                    QMessageBox::warning(this, "Import Failed", batch->failure + "\n\nNo clips were added.");
                    return;
                }
                if (batch->paste) {
                    if (editCounter != batch->revision) {
                        statusBar()->showMessage("The timeline changed while preparing media. Paste again to use the new edit.", 5000);
                        return;
                    }
                    AppState::instance().pushUndoState(batch->insert ? "Paste Insert" : "Paste");
                    registerItems(project, batch->items, offlineMedia);
                    for (auto& entry : batch->paste->clips) {
                        if (!entry.clip.generator.empty()) continue;
                        const auto path = QFileInfo(QString::fromStdString(entry.clip.filePath)).absoluteFilePath();
                        for (const auto& item : batch->items) {
                            if (item.path != path) continue;
                            entry.clip.mediaId = item.id;
                            entry.clip.filePath = item.path.toStdString();
                            entry.clip.datamoshProxyPath = item.proxy;
                            break;
                        }
                    }
                    refreshMediaMetadata();
                    commitPaste(*batch->paste, batch->insert, batch->position);
                    return;
                }
                const int row = batch->destination ? TrackLayout::indexOf(tracks, *batch->destination) : -1;
                if (batch->destination && (row < 0 || tracks[row].locked ||
                    (tracks[row].type == TimelineTrackType::Audio) != batch->audioOnly)) {
                    statusBar()->showMessage("The target changed or is locked. Nothing added. Drop on an unlocked track.", 6000);
                    return;
                }
                const bool first = tracks.empty() || (batch->position < 0 && project.getDuration() == 0);
                const double start = !first && batch->position >= 0 ? batch->position : project.getDuration();
                const bool follow = !isPlaying && editCounter == batch->revision && currentPlayhead == batch->initialPlayhead &&
                                    timelinePanel->primaryClip() == batch->selection;
                const auto count = batch->order.size();
                // sound files dropped on a video track go to an audio track, so only the room there counts
                if (row >= 0 && (batch->audioOnly || anyVideo(*batch))) {
                    double end = start;
                    for (auto i : batch->order) end += batch->items[i].length;
                    const auto& clips = tracks[row].clips;
                    if (std::any_of(clips.begin(), clips.end(), [&](const ProjectClip& c) {
                        return c.timelineStart < end - 1e-6 && c.timelineStart + c.sourceDuration > start + 1e-6;
                    })) {
                        statusBar()->showMessage("Not enough room. Drop in a longer gap or on a new track.", 6000);
                        return;
                    }
                }
                AppState::instance().pushUndoState(count == 1 ? "Import media" : QString("Import %1 files").arg(count));
                registerItems(project, batch->items, offlineMedia);
                const auto placed = placeItems(*batch, row, start);
                if (placed.video >= 0) sortTrackClips(tracks[placed.video]);
                if (placed.audio >= 0) sortTrackClips(tracks[placed.audio]);
                refreshMediaMetadata();
                refreshTrackList();
                timelinePanel->setDuration(std::max(10.0, project.getDuration() + 5.0));
                if (first && follow) timelinePanel->fitSequence();
                if (follow) {
                    applySelection(TimelineEdit::expandLinked(tracks, {placed.first}), placed.first);
                    timelinePanel->revealTrack(placed.video >= 0 ? placed.video : placed.audio);
                }
                onTimelineScrubbed(follow ? start : currentPlayhead);
                refreshActiveEffectsList();
                updateStatusBar();
                QSettings().setValue("Media/LastFolder", QFileInfo(batch->items.front().path).absolutePath());
                statusBar()->showMessage(count == 1 ? "Imported: " + QFileInfo(batch->items.front().path).fileName()
                                                  : QString("Added %1 clips in order. Undo removes the batch.").arg(count), 5000);
            });
            ready->start(20);
        }, Qt::QueuedConnection);
    });
}
