#pragma once

#include "spatial/scene.h"
#include "spatial/tracking.h"

#include <functional>
#include <vector>

// works out how the camera moved from points that were followed through the shot
namespace Spatial::Solver {

struct Track {
    int first = 0; // frame
    std::vector<Tracking::Point> at;
    QRgb color = 0xffffffff;
    int last() const { return first + int(at.size()) - 1; }
};

// hands frames to the point tracker and keeps what it found
class Tracks {
public:
    explicit Tracks(int wanted = 350) : wanted(wanted) {}
    // `color` looks a pixel up, for the cloud
    void add(const Tracking::Pyramid& picture, double time, const std::function<QRgb(double, double)>& color = {});
    int frames() const { return int(times.size()); }
    std::vector<Track> all;
    std::vector<double> times;
    int width = 0, height = 0;

private:
    int wanted;
    Tracking::Pyramid before;
    std::vector<int> live;
};

struct Options {
    double fov = 0.0;       // vertical degrees when known, 0 works it out
    double tolerance = 2.0; // pixels at 1080 lines
};

struct Result {
    bool ok = false;
    bool cancelled = false;
    QString error;
    QString note; // worth knowing even when it worked
    CameraSolve solve;
    int pointsUsed = 0;
};

Result solve(const Tracks& tracks, const Options& options, const std::function<bool(double)>& progress = {});

// turns and lifts the solve so the largest level surface is the floor. false when there is none
bool level(CameraSolve& solve);

// a surface that stands still, where tracking couldnt hold on to it: works out where it is
// from the frames that are sure and puts it into the rest. false when it moves by itself
bool carry(const CameraSolve& solve, SurfaceTrack& track, double start, double end);

} // namespace Spatial::Solver
