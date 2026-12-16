#ifndef EXPORTENCODER_H
#define EXPORTENCODER_H

#include <QString>
#include <QStringList>
#include <vector>
#include "engine/colourspace.h"

// Encoder selection and FFmpeg arguments for export. Shared by the exporter
// and the export benchmark so both run exactly the same command line.
enum class ExportEncoder {
    Auto,  // NVIDIA NVENC when it works on this machine, otherwise x264
    Nvenc,
    X264
};

enum class ExportPixelInput {
    Rgba,    // straight RGBA from the renderer (alpha / overlay exports)
    Yuv420   // I420 converted on the GPU (opaque exports)
};


struct EncoderSpec {
    int width = 0;
    int height = 0;
    double fps = 30.0;
    int crf = 18;
    bool preserveAlpha = false;
    bool useNvenc = false;
    ExportPixelInput input = ExportPixelInput::Rgba;
    QString outputPath;
    // Matrix of the YUV Z writes (GPU conversion) or asks FFmpeg to use for
    // RGBA input; the output is tagged with it (BT.709 for HD, BT.601 SD).
    YuvMatrix matrix = YuvMatrix::Bt709;
    QString audioSource;   // empty: no audio (single-source form, used by the benchmark)
    double audioStart = 0.0;
    double duration = 0.0;
    // Timeline soundtrack mixed by Z (renderSoundtrack, the playback mixer):
    // raw interleaved stereo float32 at soundtrackRate. Takes precedence over
    // audioSource; FFmpeg only encodes it to AAC.
    QString soundtrackPath;
    int soundtrackRate = 48000;
    // FFMETADATA file with [CHAPTER] sections (sequence markers), or empty.
    QString chaptersPath;
};

namespace ExportEncoding {

QString ffmpegExecutable();
// Runs a one-frame NVENC test encode once per process and caches the result.
bool nvencAvailable(const QString& ffmpegPath);
// NVENC CQ giving matched quality to x264 CRF. Measured at CRF 18 on 720p
// game footage: NVENC p5 CQ 19 had SSIM 0.9871 / PSNR 45.4 dB vs x264
// medium CRF 18 at 0.9867 / 44.6 dB (+15% file size). Other levels keep the
// same +1 offset.
int nvencCqForCrf(int crf);
bool resolveNvenc(ExportEncoder choice, bool preserveAlpha, const QString& ffmpegPath);
QStringList buildArguments(const EncoderSpec& spec);
qint64 bytesPerFrame(const EncoderSpec& spec);

} // namespace ExportEncoding

#endif // EXPORTENCODER_H
