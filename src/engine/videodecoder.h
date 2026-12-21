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
    void close();
    // Reopen a published, ordinary video source with independent demux and
    // decode cursors. Only call on a preview worker, never the GUI thread.
    std::unique_ptr<VideoDecoder> openPreviewShadow() const;

    // Poll cancellation between packets.
    bool decodeFrameAt(double timestamp, DecodedVideoFrame& outFrame,
                       const std::function<bool()>& cancelled = {});
    bool lastDecodeReachedEndOfStream() const { return endOfStream.load(std::memory_order_acquire); }
    // True when decodeFrameAt(timestamp) continues from the current position
    // (no seek): the same frame again or up to half a second ahead.
    bool canDecodeWithoutSeek(double timestamp) const;

    // Scans advance monotonically. Avoid returning to the same keyframe
    // every second without changing random-access preview/export behavior.
    void setSequentialScan(bool enabled) { sequentialScan = enabled; }
    // Dedicated software scan decoders only. Timestamp indexing drains the
    // codec, including delayed frames, then arms strict indexed lookup.
    bool indexFrames(double start, double end, std::vector<double>& pts,
                     const std::function<bool()>& cancelled);
    double getDuration() const { return duration; }
    int getWidth() const { return width; }
    int getHeight() const { return height; }
    bool mayHaveAlpha() const { return alphaPossible.load(std::memory_order_relaxed); }
    double getFps() const { return fps; }
    double frameBefore(double exclusiveEnd) const;
    const std::vector<float>& getAudioSamples() const { return audioSamples; }
    // The preloaded audio as a shared, immutable buffer (made once; later
    // calls share it). Avoids copying the whole track on every clip change.
    std::shared_ptr<const std::vector<float>> sharedAudioSamples();
    bool wasAudioPreloadSkipped() const { return audioPreloadSkipped; }
    bool hasAudioStream() const { return audioStreamIndex != -1; }

    void setDatamoshing(bool datamoshEnabled, double iDropProb, double pDupProb, int pDupCount, double pDropProb);
    void setOpticalSmear(bool smearEnabled, double frameMerge, double frameSmear, double colorBleed, double lumaBias);
    void setPlaybackQuality(int downscaleFactor);
    void setCaptureBase(bool capture);
    bool canUseAsyncFrameCache() const;
    // How the source's YUV is interpreted (matrix/range, tagged or assumed).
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
    // Immutable while installed in the engine, unlike FFmpeg's seek state.
    std::string openedPath;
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
    // Colour interpretation applied to swsCtx (engine/colourspace.h).
    YuvInterpretation colour;
    SwsContext* colourAppliedTo = nullptr;
    int colourAppliedColorspace = -1;
    int colourAppliedFullRange = -1;
    bool colourLogged = false;
    void applyColourInterpretation(const AVFrame* source);
    mutable std::mutex decodeMutex;
    // Cache eligibility must be readable without waiting for a decode under the engine lock.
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
    bool seekTo(double timestamp);
    void preDecodeAudio(const std::string& filePath);
};
