#pragma once

// Colour interpretation of decoded video, shared by the decoder, the export
// path and the tests. Z works in display-referred 8-bit RGB (sRGB/BT.709
// primaries): YUV sources are converted with the matrix and range they are
// tagged with; untagged sources follow the same fallback as FFmpeg-based
// players (HD -> BT.709, SD -> BT.601; limited range unless the pixel format
// is a full-range "J" format). Primaries and transfer are not converted (see
// describe() and the reliability report for the limitations this implies).

#include <string>

extern "C" {
#include <libavutil/pixfmt.h>
}

struct YuvInterpretation {
    int swsColorspace = 0;        // SWS_CS_* constant for libswscale
    bool fullRange = false;       // JPEG/full range input
    bool matrixFromStream = false;
    bool rangeFromStream = false;
    bool isRgbSource = false;     // no YUV matrix involved
    bool unsupportedTransfer = false; // PQ/HLG etc.: shown without tone mapping
    std::string matrixName;
    std::string describe() const;
};

namespace ColourSpace {

// Height/width threshold of the HD fallback for untagged material.
bool isHdSize(int width, int height);

YuvInterpretation interpret(AVColorSpace colorspace, AVColorRange range, AVColorTransferCharacteristic transfer,
                            AVPixelFormat format, int width, int height);

} // namespace ColourSpace

// Matrix used when Z writes YUV (export). Output follows the HD/SD convention
// and is tagged accordingly, so players decode exactly what the preview shows.
enum class YuvMatrix {
    Bt601,
    Bt709
};

struct YuvCoefficients {
    // Limited-range 8-bit: Y = 16 + y.rgb, Cb = 128 + u.rgb, Cr = 128 + v.rgb,
    // with RGB in 0..1.
    float y[3];
    float u[3];
    float v[3];
};

constexpr YuvCoefficients yuvCoefficients(YuvMatrix matrix) {
    const double kr = matrix == YuvMatrix::Bt709 ? 0.2126 : 0.299;
    const double kb = matrix == YuvMatrix::Bt709 ? 0.0722 : 0.114;
    const double kg = 1.0 - kr - kb;
    const double ys = 219.0;
    const double cs = 224.0;
    return YuvCoefficients{
        {static_cast<float>(ys * kr), static_cast<float>(ys * kg), static_cast<float>(ys * kb)},
        {static_cast<float>(-cs * 0.5 * kr / (1.0 - kb)), static_cast<float>(-cs * 0.5 * kg / (1.0 - kb)), static_cast<float>(cs * 0.5)},
        {static_cast<float>(cs * 0.5), static_cast<float>(-cs * 0.5 * kg / (1.0 - kr)), static_cast<float>(-cs * 0.5 * kb / (1.0 - kr))},
    };
}

inline YuvMatrix exportMatrixForSize(int width, int height) {
    return ColourSpace::isHdSize(width, height) ? YuvMatrix::Bt709 : YuvMatrix::Bt601;
}
