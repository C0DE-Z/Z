#include "media/exportencoder.h"

#include "media/ffmpegprocess.h"
#include <QElapsedTimer>
#include <QProcess>
#include <algorithm>
#include <mutex>

namespace ExportEncoding {

int nvencCqForCrf(int crf) {
    return std::clamp(crf + 1, 0, 51);
}

bool resolveNvenc(ExportEncoder choice, bool preserveAlpha, const QString& ffmpegPath,
                  const std::function<bool()>& cancelled) {
    if (preserveAlpha || choice == ExportEncoder::X264) return false;
    static std::mutex cacheMutex;
    static QString tested;
    static bool available = false;
    {
        std::lock_guard lock(cacheMutex);
        if (!tested.isEmpty() && tested == ffmpegPath) return available;
    }

    QProcess probe;
    probe.setProcessEnvironment(FFmpegProcess::environment());
    probe.setProcessChannelMode(QProcess::MergedChannels);
    QElapsedTimer timer;
    timer.start();
    probe.start(ffmpegPath, {"-hide_banner", "-loglevel", "error", "-f", "lavfi",
        "-i", "color=c=black:s=256x144:d=0.1", "-frames:v", "2", "-c:v", "h264_nvenc", "-f", "null", "-"});
    while (probe.state() != QProcess::NotRunning) {
        if ((cancelled && cancelled()) || timer.elapsed() >= 8000) {
            probe.kill();
            probe.waitForFinished(1000);
            return false;
        }
        probe.waitForFinished(30);
    }
    // Cancellation or a transient process failure must not poison the next export.
    if (probe.error() == QProcess::FailedToStart || probe.exitStatus() != QProcess::NormalExit) return false;
    std::lock_guard lock(cacheMutex);
    tested = ffmpegPath;
    available = probe.exitCode() == 0;
    return available;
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
