#include "videodecoder.h"
#include "engine/ffmpeglock.h"
#include <thread>
#include "cpueffects.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <QDebug>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

#ifndef AV_CH_LAYOUT_MONO
#define AV_CH_LAYOUT_MONO 0x0000000000000004ULL
#endif
#ifndef AV_CH_LAYOUT_STEREO
#define AV_CH_LAYOUT_STEREO 0x0000000000000003ULL
#endif

namespace {
constexpr int kMaxDecodedDimension = 8192;
constexpr size_t kMaxDecodedPixels = 33'177'600; // 8K UHD; reject corrupt dimensions before allocation.
constexpr size_t kMaxPreloadedAudioBytes = 128 * 1024 * 1024;
constexpr size_t kMaxPreloadedAudioSamples = kMaxPreloadedAudioBytes / sizeof(float);
constexpr int kMaxResampleFrameSamples = 262'144;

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
        hasReferenceFrame = false;
        referenceFrameRgb.clear();
        referenceFrameAlpha.clear();
        referenceFrameHasAlpha = false;
    }
}

bool VideoDecoder::hasActiveCpuEffects() const {
    std::lock_guard<std::mutex> lock(decodeMutex);
    return datamoshEnabled || opticalSmearEnabled || cpuXorEnabled || cpuOrEnabled ||
        cpuAndEnabled || cpuXnorEnabled || cpuNandEnabled;
}

bool VideoDecoder::canUseAsyncFrameCache() const {
    // Packet Datamosh is deterministic for a given proxy and settings, so its
    // decoded output can safely travel from the worker to the preview cache.
    // The legacy temporal RGB effects still depend on decoder-local history.
    return asyncCacheAllowed.load(std::memory_order_acquire);
}

void VideoDecoder::refreshAsyncCacheAllowedLocked() {
    asyncCacheAllowed.store(!opticalSmearEnabled && !cpuXorEnabled && !cpuOrEnabled &&
        !cpuAndEnabled && !cpuXnorEnabled && !cpuNandEnabled, std::memory_order_release);
}

void VideoDecoder::setOpticalSmear(bool smearEnabled, double frameMerge, double frameSmear, double colorBleed, double lumaBias) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    opticalSmearEnabled = smearEnabled;
    refreshAsyncCacheAllowedLocked();
    mergeStrength = frameMerge;
    smearStrength = frameSmear;
    bleedStrength = colorBleed;
    lumaStrength = lumaBias;
}

void VideoDecoder::setCpuXor(bool xorEnabled, double xorValue, double intensity) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    cpuXorEnabled = xorEnabled;
    refreshAsyncCacheAllowedLocked();
    this->cpuXorValue = xorValue;
    this->cpuXorIntensity = intensity;
}

void VideoDecoder::setCpuOr(bool orEnabled, double orValue, double intensity) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    cpuOrEnabled = orEnabled;
    refreshAsyncCacheAllowedLocked();
    this->cpuOrValue = orValue;
    this->cpuOrIntensity = intensity;
}

void VideoDecoder::setCpuAnd(bool andEnabled, double andValue, double intensity) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    cpuAndEnabled = andEnabled;
    refreshAsyncCacheAllowedLocked();
    this->cpuAndValue = andValue;
    this->cpuAndIntensity = intensity;
}

void VideoDecoder::setCpuXnor(bool xnorEnabled, double xnorValue, double intensity) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    cpuXnorEnabled = xnorEnabled;
    refreshAsyncCacheAllowedLocked();
    this->cpuXnorValue = xnorValue;
    this->cpuXnorIntensity = intensity;
}

void VideoDecoder::setCpuNand(bool nandEnabled, double nandValue, double intensity) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    cpuNandEnabled = nandEnabled;
    refreshAsyncCacheAllowedLocked();
    this->cpuNandValue = nandValue;
    this->cpuNandIntensity = intensity;
}

void VideoDecoder::setCaptureBase(bool capture) {
    std::lock_guard<std::mutex> lock(decodeMutex);
    captureBase = capture;
}

void VideoDecoder::setPlaybackQuality(int downscaleFactor) {
    // Applied by the next decode (under decodeMutex). Changing the scaler
    // here raced with a decode running on the worker thread, and taking the
    // mutex made the UI wait for that whole decode (up to ~0.6 s at 4K).
    requestedQualityScale.store(std::max(1, downscaleFactor), std::memory_order_release);
}

void VideoDecoder::applyRequestedQualityLocked() {
    const int requested = requestedQualityScale.load(std::memory_order_acquire);
    if (playbackQualityScale == requested) return;
    playbackQualityScale = requested;
    if (swsCtx) {
        sws_freeContext(swsCtx);
        swsCtx = nullptr;
        colourAppliedTo = nullptr;
    }
    referenceFrameRgb.clear();
    referenceFrameAlpha.clear();
    referenceFrameHasAlpha = false;
    hasReferenceFrame = false;
}

VideoDecoder::~VideoDecoder() {
    close();
    av_packet_free(&packet);
    av_packet_free(&datamoshRepeatPacket);
    av_frame_free(&frame);
    av_frame_free(&swFrame);
}

bool VideoDecoder::openFile(const std::string& filePath, bool preloadAudio, bool allowHardwareAcceleration) {
    close();

    if (!packet) {
        packet = av_packet_alloc();
    }
    if (!datamoshRepeatPacket) {
        datamoshRepeatPacket = av_packet_alloc();
    }
    if (!frame) {
        frame = av_frame_alloc();
    }
    if (!swFrame) {
        swFrame = av_frame_alloc();
    }

    if (!packet || !datamoshRepeatPacket || !frame || !swFrame) {
        qWarning() << "FFmpeg: Failed to allocate decoder working frames/buffers";
        return false;
    }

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
    hasReferenceFrame = false;
    referenceFrameRgb.clear();
    referenceFrameAlpha.clear();
    referenceFrameHasAlpha = false;
    audioSamples.clear();
    {
        std::lock_guard<std::mutex> lock(audioShareMutex);
        audioShared.reset();
    }
    audioPreloadSkipped = false;

    // Probing and decoder set-up are serialised process-wide (see ffmpeglock.h).
    // The lock is released before the optional audio pre-decode below, which
    // takes it again only for its own open.
    std::unique_lock<std::recursive_mutex> openLock(FFmpegLock::openMutex());
    if (avformat_open_input(&formatCtx, filePath.c_str(), nullptr, nullptr) != 0) {
        qWarning() << "FFmpeg: Failed to open video file:" << QString::fromStdString(filePath);
        return false;
    }

    if (avformat_find_stream_info(formatCtx, nullptr) < 0) {
        qWarning() << "FFmpeg: Failed to find stream info";
        return false;
    }

    for (unsigned int i = 0; i < formatCtx->nb_streams; i++) {
        if (formatCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            videoStreamIndex = i;
            break;
        }
    }

    if (videoStreamIndex == -1) {
        qWarning() << "FFmpeg: No video stream found. Treating as audio-only track.";
    } else {
        AVStream* stream = formatCtx->streams[videoStreamIndex];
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

        // Frame threads: measured on a 32-thread CPU, 8 threads decode 720p-4K
        // H.264/HEVC within ~5% of "all cores" while using ~40% less memory
        // (each thread keeps its own frame buffers). Z_DECODE_THREADS overrides.
        const int logicalCores = std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
        const int threadOverride = qEnvironmentVariableIntValue("Z_DECODE_THREADS");
        codecCtx->thread_count = threadOverride > 0 ? threadOverride : std::min(logicalCores, 8);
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
                // FFmpeg re-invokes this callback without the hardware format
                // when hwaccel init fails (e.g. d3d11 setup error); fall back
                // to a software format instead of failing every frame.
                for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
                    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*p);
                    if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *p;
                }
                return AV_PIX_FMT_NONE;
            };

            return true;
        };

        // Hardware decoding here always copies frames back to system memory
        // and converts NV12 on the CPU. Measured, that is 2-5x slower than
        // threaded software decoding and uses about twice the memory, so it is
        // only worth it where the CPU is the bottleneck: few cores and 1440p+
        // footage. Z_DECODE_HW=1 forces it on, Z_DECODE_HW=0 off.
        const QByteArray hwOverride = qgetenv("Z_DECODE_HW");
        const bool largeFrames = static_cast<int64_t>(stream->codecpar->width) * stream->codecpar->height >=
            static_cast<int64_t>(2560) * 1440;
        const bool hardwareHelps = hwOverride.isEmpty()
            ? (logicalCores < 8 && largeFrames)
            : hwOverride != "0";
        bool hwEnabled = false;
        if (allowHardwareAcceleration && hardwareHelps) {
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

        width = codecCtx->width;
        height = codecCtx->height;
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
        if (fps <= 0.0 || !std::isfinite(fps)) {
            fps = av_q2d(stream->r_frame_rate);
        }
        if (fps <= 0.0 || !std::isfinite(fps)) {
            fps = 30.0;
        }
    }

    duration = formatCtx->duration / (double)AV_TIME_BASE;

    for (unsigned int i = 0; i < formatCtx->nb_streams; i++) {
        if (formatCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            audioStreamIndex = i;
            break;
        }
    }

    if (audioStreamIndex != -1) {
        AVStream* astream = formatCtx->streams[audioStreamIndex];
        const AVCodec* acodec = avcodec_find_decoder(astream->codecpar->codec_id);
        if (acodec) {
            audioCodecCtx = avcodec_alloc_context3(acodec);
            if (avcodec_parameters_to_context(audioCodecCtx, astream->codecpar) >= 0) {
                if (avcodec_open2(audioCodecCtx, acodec, nullptr) >= 0) {
                    AVChannelLayout out_layout;
                    av_channel_layout_default(&out_layout, 2); 

                    AVChannelLayout in_layout = astream->codecpar->ch_layout;
                    if (in_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
                        av_channel_layout_default(&in_layout, in_layout.nb_channels > 0 ? in_layout.nb_channels : 2);
                    }

                    swrCtx = nullptr;
                    int err = swr_alloc_set_opts2(
                        &swrCtx,
                        &out_layout, AV_SAMPLE_FMT_FLT, 44100,
                        &in_layout, static_cast<AVSampleFormat>(astream->codecpar->format), astream->codecpar->sample_rate,
                        0, nullptr
                    );
                    if (err < 0 || !swrCtx) {
                        qWarning() << "FFmpeg: Failed to allocate SwrContext:" << err;
                        swrCtx = nullptr;
                    } else {
                        if (swr_init(swrCtx) < 0) {
                            qWarning() << "FFmpeg: Failed to initialize SwrContext";
                            swr_free(&swrCtx);
                            swrCtx = nullptr;
                        }
                    }
                }
            }
        }
    }

    openLock.unlock();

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
    if (audioCodecCtx) avcodec_flush_buffers(audioCodecCtx);
}

void VideoDecoder::close() {
    indexedScan = false;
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
    if (audioCodecCtx) {
        avcodec_free_context(&audioCodecCtx);
        audioCodecCtx = nullptr;
    }
    audioStreamIndex = -1;
    audioSamples.clear();
    audioPreloadSkipped = false;

    if (swsCtx) {
        sws_freeContext(swsCtx);
        swsCtx = nullptr;
        colourAppliedTo = nullptr;
    }
    if (hwDeviceCtx) {
        av_buffer_unref(&hwDeviceCtx);
        hwDeviceCtx = nullptr;
    }
    if (swrCtx) {
        swr_free(&swrCtx);
        swrCtx = nullptr;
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
    hasReferenceFrame = false;
    referenceFrameRgb.clear();
    referenceFrameAlpha.clear();
    referenceFrameHasAlpha = false;
    formatLogged = false;
    colourLogged = false;
    colourAppliedTo = nullptr;
}

bool VideoDecoder::seekTo(double timestamp) {
    if (!formatCtx || videoStreamIndex == -1) return false;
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
    if (!codecCtx || !sequentialScan || videoStreamIndex < 0 || !seekTo(start)) return false;
    lastDecodedTime = -999.0;
    referenceFrameRgb.clear();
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
            // Never collapse duplicate/ambiguous presentation timestamps.
            if (!times.empty() && t <= times.back()) return false;
            times.push_back(t);
        }
        if (read < 0) break;
    }
    return !times.empty();
}

bool VideoDecoder::canDecodeWithoutSeek(double timestamp) const {
    std::lock_guard<std::mutex> lock(decodeMutex);
    // Mirrors the needSeek test in decodeFrameAt (the reference-frame
    // shortcut for CPU effects aside).
    const double frameDur = (fps > 0.0) ? (1.0 / fps) : 0.033333;
    return lastDecodedTime >= 0.0 && timestamp >= lastDecodedTime + frameDur - 0.0005 &&
        timestamp < lastDecodedTime + 0.5;
}

bool VideoDecoder::decodeFrameAt(double timestamp, DecodedVideoFrame& outFrame,
                                 const std::function<bool()>& cancelled) {
    std::lock_guard<std::mutex> decodeLock(decodeMutex);
    applyRequestedQualityLocked();
    endOfStream = false;

    if (videoStreamIndex == -1) {
        outFrame.timestamp = timestamp;
        outFrame.width = 1280 / playbackQualityScale;
        outFrame.height = 720 / playbackQualityScale;
        outFrame.rgbData.assign(outFrame.width * outFrame.height * 3, 0);
        return true;
    }

    if (!formatCtx || !codecCtx) return false;

    // VFR headers may underreport the final presentation time. Do not clamp
    // a position verified by decoded PTS to an earlier nominal duration.
    if (!indexedScan) timestamp = std::clamp(timestamp, 0.0, duration);

    const double frameDur = (fps > 0.0) ? (1.0 / fps) : 0.033333;

    if (lastDecodedTime >= 0.0 && !referenceFrameRgb.empty()) {
        if (timestamp >= (lastDecodedTime - 0.0005) && timestamp < (lastDecodedTime + frameDur - 0.0005)) {
            outFrame.timestamp = lastDecodedTime;
            outFrame.width = width / playbackQualityScale;
            outFrame.height = height / playbackQualityScale;
            outFrame.rgbData = referenceFrameRgb;
            outFrame.alphaData = referenceFrameAlpha;
            outFrame.hasAlpha = referenceFrameHasAlpha;
            return true;
        }
    }

    // Reading forward only yields frames after the last one returned. A
    // request for that same frame again (re-render, quality change, a result
    // the caller discarded) therefore needs a seek; reading on would return
    // the *next* frame - an off-by-one that showed and cached the wrong frame.
    bool needSeek = (lastDecodedTime < 0.0) ||
        (indexedScan ? timestamp <= lastDecodedTime : timestamp < lastDecodedTime + frameDur - 0.0005) ||
        (timestamp >= lastDecodedTime + (sequentialScan ? 1.25 : 0.5));

    if (needSeek) {
        // A normal seek begins at the closest keyframe. For an I-frame mosh
        // that keyframe must be *dropped* against an earlier decoded GOP, not
        // used as a clean bootstrap, otherwise the visual break is delayed
        // until the following GOP. Two seconds safely crosses our one-second
        // proxy GOP at common 24/30/60 fps rates.
        const double seekTimestamp = datamoshEnabled && iFrameDropProb >= 0.5
            ? std::max(0.0, timestamp - 2.0)
            : timestamp;
        if (!seekTo(seekTimestamp)) {
            return false;
        }
        lastDecodedTime = -999.0;
        lastPacketTime = -999.0;
        hasReferenceFrame = false;
        referenceFrameRgb.clear();
        referenceFrameAlpha.clear();
        referenceFrameHasAlpha = false;
    }

    int maxPackets = 20000;
    while (maxPackets-- > 0) {
        if (cancelled && cancelled()) {
            // Frames skipped so far advanced lastDecodedTime past the frame
            // held as reference, so the reference no longer matches the
            // decoder position; drop it (as a seek does) so it can't be
            // returned for the wrong time.
            referenceFrameRgb.clear();
            referenceFrameAlpha.clear();
            referenceFrameHasAlpha = false;
            hasReferenceFrame = false;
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
                    // Always keep the first keyframe after a seek. It is the
                    // decoder's reference canvas; subsequent I-frame removal
                    // is what makes later P-frame motion leak across GOPs.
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
            // Read PTS from the coded frame before HW transfer — sw frames can lose timestamps.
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
                // After a seek with no timing info, keep decoding until we get a usable timestamp.
                continue;
            }

            // Skip frames that end at or before the requested time (still before the cut/target).
            if (indexedScan ? framePts < timestamp - 1e-8 :
                (framePts + frameDur <= timestamp + 0.0001 && framePts < timestamp - 0.0005)) {
                lastDecodedTime = framePts;
                continue;
            }

            int outWidth = std::max(2, ((width / playbackQualityScale) / 2) * 2);
            int outHeight = std::max(2, ((height / playbackQualityScale) / 2) * 2);
            if (static_cast<size_t>(outWidth) > kMaxDecodedPixels / static_cast<size_t>(outHeight)) {
                qWarning() << "FFmpeg: Scaled frame is too large to decode safely.";
                return false;
            }

            // Ask FFmpeg's descriptor instead of maintaining a partial list of
            // formats. This covers new packed, planar, and high-bit-depth YUVA
            // formats (including the formats commonly produced by ProRes).
            const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(
                static_cast<AVPixelFormat>(activeFrame->format));
            const bool sourceHasAlpha = descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_ALPHA);

            if (!formatLogged) {
                formatLogged = true;
                const char* formatName = av_get_pix_fmt_name((AVPixelFormat)activeFrame->format);
                qDebug() << "[VideoDecoder] Format:" << activeFrame->format
                         << "(" << (formatName ? formatName : "unknown") << ")"
                         << "dimensions:" << outWidth << "x" << outHeight
                         << "hasAlpha:" << sourceHasAlpha;
            }

            const AVPixelFormat targetFmt = sourceHasAlpha ? AV_PIX_FMT_RGBA : AV_PIX_FMT_RGB24;
            swsCtx = sws_getCachedContext(
                swsCtx,
                width, height, (AVPixelFormat)activeFrame->format,
                outWidth, outHeight, targetFmt,
                SWS_BILINEAR, nullptr, nullptr, nullptr
            );
            if (!swsCtx) {
                qDebug() << "VideoEngine Trace: swsCtx is NULL! Crash imminent.";
                return false;
            }
            applyColourInterpretation(activeFrame);
            outFrame.timestamp = framePts;
            outFrame.width = outWidth;
            outFrame.height = outHeight;
            outFrame.hasAlpha = sourceHasAlpha;
            outFrame.alphaData.clear();

            if (sourceHasAlpha) {
                const size_t rgbaSize = static_cast<size_t>(outWidth) * static_cast<size_t>(outHeight) * 4;
                std::vector<uint8_t> rgbaData(rgbaSize);
                uint8_t* dest[4] = { rgbaData.data(), nullptr, nullptr, nullptr };
                int linesize[4] = { outWidth * 4, 0, 0, 0 };
                dest[0] += linesize[0] * (outFrame.height - 1);
                linesize[0] = -linesize[0];
                sws_scale(swsCtx, activeFrame->data, activeFrame->linesize, 0, height, dest, linesize);

                const size_t rgbSize = static_cast<size_t>(outWidth) * static_cast<size_t>(outHeight) * 3;
                const size_t totalPixels = static_cast<size_t>(outWidth) * static_cast<size_t>(outHeight);
                if (outFrame.rgbData.size() != rgbSize) {
                    outFrame.rgbData.resize(rgbSize);
                }
                outFrame.alphaData.resize(totalPixels);
                for (size_t i = 0; i < totalPixels; ++i) {
                    outFrame.rgbData[i * 3 + 0] = rgbaData[i * 4 + 0];
                    outFrame.rgbData[i * 3 + 1] = rgbaData[i * 4 + 1];
                    outFrame.rgbData[i * 3 + 2] = rgbaData[i * 4 + 2];
                    outFrame.alphaData[i] = rgbaData[i * 4 + 3];
                }
            } else {
                const size_t rgbSize = static_cast<size_t>(outWidth) * static_cast<size_t>(outHeight) * 3;
                if (outFrame.rgbData.size() != rgbSize) {
                    outFrame.rgbData.resize(rgbSize);
                }
                uint8_t* dest[4] = { outFrame.rgbData.data(), nullptr, nullptr, nullptr };
                int linesize[4] = { outWidth * 3, 0, 0, 0 };
                dest[0] += linesize[0] * (outFrame.height - 1);
                linesize[0] = -linesize[0];
                sws_scale(swsCtx, activeFrame->data, activeFrame->linesize, 0, height, dest, linesize);
                outFrame.alphaData.clear();
                outFrame.hasAlpha = false;
            }

            if (captureBase && (opticalSmearEnabled || cpuXorEnabled || cpuOrEnabled ||
                    cpuAndEnabled || cpuXnorEnabled || cpuNandEnabled)) {
                outFrame.baseRgb = outFrame.rgbData;
            } else {
                outFrame.baseRgb.clear();
            }
            if (opticalSmearEnabled && !referenceFrameRgb.empty()) {
                CpuEffects::blendWithPreviousFrame(outFrame.rgbData, referenceFrameRgb, mergeStrength, smearStrength, bleedStrength, lumaStrength);
            }
            if (cpuXorEnabled && !referenceFrameRgb.empty()) {
                CpuEffects::cpuXorWithPreviousFrame(outFrame.rgbData, referenceFrameRgb, cpuXorValue, cpuXorIntensity);
            }
            if (cpuOrEnabled && !referenceFrameRgb.empty()) {
                CpuEffects::cpuOrWithPreviousFrame(outFrame.rgbData, referenceFrameRgb, cpuOrValue, cpuOrIntensity);
            }
            if (cpuAndEnabled && !referenceFrameRgb.empty()) {
                CpuEffects::cpuAndWithPreviousFrame(outFrame.rgbData, referenceFrameRgb, cpuAndValue, cpuAndIntensity);
            }
            if (cpuXnorEnabled && !referenceFrameRgb.empty()) {
                CpuEffects::cpuXnorWithPreviousFrame(outFrame.rgbData, referenceFrameRgb, cpuXnorValue, cpuXnorIntensity);
            }
            if (cpuNandEnabled && !referenceFrameRgb.empty()) {
                CpuEffects::cpuNandWithPreviousFrame(outFrame.rgbData, referenceFrameRgb, cpuNandValue, cpuNandIntensity);
            }

            // Keeping a second RGB copy costs ~24 MB per 4K frame. It is only
            // needed by temporal/CPU effects; ordinary playback relies on the
            // engine cache instead.
            const bool needsReferenceFrame = opticalSmearEnabled ||
                cpuXorEnabled || cpuOrEnabled || cpuAndEnabled || cpuXnorEnabled || cpuNandEnabled;
            if (needsReferenceFrame) {
                referenceFrameRgb = outFrame.rgbData;
                referenceFrameAlpha = outFrame.alphaData;
                referenceFrameHasAlpha = outFrame.hasAlpha;
                hasReferenceFrame = true;
            } else {
                referenceFrameRgb.clear();
                referenceFrameAlpha.clear();
                referenceFrameHasAlpha = false;
                hasReferenceFrame = false;
            }
            lastDecodedTime = framePts;
            return true;
        }

        if (readRet < 0) {
            // No frame at or after the request before the end of the stream.
            // Containers often declare a duration a frame or two past the last
            // displayable frame (e.g. a final packet flagged discard).
            endOfStream = true;
            break;
        }
    }

    if (hasReferenceFrame && !referenceFrameRgb.empty() && lastDecodedTime >= timestamp - frameDur) {
        outFrame.timestamp = lastDecodedTime;
        outFrame.width = width / playbackQualityScale;
        outFrame.height = height / playbackQualityScale;
        outFrame.rgbData = referenceFrameRgb;
        outFrame.baseRgb.clear();
        outFrame.alphaData = referenceFrameAlpha;
        outFrame.hasAlpha = referenceFrameHasAlpha;
        return true;
    }

    return false;
}

std::string VideoDecoder::colourDescription() const {
    std::lock_guard<std::mutex> lock(decodeMutex);
    return colourLogged ? colour.describe() : std::string();
}

void VideoDecoder::applyColourInterpretation(const AVFrame* source) {
    // Frame tags win; the codec context fills in what a frame leaves unset.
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
    // Output is full-range RGB; brightness/contrast/saturation neutral.
    const int result = sws_setColorspaceDetails(swsCtx, sws_getCoefficients(colour.swsColorspace), fullRange,
        sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    if (result < 0) {
        qWarning() << "[VideoDecoder] Could not apply the source colour matrix; using libswscale defaults.";
    }
    colourAppliedTo = swsCtx;
    colourAppliedColorspace = colour.swsColorspace;
    colourAppliedFullRange = fullRange;
}
