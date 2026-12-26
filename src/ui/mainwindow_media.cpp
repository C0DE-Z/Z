#include "mainwindow.h"
#include "ui/dialoglayout.h"
#include "ui/preferencesdialog.h"
#include "media/mediaimporter.h"
#include "core/appstate.h"
#include "core/shortcutmanager.h"
#include "core/timecode.h"
#include "core/captions.h"
#include "core/edl.h"
#include "core/labels.h"
#include "engine/videoengine.h"
#include "engine/thumbnailcache.h"
#include "engine/waveformcache.h"
#include "engine/videodecoder.h"
#include "engine/audioengine.h"
#include "core/audiotimeline.h"
#include "engine/generators.h"
#include "engine/scenedetect.h"
#include "engine/stabilizer.h"
#include "engine/lut.h"
#include "engine/loudness.h"
#include "engine/audiovoice.h"
#include "ui/components/audiomixerpanel.h"
#include "ui/components/sourcemonitor.h"

#include <QApplication>
#include <QScopeGuard>
#include <exception>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEventLoop>
#include <QFormLayout>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QProgressDialog>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <QDateTime>
#include <QDockWidget>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QSaveFile>
#include <QSettings>
#include <QStatusBar>

#include <algorithm>
#include <limits>
#include <memory>
#include <set>
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>

namespace {

// a decoded frame (rgb rows bottom up) as a top-down picture, at most `maxSize`
QImage pictureOf(const DecodedVideoFrame& frame, QSize maxSize) {
    if (frame.width <= 0 || frame.height <= 0 ||
        frame.rgbData.size() < static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height) * 3) {
        return {};
    }
    QImage image(frame.width, frame.height, QImage::Format_RGB888);
    if (image.isNull()) return {};
    const size_t rowBytes = static_cast<size_t>(frame.width) * 3;
    for (int y = 0; y < frame.height; ++y) {
        std::copy_n(frame.rgbData.data() + static_cast<size_t>(frame.height - 1 - y) * rowBytes, rowBytes, image.scanLine(y));
    }
    if (maxSize.isValid() && (image.width() > maxSize.width() || image.height() > maxSize.height())) {
        image = image.scaled(maxSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return image;
}

SourceMonitor::FrameProvider sourceReader(const std::string& path) {
    struct Reader {
        VideoDecoder decoder;
        bool ready = false;
    };
    return [path, state = std::make_shared<Reader>()](double time, QSize size, const std::function<bool()>& cancelled) -> QImage {
        auto& decoder = state->decoder;
        if (!state->ready) state->ready = decoder.openFile(path, false);
        if (!state->ready || cancelled()) return {};
        const int scale = std::min(decoder.getWidth() / std::max(1, size.width()),
                                   decoder.getHeight() / std::max(1, size.height()));
        decoder.setPlaybackQuality(scale >= 4 ? 4 : scale >= 2 ? 2 : 1);
        DecodedVideoFrame frame;
        if (!decoder.decodeFrameAt(time, frame, cancelled) || cancelled()) return {};
        return pictureOf(frame, size);
    };
}

std::set<std::string> usedMediaIds() {
    std::set<std::string> used;
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& clip : track.clips) {
            if (clip.generator.empty()) used.insert(clip.mediaId.empty() ? clip.id : clip.mediaId);
        }
    }
    return used;
}

// runs `work` on a worker thread while a cancellable progress dialog keeps
// the window responsive (it never blocks the ui thread)
template <typename Result>
Result runWithProgress(QWidget* parent, const QString& title, const QString& label,
                       const std::function<Result(const std::function<bool(double)>&)>& work) {
    std::atomic<double> fraction{0.0};
    std::atomic<bool> cancel{false};
    auto future = std::async(std::launch::async, [&work, &fraction, &cancel] {
        return work([&fraction, &cancel](double f) {
            fraction.store(f);
            return !cancel.load();
        });
    });
    QProgressDialog progress(label, "Cancel", 0, 1000, parent);
    progress.setWindowTitle(title);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(400);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    QEventLoop loop;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
        progress.setValue(static_cast<int>(fraction.load() * 1000.0));
        if (progress.wasCanceled()) cancel.store(true);
        if (future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) loop.quit();
    });
    timer.start(50);
    loop.exec();
    timer.stop();
    progress.close();
    return future.get();
}

} // namespace

bool MainWindow::refreshMediaMetadata() {
    bool changed = false;
    auto& engine = VideoEngine::instance();
    for (auto& item : Project::instance().media()) {
        if (!engine.isLoaded(item.id) || offlineMedia.contains(item.filePath)) continue;
        int width = 0;
        int height = 0;
        engine.getVideoSize(item.id, width, height);
        const bool video = engine.hasVideoStream(item.id);
        const bool still = engine.isStill(item.id);
        // a picture keeps the length it was placed with; the file itself has none
        const double duration = still ? (item.still && item.duration > 0.0 ? item.duration : PreferencesDialog::getStillImageSeconds())
                                      : engine.getDuration(item.id);
        const double fps = video && !still ? engine.getFps(item.id) : 0.0;
        const bool audio = engine.hasAudioStream(item.id);
        if (std::abs(item.duration - duration) > 1e-6 || item.width != width || item.height != height ||
            std::abs(item.fps - fps) > 1e-6 || item.hasAudio != audio || item.hasVideo != video || item.still != still) {
            item.duration = std::max(0.0, duration);
            item.width = width;
            item.height = height;
            item.fps = std::max(0.0, fps);
            item.hasAudio = audio;
            item.hasVideo = video;
            item.still = still;
            changed = true;
        }
    }
    return changed;
}

void MainWindow::cancelDatamoshProxy() {
    if (!proxyJob) return;
    auto job = std::move(proxyJob);
    job->cancelled.store(true);
    if (job->progress) {
        job->progress->hide();
        job->progress->deleteLater();
    }
}

void MainWindow::createDatamoshProxyAsync(const ProjectClip& clip) {
    if (proxyJob || clip.filePath.empty()) return;
    const auto& id = clip.mediaId.empty() ? clip.id : clip.mediaId;
    if (pausedProxies.contains(id)) return;
    auto job = std::make_shared<ProxyJob>();
    job->mediaId = id;
    job->source = QString::fromStdString(clip.filePath);
    proxyJob = job;
    auto* progress = new QProgressDialog("Preparing video for Datamosh…", "Cancel", 0, 100, this);
    progress->setObjectName("datamoshProgress");
    progress->setWindowTitle("Preparing Datamosh");
    progress->setMinimumDuration(350);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    progress->setValue(0);
    job->progress = progress;
    connect(progress, &QProgressDialog::canceled, this, [this, job] {
        if (proxyJob != job) return;
        pausedProxies.insert(job->mediaId);
        cancelDatamoshProxy();
        statusBar()->showMessage("Datamosh canceled. The original video is unchanged. Apply the effect again to retry.", 7000);
    });

    const QPointer<MainWindow> window(this);
    codecTransitionPool.start([window, job] {
        if (job->cancelled.load()) return;
        const auto report = [job](double value) {
            const int percent = std::clamp(qRound(value * 100), 0, 100);
            QMetaObject::invokeMethod(qApp, [job, percent] {
                if (!job->cancelled.load() && job->progress) job->progress->setValue(percent);
            }, Qt::QueuedConnection);
        };
        QString path;
        VideoEngine::PreparedVideo video;
        try {
            job->cacheKey = MediaImporter::datamoshProxyPathForSource(job->source);
            path = MediaImporter::transcodeToDatamoshProxy(job->source, report, &job->cancelled);
            if (!job->cancelled.load() && !path.isEmpty()) {
                video = VideoEngine::prepareVideo(job->source.toStdString(), path.toStdString());
            }
        } catch (const std::exception& error) {
            qWarning() << "Datamosh preparation failed:" << error.what();
        }
        if (job->cancelled.load()) return;
        QMetaObject::invokeMethod(qApp, [window, job, path, video = std::move(video)]() mutable {
            if (window && window->proxyJob == job && !job->cancelled.load()) {
                window->finishDatamoshProxy(job, path, std::move(video));
            }
        }, Qt::QueuedConnection);
    });
}

void MainWindow::finishDatamoshProxy(const std::shared_ptr<ProxyJob>& job, const QString& path,
                                     VideoEngine::PreparedVideo video) {
    proxyJob.reset();
    if (job->progress) {
        job->progress->hide();
        job->progress->deleteLater();
    }
    const auto source = job->source.toStdString();
    const auto matches = [&](const ProjectClip& clip) {
        return (clip.mediaId.empty() ? clip.id : clip.mediaId) == job->mediaId && clip.filePath == source;
    };
    const auto needsProxy = [](const AppliedEffect& effect) {
        return effect.enabled && (effect.pluginId == "datamosh" || effect.pluginId == "datamosh_bloom");
    };
    auto& project = Project::instance();
    bool inUse = false;
    for (const auto& track : project.getTracks()) {
        const bool layer = std::any_of(track.layerEffects.begin(), track.layerEffects.end(), needsProxy);
        for (const auto& clip : track.clips) {
            if (matches(clip) && (layer || std::any_of(clip.effects.begin(), clip.effects.end(), needsProxy))) {
                inUse = true;
                break;
            }
        }
        if (inUse) break;
    }
    if (!inUse) {
        if (!isPlaying) onTimelineScrubbed(currentPlayhead);
        return;
    }
    if (!video.main || !video.packets || job->cacheKey != MediaImporter::datamoshProxyPathForSource(job->source)) {
        pausedProxies.insert(job->mediaId);
        statusBar()->showMessage("Datamosh unavailable. Check the source and disk space, then apply the effect again.", 8000);
        return;
    }
    clearStackPreviews();
    VideoEngine::instance().installVideo(job->mediaId, std::move(video));
    const auto proxy = path.toStdString();
    for (auto& track : project.getTracks()) {
        for (auto& clip : track.clips) {
            if (matches(clip)) clip.datamoshProxyPath = proxy;
        }
    }
    auto* media = project.findMedia(job->mediaId);
    if (media && media->filePath == source) media->datamoshProxyPath = proxy;
    statusBar()->showMessage("Datamosh ready.", 3000);
    onTimelineScrubbed(currentPlayhead);
}

void MainWindow::refreshProjectPanel() {
    // media that left the project (undo of an import, remove unused) leaves
    // the source monitor too
    if (sourceMonitor && sourceMonitor->hasMedia() && !Project::instance().findMedia(sourceMonitor->mediaId())) {
        sourceMonitor->setMedia(std::string(), QString(), 0.0, 30.0, -1.0, -1.0, false);
    }
    if (!mediaPool) return;
    const std::set<std::string> used = usedMediaIds();
    std::vector<MediaPool::Entry> entries;
    for (const auto& item : Project::instance().media()) {
        MediaPool::Entry entry;
        entry.id = QString::fromStdString(item.id);
        entry.name = QString::fromStdString(item.name);
        entry.filePath = QString::fromStdString(item.filePath);
        entry.used = used.count(item.id) > 0;
        entry.offline = offlineMedia.contains(item.filePath);
        QStringList details;
        if (entry.offline) details << "Offline";
        const double fps = item.fps > 0.0 ? item.fps : 30.0;
        if (item.still) details << "Still";
        else if (item.duration > 0.0) details << Timecode::format(item.duration, fps, timecodeFormat);
        if (item.width > 0) details << QString("%1x%2").arg(item.width).arg(item.height);
        if (item.fps > 0.0) details << QString("%1 fps").arg(item.fps, 0, 'g', 4);
        details << (!item.hasVideo ? "Audio" : item.hasAudio ? "A+V" : "V");
        if (!entry.used) details << "unused";
        entry.details = details.join(QStringLiteral(" · "));
        entry.audioOnly = !item.hasVideo;
        entry.thumbnailTime = item.still ? 0.0 : item.duration > 0.0 ? std::min(item.duration * 0.25, 2.0) : 0.0;
        entry.tooltip = QString("%1\n%2\n%3").arg(entry.name, QDir::toNativeSeparators(entry.filePath), entry.details);
        if (entry.offline) entry.tooltip += "\nRestore the original file, then double-click to retry.";
        entries.push_back(std::move(entry));
    }
    mediaPool->setEntries(entries);
}

void MainWindow::removeUnusedMedia() {
    const std::set<std::string> used = usedMediaIds();
    auto& media = Project::instance().media();
    const auto unused = std::count_if(media.begin(), media.end(), [&](const MediaItem& m) { return !used.count(m.id); });
    if (unused == 0) {
        statusBar()->showMessage("Every media item is used in the sequence.", 3000);
        return;
    }
    AppState::instance().pushUndoState("Remove Unused");
    const bool showingRemoved = sourceMonitor && sourceMonitor->hasMedia() && !used.count(sourceMonitor->mediaId());
    media.erase(std::remove_if(media.begin(), media.end(), [&](const MediaItem& m) { return !used.count(m.id); }), media.end());
    if (showingRemoved) sourceMonitor->setMedia(std::string(), QString(), 0.0, 30.0, -1.0, -1.0, false);
    refreshProjectPanel();
    statusBar()->showMessage(QString("Removed %1 unused media item%2 from the project (files are not deleted).")
                                 .arg(unused).arg(unused == 1 ? "" : "s"), 4000);
}

bool MainWindow::ensureMediaLoaded(const std::string& id) {
    const MediaItem* item = Project::instance().findMedia(id);
    if (!item || item->filePath.empty()) return false;
    const QFileInfo source(QString::fromStdString(item->filePath));
    auto& engine = VideoEngine::instance();
    bool available = false;
    if (source.isFile() && source.isReadable()) {
        if (!offlineMedia.contains(item->filePath) && engine.isLoaded(id)) return true;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const auto resetCursor = qScopeGuard([] { QApplication::restoreOverrideCursor(); });
        try {
            available = engine.loadVideo(id, item->filePath, item->datamoshProxyPath) && engine.isLoaded(id);
        } catch (const std::exception& error) {
            qWarning() << "Could not load source" << source.filePath() << error.what();
        }
    }
    const bool changed = available ? offlineMedia.erase(item->filePath) != 0 : offlineMedia.insert(item->filePath).second;
    if (changed) {
        clearStackPreviews();
        ThumbnailCache::instance().invalidate(source.filePath());
        WaveformCache::instance().invalidate(item->filePath);
        AudioEngine::instance().invalidateSources();
        refreshProjectPanel();
    }
    return available;
}

void MainWindow::createSourceMonitorPanel(QDockWidget* tabWith) {
    auto* dock = new QDockWidget("Source Monitor", this);
    dock->setObjectName("panelSourceMonitor");
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(dock);
    sourceMonitor = new SourceMonitor(dock);
    sourceMonitor->setTimecodeStyle(timecodeFormat);
    // source playback borrows the audio engine: the media alone, from the
    // monitor's playhead; the sequence's soundtrack comes back afterwards
    sourceMonitor->setAudioHooks(
        [this](double position) {
            const MediaItem* item = Project::instance().findMedia(sourceMonitor->mediaId());
            if (!item || !item->hasAudio || item->filePath.empty()) return false;
            if (isPlaying) togglePlayback();
            AudioTimelineSegment segment;
            segment.clipId = "source-monitor";
            segment.mediaId = item->id;
            segment.filePath = item->filePath;
            segment.duration = std::max(0.0, item->duration);
            segment.envelope.map = ClipTimeMap(0.0, segment.duration, ClipSpeed{});
            auto& audio = AudioEngine::instance();
            lastAudioTimeline.clear(); // the engine no longer holds the sequence's
            audio.setTimeline({segment});
            audio.setPlayheadTime(position);
            if (audio.start()) return true;
            syncAudioTimeline();
            return false;
        },
        [this] {
            auto& audio = AudioEngine::instance();
            audio.stop();
            syncAudioTimeline();
            audio.setPlayheadTime(currentPlayhead);
        },
        [] { return AudioEngine::instance().getPlayheadTime(); });
    dock->setWidget(DialogLayout::scrollPage(sourceMonitor, "sourceMonitorScroll"));
    addDockWidget(Qt::RightDockWidgetArea, dock);
    if (tabWith) {
        tabifyDockWidget(tabWith, dock);
        tabWith->raise();
    }
    sourceMonitorDock = dock;
    connect(sourceMonitor, &SourceMonitor::marksChanged, this, [this](double in, double out) {
        // saved with the media item, outside the undo history
        if (MediaItem* item = Project::instance().findMedia(sourceMonitor->mediaId())) {
            item->markIn = in;
            item->markOut = out;
            updateProjectModifiedState();
        }
    });
    connect(sourceMonitor, &SourceMonitor::insertRequested, this, [this] { sourceEdit(true); });
    connect(sourceMonitor, &SourceMonitor::overwriteRequested, this, [this] { sourceEdit(false); });
}

void MainWindow::openInSourceMonitor(const QString& mediaId) {
    if (!sourceMonitor) return;
    const std::string id = mediaId.toStdString();
    const MediaItem* item = Project::instance().findMedia(id);
    if (!item) return;
    if (!ensureMediaLoaded(id)) {
        qWarning() << "[Source] Missing or unreadable:" << QString::fromStdString(item->filePath);
        statusBar()->showMessage("Can't open this source. Restore the file shown in its tooltip and double-click to retry.", 7000);
        return;
    }
    if (refreshMediaMetadata()) refreshProjectPanel();
    item = Project::instance().findMedia(id);
    sourceMonitor->setMedia(id, QString::fromStdString(item->name), item->duration, item->fps, item->markIn, item->markOut,
                            item->hasAudio, sourceReader(item->filePath));
    if (sourceMonitorDock) {
        sourceMonitorDock->show();
        sourceMonitorDock->raise();
    }
    sourceMonitor->setFocus(Qt::OtherFocusReason);
    statusBar()->showMessage(QString("%1 in the Source Monitor: mark In (I) and Out (O), then Insert (,) or Overwrite (.).")
                                 .arg(QString::fromStdString(item->name)), 4000);
}

void MainWindow::sourceEdit(bool insert) {
    if (!sourceMonitor || !sourceMonitor->hasMedia()) {
        statusBar()->showMessage("Open a clip in the Source Monitor first (double-click it in the Project panel).", 3500);
        return;
    }
    if (!Project::instance().findMedia(sourceMonitor->mediaId())) return;
    const int track = trackControl ? trackControl->getSelectedTrack() : -1;
    placeMedia(sourceMonitor->mediaId(), sourceMonitor->rangeStart(), sourceMonitor->rangeEnd(), track, currentPlayhead,
               insert, true);
}

void MainWindow::replaceFromSource() {
    if (!sourceMonitor || !sourceMonitor->hasMedia()) {
        statusBar()->showMessage("Double-click replacement footage in Project, then mark the source In and Out.", 4500);
        return;
    }
    if (detectionScanInProgress) {
        statusBar()->showMessage("Finish or cancel the active scan before replacing footage.", 4000);
        return;
    }
    const auto id = sourceMonitor->mediaId();
    const auto* media = Project::instance().findMedia(id);
    if (!media || !ensureMediaLoaded(id)) {
        statusBar()->showMessage("The replacement footage is offline.", 4000);
        return;
    }
    const auto selection = currentSelection();
    auto edited = Project::instance().getTracks();
    const auto result = TimelineEdit::replaceSource(edited, selection, *media, sourceMonitor->rangeStart(), sourceMonitor->rangeEnd());
    if (!result.ok) {
        statusBar()->showMessage(QString::fromStdString(result.error), 4500);
        return;
    }
    const auto primary = timelinePanel->primaryClip();
    const auto targets = TimelineEdit::expandLinked(edited, selection);
    const auto name = QString::fromStdString(media->name);
    AppState::instance().pushUndoState("Replace from Source Monitor");
    Project::instance().getTracks() = std::move(edited);
    if (targets.contains(latestDetectionFrameClipId.toStdString()) || targets.contains(detectionSourceClipId.toStdString())) {
        latestDetectionFrame.reset();
        latestDetectionFrameClipId.clear();
        latestDetectionFrameSourceTime = -1.0;
        clearDetections();
    }
    refreshAutoSequenceSize();
    afterTimelineEdit();
    refreshProjectPanel();
    applySelection(selection, primary);
    statusBar()->showMessage(QString("Replaced %1 clip(s) with %2. Timing unchanged.").arg(targets.size()).arg(name), 4000);
}

bool MainWindow::placeMedia(const std::string& mediaId, double in, double out, int targetTrack, double time, bool insert,
                            bool movePlayhead) {
    const MediaItem* item = Project::instance().findMedia(mediaId);
    if (!item) return false;
    if (!ensureMediaLoaded(mediaId)) {
        statusBar()->showMessage(QString("Can't use '%1': the file is missing or unreadable.").arg(QString::fromStdString(item->name)), 5000);
        return false;
    }
    if (refreshMediaMetadata()) refreshProjectPanel();
    item = Project::instance().findMedia(mediaId);
    const double duration = item->duration > 0.0 ? item->duration
                          : item->still ? PreferencesDialog::getStillImageSeconds() : std::max(out, 0.0);
    if (out < 0.0) out = duration; // to the end of the media
    in = std::clamp(in, 0.0, duration);
    out = std::clamp(out, 0.0, duration);
    if (out - in < 1e-3) {
        statusBar()->showMessage("The source range is empty: set the In point before the Out point.", 3500);
        return false;
    }
    // the edit is made on a copy: nothing changes (and no undo step is
    // recorded) when it is refused
    std::vector<TimelineTrack> edited = Project::instance().getTracks();
    const auto usable = [&](int index, TimelineTrackType type) {
        return index >= 0 && index < static_cast<int>(edited.size()) && edited[static_cast<size_t>(index)].type == type &&
               !edited[static_cast<size_t>(index)].locked;
    };
    // prefer the target, then an unlocked track of the same type, then a new track
    int videoTrack = -1;
    int audioTrack = -1;
    const bool targeted = movePlayhead && TimelineEdit::hasTargets(edited);
    const bool newLanes = !targeted && targetTrack >= static_cast<int>(edited.size());
    if (targeted) {
        if (item->hasVideo) videoTrack = TimelineEdit::firstTarget(edited, TimelineTrackType::Video);
        if (item->hasAudio) audioTrack = TimelineEdit::firstTarget(edited, TimelineTrackType::Audio);
        if (videoTrack < 0 && audioTrack < 0) {
            statusBar()->showMessage("No targeted track matches this source. Click a V or A label first.", 4000);
            return false;
        }
        if ((videoTrack >= 0 && edited[videoTrack].locked) || (audioTrack >= 0 && edited[audioTrack].locked)) {
            statusBar()->showMessage("A destination is locked. Unlock it or change the targeted tracks.", 4000);
            return false;
        }
    }
    if (!targeted && item->hasVideo && !newLanes) {
        if (usable(targetTrack, TimelineTrackType::Video)) videoTrack = targetTrack;
        for (int t = 0; videoTrack < 0 && t < static_cast<int>(edited.size()); ++t) {
            if (usable(t, TimelineTrackType::Video)) videoTrack = t;
        }
    }
    if (!targeted && item->hasAudio && !newLanes) {
        if (usable(targetTrack, TimelineTrackType::Audio)) audioTrack = targetTrack;
        for (int t = 0; audioTrack < 0 && t < static_cast<int>(edited.size()); ++t) {
            if (usable(t, TimelineTrackType::Audio)) audioTrack = t;
        }
    }
    if (!targeted && item->hasVideo && videoTrack < 0) {
        videoTrack = TrackLayout::add(edited, TimelineTrackType::Video);
        if (audioTrack >= videoTrack) ++audioTrack;
    }
    if (!targeted && item->hasAudio && audioTrack < 0) audioTrack = TrackLayout::add(edited, TimelineTrackType::Audio);

    ProjectClip base;
    base.mediaId = item->id;
    base.name = item->name;
    base.filePath = item->filePath;
    base.datamoshProxyPath = item->datamoshProxyPath;
    base.sourceStart = in;
    base.sourceDuration = out - in;
    base.timelineStart = time;
    std::vector<TimelineEdit::PlacedClip> placed;
    const std::string linkId = videoTrack >= 0 && audioTrack >= 0
        ? "link_" + item->id + "_" + QString::number(QDateTime::currentMSecsSinceEpoch(), 36).toStdString() : std::string();
    if (videoTrack >= 0) {
        ProjectClip video = base;
        video.id = TimelineEdit::uniqueClipId(edited, item->id);
        video.linkId = linkId;
        placed.push_back({videoTrack, video});
    }
    if (audioTrack >= 0) {
        ProjectClip audio = base;
        audio.id = TimelineEdit::uniqueClipId(edited, item->id + "_audio");
        if (!placed.empty() && audio.id == placed.front().clip.id) audio.id += "_2";
        audio.name += " (Audio)";
        audio.linkId = linkId;
        placed.push_back({audioTrack, audio});
    }
    const auto result = insert ? TimelineEdit::insertClips(edited, time, placed) : TimelineEdit::overwriteClips(edited, time, placed);
    const QString stepName = insert ? "Insert" : "Overwrite";
    if (!result.ok) {
        statusBar()->showMessage(QString::fromStdString(result.error), 4000);
        return false;
    }
    AppState::instance().pushUndoState(QString("%1 %2").arg(stepName, QString::fromStdString(item->name)));
    Project::instance().getTracks() = std::move(edited);
    std::set<std::string> ids;
    for (const auto& p : placed) ids.insert(p.clip.id);
    afterTimelineEdit();
    refreshProjectPanel();
    applySelection(ids, placed.front().clip.id);
    if (newLanes && timelinePanel) timelinePanel->revealTrack(placed.front().track);
    onTimelineScrubbed(movePlayhead ? time + (out - in) : currentPlayhead);
    statusBar()->showMessage(QString("%1: %2 (%3) at %4.")
                                 .arg(stepName, QString::fromStdString(item->name),
                                      Timecode::format(out - in, item->fps > 0.0 ? item->fps : 30.0, timecodeFormat),
                                      Timecode::format(time, sequenceFrameRate(), timecodeFormat)), 4000);
    return true;
}

void MainWindow::matchFrame() {
    if (!sourceMonitor) return;
    auto& tracks = Project::instance().getTracks();
    const auto spans = [&](const ProjectClip& c) {
        return c.enabled && currentPlayhead >= c.timelineStart - 1e-9 && currentPlayhead < c.timelineStart + c.sourceDuration - 1e-9;
    };
    const bool targeted = TimelineEdit::hasTargets(tracks);
    const ProjectClip* clip = nullptr;
    if (!targeted) {
        const ProjectClip* selected = currentClip();
        if (selected && spans(*selected) && selected->generator.empty()) clip = selected;
    }
    for (int pass = 0; pass < 2 && !clip; ++pass) {
        const TimelineTrackType type = pass == 0 ? TimelineTrackType::Video : TimelineTrackType::Audio;
        for (auto it = tracks.rbegin(); it != tracks.rend() && !clip; ++it) {
            if (it->type != type || it->hidden || (targeted && !it->targeted)) continue;
            for (const auto& c : it->clips) {
                if (spans(c) && c.generator.empty() && !c.filePath.empty()) {
                    clip = &c;
                    break;
                }
            }
        }
    }
    if (!clip) {
        statusBar()->showMessage("Match Frame: no clip with media under the playhead.", 3000);
        return;
    }
    const std::string mediaId = clip->mediaId.empty() ? clip->id : clip->mediaId;
    if (!Project::instance().findMedia(mediaId)) {
        Project::instance().addMissingMediaFromClips();
        refreshProjectPanel();
    }
    const double frame = pictureSourceTime(*clip, currentPlayhead);
    const double a = clip->sourceAtTimeline(clip->timelineStart);
    const double b = clip->sourceAtTimeline(clip->timelineStart + clip->sourceDuration);
    const double in = std::max(0.0, std::min(a, b));
    const double out = std::max(a, b);
    openInSourceMonitor(QString::fromStdString(mediaId));
    if (!sourceMonitor->hasMedia() || sourceMonitor->mediaId() != mediaId) return;
    sourceMonitor->setMarkIn(in);
    sourceMonitor->setMarkOut(out);
    sourceMonitor->setPosition(frame);
    if (mediaPool) mediaPool->selectMedia(QString::fromStdString(mediaId));
    statusBar()->showMessage(QString("Match Frame: %1 at %2.")
                                 .arg(QString::fromStdString(clip->name),
                                      Timecode::format(frame, sourceMonitor->fps(), timecodeFormat)), 3000);
}

void MainWindow::scaleSelectionToFrame(bool fill) {
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    std::vector<ProjectClip*> targets;
    for (auto& track : tracks) {
        if (track.type != TimelineTrackType::Video) continue;
        for (auto& c : track.clips) {
            if (!selection.count(c.id) || c.generator == Generators::kAdjustment) continue;
            if (track.locked) {
                statusBar()->showMessage("A selected clip is on a locked track. Unlock the track to edit it.", 3000);
                return;
            }
            targets.push_back(&c);
        }
    }
    if (targets.empty()) {
        statusBar()->showMessage("Select a video clip first.", 2500);
        return;
    }
    AppState::instance().pushUndoState(fill ? "Fill Frame" : "Fit to Frame");
    const QSize frame = sequenceFrameSize();
    for (ProjectClip* c : targets) {
        // the picture is fitted inside the frame at 100%; filling scales it
        // until both sides reach the frame's edges
        double scale = 100.0;
        const QSize source = clipSourceSize(*c);
        if (fill && source.isValid() && source.height() > 0 && frame.height() > 0) {
            const double sourceAspect = static_cast<double>(source.width()) / source.height();
            const double frameAspect = static_cast<double>(frame.width()) / frame.height();
            scale = 100.0 * std::max(sourceAspect / frameAspect, frameAspect / sourceAspect);
        }
        const double content = std::clamp(c->contentAtTimeline(currentPlayhead), 0.0, std::max(0.0, c->sourceSpan()));
        c->transform.set(ClipTransform::Scale, scale, content);
        if (!c->transform.uniformScale) c->transform.set(ClipTransform::ScaleWidth, scale, content);
    }
    if (timelinePanel) timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
    statusBar()->showMessage(QString(fill ? "Filled the frame (%1 clip%2)." : "Fitted to the frame (%1 clip%2).")
                                 .arg(targets.size()).arg(targets.size() == 1 ? "" : "s"), 3000);
}

void MainWindow::sceneEditDetection() {
    const ProjectClip* clip = currentClip();
    const TimelineTrack* track = nullptr;
    motionTargetClip(&track);
    if (!clip || !track || track->type != TimelineTrackType::Video || clip->filePath.empty() || !clip->generator.empty()) {
        statusBar()->showMessage("Select a video clip to detect its scene edits.", 3000);
        return;
    }
    QDialog dialog(this);
    dialog.setObjectName("sceneDetectDialog");
    dialog.setWindowTitle("Scene Edit Detection");
    auto* layout = new QVBoxLayout(&dialog);
    auto* intro = new QLabel("Finds the hard cuts in this clip's footage (for example an edited video that was exported "
                             "as one file) and cuts the clip into its shots.", &dialog);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* applyCuts = new QCheckBox("Apply a cut at each scene edit point", &dialog);
    applyCuts->setObjectName("sceneDetectCuts");
    applyCuts->setChecked(true);
    auto* addMarkers = new QCheckBox("Create a marker at each scene edit point", &dialog);
    addMarkers->setObjectName("sceneDetectMarkers");
    layout->addWidget(applyCuts);
    layout->addWidget(addMarkers);
    auto* form = new QFormLayout();
    auto* sensitivity = new QComboBox(&dialog);
    sensitivity->setObjectName("sceneDetectSensitivity");
    sensitivity->addItem("Low (only obvious cuts)", 0.45);
    sensitivity->addItem("Medium", 0.30);
    sensitivity->addItem("High (also soft cuts)", 0.18);
    sensitivity->setCurrentIndex(1);
    form->addRow("Sensitivity", sensitivity);
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText("Analyze");
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;
    if (!applyCuts->isChecked() && !addMarkers->isChecked()) return;
    QString message;
    runSceneDetection(clip->id, applyCuts->isChecked(), addMarkers->isChecked(), sensitivity->currentData().toDouble(), &message);
    statusBar()->showMessage(message, 6000);
}

bool MainWindow::runSceneDetection(const std::string& clipId, bool applyCuts, bool addMarkers, double threshold, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    auto& tracks = Project::instance().getTracks();
    const auto at = TimelineEdit::findClip(tracks, clipId);
    if (!at) {
        say("The clip is gone.");
        return false;
    }
    // copy what the analysis needs: the project may change while it runs
    const ProjectClip clip = tracks[static_cast<size_t>(at.track)].clips[static_cast<size_t>(at.clip)];
    if (applyCuts && tracks[static_cast<size_t>(at.track)].locked) {
        say("The clip's track is locked. Unlock it to cut the clip.");
        return false;
    }
    const double a = clip.sourceAtTimeline(clip.timelineStart);
    const double b = clip.sourceAtTimeline(clip.timelineStart + clip.sourceDuration);
    SceneDetect::Options options;
    options.threshold = std::clamp(threshold, 0.05, 0.95);
    const std::string path = clip.filePath;
    const SceneDetect::Result result = runWithProgress<SceneDetect::Result>(
        this, "Scene Edit Detection", "Detecting scene edits…", [path, a, b, options](const std::function<bool(double)>& progress) {
            return SceneDetect::detect(path, std::min(a, b), std::max(a, b), options, progress);
        });
    if (result.cancelled) {
        say("Scene Edit Detection cancelled; nothing changed.");
        return false;
    }
    if (!result.ok) {
        say(QString("Scene Edit Detection failed: %1").arg(QString::fromStdString(result.error)));
        return false;
    }
    // the clip must still be the one that was analysed
    const auto now = TimelineEdit::findClip(tracks, clipId);
    const ProjectClip* current = now ? &tracks[static_cast<size_t>(now.track)].clips[static_cast<size_t>(now.clip)] : nullptr;
    if (!current || std::abs(current->sourceStart - clip.sourceStart) > 1e-9 ||
        std::abs(current->sourceDuration - clip.sourceDuration) > 1e-9 ||
        std::abs(current->timelineStart - clip.timelineStart) > 1e-9) {
        say("The clip changed during the analysis; nothing was cut. Run Scene Edit Detection again.");
        return false;
    }
    const double frame = 1.0 / std::max(1.0, VideoEngine::instance().getFps(clip.mediaId.empty() ? clip.id : clip.mediaId));
    std::vector<double> times;
    for (double cut : result.cuts) {
        const double t = clip.timelineAtContent(cut - clip.sourceStart);
        if (t > clip.timelineStart + frame * 0.5 && t < clip.timelineStart + clip.sourceDuration - frame * 0.5) times.push_back(t);
    }
    std::sort(times.begin(), times.end());
    if (times.empty()) {
        say(QString("No scene edits found in %1 frames.").arg(result.framesAnalysed));
        return true;
    }
    AppState::instance().pushUndoState(QString("Scene Edit Detection (%1)").arg(times.size()));
    if (applyCuts) {
        // latest first: the original clip (and its linked audio) keeps its id
        // on the left of every cut
        for (auto t = times.rbegin(); t != times.rend(); ++t) splitLinkedClips(tracks, clipId, *t);
    }
    if (addMarkers) {
        auto& markers = Project::instance().getMarkers();
        int number = 0;
        for (double t : times) {
            TimelineMarker marker;
            marker.id = "marker_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toStdString();
            marker.time = t;
            marker.name = "Scene " + std::to_string(++number);
            marker.color = "#2FBFDE"; // cerulean
            markers.push_back(std::move(marker));
        }
        Project::instance().sortMarkers();
        refreshMarkersPanel();
    }
    afterTimelineEdit();
    say(QString("Scene Edit Detection: %1 scene edit%2 found in %3 frames%4.")
            .arg(times.size()).arg(times.size() == 1 ? "" : "s").arg(result.framesAnalysed)
            .arg(applyCuts ? QString(", clip cut into %1 shots").arg(times.size() + 1) : QString()));
    return true;
}

void MainWindow::stabilizeClip() {
    const ProjectClip* clip = currentClip();
    const TimelineTrack* track = nullptr;
    motionTargetClip(&track);
    if (!clip || !track || track->type != TimelineTrackType::Video || clip->filePath.empty() || !clip->generator.empty()) {
        statusBar()->showMessage("Select a video clip to stabilize.", 3000);
        return;
    }
    if (!Stabilizer::available()) {
        statusBar()->showMessage("This build of Z has no OpenCV, which the stabilizer needs.", 5000);
        return;
    }
    QDialog dialog(this);
    dialog.setObjectName("stabilizerDialog");
    dialog.setWindowTitle("Warp Stabilizer");
    auto* layout = new QVBoxLayout(&dialog);
    auto* intro = new QLabel("Smooths camera shake. The correction is written as Motion keyframes (Position, Scale, Rotation) "
                             "for every frame, replacing the clip's own Motion keyframes; Undo restores them.", &dialog);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* form = new QFormLayout();
    auto* smoothness = new QSpinBox(&dialog);
    smoothness->setObjectName("stabilizerSmoothness");
    smoothness->setRange(1, 100);
    smoothness->setValue(50);
    smoothness->setSuffix(" %");
    form->addRow("Smoothness", smoothness);
    auto* method = new QComboBox(&dialog);
    method->setObjectName("stabilizerMethod");
    method->addItem("Position, Scale, Rotation");
    method->addItem("Position");
    form->addRow("Method", method);
    auto* framing = new QComboBox(&dialog);
    framing->setObjectName("stabilizerFraming");
    framing->addItem("Stabilize, Crop, Auto-scale");
    framing->addItem("Stabilize Only (borders may show)");
    form->addRow("Framing", framing);
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText("Analyze");
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;
    Stabilizer::Options options;
    options.smoothness = smoothness->value() / 100.0;
    options.rotationAndScale = method->currentIndex() == 0;
    options.autoScale = framing->currentIndex() == 0;
    QString message;
    runStabilizer(clip->id, options, &message);
    statusBar()->showMessage(message, 6000);
}

bool MainWindow::runStabilizer(const std::string& clipId, const Stabilizer::Options& options, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    auto& tracks = Project::instance().getTracks();
    const auto at = TimelineEdit::findClip(tracks, clipId);
    if (!at || tracks[static_cast<size_t>(at.track)].type != TimelineTrackType::Video) {
        say("Select a video clip to stabilize.");
        return false;
    }
    if (tracks[static_cast<size_t>(at.track)].locked) {
        say("The clip's track is locked. Unlock it to stabilize the clip.");
        return false;
    }
    const ProjectClip clip = tracks[static_cast<size_t>(at.track)].clips[static_cast<size_t>(at.clip)];
    const double a = clip.sourceAtTimeline(clip.timelineStart);
    const double b = clip.sourceAtTimeline(clip.timelineStart + clip.sourceDuration);
    const std::string path = clip.filePath;
    const Stabilizer::Result result = runWithProgress<Stabilizer::Result>(
        this, "Warp Stabilizer", "Analyzing camera motion…", [path, a, b, options](const std::function<bool(double)>& progress) {
            return Stabilizer::analyze(path, std::min(a, b), std::max(a, b), options, progress);
        });
    if (result.cancelled) {
        say("Stabilizing cancelled; nothing changed.");
        return false;
    }
    if (!result.ok) {
        say(QString("Could not stabilize the clip: %1").arg(QString::fromStdString(result.error)));
        return false;
    }
    const auto now = TimelineEdit::findClip(tracks, clipId);
    ProjectClip* target = now ? &tracks[static_cast<size_t>(now.track)].clips[static_cast<size_t>(now.clip)] : nullptr;
    if (!target || std::abs(target->sourceStart - clip.sourceStart) > 1e-9 ||
        std::abs(target->sourceDuration - clip.sourceDuration) > 1e-9) {
        say("The clip changed during the analysis; nothing was applied. Stabilize it again.");
        return false;
    }
    AppState::instance().pushUndoState("Warp Stabilizer");
    target = &tracks[static_cast<size_t>(now.track)].clips[static_cast<size_t>(now.clip)];
    // the picture's fitted size as a share of the frame (as the compositor fits it)
    const QSize frame = sequenceFrameSize();
    const QSize source = clipSourceSize(*target);
    double fitW = 1.0;
    double fitH = 1.0;
    if (source.isValid() && source.height() > 0 && frame.height() > 0) {
        const double sourceAspect = static_cast<double>(source.width()) / source.height();
        const double frameAspect = static_cast<double>(frame.width()) / frame.height();
        if (std::abs(sourceAspect - frameAspect) > 0.01 * frameAspect) {
            if (sourceAspect > frameAspect) {
                fitH = frameAspect / sourceAspect;
            } else {
                fitW = sourceAspect / frameAspect;
            }
        }
    }
    ClipTransform& transform = target->transform;
    for (ClipTransform::Property p : {ClipTransform::PositionX, ClipTransform::PositionY, ClipTransform::Scale,
                                      ClipTransform::ScaleWidth, ClipTransform::Rotation}) {
        transform.curves[p].clear();
    }
    // rotation is measured about the picture's centre
    transform.curves[ClipTransform::AnchorX].clear();
    transform.curves[ClipTransform::AnchorY].clear();
    transform.values[ClipTransform::AnchorX] = 0.5;
    transform.values[ClipTransform::AnchorY] = 0.5;
    transform.values[ClipTransform::PositionX] = 0.5;
    transform.values[ClipTransform::PositionY] = 0.5;
    transform.values[ClipTransform::Rotation] = 0.0;
    transform.values[ClipTransform::Scale] = 100.0 * result.autoScale;
    transform.values[ClipTransform::ScaleWidth] = 100.0 * result.autoScale;
    // match the decoder's frame-boundary tolerance so corrections start with their frames
    const double lead = 0.0002;
    const auto key = [&](ClipTransform::Property p, double content, double value) {
        transform.curves[p].insertKeyframe(std::max(0.0, content - lead), value, InterpolationMode::Step);
    };
    for (const Stabilizer::FrameCorrection& c : result.frames) {
        const double content = c.time - target->sourceStart;
        const double scale = result.autoScale * c.scale;
        // the content shift, in frame fractions at the picture's displayed size
        key(ClipTransform::PositionX, content, 0.5 + c.dx * fitW * scale);
        key(ClipTransform::PositionY, content, 0.5 + c.dy * fitH * scale);
        if (options.rotationAndScale) {
            key(ClipTransform::Rotation, content, c.angle);
            key(ClipTransform::Scale, content, 100.0 * scale);
            if (!transform.uniformScale) key(ClipTransform::ScaleWidth, content, 100.0 * scale);
        }
    }
    if (timelinePanel) timelinePanel->update();
    onTimelineScrubbed(currentPlayhead);
    say(QString("Stabilized %1 frames%2.").arg(result.frames.size())
            .arg(options.autoScale ? QString(", scaled to %1% to hide the borders").arg(result.autoScale * 100.0, 0, 'f', 1)
                                   : QString()));
    return true;
}

QJsonObject MainWindow::captionStyle(const QString& text) const {
    QJsonObject settings = Generators::defaultSettings(Generators::kText);
    settings["text"] = text;
    settings["size"] = 54;
    settings["bold"] = false;
    settings["shadow"] = false;
    settings["y"] = 0.88;
    settings["background"] = true;
    settings["backgroundColor"] = "#000000";
    settings["backgroundOpacity"] = 0.7;
    settings["padding"] = 12;
    return settings;
}

bool MainWindow::importCaptionsFile(const QString& path, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        say(QString("Could not read %1: %2").arg(QDir::toNativeSeparators(path), file.errorString()));
        return false;
    }
    QString warning;
    const std::vector<Captions::Cue> cues = Captions::parseSrt(QString::fromUtf8(file.readAll()), &warning);
    if (cues.empty()) {
        say(warning);
        return false;
    }
    AppState::instance().pushUndoState("Import Captions");
    auto& tracks = Project::instance().getTracks();
    const int row = TrackLayout::add(tracks, TimelineTrackType::Video, "Captions");
    auto& captions = tracks[row];
    for (size_t i = 0; i < cues.size(); ++i) {
        const Captions::Cue& cue = cues[i];
        // overlapping cues: the earlier one ends where the next begins
        double end = cue.end;
        if (i + 1 < cues.size()) end = std::min(end, cues[i + 1].start);
        if (end - cue.start < 0.01) continue;
        ProjectClip clip;
        clip.id = "cap_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toStdString();
        clip.mediaId = clip.id;
        clip.generator = Generators::kText;
        clip.generatorSettings = captionStyle(cue.text);
        clip.name = Generators::clipName(clip.generator, clip.generatorSettings).toStdString();
        clip.label = "#A690E0";
        clip.timelineStart = cue.start;
        clip.sourceDuration = end - cue.start;
        captions.clips.push_back(std::move(clip));
    }
    const size_t placed = captions.clips.size();
    afterTimelineEdit();
    say(QString("Imported %1 caption%2 from %3 onto a new Captions track.%4")
            .arg(placed).arg(placed == 1 ? "" : "s").arg(QFileInfo(path).fileName(), warning.isEmpty() ? QString() : " " + warning));
    return true;
}

bool MainWindow::exportCaptionsFile(const QString& path, int trackIndex, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    const auto& tracks = Project::instance().getTracks();
    const auto hasText = [](const TimelineTrack& t) {
        return std::any_of(t.clips.begin(), t.clips.end(), [](const ProjectClip& c) { return c.generator == Generators::kText; });
    };
    // the given track when it has text clips, else the captions track, else
    // the first track with text
    int source = trackIndex >= 0 && trackIndex < static_cast<int>(tracks.size()) && hasText(tracks[static_cast<size_t>(trackIndex)])
                     ? trackIndex : -1;
    for (int t = 0; source < 0 && t < static_cast<int>(tracks.size()); ++t) {
        if (tracks[static_cast<size_t>(t)].name == "Captions" && hasText(tracks[static_cast<size_t>(t)])) source = t;
    }
    for (int t = 0; source < 0 && t < static_cast<int>(tracks.size()); ++t) {
        if (hasText(tracks[static_cast<size_t>(t)])) source = t;
    }
    if (source < 0) {
        say("There are no text clips to export as captions.");
        return false;
    }
    std::vector<Captions::Cue> cues;
    for (const ProjectClip& clip : tracks[static_cast<size_t>(source)].clips) {
        if (clip.generator != Generators::kText || !clip.enabled) continue;
        Captions::Cue cue;
        cue.start = clip.timelineStart;
        cue.end = clip.timelineStart + clip.sourceDuration;
        cue.text = clip.generatorSettings.value("text").toString();
        cues.push_back(std::move(cue));
    }
    std::sort(cues.begin(), cues.end(), [](const Captions::Cue& a, const Captions::Cue& b) { return a.start < b.start; });
    QSaveFile file(path);
    const QByteArray data = Captions::formatSrt(cues).toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        say(QString("Could not write %1: %2").arg(QDir::toNativeSeparators(path), file.errorString()));
        return false;
    }
    say(QString("Exported %1 caption%2 from \"%3\" to %4.")
            .arg(cues.size()).arg(cues.size() == 1 ? "" : "s")
            .arg(QString::fromStdString(tracks[static_cast<size_t>(source)].name), QFileInfo(path).fileName()));
    return true;
}

void MainWindow::importCaptions() {
    const QString path = QFileDialog::getOpenFileName(this, "Import Captions", QString(), "SubRip captions (*.srt);;All Files (*)");
    if (path.isEmpty()) return;
    QString message;
    importCaptionsFile(path, &message);
    statusBar()->showMessage(message, 6000);
}

void MainWindow::exportCaptions() {
    const QString path = QFileDialog::getSaveFileName(this, "Export Captions", "captions.srt", "SubRip captions (*.srt)");
    if (path.isEmpty()) return;
    QString message;
    exportCaptionsFile(path, trackControl ? trackControl->getSelectedTrack() : -1, &message);
    statusBar()->showMessage(message, 6000);
}

bool MainWindow::setEffectLut(const std::string& instanceId, const QString& path, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    Lut::Cube cube;
    QString error;
    if (!Lut::loadCube(path, cube, &error)) {
        say(QString("Can't use %1 as a LUT: %2").arg(QFileInfo(path).fileName(), error));
        return false;
    }
    auto* effects = activeEffects();
    if (!effects) return false;
    const auto it = std::find_if(effects->begin(), effects->end(), [&](const AppliedEffect& e) { return e.instanceId == instanceId; });
    if (it == effects->end()) {
        say("The effect is gone.");
        return false;
    }
    AppState::instance().pushUndoState("Choose LUT");
    it->resource = QFileInfo(path).absoluteFilePath().toStdString();
    refreshActiveEffectsList();
    onTimelineScrubbed(currentPlayhead);
    say(QString("LUT: %1 (%2x%2x%2).").arg(QFileInfo(path).fileName()).arg(cube.size));
    return true;
}

void MainWindow::chooseLutFile(const std::string& instanceId) {
    QSettings settings;
    const QString path = QFileDialog::getOpenFileName(this, "Choose a LUT", settings.value("Effects/LutFolder").toString(),
                                                      "Cube LUTs (*.cube);;All Files (*)");
    if (path.isEmpty()) return;
    settings.setValue("Effects/LutFolder", QFileInfo(path).absolutePath());
    QString message;
    setEffectLut(instanceId, path, &message);
    statusBar()->showMessage(message, 5000);
}

bool MainWindow::measureSequenceLoudness(QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    double start = 0.0;
    double end = Project::instance().getDuration();
    const bool ranged = markIn >= 0.0 && markOut > markIn + 1e-3;
    if (ranged) {
        start = markIn;
        end = markOut;
    }
    if (end - start <= 1e-3) {
        say("The sequence is empty: there is nothing to measure.");
        return false;
    }
    const std::vector<AudioTimelineSegment> segments =
        AudioTimeline::build(Project::instance().getTracks(), Project::instance().mediaDurations());
    const float master = static_cast<float>(Project::instance().getMasterVolume());
    const AudioBusConfig buses = AudioTimeline::buses(Project::instance().getTracks(), Project::instance().masterAudioEffects());
    const Loudness::Result result = runWithProgress<Loudness::Result>(
        this, "Loudness", "Measuring the loudness of the mix…",
        [segments, start, end, master, buses](const std::function<bool(double)>& progress) {
            return Loudness::measure(segments, start, end - start, master, progress, &buses);
        });
    if (result.cancelled) {
        say("Loudness measurement cancelled.");
        return false;
    }
    if (!result.ok) {
        say(QString("Loudness measurement failed: %1").arg(QString::fromStdString(result.error)));
        return false;
    }
    const auto lufs = [](double value) { return QString::fromStdString(Loudness::format(value)); };
    const QString range = ranged ? QString("In to Out (%1 s)").arg(end - start, 0, 'f', 1)
                                 : QString("the whole sequence (%1 s)").arg(end - start, 0, 'f', 1);
    const QString details = QString(
        "Measured over %1, after the master volume.\n"
        "Integrated: %2 (gated, ITU-R BS.1770-4)\n"
        "Loudness range: %3 LU (EBU Tech 3342)\n"
        "Max short-term (3 s): %4\n"
        "Max momentary (400 ms): %5\n"
        "Sample peak: %6 (not true peak)%7")
        .arg(range, lufs(result.integrated))
        .arg(result.loudnessRange, 0, 'f', 1)
        .arg(lufs(result.maxShortTerm), lufs(result.maxMomentary),
             QString::fromStdString(Loudness::format(result.samplePeakDb, "dBFS")),
             result.error.empty() ? QString() : "\n" + QString::fromStdString(result.error));
    if (audioMixerPanel) {
        audioMixerPanel->setLoudnessReadout(QString("I %1\nLRA %2 LU")
            .arg(std::isfinite(result.integrated) ? QString::number(result.integrated, 'f', 1) : QString("-inf"))
            .arg(result.loudnessRange, 0, 'f', 1), details);
    }
    say(QString("Loudness of %1: %2 integrated, range %3 LU, sample peak %4.")
            .arg(range, lufs(result.integrated))
            .arg(result.loudnessRange, 0, 'f', 1)
            .arg(QString::fromStdString(Loudness::format(result.samplePeakDb, "dBFS"))));
    return true;
}

bool MainWindow::exportEdlFile(const QString& path, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    const auto& tracks = Project::instance().getTracks();
    Edl::Options options;
    options.fps = sequenceFrameRate();
    options.title = currentProjectPath.isEmpty() ? QString("Sequence") : QFileInfo(currentProjectPath).completeBaseName();
    const int selected = trackControl ? trackControl->getSelectedTrack() : -1;
    if (selected >= 0 && selected < static_cast<int>(tracks.size()) &&
        tracks[static_cast<size_t>(selected)].type == TimelineTrackType::Video) {
        options.videoTrack = selected;
    }
    const Edl::Result result = Edl::exportCmx3600(tracks, options);
    if (result.events == 0) {
        say("There are no clips to list in an EDL.");
        return false;
    }
    QSaveFile file(path);
    const QByteArray data = result.text.toUtf8() + "\r\n";
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        say(QString("Could not write %1: %2").arg(QDir::toNativeSeparators(path), file.errorString()));
        return false;
    }
    say(QString("Exported %1 event%2 to %3.%4").arg(result.events).arg(result.events == 1 ? "" : "s")
            .arg(QFileInfo(path).fileName(), result.notes.isEmpty() ? QString() : " " + result.notes.join(" ")));
    return true;
}

void MainWindow::exportEdl() {
    const QString suggested = (currentProjectPath.isEmpty() ? QString("sequence") : QFileInfo(currentProjectPath).completeBaseName()) + ".edl";
    const QString path = QFileDialog::getSaveFileName(this, "Export EDL", suggested, "CMX 3600 EDL (*.edl)");
    if (path.isEmpty()) return;
    QString message;
    exportEdlFile(path, &message);
    statusBar()->showMessage(message, 8000);
}

bool MainWindow::runAutoDuck(const std::vector<std::string>& musicClipIds, const std::vector<int>& dialogueTracks,
                             const AutoDuck::Options& options, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    auto& tracks = Project::instance().getTracks();
    std::vector<std::string> music;
    double rangeStart = std::numeric_limits<double>::max();
    double rangeEnd = 0.0;
    for (const std::string& id : musicClipIds) {
        const auto at = TimelineEdit::findClip(tracks, id);
        if (!at) continue;
        const TimelineTrack& track = tracks[static_cast<size_t>(at.track)];
        if (track.type != TimelineTrackType::Audio) continue;
        if (track.locked) {
            say("A music clip is on a locked track. Unlock it to add ducking keyframes.");
            return false;
        }
        const ProjectClip& clip = track.clips[static_cast<size_t>(at.clip)];
        music.push_back(id);
        rangeStart = std::min(rangeStart, clip.timelineStart);
        rangeEnd = std::max(rangeEnd, clip.timelineStart + clip.sourceDuration);
    }
    if (music.empty()) {
        say("Select the music clips to duck (on audio tracks).");
        return false;
    }
    // the dialogue: only the chosen tracks are heard (mute and solo off
    // elsewhere), as their own mix
    std::vector<TimelineTrack> dialogue = tracks;
    bool anyDialogue = false;
    for (int t = 0; t < static_cast<int>(dialogue.size()); ++t) {
        TimelineTrack& track = dialogue[static_cast<size_t>(t)];
        const bool chosen = std::find(dialogueTracks.begin(), dialogueTracks.end(), t) != dialogueTracks.end() &&
                            track.type == TimelineTrackType::Audio;
        for (const std::string& id : music) {
            track.clips.erase(std::remove_if(track.clips.begin(), track.clips.end(),
                [&id](const ProjectClip& c) { return c.id == id; }), track.clips.end());
        }
        track.solo = false;
        track.muted = !chosen;
        anyDialogue = anyDialogue || (chosen && !track.clips.empty());
    }
    if (!anyDialogue) {
        say("Choose the dialogue tracks to duck under (audio tracks with clips).");
        return false;
    }
    const double margin = std::max(0.0, options.fade);
    const double start = std::max(0.0, rangeStart - margin);
    const double end = rangeEnd + margin;
    const std::vector<AudioTimelineSegment> segments = AudioTimeline::build(dialogue, Project::instance().mediaDurations());
    constexpr int kRate = 48000;
    constexpr double kWindow = 0.05;
    struct Analysis {
        bool cancelled = false;
        std::vector<double> levels;
    };
    const Analysis analysis = runWithProgress<Analysis>(this, "Auto Duck", "Listening to the dialogue…",
        [segments, start, end](const std::function<bool(double)>& progress) {
            Analysis result;
            AudioMixer mixer(kRate);
            const int64_t first = static_cast<int64_t>(std::llround(start * kRate));
            const int64_t total = std::max<int64_t>(1, static_cast<int64_t>(std::llround((end - start) * kRate)));
            std::vector<float> stereo(static_cast<size_t>(total) * 2, 0.0f);
            constexpr int kBlock = 4800;
            for (int64_t done = 0; done < total; done += kBlock) {
                const int count = static_cast<int>(std::min<int64_t>(kBlock, total - done));
                mixer.render(segments, first + done, count, 1.0f, stereo.data() + static_cast<size_t>(done) * 2);
                if (!progress(static_cast<double>(done + count) / static_cast<double>(total))) {
                    result.cancelled = true;
                    return result;
                }
            }
            result.levels = AutoDuck::rmsLevels(stereo, kRate, kWindow);
            return result;
        });
    if (analysis.cancelled) {
        say("Auto Duck cancelled; nothing changed.");
        return false;
    }
    const std::vector<AutoDuck::Interval> speech = AutoDuck::activity(analysis.levels, start, kWindow, options);
    // keyframes for each music clip (replacing its own volume keyframes)
    std::vector<std::pair<std::string, std::vector<GainKey>>> planned;
    int replaced = 0;
    for (const std::string& id : music) {
        const auto at = TimelineEdit::findClip(tracks, id);
        if (!at) continue;
        const ProjectClip& clip = tracks[static_cast<size_t>(at.track)].clips[static_cast<size_t>(at.clip)];
        std::vector<GainKey> keys = AutoDuck::keysFor(clip, speech, options);
        if (keys.empty()) continue;
        replaced += static_cast<int>(clip.gainKeys.size());
        planned.emplace_back(id, std::move(keys));
    }
    if (planned.empty()) {
        say(speech.empty() ? QString("No dialogue above %1 dBFS was found: nothing to duck under.").arg(options.thresholdDb, 0, 'f', 0)
                           : QString("The dialogue doesn't overlap the selected music clips: nothing changed."));
        return false;
    }
    AppState::instance().pushUndoState("Auto Duck");
    for (auto& [id, keys] : planned) {
        const auto at = TimelineEdit::findClip(tracks, id);
        if (at) tracks[static_cast<size_t>(at.track)].clips[static_cast<size_t>(at.clip)].gainKeys = std::move(keys);
    }
    afterTimelineEdit();
    say(QString("Ducked %1 music clip%2 by %3 dB under %4 speech passage%5.%6")
            .arg(planned.size()).arg(planned.size() == 1 ? "" : "s").arg(options.reduceDb, 0, 'f', 1)
            .arg(speech.size()).arg(speech.size() == 1 ? "" : "s")
            .arg(replaced > 0 ? QString(" Replaced %1 existing volume keyframe%2.").arg(replaced).arg(replaced == 1 ? "" : "s")
                              : QString()));
    return true;
}

void MainWindow::autoDuckDialog() {
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    std::vector<std::string> music;
    std::set<int> musicTracks;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (tracks[static_cast<size_t>(t)].type != TimelineTrackType::Audio) continue;
        for (const auto& clip : tracks[static_cast<size_t>(t)].clips) {
            if (selection.count(clip.id)) {
                music.push_back(clip.id);
                musicTracks.insert(t);
            }
        }
    }
    if (music.empty()) {
        statusBar()->showMessage("Select the music clips to duck (on audio tracks).", 3500);
        return;
    }
    QDialog dialog(this);
    dialog.setObjectName("autoDuckDialog");
    dialog.setWindowTitle("Auto Duck Under Dialogue");
    auto* layout = new QVBoxLayout(&dialog);
    auto* intro = new QLabel(QString("Lowers the %1 selected music clip%2 wherever the dialogue tracks speak, with volume keyframes "
                                     "(replacing the clips' own volume keyframes).").arg(music.size()).arg(music.size() == 1 ? "" : "s"),
                             &dialog);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* tracksBox = new QWidget(&dialog);
    auto* tracksLayout = new QVBoxLayout(tracksBox);
    tracksLayout->setContentsMargins(0, 0, 0, 0);
    tracksLayout->addWidget(new QLabel("Duck under:", tracksBox));
    std::vector<std::pair<int, QCheckBox*>> choices;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (tracks[static_cast<size_t>(t)].type != TimelineTrackType::Audio || musicTracks.count(t)) continue;
        auto* box = new QCheckBox(QString::fromStdString(tracks[static_cast<size_t>(t)].name), tracksBox);
        box->setObjectName(QString("duckTrack%1").arg(t));
        box->setChecked(true);
        tracksLayout->addWidget(box);
        choices.emplace_back(t, box);
    }
    if (choices.empty()) tracksLayout->addWidget(new QLabel("(no other audio tracks: put the dialogue on its own track)", tracksBox));
    layout->addWidget(tracksBox);
    QSettings settings;
    auto* form = new QFormLayout();
    const auto spin = [&](const char* name, double low, double high, double step, int decimals, const QString& suffix, const char* key,
                          double fallback, const QString& tip) {
        auto* box = new QDoubleSpinBox(&dialog);
        box->setObjectName(name);
        box->setRange(low, high);
        box->setSingleStep(step);
        box->setDecimals(decimals);
        box->setSuffix(suffix);
        box->setValue(settings.value(QString("AutoDuck/") + key, fallback).toDouble());
        box->setToolTip(tip);
        return box;
    };
    auto* reduce = spin("duckReduce", 1.0, 40.0, 1.0, 1, " dB", "Reduce", 12.0, "How far the music goes down under speech.");
    auto* sensitivity = spin("duckThreshold", -70.0, -10.0, 1.0, 0, " dBFS", "Threshold", -40.0,
                             "Dialogue louder than this (RMS over 50 ms) counts as speech. Lower: more sensitive.");
    auto* fade = spin("duckFade", 0.0, 3000.0, 50.0, 0, " ms", "FadeMs", 500.0, "Time to fade down before speech and back up after it.");
    auto* gap = spin("duckGap", 0.0, 5000.0, 50.0, 0, " ms", "GapMs", 750.0, "Pauses shorter than this stay ducked.");
    form->addRow("Reduce by", reduce);
    form->addRow("Sensitivity", sensitivity);
    form->addRow("Fade", fade);
    form->addRow("Stay down across pauses under", gap);
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText("Generate Keyframes");
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return;
    settings.setValue("AutoDuck/Reduce", reduce->value());
    settings.setValue("AutoDuck/Threshold", sensitivity->value());
    settings.setValue("AutoDuck/FadeMs", fade->value());
    settings.setValue("AutoDuck/GapMs", gap->value());
    std::vector<int> dialogue;
    for (const auto& [index, box] : choices) {
        if (box->isChecked()) dialogue.push_back(index);
    }
    AutoDuck::Options options;
    options.reduceDb = reduce->value();
    options.thresholdDb = sensitivity->value();
    options.fade = fade->value() / 1000.0;
    options.minGap = gap->value() / 1000.0;
    QString text;
    runAutoDuck(music, dialogue, options, &text);
    statusBar()->showMessage(text, 6000);
}

// markers (csv)

bool MainWindow::exportMarkersFile(const QString& path, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    std::vector<TimelineMarker> markers = Project::instance().getMarkers();
    if (markers.empty()) {
        say("There are no markers to export.");
        return false;
    }
    std::sort(markers.begin(), markers.end(), [](const TimelineMarker& a, const TimelineMarker& b) { return a.time < b.time; });
    const double fps = sequenceFrameRate();
    const auto field = [](QString text) {
        // rfc 4180: quote fields with commas, quotes or line breaks; double the quotes
        if (text.contains(',') || text.contains('"') || text.contains('\n') || text.contains('\r')) {
            text.replace("\"", "\"\"");
            text = "\"" + text + "\"";
        }
        return text;
    };
    QString csv = "Marker Name,Description,In,Out,Duration,Color\r\n";
    for (const TimelineMarker& marker : markers) {
        const double out = marker.time + std::max(0.0, marker.duration);
        csv += QString("%1,%2,%3,%4,%5,%6\r\n")
                   .arg(field(QString::fromStdString(marker.name)), field(QString::fromStdString(marker.comment)),
                        Timecode::format(marker.time, fps, 0), Timecode::format(out, fps, 0),
                        Timecode::format(std::max(0.0, marker.duration), fps, 0),
                        field(QString::fromStdString(marker.color.empty() ? std::string(Labels::kDefaultMarker) : marker.color)));
    }
    QSaveFile file(path);
    const QByteArray data = csv.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        say(QString("Could not write %1: %2").arg(QDir::toNativeSeparators(path), file.errorString()));
        return false;
    }
    say(QString("Exported %1 marker%2 to %3.").arg(markers.size()).arg(markers.size() == 1 ? "" : "s").arg(QFileInfo(path).fileName()));
    return true;
}

void MainWindow::exportMarkers() {
    const QString path = QFileDialog::getSaveFileName(this, "Export Markers", "markers.csv", "CSV (*.csv)");
    if (path.isEmpty()) return;
    QString message;
    exportMarkersFile(path, &message);
    statusBar()->showMessage(message, 5000);
}

bool MainWindow::removeSilence(const std::set<std::string>& clipIds, const Silence::Options& options, QString* message) {
    const auto say = [message](const QString& text) {
        if (message) *message = text;
    };
    auto& tracks = Project::instance().getTracks();
    const std::vector<std::string> targets = TimelineEdit::audibleClipsIn(tracks, clipIds);
    if (targets.empty()) {
        say("Select the audio clips to remove silence from.");
        return false;
    }
    // the selected clips heard alone (their own gain, fades and speed)
    TimelineTrack alone;
    alone.type = TimelineTrackType::Audio;
    double start = std::numeric_limits<double>::max();
    double end = 0.0;
    for (const std::string& id : targets) {
        const ProjectClip* clip = TimelineEdit::clipById(tracks, id);
        if (!clip) continue;
        alone.clips.push_back(*clip);
        start = std::min(start, clip->timelineStart);
        end = std::max(end, clip->timelineStart + clip->sourceDuration);
    }
    if (alone.clips.empty() || end - start <= 1e-3) return false;
    const std::vector<AudioTimelineSegment> segments = AudioTimeline::build({alone}, Project::instance().mediaDurations());
    constexpr int kRate = 48000;
    constexpr double kWindow = 0.02;
    struct Analysis {
        bool cancelled = false;
        std::vector<double> levels;
    };
    const Analysis analysis = runWithProgress<Analysis>(this, "Remove Silence", "Listening for silence…",
        [segments, start, end](const std::function<bool(double)>& progress) {
            Analysis result;
            AudioMixer mixer(kRate);
            const int64_t first = static_cast<int64_t>(std::llround(start * kRate));
            const int64_t total = std::max<int64_t>(1, static_cast<int64_t>(std::llround((end - start) * kRate)));
            std::vector<float> stereo(static_cast<size_t>(total) * 2, 0.0f);
            constexpr int kBlock = 4800;
            for (int64_t done = 0; done < total; done += kBlock) {
                const int count = static_cast<int>(std::min<int64_t>(kBlock, total - done));
                mixer.render(segments, first + done, count, 1.0f, stereo.data() + static_cast<size_t>(done) * 2);
                if (!progress(static_cast<double>(done + count) / static_cast<double>(total))) {
                    result.cancelled = true;
                    return result;
                }
            }
            result.levels = AutoDuck::rmsLevels(stereo, kRate, kWindow);
            return result;
        });
    if (analysis.cancelled) {
        say("Remove Silence cancelled; nothing changed.");
        return false;
    }
    std::vector<Silence::Interval> cuts = Silence::find(analysis.levels, start, kWindow, options);
    // only within the selected clips (gaps between them stay as they are)
    std::vector<Silence::Interval> inside;
    for (const Silence::Interval& cut : cuts) {
        for (const ProjectClip& clip : alone.clips) {
            const double a = std::max(cut.first, clip.timelineStart);
            const double b = std::min(cut.second, clip.timelineStart + clip.sourceDuration);
            if (b - a > 1e-6) inside.emplace_back(a, b);
        }
    }
    if (inside.empty()) {
        say(QString("No silence longer than %1 s below %2 dBFS was found.").arg(options.minSilence, 0, 'f', 2).arg(options.thresholdDb, 0, 'f', 0));
        return false;
    }
    std::sort(inside.begin(), inside.end());
    // latest first, so earlier ranges keep their times
    std::vector<TimelineTrack> edited = tracks;
    double removed = 0.0;
    int count = 0;
    for (auto it = inside.rbegin(); it != inside.rend(); ++it) {
        const auto result = TimelineEdit::extractRange(edited, it->first, it->second);
        if (!result.ok) {
            say(QString("Remove Silence stopped: %1").arg(QString::fromStdString(result.error)));
            return false;
        }
        removed += it->second - it->first;
        ++count;
    }
    AppState::instance().pushUndoState("Remove Silence");
    tracks = std::move(edited);
    afterTimelineEdit();
    say(QString("Removed %1 silence%2 (%3 s); the sequence is %3 s shorter.").arg(count).arg(count == 1 ? "" : "s")
            .arg(removed, 0, 'f', 2));
    return true;
}

void MainWindow::removeSilenceDialog() {
    const std::set<std::string> selection = currentSelection();
    if (TimelineEdit::audibleClipsIn(Project::instance().getTracks(), selection).empty()) {
        statusBar()->showMessage("Select the audio clips to remove silence from.", 3000);
        return;
    }
    QDialog dialog(this);
    dialog.setObjectName("removeSilenceDialog");
    dialog.setWindowTitle("Remove Silence");
    auto* form = new QFormLayout(&dialog);
    auto* intro = new QLabel("Cuts the quiet stretches out of the selected audio clips and closes the gaps; linked video and "
                             "sync-locked tracks are cut with them.", &dialog);
    intro->setWordWrap(true);
    form->addRow(intro);
    QSettings settings;
    const auto spin = [&](const char* name, double low, double high, double step, int decimals, const QString& suffix,
                          const char* key, double fallback) {
        auto* box = new QDoubleSpinBox(&dialog);
        box->setObjectName(name);
        box->setRange(low, high);
        box->setSingleStep(step);
        box->setDecimals(decimals);
        box->setSuffix(suffix);
        box->setValue(settings.value(QString("RemoveSilence/") + key, fallback).toDouble());
        return box;
    };
    auto* threshold = spin("silenceThreshold", -80.0, -10.0, 1.0, 0, " dBFS", "Threshold", -45.0);
    auto* minimum = spin("silenceMinimum", 100.0, 10000.0, 50.0, 0, " ms", "MinimumMs", 500.0);
    auto* padding = spin("silencePadding", 0.0, 2000.0, 10.0, 0, " ms", "PaddingMs", 150.0);
    form->addRow("Quieter than", threshold);
    form->addRow("For at least", minimum);
    form->addRow("Keep around speech", padding);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText("Remove Silence");
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted) return;
    settings.setValue("RemoveSilence/Threshold", threshold->value());
    settings.setValue("RemoveSilence/MinimumMs", minimum->value());
    settings.setValue("RemoveSilence/PaddingMs", padding->value());
    Silence::Options options;
    options.thresholdDb = threshold->value();
    options.minSilence = minimum->value() / 1000.0;
    options.padding = padding->value() / 1000.0;
    QString text;
    removeSilence(selection, options, &text);
    statusBar()->showMessage(text, 6000);
}
