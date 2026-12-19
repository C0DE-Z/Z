#pragma once

// Convert YUV matrix and range only, not primaries or transfer functions.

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

// Tag exported YUV with the matrix used for conversion.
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
