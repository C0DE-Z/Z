// the whole way from an encoded video to tracks, cameras and geometry
#include "engine/spatialjobs.h"
#include "test_checks.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QProcess>
#include <QTemporaryDir>

#include <atomic>
#include <cmath>
#include <thread>

using namespace Spatial;
using ZTest::check;

namespace {

constexpr int W = 640, H = 360, Frames = 72;
constexpr double Lens = 48, Fps = 24;

double texture(double x, double y) {
    const auto grain = [](int a, int b) {
        unsigned h = unsigned(a) * 374761393u + unsigned(b) * 668265263u;
        h = (h ^ (h >> 13)) * 1274126177u;
        return double((h ^ (h >> 16)) & 1023) / 1023.0;
    };
    double out = 0;
    for (const auto& [size, weight] : {std::pair{0.9, 0.3}, {0.32, 0.4}, {0.12, 0.3}}) {
        const double u = x / size, v = y / size;
        const int a = int(std::floor(u)), b = int(std::floor(v));
        const double s = u - a, t = v - b;
        out += weight * ((grain(a, b) * (1 - s) + grain(a + 1, b) * s) * (1 - t) + (grain(a, b + 1) * (1 - s) + grain(a + 1, b + 1) * s) * t);
    }
    return 20 + out * 210;
}

QMatrix4x4 cameraAt(int i) {
    const float t = float(i) / (Frames - 1);
    QMatrix4x4 m;
    m.translate(-1.4f + 2.6f * t, 1.6f + 0.15f * std::sin(t * 6), 3.0f - 0.8f * t);
    m.rotate(9 - 17 * t, 0, 1, 0);
    m.rotate(-7, 1, 0, 0);
    return m;
}

// a floor, a back wall and two pillars. also says how far ahead it is
double shade(const QVector3D& o, const QVector3D& d, double& ahead) {
    double best = 1e9, color = 128;
    const auto face = [&](double t, double u, double v, double seed) {
        if (t > 0.01 && t < best) best = t, color = texture(u + seed, v + seed * 0.7);
    };
    if (d.y() < 0) {
        const double t = -o.y() / d.y();
        face(t, o.x() + d.x() * t, o.z() + d.z() * t, 0);
    }
    if (d.z() < 0) {
        const double t = (-7 - o.z()) / d.z();
        face(t, o.x() + d.x() * t, o.y() + d.y() * t, 40);
        for (const auto& [x, z, half] : {std::tuple{-1.6, -2.5, 0.45}, {1.7, -4.0, 0.6}}) {
            const double p = (z - o.z()) / d.z(), at = o.x() + d.x() * p, up = o.y() + d.y() * p;
            if (std::abs(at - x) < half && up > 0 && up < 2.4) face(p, at, up, 90 + z);
        }
    }
    ahead = best;
    return color;
}

QString film(const QString& folder, std::vector<DepthMap>& maps) {
    const double half = std::tan(Lens / 2 / 57.29577951);
    QByteArray raw(qsizetype(W) * H * Frames, Qt::Uninitialized);
    maps.resize(Frames);
    DepthSettings range;
    std::atomic<int> next{0};
    std::vector<std::thread> threads;
    for (int k = 0; k < int(std::max(2u, std::thread::hardware_concurrency() / 2)); ++k) threads.emplace_back([&] {
        for (int i; (i = next++) < Frames;) {
            const QMatrix4x4 pose = cameraAt(i);
            const QVector3D eye = pose.column(3).toVector3D();
            DepthMap& map = maps[size_t(i)];
            map.width = W / 2;
            map.height = H / 2;
            map.time = i / Fps;
            map.values.resize(size_t(W / 2) * (H / 2));
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
                double sum = 0, ahead = 0;
                for (const double sx : {0.25, 0.75}) for (const double sy : {0.25, 0.75}) {
                    const QVector3D ray(float(((x + sx) / W * 2 - 1) * half * W / H), float((1 - (y + sy) / H * 2) * half), -1);
                    sum += shade(eye, pose.mapVector(ray), ahead);
                }
                raw[qsizetype(i) * W * H + y * W + x] = char(uchar(std::clamp(sum / 4, 0.0, 255.0)));
                if (x % 2 && y % 2) map.values[size_t(y / 2) * (W / 2) + x / 2] = uint16_t(std::clamp(range.valueAt(ahead), 0.0, 1.0) * 65535);
            }
        }
    });
    for (auto& t : threads) t.join();
    const QString source = folder + "/room.gray", out = folder + "/room.mp4";
    QFile file(source);
    if (!file.open(QIODevice::WriteOnly) || file.write(raw) != raw.size()) return {};
    file.close();
    QProcess p;
    p.start("ffmpeg", {"-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "gray", "-s", QString("%1x%2").arg(W).arg(H), "-r", QString::number(Fps), "-i", source,
                       "-c:v", "libx264", "-crf", "16", "-g", "24", "-pix_fmt", "yuv420p", out});
    if (!p.waitForStarted(5000) || !p.waitForFinished(120000) || p.exitCode() != 0) return {};
    return out;
}

std::array<QPointF, 4> pillar(int i) {
    const QMatrix4x4 all = projection(Lens, double(W) / H, QRectF(0, 0, 1, 1)) * cameraAt(i).inverted();
    std::array<QPointF, 4> out;
    const QVector3D c[4] = {{1.25f, 2.2f, -4}, {2.15f, 2.2f, -4}, {2.15f, 0.7f, -4}, {1.25f, 0.7f, -4}};
    for (size_t k = 0; k < 4; ++k) {
        const QVector3D p = all.map(c[k]);
        out[k] = {p.x() / 2 + 0.5, 0.5 - p.y() / 2};
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QTemporaryDir dir;
    std::vector<DepthMap> maps;
    const QString video = film(dir.path(), maps);
    if (video.isEmpty()) {
        std::printf("skip: ffmpeg with x264 is not on the path\n");
        return 0;
    }
    DepthStore::setRoot(dir.filePath("depth"));

    // start in the middle, go both ways
    SpatialJobs::SurfaceJob surface;
    surface.media = video;
    surface.time = 36 / Fps;
    surface.start = 0;
    surface.end = (Frames - 1) / Fps;
    surface.from.corners = pillar(36);
    QElapsedTimer clock;
    clock.start();
    const auto tracked = SpatialJobs::trackSurface(surface, {});
    double worst = 0;
    bool ordered = true;
    for (size_t i = 0; i < tracked.track.size(); ++i) {
        const auto truth = pillar(int(std::lround(tracked.track[i].time * Fps)));
        ordered = ordered && std::abs(tracked.track[i].time * Fps - double(i)) < 0.1;
        for (size_t k = 0; k < 4; ++k) worst = std::max(worst, std::hypot((tracked.track[i].corners[k].x() - truth[k].x()) * W, (tracked.track[i].corners[k].y() - truth[k].y()) * H));
    }
    std::printf("info: surface on %d frames, worst corner %.2f pixels, %.1f s %s\n", tracked.frames, worst, clock.elapsed() / 1000.0, qPrintable(tracked.error));
    check(tracked.ok && tracked.frames == Frames && ordered && tracked.lostAt < 0 && worst < 2.5, "a surface is followed both ways through a real video");
    int calls = 0;
    check(SpatialJobs::trackSurface(surface, [&](double, const QString&) { return ++calls < 5; }).cancelled, "and stops when told");

    SpatialJobs::CameraJob camera;
    camera.media = video;
    camera.start = 0;
    camera.end = (Frames - 1) / Fps;
    clock.restart();
    auto solved = SpatialJobs::solveCamera(camera, {});
    const double seconds = clock.elapsed() / 1000.0;
    double path = 1, turn = 90;
    if (solved.ok && int(solved.result.solve.poses.size()) == Frames) {
        const QMatrix4x4 start = cameraAt(0).inverted();
        const auto& poses = solved.result.solve.poses;
        const QVector3D far = (start * cameraAt(Frames - 1)).column(3).toVector3D();
        const float scale = far.length() / poses.back().position.length();
        path = turn = 0;
        for (int i = 0; i < Frames; ++i) {
            const QMatrix4x4 truth = start * cameraAt(i);
            path = std::max(path, double((truth.column(3).toVector3D() - poses[size_t(i)].position * scale).length() / far.length()));
            const QQuaternion d = QQuaternion::fromRotationMatrix(truth.normalMatrix()).inverted() * poses[size_t(i)].rotation;
            turn = std::max(turn, 2 * std::acos(std::min(1.0, std::abs(double(d.scalar())))) * 57.2958);
        }
    }
    std::printf("info: camera in %.1f s, lens %.1f for %.0f, path off by %.1f%%, turn by %.2f, %.2f px, %d points %s\n", seconds, solved.result.solve.fov, Lens, path * 100, turn,
                solved.result.solve.error, solved.result.pointsUsed, qPrintable(solved.error));
    check(solved.ok && std::abs(solved.result.solve.fov - Lens) < 3 && path < 0.05 && turn < 0.8, "the camera comes out of a real video");
    const bool level = Solver::level(solved.result.solve);
    std::printf("info: floor found %d, turned by %.2f for -7\n", level, solved.result.solve.turn.x());
    check(level && std::abs(solved.result.solve.turn.x() + 7) < 1.5, "with a level floor");

    // geometry, from the true depth and the solved camera
    const auto store = DepthStore::open(video, "test");
    for (const DepthMap& m : maps) store->put(m);
    SpatialJobs::ReconstructJob scan;
    scan.media = video;
    scan.start = 0;
    scan.end = (Frames - 1) / Fps;
    scan.scene = Scene::starter();
    scan.scene.depth.maps = "test";
    scan.scene.solve = solved.result.solve;
    // the depth is in real units and the solve is not until they are matched
    const bool matched = SpatialJobs::rangeFromSolve(video, scan.scene, scan.start, scan.end);
    std::printf("info: matched range %.2f to %.2f\n", scan.scene.depth.nearest, scan.scene.depth.farthest);
    check(matched, "depth maps are matched to the solve");
    scan.settings.detail = 1;
    scan.file = dir.filePath("points.ply");
    const auto points = SpatialJobs::reconstruct(scan, {});
    scan.points = false;
    scan.file = dir.filePath("scan.ply");
    const auto surfaceScan = SpatialJobs::reconstruct(scan, {});
    std::printf("info: %zu points, %zu triangles from %d views %s\n", points.vertices, surfaceScan.triangles, surfaceScan.views, qPrintable(points.error + surfaceScan.error));
    QString error;
    const auto mesh = MeshFile::load(dir.filePath("points.ply"), &error, false);
    int floor = 0;
    if (mesh) for (const Vertex& v : mesh->vertices) floor += std::abs(v.position.y()) < 0.08f;
    check(points.ok && surfaceScan.ok && surfaceScan.views > 8 && mesh && floor > int(mesh->vertices.size()) / 6, "points and a surface come out, with the floor at zero");
    scan.whole = false;
    scan.time = 1.0;
    check(SpatialJobs::reconstruct(scan, {}).views == 1, "a single frame works too");
    scan.time = 100;
    check(!SpatialJobs::reconstruct(scan, {}).ok, "and a time without a map is an error");
    DepthStore::setRoot({});
    if (ZTest::failures) std::printf("%d FAILURE(S)\n", ZTest::failures);
    return ZTest::failures ? 1 : 0;
}
