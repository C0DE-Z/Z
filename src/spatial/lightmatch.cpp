#include "spatial/lightmatch.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Spatial {
namespace {

double linear(double v) { return std::pow(std::max(0.0, v), 2.2); }

QColor shown(const double* c, double most) {
    const auto out = [&](double v) { return float(std::clamp(std::pow(v / std::max(1e-6, most), 1 / 2.2), 0.0, 1.0)); };
    return QColor::fromRgbF(out(c[0]), out(c[1]), out(c[2]));
}

} // namespace

LightGuess guessLight(const QImage& picture) {
    LightGuess out;
    const QImage small = picture.scaled(96, 54, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    if (small.isNull()) return out;
    double top[3] = {}, bottom[3] = {}, all = 0;
    std::vector<std::pair<double, int>> light;
    for (int y = 0; y < 54; ++y) for (int x = 0; x < 96; ++x) {
        const QRgb p = small.pixel(x, y);
        const double c[3] = {linear(qRed(p) / 255.0), linear(qGreen(p) / 255.0), linear(qBlue(p) / 255.0)};
        const double l = c[0] * 0.21 + c[1] * 0.72 + c[2] * 0.07;
        for (int k = 0; k < 3; ++k) {
            if (y < 18) top[k] += c[k] / (18 * 96);
            if (y >= 36) bottom[k] += c[k] / (18 * 96);
        }
        all += l / (54 * 96);
        light.push_back({l, y * 96 + x});
    }
    std::sort(light.begin(), light.end());
    const double dark = light[light.size() / 10].first, bright = light[light.size() * 95 / 100].first;
    // where the brightest twentieth sits, and its colour
    double cx = 0, cy = 0, sun[3] = {}, n = 0;
    for (size_t i = light.size() * 95 / 100; i < light.size(); ++i) {
        const int x = light[i].second % 96, y = light[i].second / 96;
        const QRgb p = small.pixel(x, y);
        cx += x;
        cy += y;
        sun[0] += linear(qRed(p) / 255.0);
        sun[1] += linear(qGreen(p) / 255.0);
        sun[2] += linear(qBlue(p) / 255.0);
        n += 1;
    }
    cx = cx / n / 96 * 2 - 1;
    cy = cy / n / 54;
    const double most = std::max({top[0], top[1], top[2]}), mostSun = std::max({sun[0], sun[1], sun[2]}), mostGround = std::max({bottom[0], bottom[1], bottom[2]});
    out.sky = shown(top, std::max(most, 0.02));
    out.ground = shown(bottom, std::max({mostGround, most * 0.7, 0.02}));
    // half way to white, highlights are tinted by what they fall on
    const QColor tint = shown(sun, mostSun);
    out.sun = QColor::fromRgbF((1 + tint.redF()) / 2, (1 + tint.greenF()) / 2, (1 + tint.blueF()) / 2);
    const double contrast = std::clamp((bright - dark) / std::max(0.02, bright + dark), 0.0, 1.0);
    out.ambient = std::clamp(0.15 + all * 1.8, 0.1, 1.3);
    out.intensity = std::clamp(0.3 + bright * 2.4 * contrast, 0.2, 3.0);
    out.shadow = std::clamp(0.35 + contrast * 0.5, 0.3, 0.85);
    // bright high up in the picture means it shines towards us
    const bool against = cy < 0.4 && bright > 0.7;
    out.azimuth = against ? 180 - cx * 35 : cx * 60;
    out.elevation = against ? 25 + (0.4 - cy) * 60 : 50;
    return out;
}

void applyLight(const LightGuess& guess, Scene& scene, double time) {
    scene.world.sky = guess.sky;
    scene.world.ground = guess.ground;
    scene.world.ambient = guess.ambient;
    scene.world.shadowStrength = guess.shadow;
    Object* sun = nullptr;
    for (Object& o : scene.objects) if (o.type == ObjectType::Light && o.light == LightKind::Sun && !o.locked && !sun) sun = &o;
    if (!sun) sun = &scene.add(ObjectType::Light, {}, "Sun");
    sun->light = LightKind::Sun;
    sun->set(RotationX, -guess.elevation, time);
    // seen from the camera, not from the scene
    const QVector3D ahead = scene.cameraPose(time, time).mapVector(QVector3D(0, 0, -1));
    const double facing = std::atan2(-ahead.x(), -ahead.z()) * 57.29577951308232;
    sun->set(RotationY, std::remainder(facing + guess.azimuth, 360.0), time);
    sun->set(RotationZ, 0, time);
    sun->set(Red, guess.sun.redF(), time);
    sun->set(Green, guess.sun.greenF(), time);
    sun->set(Blue, guess.sun.blueF(), time);
    sun->set(Intensity, guess.intensity, time);
}

} // namespace Spatial
