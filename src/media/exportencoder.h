#ifndef EXPORTENCODER_H
#define EXPORTENCODER_H

#include <QString>
#include <QStringList>
#include <functional>
#include "engine/colourspace.h"

// new entries go at the end. the export dialog stores these as numbers
enum class ExportEncoder {
    Auto,  // nvidia nvenc when it works on this machine, otherwise x264
    Nvenc,
    X264,
    QuickSync,    // intel
    Amf,          // AMD
    VideoToolbox  // apple
};

enum class ExportPixelInput {
    Rgba,    // straight rgba from the renderer (alpha / overlay exports)
    Yuv420   // i420 converted on the gpu (opaque exports)
};


struct EncoderSpec {
    int width = 0;
    int height = 0;
    double fps = 30.0;
    int crf = 18;
    bool preserveAlpha = false;
    // the encoder that really runs, so never auto
    ExportEncoder encoder = ExportEncoder::X264;
    ExportPixelInput input = ExportPixelInput::Rgba;
    QString outputPath;
    // matrix of the yuv Z writes (gpu conversion) or asks FFmpeg to use for
    // rgba input; the output is tagged with it (bt.709 for hd, bt.601 sd)
    YuvMatrix matrix = YuvMatrix::Bt709;
    QString audioSource;   // empty: no audio (single-source form, used by the benchmark)
    double audioStart = 0.0;
    double duration = 0.0;
    // interleaved stereo float32 at soundtrackRate. takes precedence over audioSource
    QString soundtrackPath;
    int soundtrackRate = 48000;
    // ffmetadata file with [chapter] sections (sequence markers), or empty
    QString chaptersPath;
};

namespace ExportEncoding {

// the cq offset is empirical, not a guaranteed crf equivalent
int nvencCqForCrf(int crf);
// codec and rate control for one encoder, shared by the real export and the probe
QStringList videoArguments(ExportEncoder encoder, int crf);
// short name for progress text and logs
QString label(ExportEncoder encoder);
// the encoder a choice ends up on here. a gpu encoder only counts once a
// tiny encode with the real arguments has worked, anything else gets x264
ExportEncoder resolve(ExportEncoder choice, bool preserveAlpha, const QString& ffmpegPath,
                      const std::function<bool()>& cancelled = {});
bool resolveNvenc(ExportEncoder choice, bool preserveAlpha, const QString& ffmpegPath,
                  const std::function<bool()>& cancelled = {});
QStringList buildArguments(const EncoderSpec& spec);
qint64 bytesPerFrame(const EncoderSpec& spec);

} // namespace ExportEncoding

#endif // EXPORTENCODER_H
