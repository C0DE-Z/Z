#ifndef EXPORTENCODER_H
#define EXPORTENCODER_H

#include <QString>
#include <QStringList>
#include <functional>
#include "engine/colourspace.h"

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
    // Interleaved stereo float32 at soundtrackRate. Takes precedence over audioSource.
    QString soundtrackPath;
    int soundtrackRate = 48000;
    // FFMETADATA file with [CHAPTER] sections (sequence markers), or empty.
    QString chaptersPath;
};

namespace ExportEncoding {

// The CQ offset is empirical, not a guaranteed CRF equivalent.
int nvencCqForCrf(int crf);
bool resolveNvenc(ExportEncoder choice, bool preserveAlpha, const QString& ffmpegPath,
                  const std::function<bool()>& cancelled = {});
QStringList buildArguments(const EncoderSpec& spec);
qint64 bytesPerFrame(const EncoderSpec& spec);

} // namespace ExportEncoding

#endif // EXPORTENCODER_H
