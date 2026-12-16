#ifndef WAVEFORMCACHE_H
#define WAVEFORMCACHE_H

// Waveform peaks for the timeline, decoded in the background.
//
// Each media file is decoded once (AudioSourceReader at the file's own sample
// rate) into a min/max pyramid: level 0 holds one min/max pair per channel for
// every 256 frames, each further level summarises 4 buckets of the level
// below (1024, 4096, 16384, 65536 frames). Drawing asks for the extremes of a
// source-time range (one pixel column) and reads the coarsest level that is
// still finer than the range, so the cost per column stays a handful of
// buckets at any zoom. Values are the file's sample amplitudes (a mono file
// is one lane at its own level; multichannel files are downmixed to L/R by
// libswresample). They are amplitudes, not loudness.
//
// Peaks are published while decoding: the timeline draws the part that is
// ready and is told (WaveformCache::updated, on the GUI thread) to repaint.
// Nothing here runs on the GUI thread except lookups.

#include <QObject>
#include <QString>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class WaveformPeaks {
public:
    static constexpr int kBaseBucket = 256; // frames per level-0 bucket
    static constexpr int kLevels = 5;       // 256, 1024, 4096, 16384, 65536 frames
    static constexpr int kFanIn = 4;

    WaveformPeaks(int rate, int channels, int64_t capacityFrames);

    int rate() const { return rate_; }
    int channels() const { return channels_; } // 1: mono (one lane), 2: left/right
    bool complete() const { return complete_.load(std::memory_order_acquire); }
    // Source seconds decoded so far.
    double readySeconds() const;
    double durationSeconds() const { return complete() ? duration_ : 0.0; }

    // Extremes of channel `channel` (-1: both lanes combined) over source
    // seconds [from, to], as sample amplitudes (1 = full scale). False when
    // that part has not been decoded yet (or lies outside the media).
    bool range(double from, double to, int channel, float& low, float& high) const;

    // Builder interface (the decoding worker only).
    void addFrames(const float* stereo, int frames, float monoScale);
    void finish();
    bool full() const;

private:
    static int64_t bucketFrames(int level);
    void storeBucket(int level, int64_t index, const float* lowHigh); // lowHigh[channel * 2 + 0/1]
    void readBucket(int level, int64_t index, int channel, float& low, float& high) const;

    int rate_ = 48000;
    int channels_ = 2;
    double duration_ = 0.0;
    std::array<int64_t, kLevels> capacity_{};
    std::array<std::vector<int16_t>, kLevels> data_;   // [bucket][channel][low, high]
    std::array<std::atomic<int64_t>, kLevels> ready_{}; // complete buckets per level
    std::atomic<bool> complete_{false};
    // Builder state.
    int64_t framesSeen_ = 0;
    int pending_ = 0;                                   // frames in the open level-0 bucket
    std::array<float, 4> open_{};                       // low/high per channel
    std::array<std::array<float, 4>, kLevels> partial_{}; // running extremes of open upper buckets
    std::array<int, kLevels> partialCount_{};
};

class WaveformCache : public QObject {
    Q_OBJECT
public:
    static WaveformCache& instance();

    // Peaks of a media file; the first request queues it for decoding.
    // nullptr until decoding has started (or when the file has no audio).
    std::shared_ptr<const WaveformPeaks> peaks(const std::string& path);
    // 0..1 while decoding, 1 when done, -1 when the file has no usable audio.
    double progress(const std::string& path) const;
    // Stops the workers (application exit); later requests are ignored.
    void shutdown();

    // Test hook: blocks until every queued file is decoded (or timeout).
    bool waitIdle(int timeoutMs);

signals:
    // A file's peaks grew or completed (queued to the GUI thread, throttled).
    void updated(const QString& path);

private:
    WaveformCache();
    ~WaveformCache() override;
    struct Entry {
        std::shared_ptr<WaveformPeaks> peaks;
        double progress = 0.0;
        bool failed = false;
        bool queued = true;
    };
    void workerLoop();
    void decode(const std::string& path);
    void notify(const std::string& path);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::map<std::string, Entry> entries_;
    std::deque<std::string> queue_;
    int busy_ = 0;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
};

#endif
