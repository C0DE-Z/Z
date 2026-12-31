#include "spatial/planepose.h"

#include "spatial/linear.h"

#include <QVector3D>

#include <cmath>

namespace PlanePose {
namespace {

constexpr double kRadians = 3.14159265358979323846 / 180.0;

double focalOf(double fov) { return 0.5 / std::tan(fov * kRadians / 2.0); } // in picture heights

struct Column { double x, y, z; };

double dot(const Column& a, const Column& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

} // namespace

std::optional<std::array<double, 9>> homography(const Corners& c) {
    // closed form for the unit square
    const double dx1 = c[1].x() - c[2].x(), dx2 = c[3].x() - c[2].x(), dy1 = c[1].y() - c[2].y(), dy2 = c[3].y() - c[2].y();
    const double sx = c[0].x() - c[1].x() + c[2].x() - c[3].x(), sy = c[0].y() - c[1].y() + c[2].y() - c[3].y();
    const double det = dx1 * dy2 - dx2 * dy1;
    if (std::abs(det) < 1e-12) return std::nullopt;
    const double g = (sx * dy2 - dx2 * sy) / det, h = (dx1 * sy - sx * dy1) / det;
    return std::array<double, 9>{c[1].x() - c[0].x() + g * c[1].x(), c[3].x() - c[0].x() + h * c[3].x(), c[0].x(),
                                 c[1].y() - c[0].y() + g * c[1].y(), c[3].y() - c[0].y() + h * c[3].y(), c[0].y(), g, h, 1.0};
}

Corners project(const QMatrix4x4& pose, double fov, double aspect, double width, double height) {
    const double f = focalOf(fov);
    Corners out;
    const double signs[4][2] = {{-1, 1}, {1, 1}, {1, -1}, {-1, -1}};
    for (int i = 0; i < 4; ++i) {
        const QVector3D p = pose.map(QVector3D(float(signs[i][0] * width / 2), float(signs[i][1] * height / 2), 0));
        const double z = std::max(1e-6, -double(p.z()));
        out[i] = {0.5 + f * p.x() / z / aspect, 0.5 - f * p.y() / z};
    }
    return out;
}

std::optional<QMatrix4x4> fromCorners(const Corners& corners, double fov, double aspect, double width, double height) {
    const auto h = homography(corners);
    if (!h || !(width > 0) || !(height > 0)) return std::nullopt;
    const double f = focalOf(fov);
    // columns of the picture in camera rays: x right, y up, z towards us
    const auto ray = [&](int column) {
        const double x = (*h)[column], y = (*h)[3 + column], w = (*h)[6 + column];
        return Column{(x - 0.5 * w) * aspect / f, (0.5 * w - y) / f, -w};
    };
    const Column u = ray(0), v = ray(1), t = ray(2);
    const double lu = std::sqrt(dot(u, u)) / width, lv = std::sqrt(dot(v, v)) / height;
    if (!(lu > 1e-12) || !(lv > 1e-12)) return std::nullopt;
    const double scale = 2.0 / (lu + lv);
    QVector3D x(float(u.x), float(u.y), float(u.z)), down(float(v.x), float(v.y), float(v.z));
    x.normalize();
    down.normalize();
    // split the error of a not quite square corner evenly
    const QVector3D normal = QVector3D::crossProduct(x, -down).normalized();
    const QVector3D mid = (x - down).normalized(), other = QVector3D::crossProduct(normal, mid).normalized();
    x = (mid - other).normalized();
    const QVector3D y = QVector3D::crossProduct(normal, x);
    const QVector3D corner(float(t.x * scale), float(t.y * scale), float(t.z * scale));
    const QVector3D centre = corner + x * float(width / 2) - y * float(height / 2);

    // polish against the picture: rotation vector and position
    double state[6] = {0, 0, 0, centre.x(), centre.y(), centre.z()};
    const QMatrix4x4 base(x.x(), y.x(), normal.x(), 0, x.y(), y.y(), normal.y(), 0, x.z(), y.z(), normal.z(), 0, 0, 0, 0, 1);
    const auto build = [&](const double* s) {
        QMatrix4x4 m;
        m.translate(float(s[3]), float(s[4]), float(s[5]));
        const QVector3D axis{float(s[0]), float(s[1]), float(s[2])};
        if (axis.length() > 1e-9f) m.rotate(float(axis.length() / kRadians), axis.normalized());
        return m * base;
    };
    const auto residual = [&](const double* s, double* r) {
        // double precision matters here, qt matrices are floats
        const double angle = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        const double signs[4][2] = {{-1, 1}, {1, 1}, {1, -1}, {-1, -1}};
        for (int i = 0; i < 4; ++i) {
            const double px = signs[i][0] * width / 2, py = signs[i][1] * height / 2;
            double p[3] = {x.x() * px + y.x() * py, x.y() * px + y.y() * py, x.z() * px + y.z() * py};
            Linear::rotate(s, angle, p);
            const double z = std::max(1e-6, -(p[2] + s[5]));
            r[i * 2] = (0.5 + f * (p[0] + s[3]) / z / aspect - corners[i].x()) * aspect;
            r[i * 2 + 1] = 0.5 - f * (p[1] + s[4]) / z - corners[i].y();
        }
    };
    Linear::minimize(6, 8, state, residual, 25);
    if (!(state[5] < 0) || !std::isfinite(state[5])) return std::nullopt;
    return build(state);
}

Shape estimateShape(const Corners& corners, double fallbackFov, double footageAspect) {
    Shape shape;
    shape.fov = fallbackFov;
    const auto h = homography(corners);
    if (!h) return shape;
    // the two sides of a rectangle are square to each other, which pins the lens
    // as long as the picture has real perspective in it
    const auto part = [&](int c) {
        return Column{((*h)[c] - 0.5 * (*h)[6 + c]) * footageAspect, 0.5 * (*h)[6 + c] - (*h)[3 + c], (*h)[6 + c]};
    };
    const Column u = part(0), v = part(1);
    double focal = focalOf(fallbackFov);
    if (std::abs(u.z * v.z) > 0.01 * std::sqrt((u.x * u.x + u.y * u.y) * (v.x * v.x + v.y * v.y))) {
        const double squared = -(u.x * v.x + u.y * v.y) / (u.z * v.z);
        if (squared > 0.05 && squared < 60.0) {
            focal = std::sqrt(squared);
            shape.fov = 2.0 * std::atan(0.5 / focal) / kRadians;
            shape.fovFromPerspective = true;
        }
    }
    const auto length = [&](const Column& c) { return std::sqrt((c.x * c.x + c.y * c.y) / (focal * focal) + c.z * c.z); };
    const double lv = length(v);
    if (lv > 1e-12) shape.aspect = std::clamp(length(u) / lv, 0.05, 20.0);
    return shape;
}

} // namespace PlanePose
