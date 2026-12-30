#pragma once

#include "engine/depthmodel.h"
#include "spatial/depthstore.h"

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

// windows slows down whatever isnt in front. a scan the user is waiting for isnt background work
void fullSpeed(bool on);

} // namespace SpatialJobs
