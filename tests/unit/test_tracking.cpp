#include "spatial/solver.h"
#include "spatial/tracking.h"
#include "test_checks.h"

#include <QElapsedTimer>

#include <cmath>
#include <random>

using namespace Tracking;
using ZTest::check;

namespace {

// smooth random texture, the same everywhere it is looked up
double texture(double x, double y) {
    const auto grain = [](int a, int b) {
        unsigned h = unsigned(a) * 374761393u + unsigned(b) * 668265263u;
        h = (h ^ (h >> 13)) * 1274126177u;
        return double((h ^ (h >> 16)) & 1023) / 1023.0;
    };
    double out = 0;
    for (const auto& [size, weight] : {std::pair{23.0, 0.45}, {9.0, 0.35}, {4.0, 0.2}}) {
        const double u = x / size, v = y / size;
        const int a = int(std::floor(u)), b = int(std::floor(v));
        double s = u - a, t = v - b;
        s = s * s * (3 - 2 * s);
        t = t * t * (3 - 2 * t);
        out += weight * ((grain(a, b) * (1 - s) + grain(a + 1, b) * s) * (1 - t) + (grain(a, b + 1) * (1 - s) + grain(a + 1, b + 1) * s) * t);
    }
    return 30 + out * 190;
}

Grey paint(int w, int h, const std::function<double(double, double)>& color) {
    Grey g;
    g.width = w;
    g.height = h;
    g.values.resize(size_t(w) * h);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) g.values[size_t(y) * w + x] = float(std::clamp(color(x, y), 0.0, 255.0));
    return g;
}

void testPoints() {
    const auto a = Pyramid::of(paint(480, 270, texture));
    const auto b = Pyramid::of(paint(480, 270, [](double x, double y) { return texture(x - 13.37, y + 6.21) * 0.8 + 25; }));
    const auto points = corners(a.base(), 200, 12);
    const auto found = follow(a, b, points);
    std::vector<double> misses;
    int good = 0;
    for (size_t i = 0; i < points.size(); ++i) {
        if (!found[i].ok) continue;
        ++good;
        misses.push_back(std::hypot(found[i].at.x - points[i].x - 13.37, found[i].at.y - points[i].y + 6.21));
    }
    std::sort(misses.begin(), misses.end());
    const double worst = misses.empty() ? 1e9 : misses[misses.size() * 95 / 100], typical = misses.empty() ? 1e9 : misses[misses.size() / 2];
    std::printf("info: typical miss %.3f pixels\n", typical);
    std::printf("info: %d of %d points followed, worst %.3f pixels\n", good, int(points.size()), worst);
    check(points.size() > 100 && good > int(points.size()) * 8 / 10 && worst < 0.12, "points are followed to a tenth of a pixel through a change of light");
    const auto flat = Pyramid::of(paint(480, 270, [](double, double) { return 90.0; }));
    check(corners(flat.base(), 100, 10).empty(), "an empty wall has nothing to follow");

    std::mt19937 rng(2);
    const Matrix truth{1.02, 0.03, 12, -0.02, 0.97, -7, 0.00006, -0.00004, 1};
    std::vector<Point> from, to;
    for (int i = 0; i < 120; ++i) {
        from.push_back({double(rng() % 900), double(rng() % 500)});
        to.push_back(carry(truth, from.back()));
        if (i % 3 == 0) to.back() = {double(rng() % 900), double(rng() % 500)};
    }
    std::vector<int> agree;
    const auto m = fitHomography(from, to, 1.0, &agree);
    const Point p = m ? carry(*m, {450, 250}) : Point{}, q = carry(truth, {450, 250});
    check(m && agree.size() >= 80 && std::hypot(p.x - q.x, p.y - q.y) < 1e-3, "a perspective is found with a third of the points wrong");
}

// a poster that a camera walks around, with noise, a flicker and somebody passing in front of it
void testSurface() {
    const int w = 960, h = 540, frames = 150;
    const double fov = 40, aspect = double(w) / h;
    const auto poseAt = [](int i) {
        const float t = float(i) / 149;
        QMatrix4x4 m;
        m.translate(-0.6f + 1.3f * t, 0.2f * std::sin(t * 5), -5.0f + 1.6f * t);
        m.rotate(-35 + 60 * t, 0, 1, 0);
        m.rotate(8 * std::sin(t * 7), 0, 0, 1);
        return m;
    };
    std::mt19937 rng(9);
    std::normal_distribution<double> noise(0, 3);
    const auto frame = [&](int i, PlanePose::Corners& truth) {
        truth = PlanePose::project(poseAt(i), fov, aspect, 2.0, 1.4);
        const auto back = inverse(*PlanePose::homography(truth));
        const double light = 1 + 0.15 * std::sin(i * 0.8);
        return Pyramid::of(paint(w, h, [&](double x, double y) {
            const Point p = carry(*back, {(x + 0.5) / w, (y + 0.5) / h});
            const bool on = p.x >= 0 && p.x <= 1 && p.y >= 0 && p.y <= 1;
            double v = on ? texture(p.x * 400, p.y * 280) * light : texture(x + i * 2.0 + 3000, y * 0.5);
            if (i > 60 && i < 100) {
                const double d = std::hypot(x - (200 + (i - 60) * 14), y - 300);
                if (d < 46) v = 40 + d;
            }
            return v + noise(rng);
        }));
    };
    PlanePose::Corners truth;
    SurfaceTracker tracker;
    tracker.begin(frame(0, truth), truth);
    double worst = 0, sum = 0, slowest = 0, last = 0;
    bool lost = false;
    for (int i = 1; i < frames; ++i) {
        const auto picture = frame(i, truth);
        QElapsedTimer clock;
        clock.start();
        const auto r = tracker.next(picture);
        slowest = std::max(slowest, clock.nsecsElapsed() / 1e6);
        lost = lost || r.lost;
        double miss = 0;
        for (size_t k = 0; k < 4; ++k) miss = std::max(miss, std::hypot((r.corners[k].x() - truth[k].x()) * w, (r.corners[k].y() - truth[k].y()) * h));
        worst = std::max(worst, miss);
        sum += miss;
        last = miss;
        if (qEnvironmentVariableIsSet("Z_DBG")) std::printf("%d:%.1f/%.2f ", i, miss, r.confidence);
    }
    std::printf("info: surface over %d frames: mean %.2f, worst %.2f, last %.2f pixels, slowest frame %.0f ms\n", frames, sum / (frames - 1), worst, last, slowest);
    check(!lost && sum / (frames - 1) < 0.6 && worst < 3, "a surface stays put for the whole shot");
    check(tracker.next(Pyramid::of(paint(w, h, [](double, double) { return 20.0; }))).lost, "and it says so when the surface is gone");
}

struct World {
    std::vector<QVector3D> points;
    std::vector<QMatrix4x4> cameras; // camera to world, looking down -z
    double fov = 47;
};

Spatial::Solver::Tracks project(const World& world, double noise, double wrong, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<double> jitter(0, noise);
    Spatial::Solver::Tracks out;
    out.width = 960;
    out.height = 540;
    const double f = 270 / std::tan(world.fov / 2 / 57.29577951);
    std::vector<int> open(world.points.size(), -1);
    std::vector<QPointF> drift(world.points.size());
    for (auto& d : drift) if (rng() % 1000 < wrong * 1000) d = {double(rng() % 100) / 25 - 2, double(rng() % 100) / 25 - 2};
    for (size_t i = 0; i < world.cameras.size(); ++i) {
        out.times.push_back(double(i) / 30);
        const QMatrix4x4 view = world.cameras[i].inverted();
        for (size_t k = 0; k < world.points.size(); ++k) {
            const QVector3D p = view.map(world.points[k]);
            const Point at{479.5 + p.x() / -p.z() * f + jitter(rng) + drift[k].x() * double(i), 269.5 - p.y() / -p.z() * f + jitter(rng) + drift[k].y() * double(i)};
            const bool seen = p.z() < -0.3 && at.x > 3 && at.y > 3 && at.x < 956 && at.y < 536;
            if (!seen) {
                open[k] = -1;
                continue;
            }
            if (open[k] < 0) {
                open[k] = int(out.all.size());
                Spatial::Solver::Track t;
                t.first = int(i);
                out.all.push_back(t);
            }
            out.all[size_t(open[k])].at.push_back(at);
        }
    }
    return out;
}

// how far the path is off after the best fit, as a share of its length, and the worst angle
void compare(const World& world, const Spatial::CameraSolve& solve, double& path, double& angle) {
    const QMatrix4x4 start = world.cameras.front().inverted();
    double num = 0, den = 0;
    std::vector<QVector3D> truth, got;
    for (size_t i = 0; i < world.cameras.size(); ++i) {
        truth.push_back((start * world.cameras[i]).column(3).toVector3D());
        got.push_back(solve.poses[i].position);
        num += QVector3D::dotProduct(truth.back(), got.back());
        den += QVector3D::dotProduct(got.back(), got.back());
    }
    const float scale = den > 0 ? float(num / den) : 0;
    double far = 0, miss = 0;
    angle = 0;
    for (size_t i = 0; i < truth.size(); ++i) {
        far = std::max(far, double(truth[i].length()));
        miss = std::max(miss, double((truth[i] - got[i] * scale).length()));
        const QQuaternion a = QQuaternion::fromRotationMatrix((start * world.cameras[i]).normalMatrix()), d = a.inverted() * solve.poses[i].rotation;
        angle = std::max(angle, 2 * std::acos(std::min(1.0, std::abs(double(d.scalar())))) * 57.2958);
    }
    path = far > 0 ? miss / far : miss;
}

void testSolver() {
    std::mt19937 rng(4);
    const auto random = [&](double a, double b) { return float(a + (b - a) * (rng() % 10000) / 9999.0); };
    World street;
    // a floor, a wall and some things in between
    for (int i = 0; i < 260; ++i) street.points.push_back({random(-9, 9), 0, random(-22, 2)});
    for (int i = 0; i < 160; ++i) street.points.push_back({random(-9, 9), random(0, 6), -22});
    for (int i = 0; i < 180; ++i) street.points.push_back({random(-6, 6), random(0, 2.5), random(-16, -3)});
    for (int i = 0; i < 90; ++i) {
        const float t = float(i) / 89;
        QMatrix4x4 m;
        m.translate(-1.5f + 3.2f * t, 1.6f + 0.2f * std::sin(t * 9), 4.0f - 2.0f * t);
        m.rotate(6 - 14 * t, 0, 1, 0);
        m.rotate(-6 + 2 * std::sin(t * 6), 1, 0, 0);
        street.cameras.push_back(m);
    }
    QElapsedTimer clock;
    clock.start();
    auto r = Spatial::Solver::solve(project(street, 0.25, 0.08, 1), {});
    double path = 1, angle = 90;
    if (r.ok) compare(street, r.solve, path, angle);
    std::printf("info: walk: %.1f s, lens %.1f for 47, path off by %.1f%%, angle by %.2f, error %.2f px, %d points %s\n", clock.elapsed() / 1000.0, r.solve.fov, path * 100, angle, r.solve.error,
                r.pointsUsed, qPrintable(r.error));
    check(r.ok && !r.solve.rotationOnly && std::abs(r.solve.fov - 47) < 2 && path < 0.03 && angle < 0.5, "a walk is solved without knowing the lens, with some points moving on their own");
    const bool floor = r.ok && Spatial::Solver::level(r.solve);
    double off = 0, n = 0;
    if (floor) {
        // the camera looked down by six degrees, so this only holds when the floor was found
        const QMatrix4x4 place = r.solve.alignment();
        for (const auto& p : r.solve.points) if (std::abs(place.map(p.position).y()) < 0.08) ++n;
        off = std::abs(double(r.solve.at(0).rotation.toEulerAngles().x()));
    }
    std::printf("info: %.0f points on the floor, turned by %.2f %.2f %.2f\n", n, r.solve.turn.x(), r.solve.turn.y(), r.solve.turn.z());
    check(floor && n > 60 && std::abs(r.solve.turn.x() + 6) < 1 && std::abs(r.solve.turn.z()) < 1.5 && off < 1e-3, "the floor ends up level at zero");

    Spatial::Solver::Options known;
    known.fov = 47;
    clock.restart();
    r = Spatial::Solver::solve(project(street, 0.25, 0.08, 1), known);
    if (r.ok) compare(street, r.solve, path, angle);
    std::printf("info: known lens: %.1f s, path %.1f%%, angle %.2f\n", clock.elapsed() / 1000.0, path * 100, angle);
    check(r.ok && r.solve.fov == 47 && path < 0.02 && angle < 0.3, "a known lens is kept");

    World pan = street;
    for (size_t i = 0; i < pan.cameras.size(); ++i) {
        QMatrix4x4 m;
        m.translate(0, 1.6f, 4);
        m.rotate(-18 + 36 * float(i) / 89, 0, 1, 0);
        m.rotate(-5 + 4 * std::sin(float(i) / 20), 1, 0, 0);
        pan.cameras[i] = m;
    }
    r = Spatial::Solver::solve(project(pan, 0.2, 0.05, 2), {});
    if (r.ok) compare(pan, r.solve, path, angle);
    std::printf("info: pan: lens %.1f, angle off by %.2f %s\n", r.solve.fov, angle, qPrintable(r.error));
    check(r.ok && r.solve.rotationOnly && std::abs(r.solve.fov - 47) < 4 && angle < 2.5 && !r.note.isEmpty(), "a camera that only turns is recognised");

    World locked = street;
    for (auto& c : locked.cameras) c = street.cameras.front();
    r = Spatial::Solver::solve(project(locked, 0.2, 0.05, 3), {});
    check(r.ok && r.solve.rotationOnly && r.note.contains("stands still"), "and so is one that stands still");

    auto broken = project(street, 0.2, 0, 1);
    for (auto& t : broken.all) t.at.resize(std::min<size_t>(t.at.size(), 1));
    r = Spatial::Solver::solve(broken, {});
    check(!r.ok && !r.error.isEmpty(), "points that get lost are an error, not a guess");
    r = Spatial::Solver::solve(project(street, 0.25, 0.08, 1), {}, [](double at) { return at < 0.3; });
    check(!r.ok && r.cancelled, "it can be stopped");
}

} // namespace

void testCarry() {
    using namespace Spatial;
    // a poster on a wall, tracked for a moment only while the camera walks past
    CameraSolve solve;
    solve.fov = 40;
    solve.scale = 2;
    for (int i = 0; i < 90; ++i) {
        Pose p;
        p.time = i / 30.0;
        p.position = {float(-1 + i * 0.02), 0.1f * float(std::sin(i * 0.1)), float(-i * 0.005)};
        p.rotation = QQuaternion::fromEulerAngles(0, float(4 - i * 0.08), 0);
        solve.poses.push_back(p);
    }
    const QQuaternion lean = QQuaternion::fromEulerAngles(0, 25, 0);
    const QVector3D middle{0.6f, 0.3f, -5};
    const auto seen = [&](double time, float w, float h) {
        const Pose eye = solve.at(time);
        QMatrix4x4 pose;
        pose.translate(eye.rotation.inverted().rotatedVector(middle - eye.position));
        pose.rotate(eye.rotation.inverted() * lean);
        return PlanePose::project(pose, solve.fov, 16.0 / 9, w, h);
    };
    std::mt19937 rng(3);
    std::normal_distribution<double> noise(0, 0.0003);
    for (const double guess : {1.0, 4.0}) {
        SurfaceTrack t;
        t.fov = 40;
        t.aspect = 1.5;
        t.width = guess; // really 1.5 by 1, times the scale
        for (int i = 25; i <= 45; ++i) {
            SurfaceFrame f;
            f.time = i / 30.0;
            f.corners = seen(f.time, 1.5f, 1.0f);
            f.manual = i == 35;
            if (!f.manual) for (auto& c : f.corners) c += QPointF(noise(rng), noise(rng));
            // the last ones have slipped
            if (i > 42) {
                f.confidence = 0.5f;
                for (auto& c : f.corners) c += QPointF(0.05, 0);
            }
            t.frames.push_back(f);
        }
        const bool ok = Solver::carry(solve, t, 0, 3);
        double worst = 0;
        for (const SurfaceFrame& f : t.frames) {
            const auto truth = seen(f.time, 1.5f, 1.0f);
            for (size_t i = 0; i < 4; ++i) worst = std::max(worst, std::hypot(truth[i].x() - f.corners[i].x(), truth[i].y() - f.corners[i].y()) * 1000);
        }
        std::printf("info: carried from 18 frames to %zu, worst corner %.2f thousandths of the picture, width %.2f for 3\n", t.frames.size(), worst, t.width);
        check(ok && t.frames.size() == 90 && worst < 5 && std::abs(t.width - 3) < 0.25, "a still surface goes along with the solved camera where tracking lost it");
    }
    {
        // hardly any frames to go by, but the solve knows some points on it, and one in front
        CameraSolve known = solve;
        for (int i = 0; i < 9; ++i) {
            const QVector3D on = middle + lean.rotatedVector(QVector3D((i % 3 - 1) * 0.5f, (i / 3 - 1) * 0.35f, 0));
            known.points.push_back({on, 0xffffffff});
        }
        known.points.push_back({middle * 0.5f, 0xffffffff});
        double worst[2] = {};
        for (int with = 0; with < 2; ++with) {
            SurfaceTrack t;
            t.width = 4;
            t.aspect = 1.5;
            for (int i = 33; i <= 37; ++i) {
                SurfaceFrame f;
                f.time = i / 30.0;
                f.corners = seen(f.time, 1.5f, 1.0f);
                f.manual = i == 35;
                if (!f.manual) for (auto& c : f.corners) c += QPointF(noise(rng), noise(rng));
                t.frames.push_back(f);
            }
            Solver::carry(with ? known : solve, t, 0, 3);
            for (const SurfaceFrame& f : t.frames) {
                const auto truth = seen(f.time, 1.5f, 1.0f);
                for (size_t i = 0; i < 4; ++i) worst[with] = std::max(worst[with], std::hypot(truth[i].x() - f.corners[i].x(), truth[i].y() - f.corners[i].y()) * 1000);
            }
        }
        std::printf("info: from 5 frames, worst corner %.1f thousandths without the solved points, %.1f with them\n", worst[0], worst[1]);
        check(worst[1] < 5 && worst[1] < worst[0], "points of the solve help to place it");
    }
    SurfaceTrack moving;
    moving.width = 3;
    moving.aspect = 1.5;
    for (int i = 0; i <= 40; ++i) {
        SurfaceFrame f;
        f.time = i / 30.0;
        f.corners = seen(f.time, 1.5f, 1.0f);
        for (auto& c : f.corners) c += QPointF(0, i * 0.004);
        f.manual = i == 0;
        moving.frames.push_back(f);
    }
    check(!Solver::carry(solve, moving, 0, 3) && moving.frames.size() == 41, "one that moves by itself is left alone");
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    testPoints();
    testSurface();
    testCarry();
    testSolver();
    if (ZTest::failures) std::printf("%d FAILURE(S)\n", ZTest::failures);
    return ZTest::failures ? 1 : 0;
}
