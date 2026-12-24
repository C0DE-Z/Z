#pragma once

#include <string>
#include <vector>
#include <atomic>
#include <memory>
#include <mutex>
#include <cstdint>
#include <functional>
#include "videoframe.h"
#include "engine/colourspace.h"

struct AVFormatContext;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;
struct AVBufferRef;

class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();

    bool openFile(const std::string& filePath, bool preloadAudio = true, bool allowHardwareAcceleration = true);
    // reads what the editor needs to know about the file, then lets go of it again.
    // the first decode opens it for real
    bool probeFile(const std::string& filePath, bool allowHardwareAcceleration = true);
    // another cursor on the same file. costs nothing until its first decode
    std::shared_ptr<VideoDecoder> cloneAsleep(bool allowHardwareAcceleration) const;
    // give the demuxer, codec and their threads back. the next decode reopens the file and seeks.
    // an open decoder holds 9 to 16 mb and a thread pool even when idle, and hundreds of mb once used
    void sleep(int minimumIdleMs = 0);
    // reopens ahead of time so the first frame doesnt pay for it
    void warm();
    bool isAwake() const { return awake.load(std::memory_order_acquire); }
    // true for streams packet datamosh can work on directly, as MediaImporter::isDatamoshDirectSourceEligible reports
    bool allowsPacketEdits() const { return packetEdits; }
    // steady clock milliseconds of the last decode, 0 if there never was one
    int64_t lastUsedMs() const { return lastUsed.load(std::memory_order_relaxed); }
    void markUsed();
    void close();
    // reopen a published, ordinary video source with independent demux and
    // decode cursors. only call on a preview worker, never the gui thread
    std::unique_ptr<VideoDecoder> openPreviewShadow() const;

    // poll cancellation between packets
    bool decodeFrameAt(double timestamp, DecodedVideoFrame& outFrame,
                       const std::function<bool()>& cancelled = {});
    bool lastDecodeReachedEndOfStream() const { return endOfStream.load(std::memory_order_acquire); }
    // true when decodeFrameAt(timestamp) continues from the current position
    // (no seek): the same frame again or up to half a second ahead
    bool canDecodeWithoutSeek(double timestamp) const;

    // scans advance monotonically. avoid returning to the same keyframe
    // every second without changing random-access preview/export behavior
    void setSequentialScan(bool enabled) { sequentialScan = enabled; }
    // dedicated software scan decoders only. timestamp indexing drains the
    // codec, including delayed frames, then arms strict indexed lookup
    bool indexFrames(double start, double end, std::vector<double>& pts,
                     const std::function<bool()>& cancelled);
    // 0 for a still picture: it has no length of its own and shows the same frame at any time
    double getDuration() const { return duration; }
    bool isStill() const { return stillImage; }
    // a gif or apng that moves. like stills, pictures like these dont set the sequence size
    bool isAnimatedPicture() const { return rewindToStart; }
    bool hasVideoStream() const { return pictureStream.load(std::memory_order_acquire); }
    int getWidth() const { return width; }
    int getHeight() const { return height; }
    bool mayHaveAlpha() const { return alphaPossible.load(std::memory_order_relaxed); }
    double getFps() const { return fps; }
    double frameBefore(double exclusiveEnd) const;
    const std::vector<float>& getAudioSamples() const { return audioSamples; }
    // the preloaded audio as a shared, immutable buffer (made once; later
    // calls share it). avoids copying the whole track on every clip change
    std::shared_ptr<const std::vector<float>> sharedAudioSamples();
    bool wasAudioPreloadSkipped() const { return audioPreloadSkipped; }
    bool hasAudioStream() const { return audioStreamIndex != -1; }

    void setDatamoshing(bool datamoshEnabled, double iDropProb, double pDupProb, int pDupCount, double pDropProb);
    void setOpticalSmear(bool smearEnabled, double frameMerge, double frameSmear, double colorBleed, double lumaBias);
    void setPlaybackQuality(int downscaleFactor);
    void setCaptureBase(bool capture);
    bool canUseAsyncFrameCache() const;
    // how the source's yuv is interpreted (matrix/range, tagged or assumed)
    std::string colourDescription() const;

   
    static bool hasEffectiveDatamoshSettings(
        bool requested,
        double iDropProb,
        double pDupProb,
        int pDupCount,
        double pDropProb) {
        return requested && (iDropProb >= 0.5 || pDropProb > 0.0 ||
            (pDupProb > 0.0 && pDupCount > 1));
    }

private:
    // immutable while installed in the engine, unlike FFmpeg's seek state
    std::string openedPath;
    bool hardwareAllowed = true;
    bool packetEdits = false;
    // asleep is guarded by decodeMutex. awake mirrors it for callers that must not wait on a decode
    bool asleep = false;
    std::atomic<bool> awake{false};
    std::atomic<int64_t> lastUsed{0};
    bool allocateWorkingBuffers();
    bool openStreams(bool probeOnly);
    // stills are decoded once per preview size and handed out for every time after that.
    // these three are read without the decode lock, so a wake only ever stores the final values
    std::atomic<bool> stillImage{false};
    std::atomic<bool> pictureStream{false};
    // exif orientation of a still (QImageIOHandler::Transformations)
    int stillTransform = 0;
    bool stillOriented = false;
    int readStillTurnLocked();
    int stillScale = 0;
    DecodedVideoFrame stillFrame;
    bool decodeStillLocked(DecodedVideoFrame& out);
    void orientStill(DecodedVideoFrame& picture) const;
    // gif and apng frames usually only carry what changed, so they always decode forward from the first one
    std::atomic<bool> rewindToStart{false};
    bool rewindLocked();
    void releaseStreamsLocked();
    bool wakeLocked();
    AVFormatContext* formatCtx = nullptr;
    AVCodecContext* codecCtx = nullptr;
    int videoStreamIndex = -1;
    AVFrame* frame = nullptr;
    AVFrame* swFrame = nullptr; 
    AVPacket* packet = nullptr;
    AVPacket* datamoshRepeatPacket = nullptr;
    SwsContext* swsCtx = nullptr;
    AVBufferRef* hwDeviceCtx = nullptr;
    int hwPixFmt = -1; 

    int audioStreamIndex = -1;
    std::vector<float> audioSamples; 
    std::mutex audioShareMutex;
    std::shared_ptr<const std::vector<float>> audioShared;
    bool audioPreloadSkipped = false;

    double duration = 0.0;
    int width = 0;
    int height = 0;
    std::atomic<bool> alphaPossible{true};
    double fps = 0.0;
    int playbackQualityScale = 1;
    std::atomic<int> requestedQualityScale{1};
    void applyRequestedQualityLocked();
    std::atomic<bool> endOfStream{false};
    double timeBase = 0.0;
    double streamStartTime = 0.0;
    double lastDecodedTime = -999.0;
    double lastPacketTime = -999.0;
    bool datamoshEnabled = false;
    double iFrameDropProb = 0.0;
    double pFrameDuplicateProb = 0.0;
    int pFrameDuplicateCount = 1;
    double pFrameDropProb = 0.0;
    bool datamoshBaseKeyframeSeen = false;
    int datamoshRepeatPacketsRemaining = 0;

    bool opticalSmearEnabled = false;
    double mergeStrength = 0.0;
    double smearStrength = 0.0;
    double bleedStrength = 0.0;
    double lumaStrength = 0.0;
    bool captureBase = false;

    int referenceWidth = 0;
    int referenceHeight = 0;
    std::vector<uint8_t> referenceFrameRgb;
    std::vector<uint8_t> referenceSourceRgb;
    std::vector<uint8_t> referenceFrameAlpha;
    bool referenceFrameHasAlpha = false;
    // colour interpretation applied to swsCtx (engine/colourspace.h)
    YuvInterpretation colour;
    SwsContext* colourAppliedTo = nullptr;
    int colourAppliedColorspace = -1;
    int colourAppliedFullRange = -1;
    bool colourLogged = false;
    void applyColourInterpretation(const AVFrame* source);
    mutable std::mutex decodeMutex;
    // cache eligibility must be readable without waiting for a decode under the engine lock
    std::atomic<bool> asyncCacheAllowed{true};
    void clearReferenceLocked();
    void copyReferenceLocked(DecodedVideoFrame& out) const;

    bool sequentialScan = false;
    bool indexedScan = false;
    bool variableRate = false;
    AVFrame* following = nullptr;
    bool haveInterval = false;
    double intervalEnd = 0.0;
    bool decodeInterval(double time, DecodedVideoFrame& out, const std::function<bool()>& cancelled);
    bool convertFrame(AVFrame* activeFrame, double framePts, DecodedVideoFrame& outFrame);
    // what swsCtx was built for. a change in any of these needs a new context
    struct ConverterSetup {
        int sourceWidth = 0, sourceHeight = 0, sourceFormat = -1;
        int width = 0, height = 0, format = -1;
        int threads = 0;
        bool operator==(const ConverterSetup&) const = default;
    };
    ConverterSetup converter;
    int converterThreads = 1;
    AVFrame* convertTarget = nullptr;
    std::vector<uint8_t> rgbaScratch;
    bool prepareConverter(const AVFrame* source, int outWidth, int outHeight, int format);
    bool convertPixels(const AVFrame* source, uint8_t* pixels, int bytesPerPixel);
    bool seekTo(double timestamp);
    void preDecodeAudio(const std::string& filePath);
};
