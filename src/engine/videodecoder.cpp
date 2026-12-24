#include "videodecoder.h"
#include "engine/ffmpeglock.h"
#include "engine/framepool.h"
#include <chrono>
#include <thread>
#include "cpueffects.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <QDebug>
#include <QString>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

// sws_scale_frame is what runs swscale's slice threads. it showed up in ffmpeg 5.0
#define Z_SWS_SLICE_THREADS (LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(6, 1, 100))

#ifndef AV_CH_LAYOUT_MONO
#define AV_CH_LAYOUT_MONO 0x0000000000000004ULL
#endif
#ifndef AV_CH_LAYOUT_STEREO
#define AV_CH_LAYOUT_STEREO 0x0000000000000003ULL
#endif

namespace {
constexpr int kMaxDecodedDimension = 8192;
constexpr size_t kMaxDecodedPixels = 33'177'600; // 8k uhd; reject corrupt dimensions before allocation
constexpr size_t kMaxPreloadedAudioBytes = 128 * 1024 * 1024;
constexpr size_t kMaxPreloadedAudioSamples = kMaxPreloadedAudioBytes / sizeof(float);
constexpr int kMaxResampleFrameSamples = 262'144;

int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// how a still has to be turned to stand the right way up (its exif orientation)
enum StillTurn {
    kTurnNone,
    kTurnClockwise,
    kTurnCounterClockwise,
    kTurnTranspose,
    kTurnAntiTranspose,
    kTurnMirror,
    kTurnFlip,
    kTurnHalf
};

bool turnSwapsSides(int turn) {
    return turn == kTurnClockwise || turn == kTurnCounterClockwise || turn == kTurnTranspose || turn == kTurnAntiTranspose;
}

// ffmpeg reports exif orientation as a display matrix on the frame. read it the way its own autorotate does
int stillTurnOf(const AVFrame* picture) {
    const AVFrameSideData* side = av_frame_get_side_data(picture, AV_FRAME_DATA_DISPLAYMATRIX);
    if (!side || side->size < 9 * sizeof(int32_t)) return kTurnNone;
    const auto* matrix = reinterpret_cast<const int32_t*>(side->data);
    double theta = -std::round(av_display_rotation_get(matrix));
    if (!std::isfinite(theta)) return kTurnNone;
    theta -= 360.0 * std::floor(theta / 360.0 + 0.9 / 360.0);
    if (std::abs(theta - 90.0) < 1.0) return matrix[3] > 0 ? kTurnTranspose : kTurnClockwise;
    if (std::abs(theta - 270.0) < 1.0) return matrix[3] < 0 ? kTurnAntiTranspose : kTurnCounterClockwise;
    if (std::abs(theta - 180.0) < 1.0) {
        const bool mirror = matrix[0] < 0;
        const bool flip = matrix[4] < 0;
        return mirror && flip ? kTurnHalf : mirror ? kTurnMirror : flip ? kTurnFlip : kTurnNone;
    }
    if (std::abs(theta) < 1.0 && matrix[4] < 0) return kTurnFlip;
    return kTurnNone;
}

// rows are stored bottom up. the mapping is worked out top down and flipped on the way in and out
std::vector<uint8_t> turnPlane(const std::vector<uint8_t>& source, int width, int height, int bytes, int turn) {
    const bool swap = turnSwapsSides(turn);
    const int outWidth = swap ? height : width;
    const int outHeight = swap ? width : height;
    std::vector<uint8_t> out(static_cast<size_t>(outWidth) * outHeight * bytes);
    for (int y = 0; y < outHeight; ++y) {
        uint8_t* row = out.data() + static_cast<size_t>(outHeight - 1 - y) * outWidth * bytes;
        for (int x = 0; x < outWidth; ++x) {
            int sx = x;
            int sy = y;
            switch (turn) {
            case kTurnClockwise: sx = y; sy = height - 1 - x; break;
            case kTurnCounterClockwise: sx = width - 1 - y; sy = x; break;
            case kTurnTranspose: sx = y; sy = x; break;
            case kTurnAntiTranspose: sx = width - 1 - y; sy = height - 1 - x; break;
            case kTurnMirror: sx = width - 1 - x; break;
            case kTurnFlip: sy = height - 1 - y; break;
            case kTurnHalf: sx = width - 1 - x; sy = height - 1 - y; break;
            default: break;
            }
            const uint8_t* from = source.data() + (static_cast<size_t>(height - 1 - sy) * width + sx) * bytes;
            std::copy(from, from + bytes, row + static_cast<size_t>(x) * bytes);
        }
    }
    return out;
}

// gif and apng headers often leave out the length, so count the frames
double scanAnimation(const std::string& path, int streamIndex, int& frames) {
    frames = 0;
    AVFormatContext* context = nullptr;
    if (avformat_open_input(&context, path.c_str(), nullptr, nullptr) != 0) return 0.0;
    double end = 0.0;
    if (avformat_find_stream_info(context, nullptr) >= 0 && streamIndex < static_cast<int>(context->nb_streams)) {
        const AVStream* stream = context->streams[streamIndex];
        const double base = av_q2d(stream->time_base);
        const double start = stream->start_time != AV_NOPTS_VALUE ? stream->start_time * base : 0.0;
        AVPacket* packet = av_packet_alloc();
        while (packet && frames < 100000 && av_read_frame(context, packet) >= 0) {
            if (packet->stream_index == streamIndex) {
                ++frames;
                const int64_t pts = packet->pts != AV_NOPTS_VALUE ? packet->pts : packet->dts;
                if (pts != AV_NOPTS_VALUE) end = std::max(end, (pts + std::max<int64_t>(0, packet->duration)) * base - start);
            }
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
    }
    avformat_close_input(&context);
    return end;
}

int logicalCores() {
    return std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
}

// every frame thread holds a picture, so only wide machines go past 8
int decodeThreads() {
    const int forced = qEnvironmentVariableIntValue("Z_DECODE_THREADS");
    if (forced > 0) return forced;
    const int cores = logicalCores();
    if (cores >= 24) return 16;
    if (cores >= 16) return 12;
    return std::min(cores, 8);
}

// how many slice threads a decoder may use for colour conversion
int convertThreadLimit() {
#if Z_SWS_SLICE_THREADS
    const int forced = qEnvironmentVariableIntValue("Z_CONVERT_THREADS");
    return forced > 0 ? forced : std::clamp(logicalCores() / 2, 1, 8);
#else
    return 1;
#endif
}

double datamoshPacketSample(const AVPacket* packet, uint64_t salt) {
    const uint64_t timestamp = static_cast<uint64_t>(packet->dts != AV_NOPTS_VALUE ? packet->dts : packet->pts);
    uint64_t value = timestamp ^ (static_cast<uint64_t>(packet->size) << 32) ^ salt;
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    value ^= value >> 31;
    return static_cast<double>(value & 0x00ffffffULL) / static_cast<double>(0x01000000ULL);
}
}

VideoDecoder::VideoDecoder() {
    packet = av_packet_alloc();
    datamoshRepeatPacket = av_packet_alloc();
    frame = av_frame_alloc();
    swFrame = av_frame_alloc();
}

void VideoDecoder::setDatamoshing(bool enabled, double iDropProb, double pDupProb, int pDupCount, double pDropProb) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    const int duplicateCount = std::max(1, pDupCount);
    const bool effectiveEnabled = hasEffectiveDatamoshSettings(
        enabled, iDropProb, pDupProb, duplicateCount, pDropProb);
    const double effectiveIDropProb = effectiveEnabled && iDropProb >= 0.5 ? 1.0 : 0.0;
    const double effectivePDupProb = effectiveEnabled && pDupProb > 0.0 && duplicateCount > 1 ? pDupProb : 0.0;
    const double effectivePDropProb = effectiveEnabled && pDropProb > 0.0 ? pDropProb : 0.0;
    const bool changed = datamoshEnabled != effectiveEnabled || iFrameDropProb != effectiveIDropProb ||
        pFrameDuplicateProb != effectivePDupProb || pFrameDuplicateCount != duplicateCount || pFrameDropProb != effectivePDropProb;
    datamoshEnabled = effectiveEnabled;
    iFrameDropProb = effectiveIDropProb;
    pFrameDuplicateProb = effectivePDupProb;
    pFrameDuplicateCount = duplicateCount;
    pFrameDropProb = effectivePDropProb;
    if (changed) {
        datamoshBaseKeyframeSeen = false;
        datamoshRepeatPacketsRemaining = 0;
        if (datamoshRepeatPacket) av_packet_unref(datamoshRepeatPacket);
        clearReferenceLocked();
    }
}

bool VideoDecoder::canUseAsyncFrameCache() const {
    // packet datamosh is cacheable; temporal rgb effects depend on decoder history
    return asyncCacheAllowed.load(std::memory_order_acquire);
}

void VideoDecoder::clearReferenceLocked() {
    referenceFrameRgb.clear();
    referenceSourceRgb.clear();
    referenceFrameAlpha.clear();
    referenceFrameHasAlpha = false;
    referenceWidth = referenceHeight = 0;
}

void VideoDecoder::copyReferenceLocked(DecodedVideoFrame& out) const {
    out.timestamp = lastDecodedTime;
    out.width = referenceWidth;
    out.height = referenceHeight;
    out.rgbData = referenceFrameRgb;
    if (captureBase) out.baseRgb = referenceSourceRgb;
    else out.baseRgb.clear();
    out.alphaData = referenceFrameAlpha;
    out.hasAlpha = referenceFrameHasAlpha;
}

void VideoDecoder::setOpticalSmear(bool smearEnabled, double frameMerge, double frameSmear, double colorBleed, double lumaBias) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    if (opticalSmearEnabled != smearEnabled) clearReferenceLocked();
    opticalSmearEnabled = smearEnabled;
    asyncCacheAllowed.store(!smearEnabled, std::memory_order_release);
    mergeStrength = frameMerge;
    smearStrength = frameSmear;
    bleedStrength = colorBleed;
    lumaStrength = lumaBias;
}

void VideoDecoder::setCaptureBase(bool capture) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    // the last smear frame may have been decoded without its original pixels
    if (capture && !captureBase && opticalSmearEnabled && referenceSourceRgb.empty()) clearReferenceLocked();
    captureBase = capture;
}

void VideoDecoder::setPlaybackQuality(int downscaleFactor) {
    // defer scaler changes to the next decode under decodeMutex
    requestedQualityScale.store(std::max(1, downscaleFactor), std::memory_order_release);
}

void VideoDecoder::applyRequestedQualityLocked() {
    const int requested = requestedQualityScale.load(std::memory_order_acquire);
    if (playbackQualityScale == requested) return;
    playbackQualityScale = requested;
    // the converter is rebuilt for the new output size on the next frame
    clearReferenceLocked();
}

VideoDecoder::~VideoDecoder() {
    close();
    av_packet_free(&packet);
    av_packet_free(&datamoshRepeatPacket);
    av_frame_free(&frame);
    av_frame_free(&swFrame);
}

bool VideoDecoder::openStreams(bool probeOnly) {
    std::unique_lock<std::recursive_mutex> openLock(FFmpegLock::openMutex());
    // the file may have been replaced while the decoder slept, so nothing about its streams carries over
    videoStreamIndex = -1;
    hwPixFmt = -1;
    packetEdits = false;
    if (avformat_open_input(&formatCtx, openedPath.c_str(), nullptr, nullptr) != 0) {
        qWarning() << "FFmpeg: Failed to open video file:" << QString::fromStdString(openedPath);
        return false;
    }

    if (avformat_find_stream_info(formatCtx, nullptr) < 0) {
        qWarning() << "FFmpeg: Failed to find stream info";
        return false;
    }

    for (unsigned int i = 0; i < formatCtx->nb_streams; i++) {
        // cover art in a music file is a video stream too, but not a picture to edit
        const AVStream* candidate = formatCtx->streams[i];
        if (candidate->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !(candidate->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
            videoStreamIndex = i;
            break;
        }
    }

    // other threads read these while a sleeping decoder wakes, so they only change once the open is done
    bool still = false;
    bool animated = false;
    double animationLength = 0.0;
    if (videoStreamIndex == -1) {
        qWarning() << "FFmpeg: No video stream found. Treating as audio-only track.";
    } else {
        AVStream* stream = formatCtx->streams[videoStreamIndex];
        // packet datamosh edits the stream itself: h264 in mp4 or mov, and no b frames to reorder
        const QString demuxers = formatCtx->iformat && formatCtx->iformat->name
            ? QString::fromLatin1(formatCtx->iformat->name) : QString();
        packetEdits = demuxers.split(',', Qt::SkipEmptyParts).contains("mov") &&
            stream->codecpar->codec_id == AV_CODEC_ID_H264 && stream->codecpar->video_delay <= 0;
        // png, jpeg, bmp, tiff and webp files open as image2 or one of the *_pipe demuxers
        const bool pictureFile = demuxers == QLatin1String("image2") || demuxers.endsWith(QLatin1String("_pipe"));
        animated = demuxers == QLatin1String("gif") || demuxers == QLatin1String("apng");
        int animationFrames = stream->nb_frames > 0 ? static_cast<int>(stream->nb_frames) : 0;
        if (animated && animationFrames == 0) animationLength = scanAnimation(openedPath, videoStreamIndex, animationFrames);
        // a gif with one frame is a picture like any other
        still = pictureFile || (animated && animationFrames == 1);
        if (still) animated = false;
        const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
        if (!codec) {
            qWarning() << "FFmpeg: Unsupported video codec";
            return false;
        }

        codecCtx = avcodec_alloc_context3(codec);
        if (!codecCtx) {
            return false;
        }

        if (avcodec_parameters_to_context(codecCtx, stream->codecpar) < 0) {
            qWarning() << "FFmpeg: Failed to copy codec params to context";
            return false;
        }

        // a probe only wants to know the codec opens, so it skips the thread pool
        codecCtx->thread_count = probeOnly ? 1 : decodeThreads();
        converterThreads = convertThreadLimit();
        codecCtx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        codecCtx->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT;
        codecCtx->err_recognition = 0; 

        auto codecSupportsHwAccel = [](AVCodecID codecId) -> bool {
            switch (codecId) {
            case AV_CODEC_ID_H264:
            case AV_CODEC_ID_HEVC:
            case AV_CODEC_ID_VP8:
            case AV_CODEC_ID_VP9:
            case AV_CODEC_ID_AV1:
            case AV_CODEC_ID_MPEG2VIDEO:
            case AV_CODEC_ID_MPEG4:
            case AV_CODEC_ID_VC1:
                return true;
            default:
                return false;
            }
        };
        auto tryEnableHwAccel = [&](AVHWDeviceType type) -> bool {
            if (!codecSupportsHwAccel(codec->id)) {
                return false;
            }

            if (type == AV_HWDEVICE_TYPE_NONE) {
                return false;
            }

            AVBufferRef* testDeviceCtx = nullptr;
            if (av_hwdevice_ctx_create(&testDeviceCtx, type, nullptr, nullptr, 0) < 0) {
                return false;
            }

            int selectedPixFmt = -1;
            for (int i = 0;; ++i) {
                const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
                if (!config) break;
                if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->device_type == type) {
                    selectedPixFmt = config->pix_fmt;
                    break;
                }
            }

            if (selectedPixFmt == -1) {
                av_buffer_unref(&testDeviceCtx);
                return false;
            }

            hwDeviceCtx = testDeviceCtx;
            hwPixFmt = selectedPixFmt;
            codecCtx->hw_device_ctx = av_buffer_ref(hwDeviceCtx);
            codecCtx->opaque = this;
            codecCtx->get_format = [](AVCodecContext* ctx, const enum AVPixelFormat* pix_fmts) {
                VideoDecoder* dec = static_cast<VideoDecoder*>(ctx->opaque);
                for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
                    if (*p == dec->hwPixFmt) return *p;
                }
                // FFmpeg can retry without a hardware format after hardware initialization fails
                for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
                    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*p);
                    if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *p;
                }
                return AV_PIX_FMT_NONE;
            };

            return true;
        };

        const QByteArray hwOverride = qgetenv("Z_DECODE_HW");
        const bool largeFrames = static_cast<int64_t>(stream->codecpar->width) * stream->codecpar->height >=
            static_cast<int64_t>(2560) * 1440;
        const bool hardwareHelps = hwOverride.isEmpty()
            ? (logicalCores() < 8 && largeFrames)
            : hwOverride != "0";
        bool hwEnabled = false;
        if (hardwareAllowed && hardwareHelps && !probeOnly) {
            hwEnabled = tryEnableHwAccel(av_hwdevice_find_type_by_name("d3d11va"));
            if (!hwEnabled && codecSupportsHwAccel(codec->id)) {
                hwEnabled = tryEnableHwAccel(av_hwdevice_find_type_by_name("cuda"));
            }
        }

        if (!hwEnabled) {
            hwPixFmt = -1;
        }

        if (avcodec_open2(codecCtx, codec, nullptr) < 0) {
            qWarning() << "FFmpeg: Failed to open video codec";
            return false;
        }

        int pictureWidth = codecCtx->width;
        int pictureHeight = codecCtx->height;
        if (still && pictureWidth >= 2 && pictureHeight >= 2) {
            // photos can be bigger than any video frame. they get shrunk instead of refused
            const double shrink = std::max({1.0, static_cast<double>(pictureWidth) / kMaxDecodedDimension,
                                            static_cast<double>(pictureHeight) / kMaxDecodedDimension,
                                            std::sqrt(static_cast<double>(pictureWidth) * pictureHeight / kMaxDecodedPixels)});
            if (shrink > 1.0) {
                pictureWidth = std::max(2, static_cast<int>(pictureWidth / shrink) & ~1);
                pictureHeight = std::max(2, static_cast<int>(pictureHeight / shrink) & ~1);
            }
            if (!stillOriented) {
                stillTransform = readStillTurnLocked();
                stillOriented = true;
            }
            if (turnSwapsSides(stillTransform)) std::swap(pictureWidth, pictureHeight);
        }
        width = pictureWidth;
        height = pictureHeight;
        const auto* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(stream->codecpar->format));
        alphaPossible = !format || (format->flags & (AV_PIX_FMT_FLAG_ALPHA | AV_PIX_FMT_FLAG_HWACCEL));
        if (width < 2 || height < 2 || width > kMaxDecodedDimension || height > kMaxDecodedDimension ||
            static_cast<size_t>(width) > kMaxDecodedPixels / static_cast<size_t>(height)) {
            qWarning() << "FFmpeg: Video dimensions are unsupported or unsafe:" << width << "x" << height;
            close();
            return false;
        }
        lastDecodedTime = -999.0;
        lastPacketTime = -999.0;
        timeBase = av_q2d(stream->time_base);
        streamStartTime = 0.0;
        if (stream->start_time != AV_NOPTS_VALUE && timeBase > 0.0) {
            streamStartTime = stream->start_time * timeBase;
        }

        fps = av_q2d(stream->avg_frame_rate);
        const double rate = av_q2d(stream->r_frame_rate);
        variableRate = rate > 0 && std::isfinite(rate) && fps > 0 && std::isfinite(fps) &&
                       std::abs(fps - rate) > 0.001 * rate;
        if (fps <= 0.0 || !std::isfinite(fps)) {
            fps = av_q2d(stream->r_frame_rate);
        }
        if (fps <= 0.0 || !std::isfinite(fps)) {
            fps = 30.0;
        }
    }

    const double header = formatCtx->duration != AV_NOPTS_VALUE && formatCtx->duration > 0
        ? formatCtx->duration / static_cast<double>(AV_TIME_BASE) : 0.0;
    duration = still ? 0.0 : header > 0.0 ? header : animationLength;
    stillImage = still;
    rewindToStart = animated;
    pictureStream = videoStreamIndex != -1;

    int audioIndex = -1;
    for (unsigned int i = 0; i < formatCtx->nb_streams; i++) {
        if (formatCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            audioIndex = static_cast<int>(i);
            break;
        }
    }
    audioStreamIndex = audioIndex;

    return true;
}

void VideoDecoder::releaseStreamsLocked() {
    haveInterval = false;
    if (following) av_frame_unref(following);
    if (frame) av_frame_unref(frame);
    if (swFrame) av_frame_unref(swFrame);
    if (packet) av_packet_unref(packet);
    if (datamoshRepeatPacket) av_packet_unref(datamoshRepeatPacket);
    datamoshRepeatPacketsRemaining = 0;
    datamoshBaseKeyframeSeen = false;
    sws_freeContext(swsCtx);
    swsCtx = nullptr;
    colourAppliedTo = nullptr;
    converter = {};
    rgbaScratch = {};
    if (hwDeviceCtx) av_buffer_unref(&hwDeviceCtx);
    if (codecCtx) avcodec_free_context(&codecCtx);
    if (formatCtx) avformat_close_input(&formatCtx);
    // the next frame starts with a seek, like any other jump
    lastDecodedTime = -999.0;
    lastPacketTime = -999.0;
    clearReferenceLocked();
    stillFrame = {};
    stillScale = 0;
    awake.store(false, std::memory_order_release);
}

void VideoDecoder::sleep(int minimumIdleMs) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    if (asleep || openedPath.empty() || !formatCtx) return;
    // it may have been picked up again while the caller was waiting for the lock
    if (minimumIdleMs > 0 && steadyMs() - lastUsed.load(std::memory_order_relaxed) < minimumIdleMs) return;
    releaseStreamsLocked();
    asleep = true;
}

void VideoDecoder::markUsed() {
    lastUsed.store(steadyMs(), std::memory_order_relaxed);
}

void VideoDecoder::warm() {
    std::lock_guard<std::mutex> lock(decodeMutex);
    if (!asleep || openedPath.empty()) return;
    lastUsed.store(steadyMs(), std::memory_order_relaxed);
    wakeLocked();
}

bool VideoDecoder::wakeLocked() {
    // one attempt. a source that has gone missing fails every decode after this without touching the disk again
    asleep = false;
    const int videoStream = videoStreamIndex;
    if (!openStreams(false)) {
        releaseStreamsLocked();
        // still a video source, just one with nothing behind it. -1 would make it look
        // like an audio only file, and those decode to black instead of failing
        videoStreamIndex = videoStream;
        return false;
    }
    awake.store(true, std::memory_order_release);
    return true;
}

bool VideoDecoder::probeFile(const std::string& filePath, bool allowHardwareAcceleration) {
    close();
    if (!allocateWorkingBuffers()) return false;
    openedPath = filePath;
    hardwareAllowed = allowHardwareAcceleration;
    if (!openStreams(true)) {
        close();
        return false;
    }
    std::lock_guard<std::mutex> lock(decodeMutex);
    releaseStreamsLocked();
    asleep = true;
    return true;
}

std::shared_ptr<VideoDecoder> VideoDecoder::cloneAsleep(bool allowHardwareAcceleration) const {
    if (openedPath.empty()) return nullptr;
    auto clone = std::make_shared<VideoDecoder>();
    clone->openedPath = openedPath;
    clone->hardwareAllowed = allowHardwareAcceleration;
    clone->videoStreamIndex = videoStreamIndex;
    clone->audioStreamIndex = audioStreamIndex;
    clone->duration = duration;
    clone->width = width;
    clone->height = height;
    clone->alphaPossible.store(alphaPossible.load(std::memory_order_relaxed), std::memory_order_relaxed);
    clone->fps = fps;
    clone->variableRate = variableRate;
    clone->packetEdits = packetEdits;
    clone->stillImage = stillImage.load();
    clone->pictureStream = pictureStream.load();
    clone->stillTransform = stillTransform;
    clone->stillOriented = stillOriented;
    clone->rewindToStart = rewindToStart.load();
    clone->timeBase = timeBase;
    clone->streamStartTime = streamStartTime;
    clone->requestedQualityScale.store(requestedQualityScale.load(std::memory_order_acquire), std::memory_order_release);
    clone->converterThreads = converterThreads;
    clone->asleep = true;
    return clone;
}

bool VideoDecoder::allocateWorkingBuffers() {
    if (!packet) packet = av_packet_alloc();
    if (!datamoshRepeatPacket) datamoshRepeatPacket = av_packet_alloc();
    if (!frame) frame = av_frame_alloc();
    if (!swFrame) swFrame = av_frame_alloc();
    if (packet && datamoshRepeatPacket && frame && swFrame) return true;
    qWarning() << "FFmpeg: Failed to allocate decoder working frames/buffers";
    return false;
}

bool VideoDecoder::openFile(const std::string& filePath, bool preloadAudio, bool allowHardwareAcceleration) {
    close();
    if (!allocateWorkingBuffers()) return false;

    hwPixFmt = -1;
    duration = 0.0;
    width = 0;
    height = 0;
    fps = 0.0;
    timeBase = 0.0;
    streamStartTime = 0.0;
    lastDecodedTime = -999.0;
    lastPacketTime = -999.0;
    datamoshBaseKeyframeSeen = false;
    datamoshRepeatPacketsRemaining = 0;
    av_packet_unref(datamoshRepeatPacket);
    clearReferenceLocked();

    openedPath = filePath;
    hardwareAllowed = allowHardwareAcceleration;
    if (!openStreams(false)) {
        openedPath.clear();
        return false;
    }
    awake.store(true, std::memory_order_release);

    if (preloadAudio && audioStreamIndex != -1) {
        const double maximumPreloadSeconds = static_cast<double>(kMaxPreloadedAudioSamples) / (44100.0 * 2.0);
        if (duration > maximumPreloadSeconds) {
            audioPreloadSkipped = true;
            qWarning() << "Audio preload skipped for" << QString::fromStdString(filePath)
                       << "to keep memory bounded for a long clip.";
        } else {
            preDecodeAudio(filePath);
        }
    }

    return true;
}

std::unique_ptr<VideoDecoder> VideoDecoder::openPreviewShadow() const {
    if (openedPath.empty()) return {};
    auto shadow = std::make_unique<VideoDecoder>();
    if (!shadow->openFile(openedPath, false)) return {};
    shadow->setPlaybackQuality(requestedQualityScale.load(std::memory_order_acquire));
    return shadow;
}

void VideoDecoder::preDecodeAudio(const std::string& filePath) {
    std::unique_lock<std::recursive_mutex> openLock(FFmpegLock::openMutex());
    AVFormatContext* aFormatCtx = nullptr;
    if (avformat_open_input(&aFormatCtx, filePath.c_str(), nullptr, nullptr) != 0) return;

    struct AudioPredecodeGuard {
        AVFormatContext*& fCtx;
        AVCodecContext* aCodecCtx = nullptr;
        SwrContext* swrCtx = nullptr;
        AVPacket* audioPacket = nullptr;
        AVFrame* audioFrame = nullptr;
        ~AudioPredecodeGuard() {
            if (audioPacket) av_packet_free(&audioPacket);
            if (audioFrame) av_frame_free(&audioFrame);
            if (swrCtx) swr_free(&swrCtx);
            if (aCodecCtx) avcodec_free_context(&aCodecCtx);
            if (fCtx) { avformat_close_input(&fCtx); fCtx = nullptr; }
        }
    } guard{aFormatCtx};

    if (avformat_find_stream_info(aFormatCtx, nullptr) < 0) {
        return;
    }

    int aStreamIndex = -1;
    const AVCodec* aCodec = nullptr;
    for (unsigned int i = 0; i < aFormatCtx->nb_streams; i++) {
        if (aFormatCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            aStreamIndex = i;
            aCodec = avcodec_find_decoder(aFormatCtx->streams[i]->codecpar->codec_id);
            break;
        }
    }

    if (aStreamIndex == -1 || !aCodec) {
        return;
    }

    guard.aCodecCtx = avcodec_alloc_context3(aCodec);
    if (!guard.aCodecCtx) return;
    if (avcodec_parameters_to_context(guard.aCodecCtx, aFormatCtx->streams[aStreamIndex]->codecpar) < 0) return;
    if (avcodec_open2(guard.aCodecCtx, aCodec, nullptr) < 0) {
        return;
    }
    openLock.unlock();

    guard.audioPacket = av_packet_alloc();
    guard.audioFrame = av_frame_alloc();
    if (!guard.audioPacket || !guard.audioFrame) return;

    AVChannelLayout stereoLayout = AV_CHANNEL_LAYOUT_STEREO;
    if (swr_alloc_set_opts2(
            &guard.swrCtx,
            &stereoLayout, AV_SAMPLE_FMT_FLT, 44100,
            &guard.aCodecCtx->ch_layout, guard.aCodecCtx->sample_fmt, guard.aCodecCtx->sample_rate,
            0, nullptr) < 0 || !guard.swrCtx || swr_init(guard.swrCtx) < 0) {
        qWarning() << "FFmpeg: Failed to initialize audio resampler for predecode.";
        return;
    }

    while (!audioPreloadSkipped && av_read_frame(aFormatCtx, guard.audioPacket) >= 0) {
        if (guard.audioPacket->stream_index == aStreamIndex) {
            if (avcodec_send_packet(guard.aCodecCtx, guard.audioPacket) == 0) {
                while (avcodec_receive_frame(guard.aCodecCtx, guard.audioFrame) == 0) {
                    int maxOutSamples = swr_get_out_samples(guard.swrCtx, guard.audioFrame->nb_samples);
                    if (maxOutSamples > 0 && maxOutSamples <= kMaxResampleFrameSamples) {
                        const size_t availableSamples = kMaxPreloadedAudioSamples - audioSamples.size();
                        const int outputCapacity = static_cast<int>(std::min<size_t>(maxOutSamples, availableSamples / 2));
                        if (outputCapacity <= 0) {
                            audioPreloadSkipped = true;
                            audioSamples.clear();
                            qWarning() << "Audio preload reached its memory limit; audio was skipped.";
                            break;
                        }
                        std::vector<float> resampled(static_cast<size_t>(outputCapacity) * 2);
                        uint8_t* outData[1] = { reinterpret_cast<uint8_t*>(resampled.data()) };

                        int converted = swr_convert(
                            guard.swrCtx,
                            outData, outputCapacity,
                            (const uint8_t**)guard.audioFrame->data, guard.audioFrame->nb_samples
                        );

                        if (converted > 0) {
                            audioSamples.insert(audioSamples.end(), resampled.begin(), resampled.begin() + converted * 2);
                        }
                    } else if (maxOutSamples > kMaxResampleFrameSamples) {
                        audioPreloadSkipped = true;
                        audioSamples.clear();
                        qWarning() << "Audio frame is too large to preload safely; audio was skipped.";
                        break;
                    }
                }
            }
        }
        av_packet_unref(guard.audioPacket);
    }

    if (formatCtx) {
        av_seek_frame(formatCtx, -1, 0, AVSEEK_FLAG_BACKWARD);
    }
    if (codecCtx) avcodec_flush_buffers(codecCtx);
}

void VideoDecoder::close() {
    openedPath.clear();
    asleep = false;
    awake.store(false, std::memory_order_release);
    indexedScan = false;
    variableRate = false;
    haveInterval = false;
    av_frame_free(&following);
    if (frame) {
        av_frame_free(&frame);
        frame = nullptr;
    }
    if (swFrame) {
        av_frame_free(&swFrame);
        swFrame = nullptr;
    }
    if (packet) {
        av_packet_free(&packet);
        packet = nullptr;
    }
    if (datamoshRepeatPacket) {
        av_packet_free(&datamoshRepeatPacket);
        datamoshRepeatPacket = nullptr;
    }
    audioStreamIndex = -1;
    {
        std::lock_guard<std::mutex> lock(audioShareMutex);
        audioShared.reset();
        audioSamples.clear();
    }
    audioPreloadSkipped = false;

    if (swsCtx) {
        sws_freeContext(swsCtx);
        swsCtx = nullptr;
        colourAppliedTo = nullptr;
    }
    converter = {};
    av_frame_free(&convertTarget);
    rgbaScratch = {};
    if (hwDeviceCtx) {
        av_buffer_unref(&hwDeviceCtx);
        hwDeviceCtx = nullptr;
    }
    if (codecCtx) {
        avcodec_free_context(&codecCtx);
        codecCtx = nullptr;
    }
    if (formatCtx) {
        avformat_close_input(&formatCtx);
        formatCtx = nullptr;
    }
    videoStreamIndex = -1;
    hwPixFmt = -1;
    duration = 0.0;
    width = 0;
    height = 0;
    fps = 0.0;
    timeBase = 0.0;
    streamStartTime = 0.0;
    lastDecodedTime = -999.0;
    lastPacketTime = -999.0;
    datamoshBaseKeyframeSeen = false;
    datamoshRepeatPacketsRemaining = 0;
    clearReferenceLocked();
    colourLogged = false;
    colourAppliedTo = nullptr;
    stillImage = false;
    pictureStream = false;
    stillTransform = 0;
    stillOriented = false;
    stillFrame = {};
    stillScale = 0;
    rewindToStart = false;
}

bool VideoDecoder::rewindLocked() {
    if (!formatCtx || !codecCtx || videoStreamIndex == -1) return false;
    const AVStream* stream = formatCtx->streams[videoStreamIndex];
    const int64_t first = stream->start_time != AV_NOPTS_VALUE ? stream->start_time : 0;
    if (av_seek_frame(formatCtx, videoStreamIndex, first, AVSEEK_FLAG_BACKWARD) >= 0 ||
        avformat_seek_file(formatCtx, videoStreamIndex, INT64_MIN, first, first, 0) >= 0) {
        avcodec_flush_buffers(codecCtx);
        lastPacketTime = -999.0;
        return true;
    }
    // some picture demuxers cant seek at all. opening the file again lands on the first frame too
    releaseStreamsLocked();
    return wakeLocked();
}

int VideoDecoder::readStillTurnLocked() {
    // the orientation comes with the decoded frame, not the stream, so this reads the picture once
    int turn = kTurnNone;
    for (int packets = 0; packets < 256; ++packets) {
        const int read = av_read_frame(formatCtx, packet);
        if (read >= 0 && packet->stream_index != videoStreamIndex) {
            av_packet_unref(packet);
            continue;
        }
        avcodec_send_packet(codecCtx, read >= 0 ? packet : nullptr);
        if (read >= 0) av_packet_unref(packet);
        if (avcodec_receive_frame(codecCtx, frame) >= 0) {
            turn = stillTurnOf(frame);
            av_frame_unref(frame);
            break;
        }
        if (read < 0) break;
    }
    avcodec_flush_buffers(codecCtx);
    return turn;
}

void VideoDecoder::orientStill(DecodedVideoFrame& picture) const {
    if (stillTransform == kTurnNone || picture.width <= 0 || picture.height <= 0) return;
    picture.rgbData = turnPlane(picture.rgbData, picture.width, picture.height, 3, stillTransform);
    if (!picture.alphaData.empty()) picture.alphaData = turnPlane(picture.alphaData, picture.width, picture.height, 1, stillTransform);
    if (!picture.baseRgb.empty()) picture.baseRgb = turnPlane(picture.baseRgb, picture.width, picture.height, 3, stillTransform);
    if (turnSwapsSides(stillTransform)) std::swap(picture.width, picture.height);
}

bool VideoDecoder::decodeStillLocked(DecodedVideoFrame& out) {
    if (stillScale != playbackQualityScale || stillFrame.rgbData.empty()) {
        // every decode starts from the top of the file: the probe or an earlier size already read it
        if (!rewindLocked()) return false;
        stillFrame = {};
        stillScale = 0;
        bool decoded = false;
        for (int packets = 0; packets < 256 && !decoded; ++packets) {
            const int read = av_read_frame(formatCtx, packet);
            if (read >= 0 && packet->stream_index != videoStreamIndex) {
                av_packet_unref(packet);
                continue;
            }
            avcodec_send_packet(codecCtx, read >= 0 ? packet : nullptr);
            if (read >= 0) av_packet_unref(packet);
            if (avcodec_receive_frame(codecCtx, frame) >= 0) decoded = true;
            else if (read < 0) break;
        }
        if (!decoded) return false;
        const bool converted = convertFrame(frame, 0.0, stillFrame);
        av_frame_unref(frame);
        if (!converted) return false;
        orientStill(stillFrame);
        // one picture for every time from here on, so the frame cache never asks again
        stillFrame.timestamp = 0.0;
        stillFrame.presentationEnd = std::numeric_limits<double>::infinity();
        stillScale = playbackQualityScale;
    }
    out = stillFrame;
    return true;
}

bool VideoDecoder::seekTo(double timestamp) {
    if (!formatCtx || videoStreamIndex == -1) return false;
    if (rewindToStart) return rewindLocked();
    if (timeBase <= 0.0) return false;

    const double seekSeconds = std::max(0.0, timestamp + streamStartTime);
    int64_t seekTarget = static_cast<int64_t>(seekSeconds / timeBase);

    if (av_seek_frame(formatCtx, videoStreamIndex, seekTarget, AVSEEK_FLAG_BACKWARD) < 0) {
        if (avformat_seek_file(formatCtx, videoStreamIndex, INT64_MIN, seekTarget, seekTarget, 0) < 0) {
            return false;
        }
    }

    avcodec_flush_buffers(codecCtx);
    lastPacketTime = -999.0;
    datamoshBaseKeyframeSeen = false;
    datamoshRepeatPacketsRemaining = 0;
    if (datamoshRepeatPacket) av_packet_unref(datamoshRepeatPacket);
    return true;
}

std::shared_ptr<const std::vector<float>> VideoDecoder::sharedAudioSamples() {
    std::lock_guard<std::mutex> lock(audioShareMutex);
    if (!audioShared) audioShared = std::make_shared<const std::vector<float>>(audioSamples);
    return audioShared;
}

bool VideoDecoder::indexFrames(double start, double end, std::vector<double>& times,
                               const std::function<bool()>& cancelled) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    times.clear();
    if (asleep && !wakeLocked()) return false;
    if (stillImage) {
        // the same picture all the way through
        times.push_back(start);
        return start < end;
    }
    if (!codecCtx || !sequentialScan || videoStreamIndex < 0 || !seekTo(start)) return false;
    lastDecodedTime = -999.0;
    clearReferenceLocked();
    indexedScan = true;
    bool finished = false;
    while (!finished) {
        if (cancelled && cancelled()) return false;
        const int read = av_read_frame(formatCtx, packet);
        if (read < 0 && read != AVERROR_EOF) return false;
        if (read >= 0 && packet->stream_index != videoStreamIndex) {
            av_packet_unref(packet);
            continue;
        }
        const int sent = avcodec_send_packet(codecCtx, read < 0 ? nullptr : packet);
        av_packet_unref(packet);
        if (sent < 0) return false;
        for (;;) {
            const int got = avcodec_receive_frame(codecCtx, frame);
            if (got == AVERROR_EOF || got == AVERROR(EAGAIN)) break;
            if (got < 0) return false;
            const auto pts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
            if (pts == AV_NOPTS_VALUE) return false;
            const double t = pts * timeBase - streamStartTime;
            if (t >= end - 1e-8) { finished = true; break; }
            if (t < start - 1e-8) continue;
            // never collapse duplicate/ambiguous presentation timestamps
            if (!times.empty() && t <= times.back()) return false;
            times.push_back(t);
        }
        if (read < 0) break;
    }
    return !times.empty();
}

double VideoDecoder::frameBefore(double exclusiveEnd) const {
    if (stillImage) return 0.0;
    // a reverse sample ends at this boundary, unlike a forward sample which
    // starts there. nominal-rate lookups must also clear the cache's pts slack
    if (!(exclusiveEnd > 0.0)) return 0.0;
    if (variableRate || !(fps > 0.0)) return std::max(0.0, exclusiveEnd - 1e-8);
    const double frames = std::ceil(exclusiveEnd * fps - 1e-8);
    return std::max(0.0, (frames - 1.0) / fps);
}

bool VideoDecoder::canDecodeWithoutSeek(double timestamp) const {
    std::lock_guard<std::mutex> lock(decodeMutex);
    if (stillImage) return true;
    // mirrors the needSeek test in decodeFrameAt (the reference-frame
    // shortcut for cpu effects aside)
    const double frameDur = (fps > 0.0) ? (1.0 / fps) : 0.033333;
    return lastDecodedTime >= 0.0 && timestamp >= lastDecodedTime + frameDur - 0.0005 &&
        timestamp < lastDecodedTime + 0.5;
}

bool VideoDecoder::decodeFrameAt(double timestamp, DecodedVideoFrame& outFrame,
                                 const std::function<bool()>& cancelled) {
    std::lock_guard<std::mutex> decodeLock(decodeMutex);
    applyRequestedQualityLocked();
    endOfStream = false;
    outFrame.presentationEnd = -1.0;

    if (videoStreamIndex == -1) {
        outFrame.timestamp = timestamp;
        outFrame.width = 1280 / playbackQualityScale;
        outFrame.height = 720 / playbackQualityScale;
        outFrame.rgbData.assign(outFrame.width * outFrame.height * 3, 0);
        outFrame.baseRgb.clear();
        outFrame.alphaData.clear();
        outFrame.hasAlpha = false;
        return true;
    }

    lastUsed.store(steadyMs(), std::memory_order_relaxed);
    if (asleep && !wakeLocked()) return false;
    if (!formatCtx || !codecCtx) return false;
    if (stillImage) return decodeStillLocked(outFrame);

    if (variableRate && !indexedScan && !sequentialScan && !datamoshEnabled && canUseAsyncFrameCache()) {
        return decodeInterval(std::max(0.0, timestamp), outFrame, cancelled);
    }
    if (haveInterval) {
        haveInterval = false;
        av_frame_unref(following);
        lastDecodedTime = -999.0;
    }

    // vfr headers may underreport the final presentation time. do not clamp
    // a position verified by decoded pts to an earlier nominal duration
    if (!indexedScan) timestamp = std::clamp(timestamp, 0.0, duration);

    const double frameDur = (fps > 0.0) ? (1.0 / fps) : 0.033333;

    if (lastDecodedTime >= 0.0 && !referenceFrameRgb.empty()) {
        if (timestamp >= (lastDecodedTime - 0.0005) && timestamp < (lastDecodedTime + frameDur - 0.0005)) {
            copyReferenceLocked(outFrame);
            return true;
        }
    }

    // repeating a frame needs a seek: a forward read would return its successor
    bool needSeek = (lastDecodedTime < 0.0) ||
        (indexedScan ? timestamp <= lastDecodedTime : timestamp < lastDecodedTime + frameDur - 0.0005) ||
        (timestamp >= lastDecodedTime + (sequentialScan ? 1.25 : 0.5));

    if (needSeek) {
        // start in the preceding gop so dropping the target keyframe leaves a valid reference
        const double seekTimestamp = datamoshEnabled && iFrameDropProb >= 0.5
            ? std::max(0.0, timestamp - 2.0)
            : timestamp;
        if (!seekTo(seekTimestamp)) {
            return false;
        }
        lastDecodedTime = -999.0;
        lastPacketTime = -999.0;
        clearReferenceLocked();
    }

    int maxPackets = 20000;
    while (maxPackets-- > 0) {
        if (cancelled && cancelled()) {
            // skipped frames leave the saved reference behind the decoder position
            clearReferenceLocked();
            return false;
        }
        bool isRepeatedDatamoshPacket = false;
        int readRet = 0;
        if (datamoshEnabled && datamoshRepeatPacketsRemaining > 0 && datamoshRepeatPacket && datamoshRepeatPacket->buf) {
            av_packet_unref(packet);
            if (av_packet_ref(packet, datamoshRepeatPacket) < 0) {
                datamoshRepeatPacketsRemaining = 0;
                av_packet_unref(datamoshRepeatPacket);
                continue;
            }
            --datamoshRepeatPacketsRemaining;
            isRepeatedDatamoshPacket = true;
            if (datamoshRepeatPacketsRemaining == 0) av_packet_unref(datamoshRepeatPacket);
        } else {
            readRet = av_read_frame(formatCtx, packet);
        }
        if (readRet < 0) {
            avcodec_send_packet(codecCtx, nullptr);
        } else if (packet->stream_index == videoStreamIndex) {
            if (packet->pts != AV_NOPTS_VALUE) {
                lastPacketTime = packet->pts * timeBase - streamStartTime;
            } else if (packet->dts != AV_NOPTS_VALUE) {
                lastPacketTime = packet->dts * timeBase - streamStartTime;
            }

            const bool isKeyframe = (packet->flags & AV_PKT_FLAG_KEY) != 0;
            bool dropPacket = false;
            if (datamoshEnabled && !isRepeatedDatamoshPacket) {
                if (isKeyframe) {
                    // keep the first keyframe after seeking to seed prediction
                    if (datamoshBaseKeyframeSeen) {
                        dropPacket = iFrameDropProb >= 0.5;
                    } else {
                        datamoshBaseKeyframeSeen = true;
                    }
                } else {
                    dropPacket = pFrameDropProb > 0.0 &&
                        datamoshPacketSample(packet, 0x50ULL) < pFrameDropProb;
                    if (!dropPacket && pFrameDuplicateProb > 0.0 &&
                        datamoshPacketSample(packet, 0xD00DULL) < pFrameDuplicateProb &&
                        pFrameDuplicateCount > 1 && datamoshRepeatPacket) {
                        av_packet_unref(datamoshRepeatPacket);
                        if (av_packet_ref(datamoshRepeatPacket, packet) >= 0) {
                            datamoshRepeatPacketsRemaining = pFrameDuplicateCount - 1;
                        }
                    }
                }
            }

            if (!dropPacket) {
                avcodec_send_packet(codecCtx, packet);
            }
            av_packet_unref(packet);
        } else {
            av_packet_unref(packet);
            continue;
        }

        while (avcodec_receive_frame(codecCtx, frame) >= 0) {
            // read pts from the coded frame before hw transfer — sw frames can lose timestamps
            int64_t pts = frame->best_effort_timestamp;
            if (pts == AV_NOPTS_VALUE) {
                pts = frame->pts;
            }
            if (pts == AV_NOPTS_VALUE) {
                pts = frame->pkt_dts;
            }

            AVFrame* activeFrame = frame;
            if (frame->format == hwPixFmt) {
                av_frame_unref(swFrame);
                if (av_hwframe_transfer_data(swFrame, frame, 0) < 0) {
                    continue;
                }
                av_frame_copy_props(swFrame, frame);
                activeFrame = swFrame;
            }

            bool hasValidPts = (pts != AV_NOPTS_VALUE);
            double framePts = 0.0;
            if (hasValidPts) {
                framePts = pts * timeBase - streamStartTime;
            } else if (lastPacketTime >= 0.0) {
                framePts = lastPacketTime;
                hasValidPts = true;
            } else if (lastDecodedTime >= 0.0) {
                framePts = lastDecodedTime + frameDur;
                hasValidPts = true;
            } else {
                // after a seek with no timing info, keep decoding until we get a usable timestamp
                continue;
            }

            // skip frames that end at or before the requested time (still before the cut/target)
            if (indexedScan ? framePts < timestamp - 1e-8 :
                (framePts + frameDur <= timestamp + 0.0001 && framePts < timestamp - 0.0005)) {
                lastDecodedTime = framePts;
                continue;
            }

            return convertFrame(activeFrame, framePts, outFrame);
        }

        if (readRet < 0) {
            // container duration can extend past the last displayable frame
            endOfStream = true;
            break;
        }
    }

    if (!referenceFrameRgb.empty() && lastDecodedTime >= timestamp - frameDur) {
        copyReferenceLocked(outFrame);
        return true;
    }

    return false;
}

bool VideoDecoder::decodeInterval(double time, DecodedVideoFrame& out, const std::function<bool()>& cancelled) {
    constexpr double epsilon = 1e-9;
    if (!following) following = av_frame_alloc();
    if (!following || (cancelled && cancelled())) return false;
    const auto ptsOf = [&](const AVFrame* picture) {
        const auto pts = picture->best_effort_timestamp != AV_NOPTS_VALUE ? picture->best_effort_timestamp : picture->pts;
        return pts == AV_NOPTS_VALUE ? std::numeric_limits<double>::quiet_NaN() : pts * timeBase - streamStartTime;
    };
    auto receive = [&](AVFrame* dest) -> int {
        for (int packets = 0; packets < 20000; ++packets) {
            if (cancelled && cancelled()) return AVERROR_EXIT;
            const int result = avcodec_receive_frame(codecCtx, dest);
            if (result != AVERROR(EAGAIN)) return result;
            const int read = av_read_frame(formatCtx, packet);
            if (read == AVERROR_EOF) {
                const int sent = avcodec_send_packet(codecCtx, nullptr);
                if (sent < 0 && sent != AVERROR_EOF) return sent;
            } else if (read < 0) {
                return read;
            } else {
                const int sent = packet->stream_index == videoStreamIndex ? avcodec_send_packet(codecCtx, packet) : 0;
                av_packet_unref(packet);
                if (sent < 0) return sent;
            }
        }
        return AVERROR_INVALIDDATA;
    };

    const bool seek = !haveInterval || time < lastDecodedTime - epsilon || time >= intervalEnd + 0.5;
    if (seek || time >= intervalEnd - epsilon) {
        haveInterval = false;
        if (seek) {
            av_frame_unref(following);
            if (!seekTo(time) || receive(frame) != 0) return false;
        } else if (following->buf[0]) {
            av_frame_unref(frame);
            av_frame_move_ref(frame, following);
        } else {
            endOfStream = true;
            return false;
        }
        // compare in presentation order. packet durations can follow dts rather than pts with B frames
        for (;;) {
            const double start = ptsOf(frame);
            if (!std::isfinite(start) || start > time + epsilon) return false;
            const int result = receive(following);
            if (result == AVERROR_EOF) {
#if LIBAVUTIL_VERSION_MAJOR >= 58
                const double tail = frame->duration * timeBase;
#else
                const double tail = frame->pkt_duration * timeBase;
#endif
                intervalEnd = start + (tail > 0 ? tail : 1.0 / fps);
                if (time >= intervalEnd - epsilon) {
                    endOfStream = true;
                    return false;
                }
            } else if (result == 0) {
                intervalEnd = ptsOf(following);
                if (!std::isfinite(intervalEnd)) return false;
                if (time >= intervalEnd - epsilon) {
                    av_frame_unref(frame);
                    av_frame_move_ref(frame, following);
                    continue;
                }
            } else {
                return false;
            }
            lastDecodedTime = start;
            haveInterval = true;
            break;
        }
    }
    if (cancelled && cancelled()) return false;
    AVFrame* pixels = frame;
    if (frame->format == hwPixFmt) {
        av_frame_unref(swFrame);
        if (av_hwframe_transfer_data(swFrame, frame, 0) < 0) return false;
        av_frame_copy_props(swFrame, frame);
        pixels = swFrame;
    }
    out.presentationEnd = intervalEnd;
    return convertFrame(pixels, lastDecodedTime, out);
}

bool VideoDecoder::prepareConverter(const AVFrame* source, int outWidth, int outHeight, int format) {
    // size the converter from the frame itself. streams can change resolution midway
    // slice threads lose to their own wakeups on small pictures
    const bool large = static_cast<int64_t>(source->width) * source->height >= 640 * 360;
    const ConverterSetup wanted{source->width, source->height, source->format, outWidth, outHeight, format,
                                large ? converterThreads : 1};
    if (swsCtx && converter == wanted) return true;
    sws_freeContext(swsCtx);
    // a new context can land on the old address, so forget what was applied to it
    colourAppliedTo = nullptr;
    converter = {};
    swsCtx = sws_alloc_context();
    if (!swsCtx) return false;
    av_opt_set_int(swsCtx, "srcw", wanted.sourceWidth, 0);
    av_opt_set_int(swsCtx, "srch", wanted.sourceHeight, 0);
    av_opt_set_int(swsCtx, "src_format", wanted.sourceFormat, 0);
    av_opt_set_int(swsCtx, "dstw", wanted.width, 0);
    av_opt_set_int(swsCtx, "dsth", wanted.height, 0);
    av_opt_set_int(swsCtx, "dst_format", wanted.format, 0);
    av_opt_set_int(swsCtx, "sws_flags", SWS_BILINEAR, 0);
    if (wanted.threads > 1) av_opt_set_int(swsCtx, "threads", wanted.threads, 0);
    if (sws_init_context(swsCtx, nullptr, nullptr) < 0) {
        sws_freeContext(swsCtx);
        swsCtx = nullptr;
        return false;
    }
    converter = wanted;
    return true;
}

bool VideoDecoder::convertPixels(const AVFrame* source, uint8_t* pixels, int bytesPerPixel) {
    const int stride = converter.width * bytesPerPixel;
    // rows are written bottom up, the way opengl reads them
    uint8_t* lastRow = pixels + static_cast<size_t>(stride) * (converter.height - 1);
#if Z_SWS_SLICE_THREADS
    if (converter.threads > 1) {
        if (!convertTarget) convertTarget = av_frame_alloc();
        if (!convertTarget) return false;
        // swscale wants a refcounted target. wrap our buffer instead of letting it allocate one
        convertTarget->buf[0] = av_buffer_create(pixels, static_cast<size_t>(stride) * converter.height,
                                                 [](void*, uint8_t*) {}, nullptr, 0);
        if (!convertTarget->buf[0]) return false;
        convertTarget->format = converter.format;
        convertTarget->width = converter.width;
        convertTarget->height = converter.height;
        convertTarget->data[0] = lastRow;
        convertTarget->linesize[0] = -stride;
        const int result = sws_scale_frame(swsCtx, convertTarget, source);
        av_frame_unref(convertTarget);
        return result >= 0;
    }
#endif
    uint8_t* dest[4] = { lastRow, nullptr, nullptr, nullptr };
    int linesize[4] = { -stride, 0, 0, 0 };
    return sws_scale(swsCtx, source->data, source->linesize, 0, source->height, dest, linesize) == converter.height;
}

bool VideoDecoder::convertFrame(AVFrame* activeFrame, double framePts, DecodedVideoFrame& outFrame) {
    // a still that needs turning is converted the way it was stored and turned afterwards
    const bool turned = stillImage && turnSwapsSides(stillTransform);
    const int pictureWidth = turned ? height : width;
    const int pictureHeight = turned ? width : height;
    int outWidth = std::max(2, ((pictureWidth / playbackQualityScale) / 2) * 2);
    int outHeight = std::max(2, ((pictureHeight / playbackQualityScale) / 2) * 2);
    if (static_cast<size_t>(outWidth) > kMaxDecodedPixels / static_cast<size_t>(outHeight)) {
        qWarning() << "FFmpeg: Scaled frame is too large to decode safely.";
        return false;
    }

    const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(
        static_cast<AVPixelFormat>(activeFrame->format));
    const bool sourceHasAlpha = descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_ALPHA);
    if (sourceHasAlpha) alphaPossible.store(true, std::memory_order_relaxed);

    const AVPixelFormat targetFmt = sourceHasAlpha ? AV_PIX_FMT_RGBA : AV_PIX_FMT_RGB24;
    if (activeFrame->width <= 0 || activeFrame->height <= 0 ||
        !prepareConverter(activeFrame, outWidth, outHeight, targetFmt)) {
        qWarning() << "FFmpeg could not create the colour converter.";
        return false;
    }
    applyColourInterpretation(activeFrame);
    outFrame.timestamp = framePts;
    outFrame.width = outWidth;
    outFrame.height = outHeight;
    outFrame.hasAlpha = sourceHasAlpha;
    outFrame.alphaData.clear();

    const size_t totalPixels = static_cast<size_t>(outWidth) * static_cast<size_t>(outHeight);
    // take a spare instead of growing in place. resize would zero and fault in every page first
    if (outFrame.rgbData.size() != totalPixels * 3) {
        FramePool::release(std::move(outFrame.rgbData));
        outFrame.rgbData = FramePool::acquire(totalPixels * 3);
    }
    if (sourceHasAlpha) {
        rgbaScratch.resize(totalPixels * 4);
        if (!convertPixels(activeFrame, rgbaScratch.data(), 4)) {
            qWarning() << "FFmpeg did not return a complete picture.";
            return false;
        }
        outFrame.alphaData.resize(totalPixels);
        const uint8_t* rgba = rgbaScratch.data();
        uint8_t* rgb = outFrame.rgbData.data();
        uint8_t* alpha = outFrame.alphaData.data();
        for (size_t i = 0; i < totalPixels; ++i) {
            rgb[i * 3 + 0] = rgba[i * 4 + 0];
            rgb[i * 3 + 1] = rgba[i * 4 + 1];
            rgb[i * 3 + 2] = rgba[i * 4 + 2];
            alpha[i] = rgba[i * 4 + 3];
        }
    } else if (!convertPixels(activeFrame, outFrame.rgbData.data(), 3)) {
        qWarning() << "FFmpeg did not return a complete picture.";
        return false;
    }

    if (captureBase && opticalSmearEnabled) outFrame.baseRgb = outFrame.rgbData;
    else outFrame.baseRgb.clear();
    if (opticalSmearEnabled) {
        if (!referenceFrameRgb.empty()) {
            CpuEffects::blendWithPreviousFrame(outFrame.rgbData, referenceFrameRgb, mergeStrength,
                                               smearStrength, bleedStrength, lumaStrength);
        }
        referenceWidth = outWidth;
        referenceHeight = outHeight;
        referenceSourceRgb = outFrame.baseRgb;
        referenceFrameRgb = outFrame.rgbData;
        referenceFrameAlpha = outFrame.alphaData;
        referenceFrameHasAlpha = outFrame.hasAlpha;
    }
    lastDecodedTime = framePts;
    return true;
}

std::string VideoDecoder::colourDescription() const {
    std::lock_guard<std::mutex> lock(decodeMutex);
    return colourLogged ? colour.describe() : std::string();
}

void VideoDecoder::applyColourInterpretation(const AVFrame* source) {
    // frame tags win; the codec context fills in what a frame leaves unset
    const AVColorSpace colorspace = source->colorspace != AVCOL_SPC_UNSPECIFIED
        ? source->colorspace : codecCtx->colorspace;
    const AVColorRange range = source->color_range != AVCOL_RANGE_UNSPECIFIED
        ? source->color_range : codecCtx->color_range;
    const AVColorTransferCharacteristic transfer = source->color_trc != AVCOL_TRC_UNSPECIFIED
        ? source->color_trc : codecCtx->color_trc;
    colour = ColourSpace::interpret(colorspace, range, transfer,
        static_cast<AVPixelFormat>(source->format), width, height);
    if (!colourLogged) {
        colourLogged = true;
        qInfo().noquote() << "[VideoDecoder] Colour:" << QString::fromStdString(colour.describe());
        if (colour.unsupportedTransfer) {
            qWarning() << "[VideoDecoder] HDR transfer (PQ/HLG) is displayed and exported without tone mapping.";
        }
    }
    if (colour.isRgbSource) return;
    const int fullRange = colour.fullRange ? 1 : 0;
    if (swsCtx == colourAppliedTo && colour.swsColorspace == colourAppliedColorspace &&
        fullRange == colourAppliedFullRange) {
        return;
    }
    // output is full-range rgb; brightness/contrast/saturation neutral
    const int result = sws_setColorspaceDetails(swsCtx, sws_getCoefficients(colour.swsColorspace), fullRange,
        sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    if (result < 0) {
        qWarning() << "[VideoDecoder] Could not apply the source colour matrix; using libswscale defaults.";
    }
    colourAppliedTo = swsCtx;
    colourAppliedColorspace = colour.swsColorspace;
    colourAppliedFullRange = fullRange;
}
