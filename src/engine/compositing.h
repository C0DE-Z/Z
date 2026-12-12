#ifndef COMPOSITING_H
#define COMPOSITING_H

#include <cstddef>
#include <cstdint>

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

#endif // COMPOSITING_H
