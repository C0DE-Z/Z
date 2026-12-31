#pragma once

#include "engine/depthmodel.h"
#include "spatial/depthstore.h"
#include "spatial/reconstruct.h"
#include "spatial/solver.h"

#include <QString>

#include <functional>

// the slow parts of spatial fx: everything that has to read footage. they run on
// a thread of their own with their own decoder
namespace SpatialJobs {

// false stops the job. 0..1, and what it is doing
using Progress = std::function<bool(double, const QString&)>;

struct Outcome {
    bool ok = false;
    bool cancelled = false;
    QString error;
    int frames = 0;
};

struct DepthJob {
    QString media;
    QString model;
    DepthModel::Backend backend = DepthModel::Backend::Automatic;
    int detail = 518;
    double start = 0.0, end = 0.0;
    bool single = false; // only the frame at `start`
    double interval = 0.0;
    Spatial::DepthLine::Settings line;
    QString flavour;
};
struct DepthOutcome : Outcome {
    QString device;
    double msPerFrame = 0.0;
};
// gives the memory of the last model back
void releaseModels();
DepthOutcome estimateDepth(const DepthJob& job, const Progress& progress);

// follows four corners from `time` towards both ends, or only forwards
struct SurfaceJob {
    QString media;
    double time = 0.0, start = 0.0, end = 0.0;
    Spatial::SurfaceFrame from;
    bool backwards = true;
};
struct SurfaceOutcome : Outcome {
    std::vector<Spatial::SurfaceFrame> track; // in order, with `from` in it
    double lostAt = -1.0;                     // where it could not go on
};
SurfaceOutcome trackSurface(const SurfaceJob& job, const Progress& progress);

struct CameraJob {
    QString media;
    double start = 0.0, end = 0.0;
    int points = 350;
    Spatial::Solver::Options options;
};
struct CameraOutcome : Outcome {
    Spatial::Solver::Result result;
};
CameraOutcome solveCamera(const CameraJob& job, const Progress& progress);

struct ReconstructJob {
    QString media;
    double start = 0.0, end = 0.0;
    double time = 0.0;      // the one picture when `whole` is off
    bool whole = true;      // merge views from all over the shot, needs a solved camera
    bool points = true;     // or a surface
    int views = 16;
    Spatial::Scene scene;   // for the camera and the depth range
    double clipOffset = 0;  // clip clock minus footage clock
    Spatial::Reconstruct::Settings settings;
    QString file;           // .ply to write
};
struct ReconstructOutcome : Outcome {
    int views = 0;
    size_t vertices = 0, triangles = 0;
};
ReconstructOutcome reconstruct(const ReconstructJob& job, const Progress& progress);

// distances for the depth maps from the points of a solved camera
bool rangeFromSolve(const QString& media, Spatial::Scene& scene, double start, double end);

// windows slows down whatever isnt in front. a scan the user is waiting for isnt background work
void fullSpeed(bool on);

} // namespace SpatialJobs
