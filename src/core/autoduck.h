#ifndef AUTODUCK_H
#define AUTODUCK_H

#include <utility>
#include <vector>

#include "core/clipenvelope.h"

struct ProjectClip;

namespace AutoDuck {

struct Options {
    double reduceDb = 12.0;     // how far the music goes down
    double thresholdDb = -40.0; // dialogue RMS above this is speech (dBFS)
    double fade = 0.5;          // seconds to go down before speech / up after it
    double minGap = 0.75;       // pauses shorter than this stay ducked
    double minActive = 0.15;    // bursts shorter than this are ignored
};

using Interval = std::pair<double, double>; // timeline seconds [start, end)

// Speech intervals from RMS levels (dBFS) of consecutive windows starting at
// `start`, each `window` seconds long.
std::vector<Interval> activity(const std::vector<double>& rmsDb, double start, double window, const Options& options);

// RMS level (dBFS, max of the two channels) of each `window` of a stereo signal.
std::vector<double> rmsLevels(const std::vector<float>& stereo, int rate, double window);

// Pin ducking keys to source time, not timeline time.
std::vector<GainKey> keysFor(const ProjectClip& clip, const std::vector<Interval>& speech, const Options& options);

} // namespace AutoDuck

#endif // AUTODUCK_H
