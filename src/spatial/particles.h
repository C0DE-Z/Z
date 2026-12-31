#pragma once

#include <QMatrix4x4>
#include <QVector3D>

#include <vector>

namespace Spatial {

struct Object;

struct Particle {
    QVector3D position;
    QVector3D streak; // drawn from here to there, zero for a round one
    float size = 0.0f;
    float alpha = 1.0f;
};

// where every particle is at `time`, worked out from scratch so scrubbing
// backwards and exporting give the same picture
std::vector<Particle> particlesAt(const Object& object, const QMatrix4x4& placement, double time);

} // namespace Spatial
