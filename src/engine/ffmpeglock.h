#ifndef FFMPEGLOCK_H
#define FFMPEGLOCK_H

// Opening media with FFmpeg (container probing, stream analysis, decoder and
// hardware set-up) is serialised process-wide. Concurrent
// avformat_find_stream_info / avcodec_open2 calls from several threads were
// seen to deadlock inside FFmpeg on Windows (rarely: twice in a few hundred
// test runs, when several decoders opened the same file at once). Decoding
// itself stays parallel: each decoder has its own contexts.

#include <mutex>

namespace FFmpegLock {

inline std::recursive_mutex& openMutex() {
    static std::recursive_mutex mutex;
    return mutex;
}

} // namespace FFmpegLock

#endif // FFMPEGLOCK_H
