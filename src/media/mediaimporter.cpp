#include "mediaimporter.h"
#include "engine/ffmpeglock.h"
#include <QStandardPaths>
#include <QDir>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QTemporaryFile>
#include <QProcess>
#include "media/ffmpegprocess.h"
#include <QDebug>
#include <QStringList>
#include <algorithm>

extern "C" {
#include <libavformat/avformat.h>
}

namespace {
bool probeVideoFile(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists() || info.size() <= 0) {
        return false;
    }

    // Use libavformat because deployments may not include ffprobe.
    AVFormatContext* formatContext = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    std::lock_guard<std::recursive_mutex> openLock(FFmpegLock::openMutex());
    if (avformat_open_input(&formatContext, encodedPath.constData(), nullptr, nullptr) < 0) {
        qWarning() << "Import: Discarding invalid media:" << path;
        return false;
    }

    const int streamInfoResult = avformat_find_stream_info(formatContext, nullptr);
    bool hasVideoStream = false;
    if (streamInfoResult >= 0) {
        for (unsigned int index = 0; index < formatContext->nb_streams; ++index) {
            if (formatContext->streams[index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                hasVideoStream = true;
                break;
            }
        }
    }
    avformat_close_input(&formatContext);
    if (!hasVideoStream) {
        qWarning() << "Import: Discarding media without a readable video stream:" << path;
    }
    return hasVideoStream;
}

double videoDurationSeconds(const QString& path) {
    AVFormatContext* formatContext = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    std::lock_guard<std::recursive_mutex> openLock(FFmpegLock::openMutex());
    if (avformat_open_input(&formatContext, encodedPath.constData(), nullptr, nullptr) < 0) {
        return 0.0;
    }

    double duration = 0.0;
    if (avformat_find_stream_info(formatContext, nullptr) >= 0 &&
        formatContext->duration != AV_NOPTS_VALUE) {
        duration = static_cast<double>(formatContext->duration) / AV_TIME_BASE;
    }
    avformat_close_input(&formatContext);
    return std::max(0.0, duration);
}

bool waitForTranscode(QProcess& process, double inputDurationSeconds,
                      const MediaImporter::ProgressCallback& progressCallback,
                      const std::atomic_bool* cancel, QByteArray& diagnostics) {
    if (!process.waitForStarted(5000)) {
        qWarning() << "Datamosh: failed to start FFmpeg" << process.errorString();
        return false;
    }

    QByteArray progressBuffer;
    double lastReportedProgress = -1.0;
    auto consumeProgress = [&] {
        diagnostics.append(process.readAllStandardError());
        constexpr qsizetype maxLogBytes = 16 * 1024;
        if (diagnostics.size() > maxLogBytes) diagnostics.remove(0, diagnostics.size() - maxLogBytes);
        progressBuffer.append(process.readAllStandardOutput());
        qsizetype newlineIndex = 0;
        while ((newlineIndex = progressBuffer.indexOf('\n')) >= 0) {
            const QByteArray line = progressBuffer.left(newlineIndex).trimmed();
            progressBuffer.remove(0, newlineIndex + 1);
            if (!progressCallback) continue;

            if (line.startsWith("out_time_us=") && inputDurationSeconds > 0.0) {
                bool parsed = false;
                const qint64 outputMicroseconds = line.mid(12).toLongLong(&parsed);
                if (!parsed) continue;
                const double progress = std::clamp(
                    static_cast<double>(outputMicroseconds) / (inputDurationSeconds * AV_TIME_BASE),
                    0.0, 1.0);
                if (progress >= 1.0 || progress - lastReportedProgress >= 0.002) {
                    lastReportedProgress = progress;
                    progressCallback(progress);
                }
            } else if (line == "progress=end" && lastReportedProgress < 1.0) {
                lastReportedProgress = 1.0;
                progressCallback(1.0);
            }
        }
    };

    QElapsedTimer elapsed;
    elapsed.start();
    constexpr qint64 maximumConversionMilliseconds = 30LL * 60LL * 1000LL;
    while (process.state() != QProcess::NotRunning) {
        consumeProgress();
        const bool expired = elapsed.elapsed() > maximumConversionMilliseconds;
        if (expired || (cancel && cancel->load())) {
            process.kill();
            process.waitForFinished(3000);
            if (expired) qWarning() << "Datamosh: conversion timed out after 30 minutes.";
            return false;
        }
        process.waitForFinished(75);
    }
    consumeProgress();
    return true;
}

QString cachedName(const QString& path, const QString& suffix) {
    const QFileInfo info(path);
    const auto fingerprint = (info.absoluteFilePath() + "|" + QString::number(info.size()) + "|" +
                              QString::number(info.lastModified().toMSecsSinceEpoch())).toUtf8();
    const auto hash = QCryptographicHash::hash(fingerprint, QCryptographicHash::Sha1).toHex().left(12);
    const QString base = info.completeBaseName().isEmpty() ? QStringLiteral("clip") : info.completeBaseName();
    return MediaImporter::standardizedImportDir() + "/" + base + "_" + QString::fromLatin1(hash) + suffix;
}
} // namespace

QString MediaImporter::standardizedImportDir() {
    const auto overrideDir = qEnvironmentVariable("Z_MEDIA_CACHE_DIR");
    const auto dir = overrideDir.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/standardized_imports"
        : overrideDir;
    if (!QDir().mkpath(dir)) qWarning() << "Cannot create the media cache folder:" << dir;
    return dir;
}

bool MediaImporter::isUsableVideoFile(const QString& path) {
    return probeVideoFile(path);
}

QString MediaImporter::standardizedImportPathForSource(const QString& sourcePath) {
    return cachedName(sourcePath, ".mov");
}

QString MediaImporter::datamoshProxyPathForSource(const QString& sourcePath) {
    return cachedName(sourcePath, "_datamosh.mp4");
}

bool MediaImporter::isDatamoshDirectSourceEligible(const QString& sourcePath) {
    const QFileInfo sourceInfo(sourcePath);
    // Inspect stream metadata rather than trusting the extension.
    if (!sourceInfo.isFile() || sourceInfo.suffix().compare("mp4", Qt::CaseInsensitive) != 0) {
        return false;
    }

    AVFormatContext* formatContext = nullptr;
    const QByteArray encodedPath = sourcePath.toUtf8();
    std::lock_guard<std::recursive_mutex> openLock(FFmpegLock::openMutex());
    if (avformat_open_input(&formatContext, encodedPath.constData(), nullptr, nullptr) < 0) {
        return false;
    }

    const auto closeInput = [&formatContext] {
        if (formatContext) avformat_close_input(&formatContext);
    };
    if (avformat_find_stream_info(formatContext, nullptr) < 0) {
        closeInput();
        return false;
    }

    const QString demuxerNames = formatContext->iformat && formatContext->iformat->name
        ? QString::fromLatin1(formatContext->iformat->name) : QString();
    const bool usesMovMp4Demuxer = demuxerNames.split(',', Qt::SkipEmptyParts).contains("mov");
    bool eligible = false;
    if (usesMovMp4Demuxer) {
        for (unsigned int index = 0; index < formatContext->nb_streams; ++index) {
            const AVCodecParameters* parameters = formatContext->streams[index]->codecpar;
            if (!parameters || parameters->codec_type != AVMEDIA_TYPE_VIDEO) continue;
            // Reordering implies B-frames, which packet datamosh does not support.
            eligible = parameters->codec_id == AV_CODEC_ID_H264 && parameters->video_delay <= 0;
            break;
        }
    }

    closeInput();
    return eligible;
}

QString MediaImporter::transcodeToStandardMov(const QString& sourcePath, ProgressCallback progressCallback) {
    Q_UNUSED(progressCallback);
    if (probeVideoFile(sourcePath)) {
        return sourcePath;
    }
    qWarning() << "Import: Source media is invalid or incomplete:" << sourcePath;
    return QString();
}

QString MediaImporter::transcodeToDatamoshProxy(const QString& sourcePath, ProgressCallback progressCallback,
                                                 const std::atomic_bool* cancel) {
    const auto cancelled = [cancel] { return cancel && cancel->load(); };
    if (cancelled()) return {};
    const auto cacheKey = datamoshProxyPathForSource(sourcePath);
    QString outputPath = cacheKey;
    // A damaged entry may still be referenced by an older project. Never overwrite it.
    for (int slot = 1; QFileInfo::exists(outputPath); ++slot) {
        if (cancelled()) return {};
        if (isDatamoshDirectSourceEligible(outputPath)) return outputPath;
        if (slot > 8) {
            qWarning() << "Datamosh: cannot find a free cache name for" << sourcePath;
            return {};
        }
        outputPath = cacheKey.chopped(4) + QString(".recovered-%1.mp4").arg(slot);
    }
    const double inputDurationSeconds = videoDurationSeconds(sourcePath);
    if (cancelled()) return {};
    QTemporaryFile partial(outputPath + ".partial.XXXXXX.mp4");
    if (!partial.open()) {
        qWarning() << "Datamosh: cannot create the temporary proxy:" << partial.errorString();
        return {};
    }
    partial.close();

    QProcess proc;
    proc.setProcessEnvironment(FFmpegProcess::environment());
    proc.setProcessChannelMode(QProcess::SeparateChannels);

    QStringList args{
        "-y", "-nostdin", "-hide_banner", "-loglevel", "error", "-progress", "pipe:1", "-nostats",
        "-i", sourcePath, "-map", "0:v:0", "-an", "-c:v", "libx264", "-preset", "veryfast", "-crf", "15",
        // Packet effects require closed GOPs without B-frame reordering.
        "-g", "30", "-keyint_min", "30", "-sc_threshold", "0", "-bf", "0", "-flags:v", "+cgop",
        "-pix_fmt", "yuv420p", "-movflags", "+faststart", partial.fileName()
    };
    proc.start(FFmpegProcess::executable(), args);
    QByteArray diagnostics;
    if (!waitForTranscode(proc, inputDurationSeconds, progressCallback, cancel, diagnostics) || cancelled()) return {};
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0 || !isDatamoshDirectSourceEligible(partial.fileName())) {
        qWarning() << "Datamosh: FFmpeg proxy conversion failed:" << diagnostics;
        return {};
    }
    if (cancelled() || cacheKey != datamoshProxyPathForSource(sourcePath)) return {};
    if (!partial.rename(outputPath)) {
        // Another editor may have published a complete proxy while this one encoded.
        if (isDatamoshDirectSourceEligible(outputPath)) return outputPath;
        qWarning() << "Datamosh: could not publish the cache file:" << partial.errorString();
        return {};
    }
    partial.setAutoRemove(false);
    return outputPath;
}
