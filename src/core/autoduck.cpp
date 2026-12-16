#include "core/autoduck.h"

#include "core/project.h"
#include "core/timelineedit.h"

#include <algorithm>
#include <cmath>

namespace AutoDuck {

std::vector<double> rmsLevels(const std::vector<float>& stereo, int rate, double window) {
    const size_t frames = stereo.size() / 2;
    const size_t step = static_cast<size_t>(std::max<long>(1, std::lround(window * rate)));
    std::vector<double> levels;
    levels.reserve(frames / step + 1);
    for (size_t first = 0; first < frames; first += step) {
        const size_t last = std::min(frames, first + step);
        double left = 0.0;
        double right = 0.0;
        for (size_t i = first; i < last; ++i) {
            left += static_cast<double>(stereo[i * 2]) * stereo[i * 2];
            right += static_cast<double>(stereo[i * 2 + 1]) * stereo[i * 2 + 1];
        }
        const double meanSquare = std::max(left, right) / static_cast<double>(last - first);
        levels.push_back(meanSquare > 1e-20 ? 10.0 * std::log10(meanSquare) : -200.0);
    }
    return levels;
}

std::vector<Interval> activity(const std::vector<double>& rmsDb, double start, double window, const Options& options) {
    std::vector<Interval> speech;
    for (size_t i = 0; i < rmsDb.size(); ++i) {
        if (!(rmsDb[i] > options.thresholdDb)) continue;
        const double a = start + static_cast<double>(i) * window;
        const double b = a + window;
        if (!speech.empty() && std::abs(speech.back().second - a) < 1e-9) {
            speech.back().second = b;
        } else {
            speech.emplace_back(a, b);
        }
    }
    // Short pauses stay ducked: join intervals closer than the minimum gap.
    std::vector<Interval> joined;
    for (const Interval& interval : speech) {
        if (!joined.empty() && interval.first - joined.back().second < options.minGap) {
            joined.back().second = interval.second;
        } else {
            joined.push_back(interval);
        }
    }
    // Blips (a cough, a click) don't duck the music.
    joined.erase(std::remove_if(joined.begin(), joined.end(), [&](const Interval& interval) {
        return interval.second - interval.first < options.minActive;
    }), joined.end());
    return joined;
}

std::vector<GainKey> keysFor(const ProjectClip& clip, const std::vector<Interval>& speech, const Options& options) {
    const double c0 = clip.timelineStart;
    const double c1 = clip.timelineStart + clip.sourceDuration;
    const double fade = std::max(0.0, options.fade);
    // The ducks that reach this clip; ducks whose fades would meet stay down
    // in between (no dip back up).
    std::vector<Interval> ducks;
    for (const Interval& interval : speech) {
        if (interval.second + fade <= c0 || interval.first - fade >= c1) continue;
        if (!ducks.empty() && interval.first - fade <= ducks.back().second + fade) {
            ducks.back().second = std::max(ducks.back().second, interval.second);
        } else {
            ducks.push_back(interval);
        }
    }
    if (ducks.empty()) return {};
    const double base = TimelineEdit::clipLevelDb(clip);
    const auto depthAt = [&](double t) {
        double depth = 0.0;
        for (const Interval& duck : ducks) {
            double d = 0.0;
            if (t >= duck.first && t <= duck.second) d = 1.0;
            else if (fade > 0.0 && t > duck.first - fade && t < duck.first) d = (t - (duck.first - fade)) / fade;
            else if (fade > 0.0 && t > duck.second && t < duck.second + fade) d = (duck.second + fade - t) / fade;
            depth = std::max(depth, d);
        }
        return depth;
    };
    std::vector<double> times = {c0, c1};
    for (const Interval& duck : ducks) {
        for (double t : {duck.first - fade, duck.first, duck.second, duck.second + fade}) times.push_back(std::clamp(t, c0, c1));
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end(), [](double a, double b) { return std::abs(a - b) < 1e-6; }), times.end());
    std::vector<GainKey> keys;
    keys.reserve(times.size());
    for (double t : times) {
        GainKey key;
        key.sourceTime = clip.sourceAtTimeline(t);
        key.gainDb = ClipGain::clampDb(base - options.reduceDb * depthAt(t));
        key.smooth = false;
        keys.push_back(key);
    }
    ClipGain::sortKeys(keys);
    return keys;
}

} // namespace AutoDuck
