#ifndef FFMPEGLOCK_H
#define FFMPEGLOCK_H

// Serialize FFmpeg probing and decoder setup, not decoding.

#include <mutex>

namespace FFmpegLock {

inline std::recursive_mutex& openMutex() {
    static std::recursive_mutex mutex;
    return mutex;
}

} // namespace FFmpegLock

#endif // FFMPEGLOCK_H
