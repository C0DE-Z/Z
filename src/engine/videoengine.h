#ifndef VIDEOENGINE_H
#define VIDEOENGINE_H

#include <string>
#include <vector>
#include <atomic>
#include <functional>
#include <limits>
#include <mutex>
#include <memory>
#include <map>
#include <thread>
#include <condition_variable>
#include <cstdint>
#include "videodecoder.h"

class VideoEngine {
public:
    static VideoEngine& instance() {
        static VideoEngine inst;
        return inst;
    }

    ~VideoEngine();

    bool loadVideo(const std::string& clipId, const std::string& filePath, const std::string& datamoshProxyPath = {});
    bool getFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame);
    // True when a synchronous getFrame() would not need a seek (cheap).
    bool canDecodeWithoutSeek(const std::string& clipId, double timestamp);
    // Called on the async worker thread after it caches a frame. The
    // listener must be thread-safe (MainWindow posts to the UI thread).
    using FrameReadyListener = std::function<void(const std::string& clipId, double timestamp)>;
    void setFrameReadyListener(FrameReadyListener listener);
    void requestFrameAsync(const std::string& clipId, double timestamp);
    // Like requestFrameAsync, but always restarts the worker at `timestamp`
    // (a paused seek that must be delivered, not a playback prefetch hint).
    void requestFrameDecode(const std::string& clipId, double timestamp);
    bool tryGetCachedFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame);
    std::shared_ptr<const DecodedVideoFrame> tryGetCachedFramePtr(const std::string& clipId, double timestamp);
    // Latest cached frame whose presentation time is at or before
    // `timestamp` and no older than maxAgeSeconds: used while the exact frame
    // is still being decoded, so playback holds the previous frame instead of
    // showing one before its time.
    std::shared_ptr<const DecodedVideoFrame> tryGetCachedFrameAtOrBefore(const std::string& clipId, double timestamp, double maxAgeSeconds);
    std::shared_ptr<const DecodedVideoFrame> tryGetNearestCachedFramePtr(const std::string& clipId, double timestamp, double maxAgeSeconds = 0.08);
    bool tryGetNearestCachedFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame, double maxAgeSeconds = 0.08);
    void requestCursorFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame);
    bool isCursorFrameAvailable(const std::string& clipId, double timestamp);
    void setAsyncDecodeEnabled(bool enabled);
    bool isAsyncDecodeEnabled() const;
    bool isClipCacheable(const std::string& clipId) const;
    bool hasDatamoshPacketSource(const std::string& clipId) const;
    bool usesDirectDatamoshSource(const std::string& clipId) const;
    void setDatamoshing(const std::string& clipId, bool datamoshEnabled, double iDropProb, double pDupProb, int pDupCount, double pDropProb);
    void setOpticalSmear(const std::string& clipId, bool smearEnabled, double frameMerge, double frameSmear, double colorBleed, double lumaBias);
    void setCpuXor(const std::string& clipId, bool xorEnabled, double xorValue, double intensity);
    void setCpuOr(const std::string& clipId, bool orEnabled, double orValue, double intensity);
    void setCpuAnd(const std::string& clipId, bool andEnabled, double andValue, double intensity);
    void setCpuXnor(const std::string& clipId, bool xnorEnabled, double xnorValue, double intensity);
    void setCpuNand(const std::string& clipId, bool nandEnabled, double nandValue, double intensity);
    void setPlaybackQuality(int downscaleFactor);
    int playbackQuality() const;
    // Export prefetch: while set (and async decode is enabled), timeline
    // renders that are not playback take exact cache hits from the async
    // worker, which decodes ahead on its own decoder, so decoding overlaps
    // GPU rendering and encoding. Frames are only ever taken on an exact
    // presentation-interval match; there is no nearest-frame fallback.
    void setExportPrefetch(bool enabled);
    bool isExportPrefetchEnabled() const;
    void setCaptureBase(const std::string& clipId, bool capture);

    double getDuration(const std::string& clipId);
    // Native (not playback-downscaled) frame size of a loaded clip.
    bool getVideoSize(const std::string& clipId, int& width, int& height);

    double getFps(const std::string& clipId);
    bool getAudioSamples(const std::string& clipId, std::vector<float>& outSamples);
    // Shared preloaded audio (no copy); null when the clip has none.
    std::shared_ptr<const std::vector<float>> sharedAudioSamples(const std::string& clipId);
    bool wasAudioPreloadSkipped(const std::string& clipId);
    bool hasAudioStream(const std::string& clipId);

    size_t getCacheFrameCount() const;
    size_t getCacheByteSize() const;

    void clear();

private:
    VideoEngine() = default;
    std::map<std::string, std::shared_ptr<VideoDecoder>> decoders;
    std::map<std::string, std::shared_ptr<VideoDecoder>> datamoshDecoders;
    std::map<std::string, std::shared_ptr<VideoDecoder>> asyncDecoders;
    std::map<std::string, std::shared_ptr<VideoDecoder>> asyncDatamoshDecoders;
    std::map<std::string, bool> datamoshActive;
    std::map<std::string, bool> directDatamoshSources;
    std::map<std::string, bool> captureBaseClips;
    void attachDatamoshBase(const std::string& clipId, double timestamp, DecodedVideoFrame& frame, bool asynchronous);
    struct DatamoshSettings {
        bool active = false;
        double iDropProb = 0.0;
        double pDupProb = 0.0;
        int pDupCount = 1;
        double pDropProb = 0.0;

        bool operator==(const DatamoshSettings&) const = default;
    };
    std::map<std::string, DatamoshSettings> datamoshSettings;

    struct CpuEffectParams {
        bool enabled = false;
        double val = 0.0;
        double intensity = 0.0;
        bool operator==(const CpuEffectParams&) const = default;
    };
    std::map<std::string, CpuEffectParams> xorSettings;
    std::map<std::string, CpuEffectParams> orSettings;
    std::map<std::string, CpuEffectParams> andSettings;
    std::map<std::string, CpuEffectParams> xnorSettings;
    std::map<std::string, CpuEffectParams> nandSettings;
    struct SmearParams {
        bool enabled = false;
        double merge = 0.0;
        double smear = 0.0;
        double bleed = 0.0;
        double luma = 0.0;
        bool operator==(const SmearParams&) const = default;
    };
    std::map<std::string, SmearParams> smearSettings;

    mutable std::mutex engineMutex;
    mutable std::mutex cacheMutex;

    std::thread workerThread;
    mutable std::mutex workerMutex;
    std::condition_variable workerCv;
    bool workerStop = false;
    bool workerHasRequest = false;
    bool asyncDecodeEnabled = false;
    std::atomic<bool> exportPrefetch{false};
    std::mutex listenerMutex;
    FrameReadyListener frameReadyListener;
    int playbackQualityFactor = 1;
    std::string workerClipId;
    double workerPlayheadTimestamp = 0.0;
    double workerNextDecodeTime = 0.0;
    uint64_t workerGeneration = 0;

    static const size_t MAX_CACHE_SIZE = 96;
    static const size_t MAX_CACHE_BYTES = 512 * 1024 * 1024;

    struct CacheEntry {
        std::string clipId;
        double timestamp;
        std::shared_ptr<DecodedVideoFrame> frame;
    };
    // A cached frame answers a request only when its presentation interval
    // [pts, pts + frameDuration) contains the requested time. The former
    // fixed 45 ms tolerance exceeded one frame at 30 fps and above, so
    // sequential requests were served the previous frame (duplicate) and the
    // decoder then skipped ahead (drop) - visible as judder in playback and
    // exports.
    static bool cacheEntryCovers(const CacheEntry& entry, const std::string& clipId,
                                 double timestamp, double frameDuration);
    // Returns the decoder for a clip and its frame duration, or nullptr when
    // the clip's frames may not be cached.
    std::shared_ptr<VideoDecoder> cacheableDecoder(const std::string& clipId, double& frameDuration) const;
    std::vector<CacheEntry> frameCache;
    // Bumped (under cacheMutex) whenever cached frames are invalidated. A
    // decode that started under an older epoch was made with settings that
    // no longer apply (preview quality, effects, source file), so its frame
    // is not cached: it would otherwise survive the invalidation and be
    // served as the current frame indefinitely.
    std::atomic<uint64_t> cacheEpoch{0};
    uint64_t currentCacheEpoch() const { return cacheEpoch.load(std::memory_order_acquire); }

    static size_t frameByteSize(const DecodedVideoFrame& frame);
    std::shared_ptr<VideoDecoder> decoderForClipLocked(const std::string& clipId, bool asynchronous) const;
    // playhead: where frames are being consumed (NaN: the frame's own time).
    // epoch: currentCacheEpoch() taken before decoding; returns false (and
    // drops the frame) when the cache was invalidated in the meantime.
    bool addToCache(const std::string& clipId, double timestamp, std::shared_ptr<DecodedVideoFrame> frame,
                    uint64_t epoch, double playhead = std::numeric_limits<double>::quiet_NaN());
    bool getFromCache(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame);
    void invalidateCacheForClip(const std::string& clipId);
    // After the cache lost frames the worker believed were decoded: restart
    // decode-ahead from the playhead (workerMutex must be held).
    void restartWorkerLocked();
    void workerLoop();
};

#endif
