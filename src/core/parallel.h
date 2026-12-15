#pragma once

#include <QThreadPool>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <latch>

namespace Parallel {

// Runs body(begin, end) over [0, count) on pooled threads, calling thread
// included. Uses Qt's global pool so workers are reused; creating threads per
// call cost more than the work itself on Windows. Jobs below minWork stay on
// the calling thread, and maxThreads caps the split (memory-bound loops stop
// scaling early).
//
// Work is handed out in small grains from a shared counter instead of one
// fixed slice per thread: on hybrid CPUs (P + E cores) and with pool threads
// waking at different times, fixed slices left the call waiting for the
// slowest worker. Each index is still processed exactly once, by one thread.
template <typename Body>
void forRanges(std::size_t count, std::size_t workPerItem, const Body& body,
               int maxThreads = 8, std::size_t minWork = 150000) {
    if (count == 0) return;
    const std::size_t totalWork = count * workPerItem;
    QThreadPool* pool = QThreadPool::globalInstance();
    const std::size_t poolThreads = static_cast<std::size_t>(std::max(1, pool->maxThreadCount()));
    const std::size_t threads = totalWork < minWork
        ? 1
        : std::min({poolThreads + 1, static_cast<std::size_t>(std::max(1, maxThreads)), count});
    if (threads <= 1) {
        body(std::size_t{0}, count);
        return;
    }
    const std::size_t grain = std::max<std::size_t>(1, count / (threads * 4));
    std::atomic<std::size_t> next{0};
    const auto drain = [&body, &next, count, grain] {
        for (;;) {
            const std::size_t begin = next.fetch_add(grain, std::memory_order_relaxed);
            if (begin >= count) return;
            body(begin, std::min(count, begin + grain));
        }
    };
    std::latch done(static_cast<std::ptrdiff_t>(threads - 1));
    for (std::size_t t = 1; t < threads; ++t) {
        pool->start([&drain, &done] {
            drain();
            done.count_down();
        });
    }
    drain();
    done.wait();
}

} // namespace Parallel
