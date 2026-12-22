#include "mediaexporter.h"
#include "media/ffmpegprocess.h"
#include "core/audiotimeline.h"
#include "engine/audiovoice.h"
#include "engine/loudness.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include "engine/videoengine.h"
#include "core/project.h"
#include "core/logging.h"
#include "engine/glwidget.h"
#include "engine/compositing.h"
#include <QStorageInfo>
#include <QScopeGuard>
#include <QTemporaryFile>
#include <QDateTime>
#include <filesystem>
#include <QFile>
#include <QProgressDialog>
#include <QProcess>
#include <QCoreApplication>
#include <QEventLoop>
#include <QMessageBox>
#include <QElapsedTimer>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <unordered_map>
#include <vector>

namespace {
QString collectSoundtrack(const ExportSettings& settings, std::vector<AudioTimelineSegment>& segments) {
    if (!settings.includeAudio) return {};
    const auto& project = Project::instance();
    segments = AudioTimeline::clipToRange(AudioTimeline::build(project.getTracks(), project.mediaDurations()),
                                          settings.startTime, settings.duration);
    auto& engine = VideoEngine::instance();
    std::unordered_map<std::string, bool> audible;
    for (const auto& segment : segments) {
        if (audible.contains(segment.mediaId)) continue;
        const bool hasAudio = engine.hasAudioStream(segment.mediaId);
        audible.emplace(segment.mediaId, hasAudio);
        int width, height;
        if (!hasAudio && engine.getVideoSize(segment.mediaId, width, height)) continue;
        const QFileInfo source(QString::fromStdString(segment.filePath));
        if (!hasAudio || !source.isFile() || !source.isReadable()) {
            return QDir::toNativeSeparators(source.absoluteFilePath());
        }
    }
    std::erase_if(segments, [&](const auto& segment) { return !audible.at(segment.mediaId); });
    return {};
}

// removes a temporary file when the export returns, whatever the outcome
struct TemporaryFile {
    QString path;
    ~TemporaryFile() {
        if (!path.isEmpty()) QFile::remove(path);
    }
};
} // namespace

void MediaExporter::exportVideo(
    QWidget* parentWindow,
    const QString& activeClipId,
    const QString& projectPath,
    GLWidget* glWidget,
    std::function<void(double)> scrubCallback,
    std::function<void()> togglePlaybackCallback,
    bool wasPlaying,
    double markIn,
    double markOut,
    QSize sequenceSize,
    double sequenceFps,
    FramePreparation prepareFrame,
    std::function<void(const QString&, const QString&)> publishedCallback,
    std::function<void()> canceledCallback,
    SpaceProbe availableBytes
) {
    const auto reportCancellation = [&] {
        if (canceledCallback) canceledCallback();
        else QMessageBox::information(parentWindow, "Export Canceled", "Export canceled. No output was replaced.");
    };
    if (activeClipId.isEmpty()) {
        QMessageBox::information(parentWindow, "Export Video", "Please import and select a video clip on the timeline before exporting.");
        return;
    }

    double fps = sequenceFps > 0.0 ? sequenceFps : VideoEngine::instance().getFps(activeClipId.toStdString());
    if (fps <= 0.0) fps = 30.0;
    // match sequence uses the native frame, not the preview size
    int srcW = sequenceSize.isValid() ? sequenceSize.width() : 0;
    int srcH = sequenceSize.isValid() ? sequenceSize.height() : 0;
    if (srcW <= 0 && !VideoEngine::instance().getVideoSize(activeClipId.toStdString(), srcW, srcH)) {
        srcW = glWidget->getLastFrameWidth();
        srcH = glWidget->getLastFrameHeight();
    }
    if (srcW <= 0) srcW = glWidget->width();
    if (srcH <= 0) srcH = glWidget->height();
    if (srcW <= 0) srcW = 1920;
    if (srcH <= 0) srcH = 1080;

    double duration = 0.0;
    for (const auto& t : Project::instance().getTracks()) {
        for (const auto& c : t.clips) {
            duration = std::max(duration, c.timelineStart + c.sourceDuration);
        }
    }
    if (duration <= 0.0) duration = 10.0;

    // freeze before the modal setup runs. otherwise the timer can reach the
    // end of the sequence and a later toggle would start playback mid-export
    if (wasPlaying) togglePlaybackCallback();
    const auto resumePlayback = qScopeGuard([&] {
        if (wasPlaying) togglePlaybackCallback();
    });
    const auto choice = chooseDestination(parentWindow, projectPath, srcW, srcH, fps, duration, markIn, markOut);
    if (!choice) return;
    ExportSettings settings = *choice;
    if (settings.width < 2 || settings.height < 2) {
        QMessageBox::warning(parentWindow, "Check Export Size",
            "This resolution is too small for video. Choose a larger resolution or correct the sequence settings.");
        return;
    }
    // the range is half-open: include a partial last frame, not one starting at out
    const double count = std::ceil(settings.duration * settings.fps - 1e-7);
    if (!std::isfinite(count) || settings.fps <= 0 || settings.duration <= 0 ||
        count > std::numeric_limits<int>::max()) {
        QMessageBox::warning(parentWindow, "Check Export Range", "Choose a shorter range and a valid frame rate.");
        return;
    }
    const int totalFrames = std::max(1, static_cast<int>(count));
    std::vector<AudioTimelineSegment> soundtrack;
    const auto missing = collectSoundtrack(settings, soundtrack);
    if (!missing.isEmpty()) {
        qWarning() << "[Export] Unavailable audio source:" << missing;
        QMessageBox::warning(parentWindow, "Audio Source Unavailable",
            QString("Z cannot read the audio source:\n%1\n\nRestore it and double-click it in Project to retry. "
                    "To export without this sound, mute its track or turn off Include Master Audio. "
                    "No output was replaced.").arg(missing));
        return;
    }
    const QFileInfo destination(settings.outputPath);
    const QString finalOutputPath = destination.absoluteFilePath();
    const bool replacing = destination.exists();
    const auto priorSize = destination.size();
    const auto priorModified = destination.lastModified();
    if (!availableBytes) {
        availableBytes = [](const QString& path) -> qint64 {
            const QStorageInfo storage(path);
            return storage.isValid() && storage.isReady() ? storage.bytesAvailable() : -1;
        };
    }
    const auto diskFull = [&] {
        qWarning() << "[Export] No free space:" << destination.absolutePath();
        QMessageBox::critical(parentWindow, "Disk Full",
            QString("There is no space left in %1. Free some space or choose another drive and export again. "
                    "Your project is safe. No output was replaced.").arg(QDir::toNativeSeparators(destination.absolutePath())));
    };
    TemporaryFile staged;
    {
        const QFileInfo finalInfo(finalOutputPath);
        settings.outputPath = finalInfo.absolutePath() + "/" + finalInfo.completeBaseName() + ".partial." + finalInfo.suffix();
        QFile reservation(settings.outputPath);
        if (!reservation.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            QMessageBox::critical(parentWindow, "Export Failed",
                "Z needs a free temporary filename in this folder. Choose a different name or folder. "
                "Your project and source media are not affected.\n\n" + QDir::toNativeSeparators(settings.outputPath));
            return;
        }
        reservation.close();
        staged.path = settings.outputPath;
        const qint64 freeBytes = availableBytes(finalInfo.absolutePath());
        if (freeBytes == 0) {
            diskFull();
            return;
        }
        // ~50 mbit/s is well above what the h.264 presets produce at 1080p;
        // ProRes 4444 needs far more, so scale the estimate for alpha exports
        const double bytesPerSecond = (settings.preserveAlpha ? 60.0 : 6.25) * 1024.0 * 1024.0;
        const double estimate = settings.duration * bytesPerSecond;
        if (freeBytes > 0 && freeBytes < estimate) {
            const auto choice = QMessageBox::warning(parentWindow, "Low Disk Space",
                QString("The export may need up to about %1 MB, but only %2 MB are free on %3.\n\n"
                        "If the disk fills up, the export stops with an error and no file is created. Continue anyway?")
                    .arg(std::ceil(estimate / (1024 * 1024)), 0, 'f', 0).arg(freeBytes / (1024 * 1024))
                    .arg(QDir::toNativeSeparators(finalInfo.absolutePath())),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
            if (choice != QMessageBox::Yes) return;
        }
    }

    qInfo().noquote() << "[Export] Rendering" << QDir::toNativeSeparators(finalOutputPath)
                      << "via temporary file" << QDir::toNativeSeparators(settings.outputPath);
    auto& engine = VideoEngine::instance();
    const bool logsWereEnabled = AppLogging::enabled();
    const bool asyncWasEnabled = engine.isAsyncDecodeEnabled();
    const bool prefetchWasEnabled = engine.isExportPrefetchEnabled();
    const int previousQuality = engine.playbackQuality();
    const auto restorePreview = qScopeGuard([&] {
        // changing scale invalidates cached frames and pending decode work.
        // restore it before requesting the paused preview, on every exit
        engine.setExportPrefetch(prefetchWasEnabled);
        engine.setPlaybackQuality(previousQuality);
        engine.setAsyncDecodeEnabled(asyncWasEnabled);
        AppLogging::setEnabled(logsWereEnabled);
        scrubCallback(settings.startTime);
    });
    AppLogging::setEnabled(false);
    engine.setPlaybackQuality(1);
    engine.setExportPrefetch(true);
    engine.setAsyncDecodeEnabled(true);

    QProgressDialog progress("Preparing video…", "Cancel Export", 0, totalFrames, parentWindow);
    progress.setWindowTitle("Export Video");
    progress.setAccessibleName("Video export progress");
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    progress.show();

    int exportW = settings.width;
    int exportH = settings.height;
    if (exportW % 2 != 0) exportW--;
    if (exportH % 2 != 0) exportH--;

    const QString ffmpegPath = FFmpegProcess::executable();
    EncoderSpec spec;
    spec.width = exportW;
    spec.height = exportH;
    spec.fps = settings.fps;
    spec.crf = settings.crf;
    spec.preserveAlpha = settings.preserveAlpha;
    spec.outputPath = settings.outputPath;
    spec.input = (!settings.preserveAlpha && !glWidget->exportNeedsCpuOverlay())
        ? ExportPixelInput::Yuv420 : ExportPixelInput::Rgba;
    // bt.709 for hd output, bt.601 for sd, on every path, and tagged
    spec.matrix = exportMatrixForSize(exportW, exportH);
    glWidget->setExportYuvMatrix(spec.matrix);
    progress.setLabelText("Checking hardware encoder…");
    QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    if (progress.wasCanceled()) {
        reportCancellation();
        return;
    }
    spec.encoder = ExportEncoding::resolve(settings.encoder, settings.preserveAlpha, ffmpegPath, [&] {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        return progress.wasCanceled();
    });
    if (progress.wasCanceled()) {
        reportCancellation();
        return;
    }
    // only a named gpu encoder counts as a fallback. auto never promised one
    const bool fellBack = !settings.preserveAlpha && spec.encoder == ExportEncoder::X264 &&
        settings.encoder != ExportEncoder::X264 && settings.encoder != ExportEncoder::Auto;
    if (fellBack) {
        qWarning().noquote() << ExportEncoding::label(settings.encoder) << "requested but unavailable; exporting with x264.";
    }
    // use the playback mix. FFmpeg only encodes the audio
    const QDir outputDir = destination.dir();
    QTemporaryFile soundtrackFile(outputDir.filePath("z-sound-XXXXXX.f32"));
    QTemporaryFile chaptersFile(outputDir.filePath("z-chapters-XXXXXX.txt"));
    QString loudnessNote;
    int chapterCount = 0;
    if (settings.chapters) {
        // markers in the range, in time order: each chapter runs to the next one
        std::vector<TimelineMarker> markers;
        for (const TimelineMarker& marker : Project::instance().getMarkers()) {
            if (marker.time >= settings.startTime - 1e-9 && marker.time < settings.startTime + settings.duration - 1e-3) {
                markers.push_back(marker);
            }
        }
        std::sort(markers.begin(), markers.end(), [](const TimelineMarker& a, const TimelineMarker& b) { return a.time < b.time; });
        if (!markers.empty()) {
            const auto escape = [](QString text) {
                text.replace("\\", "\\\\").replace("=", "\\=").replace(";", "\\;").replace("#", "\\#").replace("\n", "\\\n");
                return text;
            };
            // mp4 / mov chapter tracks start at 0 (and YouTube expects a
            // chapter at 0:00): time before the first marker is its own chapter
            if (markers.front().time - settings.startTime > 1e-3) {
                TimelineMarker opening;
                opening.time = settings.startTime;
                opening.name = "Start";
                markers.insert(markers.begin(), opening);
            }
            QString metadata = ";FFMETADATA1\n";
            for (size_t i = 0; i < markers.size(); ++i) {
                const double start = markers[i].time - settings.startTime;
                const double end = i + 1 < markers.size() ? markers[i + 1].time - settings.startTime : settings.duration;
                const QString title = markers[i].name.empty() ? QString("Chapter %1").arg(i + 1) : QString::fromStdString(markers[i].name);
                metadata += QString("[CHAPTER]\nTIMEBASE=1/1000\nSTART=%1\nEND=%2\ntitle=%3\n")
                                .arg(std::llround(start * 1000.0)).arg(std::llround(end * 1000.0)).arg(escape(title));
            }
            const auto bytes = metadata.toUtf8();
            if (!chaptersFile.open() || chaptersFile.write(bytes) != bytes.size() || !chaptersFile.flush()) {
                QMessageBox::critical(parentWindow, "Export Failed", "Could not save chapter data. Check write access and free space, then try again.");
                return;
            }
            chaptersFile.close();
            spec.chaptersPath = chaptersFile.fileName();
            chapterCount = static_cast<int>(markers.size());
        }
    }
    if (settings.includeAudio) {
        spec.duration = settings.duration;
        const AudioBusConfig buses = AudioTimeline::buses(Project::instance().getTracks(), Project::instance().masterAudioEffects());
        float masterGain = static_cast<float>(Project::instance().getMasterVolume());
        if (!soundtrack.empty() && settings.normalizeLoudness) {
            // measure the mix exactly as it will be exported, then set the
            // master gain for the target (held back by the peak ceiling)
            progress.setLabelText("Measuring loudness…");
            progress.setRange(0, 1000);
            QElapsedTimer measureUi;
            measureUi.start();
            const Loudness::Result measured = Loudness::measure(soundtrack, 0.0, settings.duration, masterGain,
                [&](double fraction) {
                    if (measureUi.elapsed() >= 66) {
                        measureUi.restart();
                        progress.setValue(static_cast<int>(fraction * 1000.0));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                    }
                    return !progress.wasCanceled();
                }, &buses);
            if (measured.cancelled) {
                reportCancellation();
                return;
            }
            if (measured.ok && std::isfinite(measured.integrated)) {
                double gainDb = settings.loudnessTarget - measured.integrated;
                bool peakLimited = false;
                if (std::isfinite(measured.samplePeakDb) && measured.samplePeakDb + gainDb > settings.peakCeiling) {
                    gainDb = settings.peakCeiling - measured.samplePeakDb;
                    peakLimited = true;
                }
                masterGain = static_cast<float>(masterGain * std::pow(10.0, gainDb / 20.0));
                const double reached = measured.integrated + gainDb;
                loudnessNote = QString("Loudness: %1 LUFS measured, %2 dB applied, %3 LUFS exported%4.")
                    .arg(measured.integrated, 0, 'f', 1)
                    .arg(gainDb >= 0.0 ? QString("+%1").arg(gainDb, 0, 'f', 1) : QString::number(gainDb, 'f', 1))
                    .arg(reached, 0, 'f', 1)
                    .arg(peakLimited ? QString(" (held back so the sample peak stays at %1 dBFS; target %2 LUFS)")
                                           .arg(settings.peakCeiling, 0, 'f', 1).arg(settings.loudnessTarget, 0, 'f', 1)
                                     : QString());
                qInfo() << "[Export]" << loudnessNote;
            } else {
                loudnessNote = "Loudness: the soundtrack is silent; no normalization was applied.";
            }
        }
        if (!soundtrack.empty()) {
            constexpr int kSoundtrackRate = 48000;
            const QFileInfo partialInfo(settings.outputPath);
            const int64_t soundtrackFrames = static_cast<int64_t>(std::llround(settings.duration * kSoundtrackRate));
            int64_t mixedFrames = 0;
            bool writeFailed = !soundtrackFile.open();
            progress.setLabelText("Mixing soundtrack…");
            progress.setRange(0, 1000);
            QElapsedTimer mixTimer;
            mixTimer.start();
            QElapsedTimer mixUi;
            mixUi.start();
            const bool mixed = !writeFailed && renderSoundtrack(soundtrack, kSoundtrackRate, soundtrackFrames,
                masterGain,
                [&](const float* samples, int frames) {
                    const qint64 bytes = static_cast<qint64>(frames) * 2 * static_cast<qint64>(sizeof(float));
                    if (soundtrackFile.write(reinterpret_cast<const char*>(samples), bytes) != bytes) {
                        writeFailed = true;
                        return false;
                    }
                    mixedFrames += frames;
                    if (mixUi.elapsed() >= 66) {
                        mixUi.restart();
                        progress.setValue(static_cast<int>(1000 * mixedFrames / std::max<int64_t>(1, soundtrackFrames)));
                        progress.setLabelText(QString("Mixing soundtrack: %1 of %2 s")
                            .arg(static_cast<double>(mixedFrames) / kSoundtrackRate, 0, 'f', 1)
                            .arg(settings.duration, 0, 'f', 1));
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                    }
                    return !progress.wasCanceled();
                }, &buses);
            if (!writeFailed && !soundtrackFile.flush()) writeFailed = true;
            soundtrackFile.close();
            if (soundtrackFile.error() != QFileDevice::NoError) writeFailed = true;
            qInfo() << "Export profile: soundtrack mix" << mixTimer.elapsed() << "ms for" << settings.duration
                    << "s," << soundtrack.size() << "clip segments";
            if (!mixed || writeFailed) {
                const bool canceled = progress.wasCanceled() && !writeFailed;
                if (canceled) {
                    reportCancellation();
                } else if (!writeFailed) {
                    QMessageBox::critical(parentWindow, "Audio Source Unavailable",
                        "An audio source could not be read during export. Check your files or mute the affected track "
                        "and export again. No output was replaced.");
                } else {
                    QMessageBox::critical(parentWindow, "Export Failed",
                        QString("The soundtrack could not be written to a temporary file in\n%1\n\n"
                                "No video was saved. Your project and source media are not affected. Check that the "
                                "folder is writable and the disk is not full, then export again.")
                            .arg(QDir::toNativeSeparators(partialInfo.absolutePath())));
                }
                return;
            }
            spec.soundtrackPath = soundtrackFile.fileName();
            spec.soundtrackRate = kSoundtrackRate;
            progress.setRange(0, totalFrames);
            progress.setValue(0);
        }
    }
    const QStringList arguments = ExportEncoding::buildArguments(spec);
    const QString encoderLabel = settings.preserveAlpha ? QStringLiteral("ProRes 4444") : ExportEncoding::label(spec.encoder);
    qInfo() << "Export encoder:" << encoderLabel << "input" << (spec.input == ExportPixelInput::Yuv420 ? "yuv420p (GPU)" : "rgba");

    QByteArray encoderLog;
    QProcess proc;
    proc.setProcessEnvironment(FFmpegProcess::environment());
    proc.setProcessChannelMode(QProcess::MergedChannels);
    const auto drain = [&] {
        encoderLog.append(proc.readAllStandardOutput());
        constexpr qsizetype keep = 16 * 1024;
        if (encoderLog.size() > keep) encoderLog.remove(0, encoderLog.size() - keep);
    };
    QObject::connect(&proc, &QProcess::readyReadStandardOutput, &proc, drain);
    proc.start(ffmpegPath, arguments);
    if (!proc.waitForStarted()) {
        QMessageBox::critical(parentWindow, "Export Failed", "Could not start FFmpeg encoder process. Please verify FFmpeg is installed and accessible.");
        return;
    }

    QElapsedTimer timer;
    timer.start();

    // keep rendering on the gl context thread
    std::vector<uint8_t> rgbaBuffer;
    std::vector<uint8_t> frameBuffer;
    const qint64 frameBytes = ExportEncoding::bytesPerFrame(spec);
    const bool yuvInput = spec.input == ExportPixelInput::Yuv420;
    // throttle ui refresh, not per-frame cancellation checks
    QElapsedTimer uiRefresh;
    uiRefresh.start();
    auto refreshUiIfDue = [&]() {
        if (uiRefresh.elapsed() < 66) return;
        uiRefresh.restart();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    };
    auto writeFrame = [&](const std::vector<uint8_t>& frame) {
        if (static_cast<qint64>(frame.size()) != frameBytes) return false;
        qint64 offset = 0;
        while (offset < frameBytes) {
            const qint64 chunkSize = std::min<qint64>(frameBytes - offset, 4 * 1024 * 1024);
            const qint64 accepted = proc.write(
                reinterpret_cast<const char*>(frame.data() + offset), chunkSize);
            if (accepted < 0) return false;
            if (accepted == 0) {
                proc.waitForBytesWritten(50);
                refreshUiIfDue();
                if (progress.wasCanceled() || proc.state() == QProcess::NotRunning) return false;
                continue;
            }
            offset += accepted;
        }
        // let FFmpeg drain in the background; only block when the queue is deep
        while (proc.bytesToWrite() > frameBytes * 3) {
            proc.waitForBytesWritten(50);
            refreshUiIfDue();
            if (progress.wasCanceled() || proc.state() == QProcess::NotRunning) return false;
        }
        return true;
    };
    int encodedFrames = 0;
    qint64 scrubAndDecodeNs = 0;
    qint64 renderAndReadbackNs = 0;
    qint64 pipeWriteNs = 0;

    auto abandonExport = [&]() {
        glWidget->resetExportYuv420Pipeline();
        glWidget->releaseExportTargets();
        proc.kill();
        proc.waitForFinished();
    };
    auto reportWriteFailure = [&]() {
        const bool canceled = progress.wasCanceled();
        abandonExport();
        drain();
        const QString encoderOutput = QString::fromLocal8Bit(encoderLog).trimmed();
        if (canceled) {
            reportCancellation();
        } else {
            qWarning() << "[Export] Encoder stopped accepting frames:" << encoderOutput.right(2000);
            QMessageBox box(QMessageBox::Critical, "Export Failed",
                QString("The video encoder (FFmpeg) stopped accepting frames after %1 of %2, so no video was saved.\n\n"
                        "Your project and source media are not affected. Common causes are a full disk or a folder you "
                        "cannot write to.").arg(encodedFrames).arg(totalFrames),
                QMessageBox::Ok, parentWindow);
            box.setDetailedText(encoderOutput.isEmpty() ? QStringLiteral("No output from FFmpeg.") : encoderOutput.right(4000));
            box.exec();
        }
    };
    auto updateProgress = [&]() {
        if (uiRefresh.elapsed() >= 66 || encodedFrames == totalFrames) {
            uiRefresh.restart();
            const double elapsedSec = timer.elapsed() / 1000.0;
            const double fpsRender = encodedFrames / std::max(0.001, elapsedSec);
            const double remainingSec = (totalFrames - encodedFrames) / std::max(0.001, fpsRender);
            progress.setLabelText(QString("Rendering and encoding frame %1 of %2 (%3 fps, %5)\nETA: %4s remaining")
                .arg(encodedFrames).arg(totalFrames)
                .arg(fpsRender, 0, 'f', 1)
                .arg(static_cast<int>(remainingSec))
                .arg(encoderLabel));
            progress.setValue(encodedFrames);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        }
    };
    // pipelined yuv readback returns the previous frame
    glWidget->resetExportYuv420Pipeline();
    auto flushPipelinedFrame = [&]() {
        bool havePending = false;
        if (!glWidget->finishExportYuv420Pipeline(frameBuffer, havePending)) return false;
        if (!havePending) return true;
        QElapsedTimer writeTimer;
        writeTimer.start();
        if (!writeFrame(frameBuffer)) return false;
        pipeWriteNs += writeTimer.nsecsElapsed();
        ++encodedFrames;
        updateProgress();
        return true;
    };

    QElapsedTimer spaceCheck;
    for (int i = 0; i < totalFrames; ++i) {
        if (progress.wasCanceled()) {
            abandonExport();
            reportCancellation();
            return;
        }

        if (!spaceCheck.isValid() || spaceCheck.elapsed() >= 2000) {
            if (availableBytes(destination.absolutePath()) == 0) {
                abandonExport();
                diskFull();
                return;
            }
            spaceCheck.start();
        }
        const double time = settings.startTime + (static_cast<double>(i) / settings.fps);
        QElapsedTimer stageTimer;
        stageTimer.start();
        if (prepareFrame) {
            const auto error = prepareFrame(time, QSize(exportW, exportH), [&] {
                refreshUiIfDue();
                return progress.wasCanceled();
            });
            if (!error.isEmpty() || progress.wasCanceled()) {
                const bool cancelled = progress.wasCanceled();
                abandonExport();
                if (cancelled) {
                    reportCancellation();
                } else {
                    qWarning() << "[Export] Frame preparation failed" << i + 1 << error;
                    QMessageBox box(QMessageBox::Critical, "Export Error",
                        QString("Z could not prepare frame %1 of %2 (%3 seconds).")
                            .arg(i + 1).arg(totalFrames).arg(time, 0, 'f', 3), QMessageBox::Ok, parentWindow);
                    box.setInformativeText("Check the clips and effects at this time. Restore any offline media, then try again. "
                                           "The project and existing output are unchanged.");
                    box.setDetailedText(error);
                    box.exec();
                }
                return;
            }
        } else {
            scrubCallback(time);
        }
        scrubAndDecodeNs += stageTimer.nsecsElapsed();
        stageTimer.restart();
        bool rendered = false;
        bool haveFrame = true;
        if (yuvInput) {
            rendered = glWidget->renderExportFrameYuv420Pipelined(exportW, exportH, frameBuffer, haveFrame);
            if (!rendered) {
                // drain the pending frame before falling back to keep frames in order
                if (!flushPipelinedFrame()) {
                    reportWriteFailure();
                    return;
                }
                haveFrame = true;
                rendered = glWidget->renderExportFrameYuv420(exportW, exportH, frameBuffer);
                if (!rendered && glWidget->renderExportFrame(exportW, exportH, rgbaBuffer)) {
                    frameBuffer.resize(static_cast<size_t>(frameBytes));
                    rgbaToI420(rgbaBuffer.data(), exportW, exportH, frameBuffer.data(), spec.matrix);
                    rendered = true;
                }
            }
        } else {
            rendered = glWidget->renderExportFrame(exportW, exportH, rgbaBuffer);
            if (rendered && !settings.preserveAlpha) {
                flattenRgbaOntoBlack(rgbaBuffer.data(), rgbaBuffer.size() / 4);
            }
        }
        if (!rendered) {
            abandonExport();
            QMessageBox::critical(parentWindow, "Export Error",
                QString("The graphics device could not render frame %1 of %2. Try a lower export resolution, "
                        "or close other graphics applications and try again. No output was replaced.").arg(i + 1).arg(totalFrames));
            return;
        }
        renderAndReadbackNs += stageTimer.nsecsElapsed();

        if (!haveFrame) continue; // first pipelined frame: nothing to write yet
        stageTimer.restart();
        if (!writeFrame(yuvInput ? frameBuffer : rgbaBuffer)) {
            reportWriteFailure();
            return;
        }
        pipeWriteNs += stageTimer.nsecsElapsed();
        ++encodedFrames;
        updateProgress();
    }
    if (yuvInput && !flushPipelinedFrame()) {
        reportWriteFailure();
        return;
    }
    if (progress.wasCanceled()) {
        abandonExport();
        reportCancellation();
        return;
    }
    if (encodedFrames != totalFrames) {
        abandonExport();
        QMessageBox::critical(parentWindow, "Export Stopped",
            QString("Only %1 of %2 frames reached the encoder. The video was not saved.")
                .arg(encodedFrames).arg(totalFrames));
        return;
    }
    glWidget->releaseExportTargets(); // all frames rendered

    const double scrubMsPerFrame = scrubAndDecodeNs / 1.0e6 / std::max(1, encodedFrames);
    const double renderMsPerFrame = renderAndReadbackNs / 1.0e6 / std::max(1, encodedFrames);
    const double pipeMsPerFrame = pipeWriteNs / 1.0e6 / std::max(1, encodedFrames);
    qInfo() << "Export profile:" << encodedFrames << "frames; timeline scrub/decode avg"
        << scrubMsPerFrame << "ms; GPU render/readback avg" << renderMsPerFrame
        << "ms; FFmpeg pipe wait/write avg" << pipeMsPerFrame << "ms";

    proc.closeWriteChannel();
    progress.setLabelText("Finishing video…");
    progress.setRange(0, 0);

    QElapsedTimer encoderFinalizeTimer;
    encoderFinalizeTimer.start();
    bool canceledDuringFinalize = false;
    while (proc.state() != QProcess::NotRunning) {
        proc.waitForFinished(100);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (progress.wasCanceled()) {
            proc.kill();
            proc.waitForFinished();
            canceledDuringFinalize = true;
            break;
        }
    }
    if (canceledDuringFinalize || progress.wasCanceled()) {
        reportCancellation();
        return;
    }
    progress.hide();
    const bool encoderFinished = proc.state() == QProcess::NotRunning;
    qInfo() << "Export profile: FFmpeg finalization" << encoderFinalizeTimer.elapsed() << "ms";
    bool published = false;
    QString publishError;
    if (encoderFinished && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0 && QFileInfo(settings.outputPath).size() > 0) {
        const QFileInfo now(finalOutputPath);
        if (now.exists() != replacing || (replacing && (now.size() != priorSize || now.lastModified() != priorModified))) {
            publishError = QStringLiteral("the destination changed during export and was not overwritten");
        } else {
            // renaming within the same folder replaces a file without deleting it first
            std::error_code error;
            std::filesystem::rename(QFileInfo(settings.outputPath).filesystemFilePath(), now.filesystemFilePath(), error);
            if (error) publishError = QStringLiteral("the file could not be moved into place (is the destination open?)");
            else published = true;
        }
        staged.path.clear();
    }
    if (!published && publishError.isEmpty()) {
        drain();
        const QString errOutput = QString::fromLocal8Bit(encoderLog).trimmed();
        qWarning() << "[Export] FFmpeg failed, exit code" << proc.exitCode() << ":" << errOutput.right(2000);
        QMessageBox box(QMessageBox::Critical, "Export Failed",
            QString("The video encoder (FFmpeg) stopped with an error, so no video was saved to:\n%1\n\n"
                    "Your project and source media are not affected. Common causes are a full disk, a folder "
                    "you cannot write to, or an encoder setting this machine does not support - try another "
                    "folder or encoder and export again.")
                .arg(QDir::toNativeSeparators(finalOutputPath)),
            QMessageBox::Ok, parentWindow);
        box.setDetailedText(errOutput.isEmpty() ? QStringLiteral("FFmpeg exit code %1 (no error output).").arg(proc.exitCode()) : errOutput.right(4000));
        box.exec();
    } else if (!published) {
        qWarning() << "[Export] Could not publish" << settings.outputPath << "to" << finalOutputPath << ":" << publishError;
        QMessageBox::warning(parentWindow, "Export Saved Under a Temporary Name",
            QString("The video was rendered, but %1.\n\nIt has been kept as:\n%2\n\nRename it yourself, or close the "
                    "program using the old file and export again.")
                .arg(publishError, QDir::toNativeSeparators(settings.outputPath)));
    } else {
        QStringList details{QDir::toNativeSeparators(finalOutputPath), "Encoder: " + encoderLabel};
        if (fellBack) details.last() += QString(" (%1 is not available on this computer)").arg(ExportEncoding::label(settings.encoder));
        details << QString("%1 frames at %2 fps").arg(encodedFrames).arg(settings.fps, 0, 'g', 8);
        if (!loudnessNote.isEmpty()) details << loudnessNote;
        if (chapterCount > 0) details << QString("%1 chapter%2 from the sequence markers.").arg(chapterCount).arg(chapterCount == 1 ? "" : "s");
        if (publishedCallback) publishedCallback(finalOutputPath, details.join('\n'));
    }
}
