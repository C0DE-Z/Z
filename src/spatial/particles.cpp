#include "spatial/particles.h"

#include "spatial/scene.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Spatial {
namespace {

float noise(uint32_t index, uint32_t channel, uint32_t seed) {
    uint32_t h = index * 0x9E3779B1u ^ channel * 0x85EBCA77u ^ seed * 0xC2B2AE3Du;
    h = (h ^ h >> 15) * 0x2C1B3C6Du;
    h = (h ^ h >> 12) * 0x297A2D39u;
    return float((h ^ h >> 15) >> 8) / 16777216.0f;
}

} // namespace

std::vector<Particle> particlesAt(const Object& o, const QMatrix4x4& m, double time) {
    std::vector<Particle> out;
    const int count = int(std::lround(o.count * o.at(Amount, time)));
    out.reserve(size_t(std::max(0, count)));
    const uint32_t seed = uint32_t(o.seed);
    const float floor = float(o.floor), speed = float(o.speed);
    const float top = m.map(QVector3D(0, 0.5f, 0)).y();
    for (int i = 0; i < count; ++i) {
        const uint32_t n = uint32_t(i);
        const auto r = [&](uint32_t channel) { return noise(n, channel, seed); };
        Particle p;
        p.size = float(o.size) * (0.5f + r(9));
        if (o.particles == "sparks") {
            const float life = float(o.lifetime) * (0.4f + 0.6f * r(1));
            const double cycle = time / life + r(2);
            const uint32_t turn = uint32_t(int64_t(std::floor(cycle)));
            const float t = float((cycle - std::floor(cycle)) * life);
            const auto fresh = [&](uint32_t c) { return noise(n + turn * 7919u, c, seed); };
            const float angle = fresh(3) * 6.2831853f, spread = 0.25f + 0.75f * fresh(4);
            QVector3D v(std::sin(angle) * spread, 1.2f + 1.8f * fresh(5), std::cos(angle) * spread);
            v = m.mapVector(v).normalized() * v.length() * speed;
            const QVector3D from = m.map(QVector3D(0, 0, 0));
            const auto at = [&](float s) {
                QVector3D q = from + v * s - QVector3D(0, 4.9f * s * s, 0);
                if (q.y() < floor && from.y() >= floor) {
                    // one lossy bounce, solved exactly
                    const float hit = (v.y() + std::sqrt(std::max(0.0f, v.y() * v.y() + 19.6f * (from.y() - floor)))) / 9.8f;
                    const float after = s - hit, up = (9.8f * hit - v.y()) * 0.35f;
                    q = QVector3D(from.x() + v.x() * (hit + after * 0.5f), floor + std::max(0.0f, up * after - 4.9f * after * after),
                                  from.z() + v.z() * (hit + after * 0.5f));
                }
                return q;
            };
            p.position = at(t);
            p.streak = at(std::max(0.0f, t - 0.03f)) - p.position;
            p.alpha = 1.0f - t / life;
            p.size *= 0.4f + 0.6f * p.alpha;
        } else if (o.particles == "rain" || o.particles == "snow") {
            const bool rain = o.particles == "rain";
            const float fall = speed * (rain ? 7.0f : 0.7f) * (0.8f + 0.4f * r(1)), height = std::max(0.01f, top - floor);
            const double cycle = time * fall / height + r(2);
            const float f = float(cycle - std::floor(cycle));
            QVector3D q = m.map(QVector3D(r(3) - 0.5f, 0.5f, r(4) - 0.5f));
            q.setY(top - f * height);
            if (!rain) {
                const float phase = r(5) * 6.2831853f, sway = 0.15f * (0.5f + r(6));
                q += QVector3D(std::sin(float(time) * 1.3f + phase), 0, std::cos(float(time) * 1.1f + phase * 1.7f)) * sway;
            } else {
                p.streak = QVector3D(0, fall * 0.035f, 0);
                p.size *= 0.35f;
            }
            p.position = q;
            // no popping in at the top
            p.alpha = std::clamp(f * 12.0f, 0.0f, 1.0f) * (rain ? 0.6f : 1.0f);
        } else {
            const float life = float(o.lifetime) * (0.6f + 0.8f * r(1));
            const double cycle = time / life + r(2);
            const float f = float(cycle - std::floor(cycle));
            QVector3D q = m.map(QVector3D(r(3) - 0.5f, r(4) - 0.5f, r(5) - 0.5f));
            const float a = r(6) * 6.2831853f, b = r(7) * 6.2831853f, w = float(time) * speed * (0.3f + 0.5f * r(8));
            q += QVector3D(std::sin(w + a), std::sin(w * 0.7f + b) + 0.3f * (f - 0.5f), std::cos(w * 0.9f + a + b)) * 0.25f;
            p.position = q;
            p.alpha = std::min(1.0f, std::min(f, 1.0f - f) * 5.0f);
        }
        out.push_back(p);
    }
    return out;
}

} // namespace Spatial
