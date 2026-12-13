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
        // The GPU already produced limited-range YUV with this matrix. Say so
        // on the input: with only the output tagged, FFmpeg inserts an
        // automatic scale pass (unknown -> bt709/tv) on every frame, which
        // cost ~10% of export throughput.
        a << "-colorspace" << matrixName << "-color_primaries" << matrixName
          << "-color_trc" << matrixName << "-color_range" << "tv";
    }
    a << "-i" << "pipe:0";
    if (!spec.audioSegments.empty()) {
        // Each segment is its own input with input-side seeking (fast and
        // sample accurate for audio); silence comes from anullsrc. The pieces
        // are concatenated in order, so the soundtrack follows the edit.
        QStringList filters;
        QString concatInputs;
        int inputIndex = 1;
        int segmentIndex = 0;
        for (const AudioSegment& segment : spec.audioSegments) {
            if (segment.duration <= 0.0) continue;
            const QString label = QString("s%1").arg(segmentIndex++);
            const QString duration = QString::number(segment.duration, 'f', 6);
            if (segment.file.isEmpty()) {
                filters << QString("anullsrc=r=48000:cl=stereo,atrim=duration=%1[%2]").arg(duration, label);
            } else {
                a << "-ss" << QString::number(segment.sourceStart, 'f', 6) << "-t" << duration << "-i" << segment.file;
                filters << QString("[%1:a:0]aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo,"
                                   "apad=whole_dur=%2,atrim=duration=%2,asetpts=PTS-STARTPTS[%3]")
                               .arg(inputIndex++).arg(duration, label);
            }
            concatInputs += "[" + label + "]";
        }
        if (segmentIndex > 0) {
            filters << QString("%1concat=n=%2:v=0:a=1[aout]").arg(concatInputs).arg(segmentIndex);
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
    // Colour: RGBA input is converted by FFmpeg with the same matrix the GPU
    // path uses, and every output is tagged so players decode what Z showed.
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
