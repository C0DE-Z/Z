#include "media/exportencoder.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <algorithm>
#include <mutex>

namespace ExportEncoding {

QString ffmpegExecutable() {
#ifdef _WIN32
    const QString bundled = QDir(QCoreApplication::applicationDirPath()).filePath("ffmpeg.exe");
    return QFileInfo(bundled).isFile() ? bundled : QStringLiteral("ffmpeg.exe");
#else
    return QStringLiteral("ffmpeg");
#endif
}

bool nvencAvailable(const QString& ffmpegPath) {
    static std::once_flag once;
    static bool available = false;
    std::call_once(once, [&] {
        QProcess probe;
        probe.setProcessChannelMode(QProcess::MergedChannels);
        probe.start(ffmpegPath, {"-hide_banner", "-loglevel", "error", "-f", "lavfi",
            "-i", "color=c=black:s=256x144:d=0.1", "-frames:v", "2", "-c:v", "h264_nvenc", "-f", "null", "-"});
        available = probe.waitForFinished(8000) && probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0;
    });
    return available;
}

int nvencCqForCrf(int crf) {
    return std::clamp(crf + 1, 0, 51);
}

bool resolveNvenc(ExportEncoder choice, bool preserveAlpha, const QString& ffmpegPath) {
    if (preserveAlpha || choice == ExportEncoder::X264) return false;
    return nvencAvailable(ffmpegPath);
}

qint64 bytesPerFrame(const EncoderSpec& spec) {
    const qint64 pixels = static_cast<qint64>(spec.width) * spec.height;
    return spec.input == ExportPixelInput::Yuv420 ? pixels * 3 / 2 : pixels * 4;
}

QStringList buildArguments(const EncoderSpec& spec) {
    const bool bt709 = spec.matrix == YuvMatrix::Bt709;
    const QString matrixName = bt709 ? "bt709" : "smpte170m";
    QStringList a;
    a << "-y" << "-loglevel" << "error" << "-nostats"
      << "-f" << "rawvideo"
      << "-pix_fmt" << (spec.input == ExportPixelInput::Yuv420 ? "yuv420p" : "rgba")
      << "-s" << QString("%1x%2").arg(spec.width).arg(spec.height)
      << "-r" << QString::number(spec.fps);
    if (spec.input == ExportPixelInput::Yuv420) {
        a << "-colorspace" << matrixName << "-color_primaries" << matrixName
          << "-color_trc" << matrixName << "-color_range" << "tv";
    }
    a << "-i" << "pipe:0";
    if (!spec.audioSegments.empty()) {

        QStringList filters;
        QString mixInputs;
        int inputIndex = 1;
        int segmentIndex = 0;
        for (const AudioSegment& segment : spec.audioSegments) {
            if (segment.duration <= 0.0 || segment.file.isEmpty()) continue;
            const QString label = QString("s%1").arg(segmentIndex++);
            const QString duration = QString::number(segment.duration, 'f', 6);
            const qint64 delayMs = std::max<qint64>(0, qRound64(segment.timelineOffset * 1000.0));
            a << "-ss" << QString::number(segment.sourceStart, 'f', 6) << "-t" << duration << "-i" << segment.file;
            QString gainExpr = QString::number(segment.gain, 'f', 6);
            const QString clipT = QString("(t+%1)").arg(QString::number(segment.clipOffset, 'f', 6));
            if (segment.fadeIn > 1e-6) {
                gainExpr += QString("*min(1,max(0,%1/%2))").arg(clipT, QString::number(segment.fadeIn, 'f', 6));
            }
            if (segment.fadeOut > 1e-6) {
                gainExpr += QString("*min(1,max(0,(%1-%2)/%3))").arg(QString::number(segment.clipDuration, 'f', 6), clipT,
                                                                   QString::number(segment.fadeOut, 'f', 6));
            }
            const QString gainFilter = (segment.fadeIn > 1e-6 || segment.fadeOut > 1e-6)
                ? QString("aeval='val(0)*%1|val(1)*%1':c=same").arg(gainExpr)
                : QString("volume=%1").arg(gainExpr);
            filters << QString("[%1:a:0]aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo,"
                               "atrim=duration=%2,asetpts=PTS-STARTPTS,%3,adelay=%4:all=1[%5]")
                           .arg(inputIndex++).arg(duration).arg(gainFilter).arg(delayMs).arg(label);
            mixInputs += "[" + label + "]";
        }
        if (segmentIndex > 0) {
            const QString total = QString::number(std::max(spec.duration, 0.001), 'f', 6);
            if (segmentIndex == 1) {
                filters << QString("%1apad,atrim=duration=%2[aout]").arg(mixInputs, total);
            } else {
                filters << QString("%1amix=inputs=%2:normalize=0:dropout_transition=0,apad,atrim=duration=%3[aout]")
                               .arg(mixInputs).arg(segmentIndex).arg(total);
            }
            a << "-filter_complex" << filters.join(';')
              << "-map" << "0:v:0" << "-map" << "[aout]"
              << "-c:a" << "aac" << "-b:a" << "192k";
        } else {
            a << "-map" << "0:v:0";
        }
    } else if (!spec.audioSource.isEmpty()) {
        a << "-ss" << QString::number(spec.audioStart, 'f', 3)
          << "-t" << QString::number(spec.duration, 'f', 3)
          << "-i" << spec.audioSource
          << "-map" << "0:v:0"
          << "-map" << "1:a:0?"
          << "-c:a" << "aac"
          << "-b:a" << "192k";
    } else {
        a << "-map" << "0:v:0";
    }

    if (spec.input == ExportPixelInput::Rgba) {
        a << "-vf" << QString("scale=out_color_matrix=%1:out_range=tv").arg(bt709 ? "bt709" : "bt601");
    }
    a << "-colorspace" << matrixName
      << "-color_primaries" << matrixName
      << "-color_trc" << matrixName
      << "-color_range" << "tv";
    const bool isMov = spec.outputPath.endsWith(".mov", Qt::CaseInsensitive);
    if (isMov && spec.preserveAlpha) {
        // ProRes 4444 preserves the source alpha plane in a MOV container.
        a << "-c:v" << "prores_ks" << "-profile:v" << "4444" << "-pix_fmt" << "yuva444p10le"
          << "-alpha_bits" << "16" << "-threads" << "0" << "-movflags" << "+faststart";
    } else if (spec.useNvenc) {
        a << "-c:v" << "h264_nvenc" << "-preset" << "p5" << "-tune" << "hq" << "-rc" << "vbr"
          << "-cq" << QString::number(nvencCqForCrf(spec.crf)) << "-b:v" << "0"
          << "-pix_fmt" << "yuv420p" << "-movflags" << "+faststart";
    } else {
        a << "-c:v" << "libx264" << "-preset" << "medium" << "-crf" << QString::number(spec.crf)
          << "-pix_fmt" << "yuv420p" << "-threads" << "0" << "-movflags" << "+faststart";
    }
    a << spec.outputPath;
    return a;
}

} // namespace ExportEncoding
