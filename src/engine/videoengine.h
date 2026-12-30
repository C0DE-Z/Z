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
#include <deque>
#include <condition_variable>
#include <cstdint>
#include <QThreadPool>
#include "videodecoder.h"
#include "core/workerthread.h"

class VideoEngine {
public:
    static VideoEngine& instance() {
        static VideoEngine inst;
        return inst;
    }

    ~VideoEngine();

    struct PreparedVideo {
        std::shared_ptr<VideoDecoder> main, async, packets, asyncPackets;
    };
    static PreparedVideo prepareVideo(const std::string& filePath, const std::string& datamoshProxyPath = {});
    // true when the source is one of the few that get opened ahead of their first frame
    bool installVideo(const std::string& clipId, PreparedVideo video);
    bool loadVideo(const std::string& clipId, const std::string& filePath, const std::string& datamoshProxyPath = {});
    bool getFrame(const std::string& clipId, double timestamp, DecodedVideoFrame& outFrame);
    // same decode without the copy: the frame is shared with the cache, so treat it as read only
    std::shared_ptr<const DecodedVideoFrame> getFramePtr(const std::string& clipId, double timestamp);
    // export only: let the decode-ahead worker deliver the frame. decoding it here as well
    // just races the worker and does every frame twice. null when the worker cant supply it
    std::shared_ptr<const DecodedVideoFrame> waitForFrame(const std::string& clipId, double timestamp, int timeoutMs);
    // true when a synchronous getFrame() would not need a seek (cheap)
    bool canDecodeWithoutSeek(const std::string& clipId, double timestamp);
    // called on the async worker thread after it caches a frame. the
    // listener must be thread-safe (MainWindow posts to the ui thread)
    using FrameReadyListener = std::function<void(const std::string& clipId, double timestamp)>;
    void setFrameReadyListener(FrameReadyListener listener);
    void requestFrameAsync(const std::string& clipId, double timestamp);
    std::shared_ptr<const DecodedVideoFrame> tryGetCachedFramePtr(const std::string& clipId, double timestamp);
    // playback may hold a recent frame but must never display a future one
    std::shared_ptr<const DecodedVideoFrame> tryGetCachedFrameAtOrBefore(const std::string& clipId, double timestamp, double maxAgeSeconds);
    void setAsyncDecodeEnabled(bool enabled);
    bool isAsyncDecodeEnabled() const;

    using FrameKey = std::pair<std::string, double>;
    using PreviewFrames = std::map<FrameKey, std::shared_ptr<const DecodedVideoFrame>>;
    enum class PreviewState { Pending, Ready, Failed };
    PreviewState requestPreview(const std::vector<FrameKey>& sources, PreviewFrames& frames,
                                std::string& failedSource);
    // on a single-layer run, stage one upcoming same-source inset without
    // stopping the forward buffer. no frame is published before the cut
    void primePreviewShadow(const FrameKey& target);
    void cancelShadowWarmup();
    void cancelPreview();
    void suspendPreviewWork();
    struct PreviewMetrics {
        uint64_t hits = 0, misses = 0, cancelled = 0, decoded = 0, decodeUs = 0;
        size_t outstanding = 0;
        uint64_t shadowOpens = 0, shadowDecoded = 0, shadowFallbacks = 0;
        size_t shadowLanes = 0;
        uint64_t shadowWarmHits = 0;
        bool warmingShadow = false;
    };
    PreviewMetrics previewMetrics() const;
    bool isClipCacheable(const std::string& clipId) const;
    bool hasDatamoshPacketSource(const std::string& clipId) const;
    void setDatamoshing(const std::string& clipId, bool datamoshEnabled, double iDropProb, double pDupProb, int pDupCount, double pDropProb);
    void setOpticalSmear(const std::string& clipId, bool smearEnabled, double frameMerge, double frameSmear, double colorBleed, double lumaBias);
    void setPlaybackQuality(int downscaleFactor);
    int playbackQuality() const;
    // export prefetch accepts exact presentation intervals only
    void setExportPrefetch(bool enabled);
    bool isExportPrefetchEnabled() const;
    void setCaptureBase(const std::string& clipId, bool capture);

    double getDuration(const std::string& clipId);
    // native (not playback-downscaled) frame size of a loaded clip
    bool getVideoSize(const std::string& clipId, int& width, int& height, bool* mayHaveAlpha = nullptr);

    double getFps(const std::string& clipId);
    double frameBefore(const std::string& clipId, double exclusiveEnd) const;
    bool hasAudioStream(const std::string& clipId);
    // a decoder is installed for this id, whether it has a picture, sound or both
    bool isLoaded(const std::string& clipId) const;
    bool hasVideoStream(const std::string& clipId) const;
    // a still picture: every source time shows it, and it has no length of its own
    bool isStill(const std::string& clipId) const;
    // a still or an animated gif/apng rather than camera footage
    bool isPicture(const std::string& clipId) const;

    size_t getCacheFrameCount() const;
    size_t getCacheByteSize() const;
    // puts decoders that have not produced a frame for idleMs back to sleep and says how many.
    // safe from any thread. a sleeping decoder reopens its file on the next frame it is asked for
    size_t sleepIdleDecoders(int idleMs);
    // counts these sources as just used, without waking any that sleep
    void keepAwake(const std::vector<std::string>& ids);
    size_t awakeDecoderCount() const;

    void clear();
    // stops the worker threads for good. call it before main returns, see engine/shutdown.h
    void shutdown();

private:
    void stopWorkers();
    VideoEngine();
    struct PreviewBatch;
    struct ShadowWarmup;
    void cancelPreviewLocked();
    bool allowsShadowLocked(const std::string& id, const VideoDecoder& decoder) const;
    void decodePreview(const std::shared_ptr<PreviewBatch>& batch);
    mutable std::mutex previewMutex;
    std::shared_ptr<PreviewBatch> previewBatch;
    std::shared_ptr<ShadowWarmup> shadowWarmup;
    std::atomic<uint64_t> previewSerial{0};
    std::atomic<uint64_t> previewHits{0}, previewMisses{0}, previewCancelled{0};
    std::atomic<uint64_t> previewDecoded{0}, previewDecodeUs{0};
    std::atomic<uint64_t> shadowOpens{0}, shadowDecoded{0}, shadowFallbacks{0}, shadowWarmHits{0};
    QThreadPool previewWorkers;
    std::map<std::string, std::shared_ptr<VideoDecoder>> decoders;
    std::map<std::string, std::shared_ptr<VideoDecoder>> datamoshDecoders;
    std::map<std::string, std::shared_ptr<VideoDecoder>> asyncDecoders;
    std::map<std::string, std::shared_ptr<VideoDecoder>> asyncDatamoshDecoders;
    std::map<std::string, bool> datamoshActive;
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
    // signalled when a frame lands in the cache or the worker gives up on one
    std::condition_variable cacheCv;
    uint64_t workerStalls = 0;
    int waitBackoff = 0;

    // opens the first sources of a project ahead of their first frame
    void warmLoop();
    WorkerThread warmThread;
    std::mutex warmMutex;
    std::condition_variable warmCv;
    std::deque<std::shared_ptr<VideoDecoder>> warmQueue;
    bool warmStop = false;

    WorkerThread workerThread;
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
        double timestamp = 0.0;
        std::shared_ptr<DecodedVideoFrame> frame;
    };
    // match the half-open presentation interval, never a fixed time tolerance
    static bool cacheEntryCovers(const CacheEntry& entry, const std::string& clipId,
                                 double timestamp, double frameDuration);
    std::vector<CacheEntry> frameCache;
    // reject in-flight decodes from before the last cache invalidation
    std::atomic<uint64_t> cacheEpoch{0};
    uint64_t currentCacheEpoch() const { return cacheEpoch.load(std::memory_order_acquire); }

    static size_t frameByteSize(const DecodedVideoFrame& frame);
    std::shared_ptr<VideoDecoder> decoderForClipLocked(const std::string& clipId, bool asynchronous) const;
    // capture epoch before decoding. a NaN playhead uses the frame timestamp
    bool addToCache(const std::string& clipId, double timestamp, std::shared_ptr<DecodedVideoFrame> frame,
                    uint64_t epoch, double playhead = std::numeric_limits<double>::quiet_NaN(),
                    bool layered = false);
    void invalidateCacheForClip(const std::string& clipId);
    // after the cache lost frames the worker believed were decoded: restart
    // decode-ahead from the playhead (workerMutex must be held)
    void restartWorkerLocked();
    void stopPreviewCursor();
    void workerLoop();
};

#endif
