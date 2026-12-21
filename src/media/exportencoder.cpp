#include "media/exportencoder.h"

#include "media/ffmpegprocess.h"
#include <QElapsedTimer>
#include <QProcess>
#include <algorithm>
#include <map>
#include <mutex>
#include <utility>

namespace ExportEncoding {

int nvencCqForCrf(int crf) {
    return std::clamp(crf + 1, 0, 51);
}

QString label(ExportEncoder encoder) {
    switch (encoder) {
        case ExportEncoder::Nvenc: return QStringLiteral("NVENC");
        case ExportEncoder::QuickSync: return QStringLiteral("Quick Sync");
        case ExportEncoder::Amf: return QStringLiteral("AMF");
        case ExportEncoder::VideoToolbox: return QStringLiteral("VideoToolbox");
        default: return QStringLiteral("x264");
    }
}

QStringList videoArguments(ExportEncoder encoder, int crf) {
    const int quality = std::clamp(crf, 0, 51);
    switch (encoder) {
        case ExportEncoder::Nvenc:
            return {"-c:v", "h264_nvenc", "-preset", "p5", "-tune", "hq", "-rc", "vbr",
                    "-cq", QString::number(nvencCqForCrf(crf)), "-b:v", "0", "-pix_fmt", "yuv420p"};
        case ExportEncoder::QuickSync:
            // icq is the quick sync mode that behaves like crf. the encoder only takes nv12
            return {"-c:v", "h264_qsv", "-preset", "medium", "-global_quality", QString::number(std::max(1, quality)),
                    "-look_ahead", "0", "-pix_fmt", "nv12"};
        case ExportEncoder::Amf:
            // constant qp never drops below what crf would give, it just spends more bits
            return {"-c:v", "h264_amf", "-quality", "quality", "-rc", "cqp", "-qp_i", QString::number(quality),
                    "-qp_p", QString::number(quality), "-qp_b", QString::number(std::min(51, quality + 2)),
                    "-pix_fmt", "yuv420p"};
        case ExportEncoder::VideoToolbox:
            // 1 to 100, higher is better. constant quality needs apple silicon, intel macs fail the probe
            return {"-c:v", "h264_videotoolbox", "-q:v", QString::number(std::clamp(100 - 2 * quality, 1, 100)),
                    "-pix_fmt", "yuv420p"};
        default:
            return {"-c:v", "libx264", "-preset", "medium", "-crf", QString::number(crf),
                    "-pix_fmt", "yuv420p", "-threads", "0"};
    }
}

namespace {
// runs two frames through the encoder with the same arguments an export would use
bool probe(ExportEncoder encoder, const QString& ffmpegPath, const std::function<bool()>& cancelled) {
    static std::mutex cacheMutex;
    static std::map<std::pair<QString, ExportEncoder>, bool> cache;
    const auto key = std::make_pair(ffmpegPath, encoder);
    {
        std::lock_guard lock(cacheMutex);
        if (const auto known = cache.find(key); known != cache.end()) return known->second;
    }

    QProcess process;
    process.setProcessEnvironment(FFmpegProcess::environment());
    process.setProcessChannelMode(QProcess::MergedChannels);
    QElapsedTimer timer;
    timer.start();
    QStringList arguments = {"-hide_banner", "-loglevel", "error", "-f", "lavfi",
                             "-i", "color=c=black:s=256x144:d=0.1", "-frames:v", "2"};
    arguments << videoArguments(encoder, 23) << "-f" << "null" << "-";
    process.start(ffmpegPath, arguments);
    while (process.state() != QProcess::NotRunning) {
        if ((cancelled && cancelled()) || timer.elapsed() >= 8000) {
            process.kill();
            process.waitForFinished(1000);
            return false;
        }
        process.waitForFinished(30);
    }
    // cancellation or a transient process failure must not poison the next export
    if (process.error() == QProcess::FailedToStart || process.exitStatus() != QProcess::NormalExit) return false;
    std::lock_guard lock(cacheMutex);
    return cache[key] = process.exitCode() == 0;
}
} // namespace

ExportEncoder resolve(ExportEncoder choice, bool preserveAlpha, const QString& ffmpegPath,
                      const std::function<bool()>& cancelled) {
    if (preserveAlpha || choice == ExportEncoder::X264) return ExportEncoder::X264;
    // auto stays on nvenc. the other gpu encoders are only used when asked for by name
    const ExportEncoder wanted = choice == ExportEncoder::Auto ? ExportEncoder::Nvenc : choice;
    return probe(wanted, ffmpegPath, cancelled) ? wanted : ExportEncoder::X264;
}

bool resolveNvenc(ExportEncoder choice, bool preserveAlpha, const QString& ffmpegPath,
                  const std::function<bool()>& cancelled) {
    if (choice != ExportEncoder::Auto && choice != ExportEncoder::Nvenc) return false;
    return resolve(choice, preserveAlpha, ffmpegPath, cancelled) == ExportEncoder::Nvenc;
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
    // inputs first (their options must not mix with output options), then the mapping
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
        // ProRes 4444 preserves the source alpha plane in a mov container
        a << "-c:v" << "prores_ks" << "-profile:v" << "4444" << "-pix_fmt" << "yuva444p10le"
          << "-alpha_bits" << "16" << "-threads" << "0";
    } else {
        a << videoArguments(spec.encoder, spec.crf);
    }
    a << "-movflags" << "+faststart" << spec.outputPath;
    return a;
}

} // namespace ExportEncoding
