#include "spatial/reconstruct.h"
#include "test_checks.h"

#include <QElapsedTimer>

#include <cmath>
#include <random>

using namespace Spatial;
using ZTest::check;

namespace {

// a floor at zero, a wall at z = -8 and a ball in between
double cast(const QVector3D& from, const QVector3D& along) {
    double best = 1e9;
    if (along.y() < -1e-6f) best = std::min(best, double(-from.y() / along.y()));
    if (along.z() < -1e-6f) best = std::min(best, double((-8 - from.z()) / along.z()));
    const QVector3D c = from - QVector3D(0.5f, 1, -4);
    const double a = along.lengthSquared(), b = QVector3D::dotProduct(c, along), q = b * b - a * (c.lengthSquared() - 1);
    if (q > 0 && -b - std::sqrt(q) > 0) best = std::min(best, (-b - std::sqrt(q)) / a);
    return best;
}

double miss(const QVector3D& p) {
    return std::min({double(std::abs(p.y())), double(std::abs(p.z() + 8)), double(std::abs((p - QVector3D(0.5f, 1, -4)).length() - 1))});
}

Reconstruct::View look(const QMatrix4x4& pose, double noise, std::mt19937& rng) {
    Reconstruct::View v;
    v.pose = pose;
    v.fov = 50;
    v.range.nearest = 1;
    v.range.farthest = 40;
    auto map = std::make_shared<DepthMap>();
    map->width = 480;
    map->height = 270;
    map->values.resize(480 * 270);
    const double half = std::tan(25 / 57.29577951);
    std::normal_distribution<double> wobble(0, noise);
    for (int y = 0; y < 270; ++y) for (int x = 0; x < 480; ++x) {
        QVector3D ray(float(((x + 0.5) / 480 * 2 - 1) * half * 16 / 9), float((1 - (y + 0.5) / 270 * 2) * half), -1);
        const double z = cast(pose.column(3).toVector3D(), pose.mapVector(ray)); // the ray has length one ahead
        map->values[size_t(y) * 480 + x] = uint16_t(std::clamp(v.range.valueAt(z * (1 + wobble(rng))) * 65535.0, 0.0, 65535.0));
    }
    v.depth = map;
    v.picture = QImage(64, 36, QImage::Format_RGB32);
    v.picture.fill(QColor(120, 80, 40));
    return v;
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::mt19937 rng(3);
    std::vector<Reconstruct::View> views;
    for (int i = 0; i < 12; ++i) {
        QMatrix4x4 pose;
        pose.translate(-2.0f + 4.0f * i / 11, 1.6f, 1);
        pose.rotate(14 - 28.0f * i / 11, 0, 1, 0);
        pose.rotate(-8, 1, 0, 0);
        views.push_back(look(pose, 0.006, rng));
    }
    const auto judge = [](const Mesh& m, double limit) {
        int good = 0;
        for (const Vertex& v : m.vertices) good += miss(v.position) < limit;
        return m.vertices.empty() ? 0.0 : double(good) / double(m.vertices.size());
    };
    Reconstruct::Settings settings;
    QElapsedTimer clock;
    clock.start();
    const Mesh points = Reconstruct::cloud(views, settings);
    std::printf("info: %zu points in %lld ms, %.1f%% within 5 cm\n", points.vertices.size(), clock.elapsed(), judge(points, 0.05) * 100);
    check(points.vertices.size() > 20000 && points.indices.empty() && judge(points, 0.08) > 0.97, "points of many views land on the real surfaces");
    check((points.vertices[0].color & 255) == 120, "and keep their color");
    settings.detail = 0;
    check(Reconstruct::cloud(views, settings).vertices.size() < points.vertices.size() / 2, "less detail is fewer points");
    settings.detail = 2;

    clock.restart();
    const Mesh merged = Reconstruct::surface(views, settings);
    double facing = 0;
    for (size_t i = 0; i + 2 < merged.indices.size(); i += 3) {
        const QVector3D &a = merged.vertices[merged.indices[i]].position, &b = merged.vertices[merged.indices[i + 1]].position, &c = merged.vertices[merged.indices[i + 2]].position;
        facing += QVector3D::dotProduct(QVector3D::crossProduct(b - a, c - a), QVector3D(0, 1.6f, 1) - a) > 0;
    }
    facing /= std::max<size_t>(1, merged.indices.size() / 3);
    std::printf("info: %zu triangles in %lld ms, %.1f%% within 8 cm, %.0f%% face the camera\n", merged.indices.size() / 3, clock.elapsed(), judge(merged, 0.08) * 100, facing * 100);
    check(merged.indices.size() > 30000 && judge(merged, 0.1) > 0.95 && facing > 0.97, "merged views make one surface that faces outwards");
    const Mesh one = Reconstruct::surface({views[6]}, settings);
    bool curtain = false;
    for (size_t i = 0; i + 2 < one.indices.size(); i += 3) for (int k = 0; k < 3; ++k) {
        curtain = curtain || (one.vertices[one.indices[i + size_t(k)]].position - one.vertices[one.indices[i + size_t((k + 1) % 3)]].position).length() > 1.5f;
    }
    check(one.indices.size() > 30000 && judge(one, 0.12) > 0.95 && !curtain, "a single view makes a relief without curtains at the edges");
    check(Reconstruct::cloud(views, settings, [](double at) { return at < 0.3; }).vertices.empty(), "it can be stopped");

    const auto found = Reconstruct::flats(views[6]);
    bool floor = false, wall = false;
    for (const auto& f : found) {
        const QVector3D n = f.pose.column(2).toVector3D(), at = f.pose.column(3).toVector3D();
        std::printf("info: %s %.0f%% normal %.3f %.3f %.3f at %.2f %.2f %.2f, %.1f by %.1f\n", qPrintable(f.name), f.share * 100, n.x(), n.y(), n.z(), at.x(), at.y(), at.z(), f.width, f.height);
        floor = floor || (f.name == "Floor" && n.y() > 0.995f && std::abs(at.y()) < 0.1f);
        wall = wall || (f.name == "Wall" && n.z() > 0.995f && std::abs(at.z() + 8) < 0.2f);
    }
    check(floor && wall, "the floor and the wall are found where they are");
    auto sky = std::make_shared<DepthMap>(*views[6].depth);
    std::fill(sky->values.begin(), sky->values.end(), uint16_t(6100));
    Reconstruct::View up = views[6];
    up.depth = sky;
    check(Reconstruct::flats(up).empty(), "an empty sky is no wall");

    std::vector<Reconstruct::Sample> samples;
    DepthSettings truth, fit;
    truth.nearest = 2.5;
    truth.farthest = 60;
    for (int i = 0; i < 80; ++i) {
        const double z = 3 + (rng() % 3000) / 100.0;
        samples.push_back({truth.valueAt(z) + (int(rng() % 100) - 50) / 20000.0, i % 5 ? z : z * 3});
    }
    check(Reconstruct::matchRange(samples, fit) && std::abs(fit.nearest - 2.5) < 0.1 && std::abs(fit.farthest - 60) < 12, "distances are matched to a solved camera");
    // a map where the horizon sits at 0.2 instead of at the bottom
    samples.clear();
    for (int i = 0; i < 80; ++i) {
        const double z = 3 + (rng() % 3000) / 100.0;
        samples.push_back({0.2 + 0.8 * 2.5 / z, z});
    }
    check(Reconstruct::matchRange(samples, fit) && std::abs(fit.distance(0.2 + 0.8 * 2.5 / 20) - 20) < 0.5 && std::abs(fit.distance(0.2 + 0.8 * 2.5 / 4) - 4) < 0.1,
          "a horizon above the bottom of the map keeps far things far");
    for (auto& s : samples) s.value = double(rng() % 1000) / 1000;
    check(!Reconstruct::matchRange(samples, fit), "but not when the maps say something else");
    if (ZTest::failures) std::printf("%d FAILURE(S)\n", ZTest::failures);
    return ZTest::failures ? 1 : 0;
}
