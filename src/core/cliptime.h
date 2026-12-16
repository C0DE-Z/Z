#ifndef CLIPTIME_H
#define CLIPTIME_H

// Clip time remapping: which source (media) time plays at each moment of a
// clip on the timeline. Header-only so every target that compiles the
// project model gets it.
//
// A clip plays the source range [sourceStart, sourceStart + span]. Its speed v
// is in source seconds per timeline second and is either constant or a ramp:
// speed points pinned to *source* times (so they stay on the same footage when
// the clip is trimmed, split, moved or retimed), interpolated linearly in
// source time and held constant before the first and after the last point.
// Speeds are clamped to [kMinSpeed, kMaxSpeed] > 0, so the mapping is strictly
// increasing and invertible: no jumps, no reversals inside a clip.
//
// A frame hold (Premiere's Add Frame Hold) shows the frame at the in-point
// for the clip's whole duration: its source span is zero, the speed is 0 and
// the clip can be any length.
//
//   timeline offset at which source s plays:  U(s) = integral_{sourceStart}^{s} ds / v(s)
//   timeline duration of the clip:            D    = U(sourceStart + span)
//   forward clip:  source(u) = U^-1(u)
//   reversed clip: source(u) = U^-1(D - u)   (same footage and speeds, played backwards)
//
// On each linear ramp segment v(s) = v0 + k (s - s0), the integral is
// ln(v1 / v0) / k and its inverse s = s0 + v0 (e^{k u} - 1) / k, so mapping in
// both directions is exact (no numeric integration or iteration).

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

constexpr double kMinClipSpeed = 0.05;
constexpr double kMaxClipSpeed = 20.0;

struct SpeedPoint {
    double sourceTime = 0.0; // seconds in the media
    double speed = 1.0;      // source seconds per timeline second
    bool operator==(const SpeedPoint&) const = default;
};

struct ClipSpeed {
    double speed = 1.0;              // constant speed when `points` is empty
    std::vector<SpeedPoint> points;  // ramp, sorted by sourceTime
    bool reverse = false;
    bool hold = false;               // frame hold: speed, points and reverse unused

    bool isRamp() const { return !hold && !points.empty(); }
    bool isIdentity() const { return !hold && points.empty() && std::abs(speed - 1.0) < 1e-12 && !reverse; }
    bool operator==(const ClipSpeed&) const = default;
};

namespace ClipTime {

inline double clampSpeed(double speed) {
    if (!std::isfinite(speed)) return 1.0;
    return std::clamp(speed, kMinClipSpeed, kMaxClipSpeed);
}

// Sorted points with clamped speeds; points closer than 1 µs are merged.
inline ClipSpeed sanitized(const ClipSpeed& input) {
    ClipSpeed out;
    if (input.hold) {
        out.hold = true;
        return out;
    }
    out.reverse = input.reverse;
    out.speed = clampSpeed(input.speed);
    for (const SpeedPoint& point : input.points) {
        if (!std::isfinite(point.sourceTime)) continue;
        out.points.push_back({point.sourceTime, clampSpeed(point.speed)});
    }
    std::sort(out.points.begin(), out.points.end(),
        [](const SpeedPoint& a, const SpeedPoint& b) { return a.sourceTime < b.sourceTime; });
    std::vector<SpeedPoint> unique;
    for (const SpeedPoint& point : out.points) {
        if (!unique.empty() && point.sourceTime - unique.back().sourceTime < 1e-6) unique.back() = point;
        else unique.push_back(point);
    }
    out.points = std::move(unique);
    return out;
}

} // namespace ClipTime

class ClipTimeMap {
public:
    ClipTimeMap() = default;
    // `duration` is the clip's length on the timeline.
    ClipTimeMap(double sourceStart, double duration, const ClipSpeed& speed)
        : start_(sourceStart), duration_(std::max(0.0, duration)) {
        const ClipSpeed clean = ClipTime::sanitized(speed);
        hold_ = clean.hold;
        if (hold_) {
            span_ = 0.0;
            return;
        }
        reverse_ = clean.reverse;
        constant_ = clean.speed;
        points_ = clean.points;
        if (points_.size() == 1) {
            constant_ = points_.front().speed;
            points_.clear();
        }
        span_ = forwardSource(duration_) - start_;
    }

    bool operator==(const ClipTimeMap&) const = default;

    double sourceStart() const { return start_; }
    double sourceEnd() const { return start_ + span_; }
    double sourceSpan() const { return span_; }
    double duration() const { return duration_; }
    bool reversed() const { return reverse_; }
    bool isRamp() const { return !points_.empty(); }
    bool identity() const { return !hold_ && points_.empty() && constant_ == 1.0 && !reverse_; }
    bool hold() const { return hold_; }
    double constantSpeed() const { return constant_; }

    // Source time playing `local` timeline seconds into the clip. Not clamped:
    // outside [0, duration] the speed curve is extrapolated (used for trims).
    double sourceAt(double local) const {
        if (hold_) return start_;
        return reverse_ ? forwardSource(duration_ - local) : forwardSource(local);
    }
    // Local timeline seconds at which `sourceTime` plays (inverse of sourceAt).
    double localAt(double sourceTime) const {
        if (hold_) return 0.0;
        const double forward = forwardOffset(sourceTime);
        return reverse_ ? duration_ - forward : forward;
    }
    // Speed at `local`, negative when reversed.
    double speedAt(double local) const {
        if (hold_) return 0.0;
        const double v = speedAtSource(sourceAt(local));
        return reverse_ ? -v : v;
    }
    // Speed (> 0) of the curve at a source time.
    double speedAtSource(double sourceTime) const {
        if (hold_) return 0.0;
        if (points_.empty()) return constant_;
        if (sourceTime <= points_.front().sourceTime) return points_.front().speed;
        if (sourceTime >= points_.back().sourceTime) return points_.back().speed;
        const auto upper = std::upper_bound(points_.begin(), points_.end(), sourceTime,
            [](double s, const SpeedPoint& p) { return s < p.sourceTime; });
        const SpeedPoint& b = *upper;
        const SpeedPoint& a = *(upper - 1);
        const double f = (sourceTime - a.sourceTime) / (b.sourceTime - a.sourceTime);
        return a.speed + (b.speed - a.speed) * f;
    }

    // U(s): timeline seconds from sourceStart to s, played forwards (signed).
    double forwardOffset(double sourceTime) const { return integral(start_, sourceTime); }
    // U^-1(u): source time reached `offset` timeline seconds after sourceStart.
    double forwardSource(double offset) const { return advance(start_, offset); }

    // Timeline seconds needed to play source [a, b] (signed if b < a).
    double integral(double a, double b) const {
        if (hold_) {
            // Any length plays no footage: reaching other footage takes forever.
            if (b > a) return std::numeric_limits<double>::infinity();
            return b < a ? -std::numeric_limits<double>::infinity() : 0.0;
        }
        if (b < a) return -integral(b, a);
        if (points_.empty()) return (b - a) / constant_;
        double total = 0.0;
        double x = a;
        while (x < b) {
            const Region region = regionAt(x, true);
            const double end = std::min(b, region.end);
            total += segmentIntegral(x, end);
            if (end <= x) break;
            x = end;
        }
        return total;
    }

    // Source time reached after `offset` timeline seconds from source `from`.
    double advance(double from, double offset) const {
        if (hold_) return from;
        if (points_.empty()) return from + offset * constant_;
        double x = from;
        double remaining = offset;
        const bool forward = offset >= 0.0;
        for (int guard = 0; guard < static_cast<int>(points_.size()) + 4; ++guard) {
            if (std::abs(remaining) <= 0.0) return x;
            const Region region = regionAt(x, forward);
            const double boundary = forward ? region.end : region.begin;
            const double regionTime = std::isfinite(boundary) ? segmentIntegral(x, boundary) : remaining;
            if (forward ? remaining <= regionTime : remaining >= regionTime) {
                return solveInSegment(x, remaining);
            }
            remaining -= regionTime;
            x = boundary;
        }
        return solveInSegment(x, remaining);
    }

private:
    struct Region {
        double begin = -std::numeric_limits<double>::infinity();
        double end = std::numeric_limits<double>::infinity();
    };

    // The constant or linear piece containing x. At a breakpoint, `forward`
    // picks the piece on the side being walked into.
    Region regionAt(double x, bool forward) const {
        Region region;
        if (points_.empty()) return region;
        const double first = points_.front().sourceTime;
        const double last = points_.back().sourceTime;
        if (forward ? x < first : x <= first) {
            region.end = first;
            return region;
        }
        if (forward ? x >= last : x > last) {
            region.begin = last;
            return region;
        }
        auto upper = forward
            ? std::upper_bound(points_.begin(), points_.end(), x, [](double s, const SpeedPoint& p) { return s < p.sourceTime; })
            : std::lower_bound(points_.begin(), points_.end(), x, [](const SpeedPoint& p, double s) { return p.sourceTime < s; });
        region.begin = (upper - 1)->sourceTime;
        region.end = upper->sourceTime;
        return region;
    }

    // Exact integral of 1/v over [x0, x1] inside one region (signed).
    double segmentIntegral(double x0, double x1) const {
        const double v0 = speedAtSource(x0);
        const double v1 = speedAtSource(x1);
        const double dv = v1 - v0;
        if (std::abs(dv) <= 1e-12 * v0) return (x1 - x0) / v0;
        return (x1 - x0) * std::log1p(dv / v0) / dv;
    }

    // Source position after `offset` timeline seconds from x, within x's region.
    double solveInSegment(double x, double offset) const {
        const double v0 = speedAtSource(x);
        const double k = slopeAt(x, offset >= 0.0);
        if (std::abs(k) <= 1e-12) return x + v0 * offset;
        return x + v0 * std::expm1(k * offset) / k;
    }

    // dv/ds of the region entered from x in the given direction.
    double slopeAt(double x, bool forward) const {
        const Region region = regionAt(x, forward);
        if (!std::isfinite(region.begin) || !std::isfinite(region.end)) return 0.0;
        const double width = region.end - region.begin;
        if (width <= 0.0) return 0.0;
        return (speedAtSource(region.end) - speedAtSource(region.begin)) / width;
    }

    double start_ = 0.0;
    double duration_ = 0.0;
    double span_ = 0.0;
    double constant_ = 1.0;
    bool reverse_ = false;
    bool hold_ = false;
    std::vector<SpeedPoint> points_;
};

namespace ClipTime {

// Timeline duration that plays `span` source seconds from `sourceStart`.
inline double durationForSpan(double sourceStart, double span, const ClipSpeed& speed) {
    const ClipTimeMap probe(sourceStart, 0.0, speed);
    return probe.integral(sourceStart, sourceStart + std::max(0.0, span));
}

} // namespace ClipTime

#endif
