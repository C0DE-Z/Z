#pragma once

#include "spatial/depthmap.h"
#include "spatial/mesh.h"
#include "spatial/scene.h"

#include <functional>
#include <memory>
#include <vector>

// rough geometry from depth maps. with one view, or without a solved camera, this is a
// guess from a single eye: the shapes are plausible, not measured
namespace Spatial::Reconstruct {

struct View {
    std::shared_ptr<const DepthMap> depth;
    QImage picture;  // of the same frame, any size
    QMatrix4x4 pose; // camera to scene
    double fov = 40.0;
    double aspect = 16.0 / 9.0;
    DepthSettings range; // turns map values into distances
};

struct Settings {
    int detail = 2;           // 0 rough to 3 fine
    double cleaning = 0.5;    // 0 keeps everything
    double smoothing = 0.3;
    double reach = 30.0;      // nothing further away than this
};

using Progress = std::function<bool(double)>;

// points only, no triangles. empty when stopped
Mesh cloud(const std::vector<View>& views, const Settings& settings, const Progress& progress = {});
// one view gives a relief of that picture, several are merged into one surface
Mesh surface(const std::vector<View>& views, const Settings& settings, const Progress& progress = {});

struct Flat {
    QString name;             // Floor, Ceiling, Wall
    QMatrix4x4 pose;          // x and y along it, z out of it, in the scene
    double width = 0, height = 0;
    double share = 0;         // of the picture
    std::array<QPointF, 4> corners; // where it is in the picture, 0..1
};
// flat things in one picture, largest first
std::vector<Flat> flats(const View& view, int most = 5);

// distances that make the maps agree with the points of a camera solve. false when they dont
struct Sample {
    double value;    // of the map
    double distance; // ahead of the camera
};
bool matchRange(const std::vector<Sample>& samples, DepthSettings& range);

} // namespace Spatial::Reconstruct
