#ifndef COMPOSITING_H
#define COMPOSITING_H

#include <cstddef>
#include <cstdint>
#include "engine/colourspace.h"

// The renderer produces straight (non-premultiplied) RGBA. Opaque encoders
// simply drop alpha, which would reveal pixels that the preview shows as
// transparent (masked-out or transparent source areas). Flatten onto black
// first so opaque exports match the preview's empty-canvas result.
inline void flattenRgbaOntoBlack(uint8_t* rgba, size_t pixelCount) {
    for (size_t i = 0; i < pixelCount; ++i) {
        uint8_t* pixel = rgba + i * 4;
        const unsigned alpha = pixel[3];
        if (alpha == 255) continue;
        pixel[0] = static_cast<uint8_t>((pixel[0] * alpha + 127) / 255);
        pixel[1] = static_cast<uint8_t>((pixel[1] * alpha + 127) / 255);
        pixel[2] = static_cast<uint8_t>((pixel[2] * alpha + 127) / 255);
        pixel[3] = 255;
    }
}

// CPU version of the GPU export conversion (GLWidget::renderExportFrameYuv420):
// top-down RGBA -> I420, flattened onto black, limited range in the given
// matrix, 2x2 chroma average. Used as a fallback and as the reference in tests.
inline void rgbaToI420(const uint8_t* rgba, int width, int height, uint8_t* out,
                       YuvMatrix matrix = YuvMatrix::Bt601) {
    const YuvCoefficients k = yuvCoefficients(matrix);
    const auto flat = [&](int x, int y, int channel) {
        const uint8_t* p = rgba + (static_cast<size_t>(y) * width + x) * 4;
        return p[channel] * (p[3] / 255.0f) / 255.0f;
    };
    const auto clampRound = [](float v) {
        v = v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v);
        return static_cast<uint8_t>(v + 0.5f);
    };
    uint8_t* yPlane = out;
    uint8_t* uPlane = out + static_cast<size_t>(width) * height;
    uint8_t* vPlane = uPlane + static_cast<size_t>(width / 2) * (height / 2);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            yPlane[static_cast<size_t>(y) * width + x] = clampRound(
                16.0f + k.y[0] * flat(x, y, 0) + k.y[1] * flat(x, y, 1) + k.y[2] * flat(x, y, 2));
        }
    }
    for (int y = 0; y < height / 2; ++y) {
        for (int x = 0; x < width / 2; ++x) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    r += flat(2 * x + dx, 2 * y + dy, 0);
                    g += flat(2 * x + dx, 2 * y + dy, 1);
                    b += flat(2 * x + dx, 2 * y + dy, 2);
                }
            }
            r *= 0.25f;
            g *= 0.25f;
            b *= 0.25f;
            const size_t i = static_cast<size_t>(y) * (width / 2) + x;
            uPlane[i] = clampRound(128.0f + k.u[0] * r + k.u[1] * g + k.u[2] * b);
            vPlane[i] = clampRound(128.0f + k.v[0] * r + k.v[1] * g + k.v[2] * b);
        }
    }
}

#endif // COMPOSITING_H
