#ifndef SILENCE_H
#define SILENCE_H

// Remove Silence (jump cuts for talking-head footage and podcasts): the
// quiet stretches of audio clips, found on their rendered sound, are cut out
// of the sequence and the gaps closed (linked and sync-locked tracks follow).
// A stretch counts when its RMS level stays below the threshold for at least
// the minimum length; the padding keeps a little air around the speech.

#include <algorithm>
#include <utility>
#include <vector>

namespace Silence {

struct Options {
    double thresholdDb = -45.0; // RMS below this (dBFS) is silence
    double minSilence = 0.5;    // seconds; shorter pauses stay
    double padding = 0.15;      // seconds kept on each side of the speech
};

using Interval = std::pair<double, double>; // timeline seconds [start, end)

// Silent stretches to remove, from RMS levels (dBFS) of consecutive windows
// starting at `start`, each `window` seconds long. Ranges are already
// shortened by the padding and never empty.
inline std::vector<Interval> find(const std::vector<double>& rmsDb, double start, double window, const Options& options) {
    std::vector<Interval> runs;
    for (size_t i = 0; i < rmsDb.size(); ++i) {
        if (rmsDb[i] >= options.thresholdDb) continue;
        const double a = start + static_cast<double>(i) * window;
        if (!runs.empty() && runs.back().second >= a - 1e-9) {
            runs.back().second = a + window;
        } else {
            runs.emplace_back(a, a + window);
        }
    }
    std::vector<Interval> cuts;
    for (const Interval& run : runs) {
        if (run.second - run.first < options.minSilence - 1e-9) continue;
        const double a = run.first + options.padding;
        const double b = run.second - options.padding;
        if (b - a > 1e-6) cuts.emplace_back(a, b);
    }
    return cuts;
}

} // namespace Silence

#endif // SILENCE_H
