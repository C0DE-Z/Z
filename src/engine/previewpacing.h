#pragma once

#include <algorithm>
#include <cmath>

class PreviewPacing {
public:
    static int wakeIntervalMs(double fps) {
        return std::clamp(int(500.0 / std::max(1.0, fps)), 4, 16);
    }

    int sample(int advance, double fps, double submitMs) {
        if (advance < 1 || !(fps > 0)) return divisor;
        const int window = std::max(8, int(std::lround(fps * 0.5)));
        elapsed += std::min(advance, window);
        ++samples;
        cost += submitMs * fps / 1000.0;
        if (elapsed < window) return divisor;

        const int skipped = elapsed - samples;
        const double utilization = cost / samples;
        const auto missedLimit = divisor == 1 ? std::max(2, window / 15) : std::max(4, window / 4);
        if (skipped >= missedLimit || utilization > 0.8) {
            divisor = std::min(4, divisor * 2);
            stable = 0;
        } else if (skipped == 0 && utilization < 0.4 && divisor > 1) {
            if (++stable == 5) {
                divisor /= 2;
                stable = 0;
            }
        } else {
            stable = 0;
        }
        elapsed = samples = 0;
        cost = 0.0;
        return divisor;
    }

private:
    int elapsed = 0;
    int samples = 0;
    int stable = 0;
    int divisor = 1;
    double cost = 0.0;
};
