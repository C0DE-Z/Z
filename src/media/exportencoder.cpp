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
    // Inputs first (their options must not mix with output options), then the mapping.
    int nextInput = 1;
    int audioInput = -1;
    if (!spec.soundtrackPath.isEmpty()) {
        a << "-f" << "f32le" << "-ar" << QString::number(spec.soundtrackRate) << "-ac" << "2"
          << "-i" << spec.soundtrackPath;
        audioInput = nextInput++;
    } else if (!spec.audioSource.isEmpty()) {
        a << "-ss" << QString::number(spec.audioStart, 'f', 3)
          << "-t" << QString::number(spec.duration, 'f', 3)
          << "-i" << spec.audioSource;
        audioInput = nextInput++;
    }
    int chaptersInput = -1;
    if (!spec.chaptersPath.isEmpty()) {
        a << "-f" << "ffmetadata" << "-i" << spec.chaptersPath;
        chaptersInput = nextInput++;
    }
    a << "-map" << "0:v:0";
    if (audioInput >= 0) {
        a << "-map" << QString("%1:a:0%2").arg(audioInput).arg(spec.soundtrackPath.isEmpty() ? "?" : "")
          << "-c:a" << "aac" << "-b:a" << "192k";
    }
    if (chaptersInput >= 0) a << "-map_chapters" << QString::number(chaptersInput);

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
