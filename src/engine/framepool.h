#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

// spare picture buffers. a fresh 25 mb vector costs more in page faults and
// zero fill than converting a 4k frame into it
namespace FramePool {

namespace detail {
struct Spares {
    std::mutex mutex;
    std::vector<std::vector<uint8_t>> buffers;
    std::size_t bytes = 0;
};

// never destroyed: a decode thread can still hand a buffer back while the
// statics are going away at exit
inline Spares& spares() {
    static Spares& pool = *new Spares;
    return pool;
}

constexpr std::size_t kMaxSpares = 3;
constexpr std::size_t kMaxSpareBytes = 128u * 1024u * 1024u;
} // namespace detail

// contents are whatever the last owner left behind
inline std::vector<uint8_t> acquire(std::size_t bytes) {
    {
        auto& pool = detail::spares();
        std::lock_guard lock(pool.mutex);
        const auto match = std::find_if(pool.buffers.begin(), pool.buffers.end(),
            [bytes](const std::vector<uint8_t>& buffer) { return buffer.size() == bytes; });
        if (match != pool.buffers.end()) {
            std::vector<uint8_t> buffer = std::move(*match);
            pool.buffers.erase(match);
            pool.bytes -= bytes;
            return buffer;
        }
    }
    return std::vector<uint8_t>(bytes);
}

inline void release(std::vector<uint8_t>&& buffer) {
    const std::size_t bytes = buffer.size();
    if (bytes == 0 || bytes > detail::kMaxSpareBytes) return;
    // freed after the lock is gone
    std::vector<std::vector<uint8_t>> dropped;
    auto& pool = detail::spares();
    std::lock_guard lock(pool.mutex);
    // oldest first, so sizes nobody asks for anymore age out
    while (!pool.buffers.empty() &&
           (pool.buffers.size() >= detail::kMaxSpares || pool.bytes + bytes > detail::kMaxSpareBytes)) {
        pool.bytes -= pool.buffers.front().size();
        dropped.push_back(std::move(pool.buffers.front()));
        pool.buffers.erase(pool.buffers.begin());
    }
    pool.bytes += bytes;
    pool.buffers.push_back(std::move(buffer));
}

inline void clear() {
    auto& pool = detail::spares();
    std::lock_guard lock(pool.mutex);
    pool.buffers.clear();
    pool.bytes = 0;
}

} // namespace FramePool
