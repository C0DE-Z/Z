#pragma once

#include <QImage>

#include <cstdint>
#include <memory>
#include <vector>

namespace Spatial {

// relative inverse depth of one footage frame, 0 far to 65535 near, top row first
struct DepthMap {
    int width = 0;
    int height = 0;
    double time = 0.0;
    std::vector<uint16_t> values;

    bool empty() const { return values.empty(); }
    // bilinear, x and y from 0 to 1
    double sample(double x, double y) const;
    QImage picture(bool color) const;
};

// near is warm, far is blue
QRgb depthColor(double value);

} // namespace Spatial
