#pragma once

#include <QMatrix4x4>
#include <QPointF>

#include <array>
#include <optional>

// a flat rectangle seen by a camera, from where its corners are in the picture
namespace PlanePose {

using Corners = std::array<QPointF, 4>; // 0..1 from the top left, clockwise

// row major, maps the unit square (u right, v down) onto the corners
std::optional<std::array<double, 9>> homography(const Corners& corners);
std::optional<QMatrix4x4> fromCorners(const Corners& corners, double fov, double footageAspect, double width, double height);
// where the corners of that rectangle land, the inverse of fromCorners
Corners project(const QMatrix4x4& pose, double fov, double footageAspect, double width, double height);

struct Shape {
    double aspect = 1.0;
    double fov = 40.0;
    bool fovFromPerspective = false; // false when the view is too square on to tell
};
Shape estimateShape(const Corners& corners, double fallbackFov, double footageAspect);

} // namespace PlanePose
