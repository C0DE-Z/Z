#ifndef MASKPATH_H
#define MASKPATH_H

#include <cstddef>
#include <vector>
#include "core/keyframe.h"

struct MaskPoint {
    float x = 0.5f; // normalized 0..1
    float y = 0.5f;
    float inHandleX = 0.0f;  // relative to (x, y)
    float inHandleY = 0.0f;
    float outHandleX = 0.0f;
    float outHandleY = 0.0f;
};

struct MaskPathKeyframe {
    double time = 0.0; // clip-local seconds
    std::vector<MaskPoint> points;
    InterpolationMode mode = InterpolationMode::Linear;
};

namespace MaskPath {

constexpr double kKeyTolerance = 0.001;

bool isSmooth(const MaskPoint& point);

// Two shapes can be interpolated only when their vertices correspond 1:1.
bool compatible(const std::vector<MaskPoint>& a, const std::vector<MaskPoint>& b);

std::vector<MaskPoint> lerp(const std::vector<MaskPoint>& a, const std::vector<MaskPoint>& b, double t);

// Hold the previous path when vertex layouts differ.
std::vector<MaskPoint> evaluate(
    const std::vector<MaskPathKeyframe>& keys,
    const std::vector<MaskPoint>& base,
    double time,
    bool* topologyHeld = nullptr);

void setKeyframe(std::vector<MaskPathKeyframe>& keys, double time, const std::vector<MaskPoint>& points,
    InterpolationMode mode = InterpolationMode::Linear);
bool removeKeyframe(std::vector<MaskPathKeyframe>& keys, double time, double tolerance = kKeyTolerance);
bool hasKeyframeAt(const std::vector<MaskPathKeyframe>& keys, double time, double tolerance = kKeyTolerance);

// Rebase a split. Curved segments may need control keys before the new in-point.
void retime(std::vector<MaskPathKeyframe>& keys, const std::vector<MaskPoint>& base, double newStart);
void retime(AnimationCurve& curve, double newStart);

// Closed paths wrap the last segment to vertex zero. No segment returns -1.
int nearestSegment(const std::vector<MaskPoint>& points, bool closed, float x, float y,
    float* outT = nullptr, float* outDistance = nullptr);

// Split by de Casteljau to preserve the shape. Return the new index or -1.
int insertPoint(std::vector<MaskPoint>& points, bool closed, int segment, float t);

// Removes a vertex while keeping at least `minimumPoints`.
bool removePoint(std::vector<MaskPoint>& points, int index, size_t minimumPoints = 3);

// Corner -> smooth (Catmull-Rom tangents from neighbours) or smooth -> corner.
void toggleSmooth(std::vector<MaskPoint>& points, bool closed, int index);

// Ramer-Douglas-Peucker simplification for freehand strokes.
std::vector<MaskPoint> simplify(const std::vector<MaskPoint>& points, float tolerance, size_t maximumPoints = 96);

// Equivalent editable vertices for parametric shapes (normalized, centred on 0.5).
std::vector<MaskPoint> rectanglePoints();
std::vector<MaskPoint> ellipsePoints();

} // namespace MaskPath

#endif // MASKPATH_H
