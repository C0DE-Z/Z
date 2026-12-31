#pragma once

#include "spatial/planepose.h"

#include <array>
#include <optional>
#include <vector>

// following things through a shot: single points, and flat surfaces as a whole.
// pixels run from the top left of the picture
namespace Tracking {

struct Grey {
    int width = 0, height = 0;
    std::vector<float> values; // 0..255
    float at(double x, double y) const; // bilinear, the border goes on forever
};

struct Pyramid {
    std::vector<Grey> levels; // full size first
    static Pyramid of(Grey picture, int count = 4);
    const Grey& base() const { return levels.front(); }
    bool empty() const { return levels.empty(); }
};

struct Point {
    double x = 0.0, y = 0.0;
};

// spots that can be found again, best first. only inside `area` when it has corners,
// and away from `taken`
std::vector<Point> corners(const Grey& picture, int count, double spacing, const std::vector<Point>& area = {}, const std::vector<Point>& taken = {});

struct Followed {
    Point at;
    bool ok = false;
};
// where every point went. checked by going back again
std::vector<Followed> follow(const Pyramid& from, const Pyramid& to, const std::vector<Point>& points, int radius = 9);

using Matrix = std::array<double, 9>;
Point carry(const Matrix& m, const Point& p);
std::optional<Matrix> inverse(const Matrix& m);
Matrix multiply(const Matrix& a, const Matrix& b);
// the perspective that takes most of `from` to `to`
std::optional<Matrix> fitHomography(const std::vector<Point>& from, const std::vector<Point>& to, double tolerance, std::vector<int>* inliers = nullptr);

// a flat patch that keeps its look. compares with where it started, not only with
// the frame before, so it doesnt slide away over time
class SurfaceTracker {
public:
    struct Result {
        PlanePose::Corners corners;
        double confidence = 0.0; // how much it still looks like itself, 0..1
        bool lost = false;
    };
    void begin(const Pyramid& picture, const PlanePose::Corners& corners);
    Result next(const Pyramid& picture);

private:
    struct Look {
        std::vector<float> patch;
        std::vector<uint8_t> seen;
    };
    Pyramid before;
    std::array<Point, 4> quad{};
    Look first, recent;
    int unsure = 0; // frames in a row that only points vouch for
    static Look sample(const Pyramid& picture, const std::array<Point, 4>& quad);
    static double compare(const Look& a, const Look& b);
    std::array<Point, 4> settle(const Pyramid& picture, const Look& look, const std::array<Point, 4>& start, double& score) const;
};

} // namespace Tracking
