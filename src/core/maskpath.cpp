#include "core/maskpath.h"

#include <algorithm>
#include <cmath>

namespace {

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
Vec2 operator*(Vec2 a, float s) { return {a.x * s, a.y * s}; }

Vec2 mix(Vec2 a, Vec2 b, float t) { return a + (b - a) * t; }

float length(Vec2 v) { return std::sqrt(v.x * v.x + v.y * v.y); }

Vec2 position(const MaskPoint& p) { return {p.x, p.y}; }
Vec2 outControl(const MaskPoint& p) { return {p.x + p.outHandleX, p.y + p.outHandleY}; }
Vec2 inControl(const MaskPoint& p) { return {p.x + p.inHandleX, p.y + p.inHandleY}; }

Vec2 cubic(Vec2 p0, Vec2 c1, Vec2 c2, Vec2 p3, float t) {
    const Vec2 a = mix(p0, c1, t);
    const Vec2 b = mix(c1, c2, t);
    const Vec2 c = mix(c2, p3, t);
    return mix(mix(a, b, t), mix(b, c, t), t);
}

float distanceToSegment(Vec2 p, Vec2 a, Vec2 b, float* outT) {
    const Vec2 ab = b - a;
    const float lengthSquared = ab.x * ab.x + ab.y * ab.y;
    float t = 0.0f;
    if (lengthSquared > 1e-12f) {
        t = std::clamp(((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / lengthSquared, 0.0f, 1.0f);
    }
    if (outT) *outT = t;
    return length(p - (a + ab * t));
}

// Path keys lack scalar slopes, so Auto Bezier uses flat handles.
double easeFor(InterpolationMode mode, double t) {
    switch (mode) {
        case InterpolationMode::Step:
            return 0.0;
        case InterpolationMode::Bezier:
        case InterpolationMode::AutoBezier:
            return t * t * (3.0 - 2.0 * t);
        case InterpolationMode::Linear:
        default:
            return t;
    }
}

void simplifyRange(const std::vector<MaskPoint>& points, size_t first, size_t last, float tolerance,
    std::vector<bool>& keep) {
    if (last <= first + 1) return;
    float maxDistance = -1.0f;
    size_t index = first;
    for (size_t i = first + 1; i < last; ++i) {
        const float d = distanceToSegment(position(points[i]), position(points[first]), position(points[last]), nullptr);
        if (d > maxDistance) {
            maxDistance = d;
            index = i;
        }
    }
    if (maxDistance > tolerance) {
        keep[index] = true;
        simplifyRange(points, first, index, tolerance, keep);
        simplifyRange(points, index, last, tolerance, keep);
    }
}

} // namespace

namespace MaskPath {

bool isSmooth(const MaskPoint& point) {
    return point.inHandleX != 0.0f || point.inHandleY != 0.0f ||
        point.outHandleX != 0.0f || point.outHandleY != 0.0f;
}

bool compatible(const std::vector<MaskPoint>& a, const std::vector<MaskPoint>& b) {
    return !a.empty() && a.size() == b.size();
}

std::vector<MaskPoint> lerp(const std::vector<MaskPoint>& a, const std::vector<MaskPoint>& b, double t) {
    if (!compatible(a, b)) return a;
    const float f = static_cast<float>(std::clamp(t, 0.0, 1.0));
    std::vector<MaskPoint> result(a.size());
    for (size_t i = 0; i < a.size(); ++i) {
        result[i].x = a[i].x + (b[i].x - a[i].x) * f;
        result[i].y = a[i].y + (b[i].y - a[i].y) * f;
        result[i].inHandleX = a[i].inHandleX + (b[i].inHandleX - a[i].inHandleX) * f;
        result[i].inHandleY = a[i].inHandleY + (b[i].inHandleY - a[i].inHandleY) * f;
        result[i].outHandleX = a[i].outHandleX + (b[i].outHandleX - a[i].outHandleX) * f;
        result[i].outHandleY = a[i].outHandleY + (b[i].outHandleY - a[i].outHandleY) * f;
    }
    return result;
}

std::vector<MaskPoint> evaluate(
    const std::vector<MaskPathKeyframe>& keys,
    const std::vector<MaskPoint>& base,
    double time,
    bool* topologyHeld) {
    if (topologyHeld) *topologyHeld = false;
    if (keys.empty()) return base;
    if (time <= keys.front().time) return keys.front().points;
    if (time >= keys.back().time) return keys.back().points;

    const auto next = std::upper_bound(keys.begin(), keys.end(), time,
        [](double value, const MaskPathKeyframe& key) { return value < key.time; });
    const MaskPathKeyframe& k2 = *next;
    const MaskPathKeyframe& k1 = *(next - 1);
    const double duration = k2.time - k1.time;
    if (duration <= 0.0 || k1.mode == InterpolationMode::Step) return k1.points;
    if (!compatible(k1.points, k2.points)) {
        if (topologyHeld) *topologyHeld = true;
        return k1.points;
    }
    return lerp(k1.points, k2.points, easeFor(k1.mode, (time - k1.time) / duration));
}

void setKeyframe(std::vector<MaskPathKeyframe>& keys, double time, const std::vector<MaskPoint>& points,
    InterpolationMode mode) {
    // Bakes and project loads append chronological keys. Avoid scanning and
    // sorting the entire track for every frame of a long shot.
    if (keys.empty() || time >= keys.back().time + kKeyTolerance) {
        keys.push_back({time, points, mode});
        return;
    }
    const auto existing = std::find_if(keys.begin(), keys.end(), [time](const MaskPathKeyframe& key) {
        return std::abs(key.time - time) < kKeyTolerance;
    });
    if (existing != keys.end()) {
        existing->points = points;
        return;
    }
    keys.push_back({time, points, mode});
    std::sort(keys.begin(), keys.end(), [](const MaskPathKeyframe& a, const MaskPathKeyframe& b) {
        return a.time < b.time;
    });
}

bool removeKeyframe(std::vector<MaskPathKeyframe>& keys, double time, double tolerance) {
    const size_t before = keys.size();
    keys.erase(std::remove_if(keys.begin(), keys.end(), [time, tolerance](const MaskPathKeyframe& key) {
        return std::abs(key.time - time) <= tolerance;
    }), keys.end());
    return keys.size() != before;
}

bool hasKeyframeAt(const std::vector<MaskPathKeyframe>& keys, double time, double tolerance) {
    return std::any_of(keys.begin(), keys.end(), [time, tolerance](const MaskPathKeyframe& key) {
        return std::abs(key.time - time) <= tolerance;
    });
}

namespace {
template<class Key>
size_t shiftToInPoint(std::vector<Key>& keys, double shift) {
    size_t before = 0;
    for (auto& key : keys) {
        key.time -= shift;
        if (std::abs(key.time) < 1e-10) key.time = 0.0;
        if (key.time < 0.0) ++before;
    }
    return before;
}
} // namespace

void retime(std::vector<MaskPathKeyframe>& keys, const std::vector<MaskPoint>& base, double newStart) {
    const size_t before = shiftToInPoint(keys, newStart);
    if (before == 0) return;
    if (before < keys.size() && keys[before].time == 0.0) {
        keys.erase(keys.begin(), keys.begin() + before);
        return;
    }
    keys.erase(keys.begin(), keys.begin() + (before - 1));
    auto& first = keys.front();
    // Eased segments need their original endpoints, not a second ease-in at the cut.
    if (keys.size() == 1 || (keys[1].time >= kKeyTolerance &&
            (first.mode == InterpolationMode::Linear || first.mode == InterpolationMode::Step))) {
        first.points = evaluate(keys, base, 0.0);
        first.time = 0.0;
    }
}

void retime(AnimationCurve& curve, double newStart) {
    auto& keys = curve.getKeyframes();
    const size_t before = shiftToInPoint(keys, newStart);
    if (before == 0) return;
    const auto next = keys.begin() + before;
    if (next == keys.end()) {
        keys.erase(keys.begin(), next - 1);
        keys.front().time = 0.0;
    } else if (next->time == 0.0 && next->mode != InterpolationMode::AutoBezier) {
        keys.erase(keys.begin(), next);
    } else if (next->time >= kKeyTolerance && next->mode != InterpolationMode::AutoBezier &&
               (next - 1)->mode == InterpolationMode::Linear && curve.incomingMode(before) == InterpolationMode::Linear) {
        const double boundary = curve.evaluate(0.0);
        keys.erase(keys.begin(), next - 1);
        keys.front().time = 0.0;
        keys.front().value = boundary;
    } else if (before > 2) {
        // Automatic slopes use a neighbour on each side of the segment.
        keys.erase(keys.begin(), next - 2);
    }
}

int nearestSegment(const std::vector<MaskPoint>& points, bool closed, float x, float y,
    float* outT, float* outDistance) {
    const size_t count = points.size();
    if (count < 2) return -1;
    const size_t segments = closed ? count : count - 1;
    constexpr int samples = 24;
    const Vec2 target{x, y};
    int bestSegment = -1;
    float bestDistance = 1e30f;
    float bestT = 0.0f;
    for (size_t s = 0; s < segments; ++s) {
        const MaskPoint& a = points[s];
        const MaskPoint& b = points[(s + 1) % count];
        Vec2 previous = position(a);
        for (int i = 1; i <= samples; ++i) {
            const float t = static_cast<float>(i) / samples;
            const Vec2 current = cubic(position(a), outControl(a), inControl(b), position(b), t);
            float localT = 0.0f;
            const float d = distanceToSegment(target, previous, current, &localT);
            if (d < bestDistance) {
                bestDistance = d;
                bestSegment = static_cast<int>(s);
                bestT = (static_cast<float>(i - 1) + localT) / samples;
            }
            previous = current;
        }
    }
    if (outT) *outT = bestT;
    if (outDistance) *outDistance = bestDistance;
    return bestSegment;
}

int insertPoint(std::vector<MaskPoint>& points, bool closed, int segment, float t) {
    const int count = static_cast<int>(points.size());
    const int segments = closed ? count : count - 1;
    if (count < 2 || segment < 0 || segment >= segments) return -1;
    t = std::clamp(t, 0.0f, 1.0f);
    MaskPoint& a = points[static_cast<size_t>(segment)];
    MaskPoint& b = points[static_cast<size_t>((segment + 1) % count)];

    MaskPoint inserted;
    if (!isSmooth(a) && !isSmooth(b)) {
        const Vec2 p = mix(position(a), position(b), t);
        inserted.x = p.x;
        inserted.y = p.y;
    } else {
        const Vec2 p0 = position(a);
        const Vec2 c1 = outControl(a);
        const Vec2 c2 = inControl(b);
        const Vec2 p3 = position(b);
        const Vec2 p01 = mix(p0, c1, t);
        const Vec2 p12 = mix(c1, c2, t);
        const Vec2 p23 = mix(c2, p3, t);
        const Vec2 p012 = mix(p01, p12, t);
        const Vec2 p123 = mix(p12, p23, t);
        const Vec2 m = mix(p012, p123, t);
        a.outHandleX = p01.x - p0.x;
        a.outHandleY = p01.y - p0.y;
        b.inHandleX = p23.x - p3.x;
        b.inHandleY = p23.y - p3.y;
        inserted.x = m.x;
        inserted.y = m.y;
        inserted.inHandleX = p012.x - m.x;
        inserted.inHandleY = p012.y - m.y;
        inserted.outHandleX = p123.x - m.x;
        inserted.outHandleY = p123.y - m.y;
    }
    const int index = segment + 1;
    points.insert(points.begin() + index, inserted);
    return index;
}

bool removePoint(std::vector<MaskPoint>& points, int index, size_t minimumPoints) {
    if (index < 0 || index >= static_cast<int>(points.size()) || points.size() <= minimumPoints) return false;
    points.erase(points.begin() + index);
    return true;
}

void toggleSmooth(std::vector<MaskPoint>& points, bool closed, int index) {
    const int count = static_cast<int>(points.size());
    if (index < 0 || index >= count) return;
    MaskPoint& point = points[static_cast<size_t>(index)];
    if (isSmooth(point)) {
        point.inHandleX = point.inHandleY = point.outHandleX = point.outHandleY = 0.0f;
        return;
    }
    if (count < 2) return;
    const bool hasPrevious = closed || index > 0;
    const bool hasNext = closed || index < count - 1;
    const Vec2 here = position(point);
    const Vec2 previous = hasPrevious ? position(points[static_cast<size_t>((index - 1 + count) % count)]) : here;
    const Vec2 next = hasNext ? position(points[static_cast<size_t>((index + 1) % count)]) : here;
    Vec2 tangent = (hasPrevious && hasNext) ? (next - previous) * (1.0f / 6.0f)
        : (next - previous) * (1.0f / 3.0f);
    if (length(tangent) < 1e-5f) tangent = {0.03f, 0.0f};
    point.outHandleX = tangent.x;
    point.outHandleY = tangent.y;
    point.inHandleX = -tangent.x;
    point.inHandleY = -tangent.y;
}

std::vector<MaskPoint> simplify(const std::vector<MaskPoint>& points, float tolerance, size_t maximumPoints) {
    if (points.size() <= 3) return points;
    float currentTolerance = std::max(1e-5f, tolerance);
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::vector<bool> keep(points.size(), false);
        keep.front() = true;
        keep.back() = true;
        simplifyRange(points, 0, points.size() - 1, currentTolerance, keep);
        std::vector<MaskPoint> result;
        for (size_t i = 0; i < points.size(); ++i) {
            if (keep[i]) {
                MaskPoint p = points[i];
                p.inHandleX = p.inHandleY = p.outHandleX = p.outHandleY = 0.0f;
                result.push_back(p);
            }
        }
        // A closed freehand stroke usually ends where it started.
        if (result.size() > 3 && length(position(result.front()) - position(result.back())) < currentTolerance) {
            result.pop_back();
        }
        if (result.size() <= std::max<size_t>(3, maximumPoints)) return result;
        currentTolerance *= 1.6f;
    }
    return points;
}

std::vector<MaskPoint> rectanglePoints() {
    return {
        {0.25f, 0.25f, 0, 0, 0, 0},
        {0.75f, 0.25f, 0, 0, 0, 0},
        {0.75f, 0.75f, 0, 0, 0, 0},
        {0.25f, 0.75f, 0, 0, 0, 0}
    };
}

std::vector<MaskPoint> ellipsePoints() {
    constexpr float r = 0.25f;
    constexpr float k = 0.5522847f * r;
    return {
        {0.50f, 0.25f, -k, 0.0f, k, 0.0f},
        {0.75f, 0.50f, 0.0f, -k, 0.0f, k},
        {0.50f, 0.75f, k, 0.0f, -k, 0.0f},
        {0.25f, 0.50f, 0.0f, k, 0.0f, -k}
    };
}

} // namespace MaskPath
