#pragma once

#include <array>
#include <cstddef>

// Written and read on the render thread. No locks or allocations per frame.
template<std::size_t Frames>
class FrameTimeWindow {
    static_assert(Frames > 0);
public:
    void add(double milliseconds) {
        total += milliseconds - samples[next];
        samples[next] = milliseconds;
        next = (next + 1) % Frames;
        if (count < Frames) ++count;
    }

    double average() const { return count ? total / count : 0.0; }

private:
    std::array<double, Frames> samples{};
    double total = 0.0;
    std::size_t next = 0;
    std::size_t count = 0;
};
