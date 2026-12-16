#include "audiosource.h"
#include "engine/ffmpeglock.h"
#include <algorithm>
#include <cmath>
#include <cstring>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
}

AudioSourceReader::~AudioSourceReader() {
    close();
}

void AudioSourceReader::close() {
    if (packet) av_packet_free(&packet);
    if (frame) av_frame_free(&frame);
    if (swrCtx) swr_free(&swrCtx);
    if (codecCtx) avcodec_free_context(&codecCtx);
    if (formatCtx) avformat_close_input(&formatCtx);
    streamIndex = -1;
    fifo.clear();
    fifoRead = 0;
}

static bool makeResampler(SwrContext** ctx, const AVCodecContext* codec, int outputRate) {
    if (*ctx) swr_free(ctx);
    AVChannelLayout inLayout{};
    if (codec->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC || codec->ch_layout.nb_channels <= 0) {
        av_channel_layout_default(&inLayout, codec->ch_layout.nb_channels > 0 ? codec->ch_layout.nb_channels : 2);
    } else if (av_channel_layout_copy(&inLayout, &codec->ch_layout) < 0) {
        return false;
    }
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    const int result = swr_alloc_set_opts2(ctx, &stereo, AV_SAMPLE_FMT_FLT, outputRate,
                                           &inLayout, codec->sample_fmt, codec->sample_rate, 0, nullptr);
    av_channel_layout_uninit(&inLayout);
    if (result < 0 || !*ctx || swr_init(*ctx) < 0) {
        if (*ctx) swr_free(ctx);
        return false;
    }
    return true;
}

bool AudioSourceReader::open(const std::string& path, int outputRate) {
    close();
    outRate = std::max(8000, outputRate);
    lastError.clear();
    std::lock_guard<std::recursive_mutex> openLock(FFmpegLock::openMutex());
    if (avformat_open_input(&formatCtx, path.c_str(), nullptr, nullptr) < 0) {
        lastError = "cannot open file";
        formatCtx = nullptr;
        return false;
    }
    if (avformat_find_stream_info(formatCtx, nullptr) < 0) {
        lastError = "cannot read stream info";
        close();
        return false;
    }
    const AVCodec* codec = nullptr;
    streamIndex = av_find_best_stream(formatCtx, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (streamIndex < 0 || !codec) {
        lastError = "no audio stream";
        close();
        return false;
    }
    codecCtx = avcodec_alloc_context3(codec);
    if (!codecCtx || avcodec_parameters_to_context(codecCtx, formatCtx->streams[streamIndex]->codecpar) < 0 ||
        avcodec_open2(codecCtx, codec, nullptr) < 0) {
        lastError = "cannot open audio decoder";
        close();
        return false;
    }
    if (codecCtx->sample_rate <= 0 || !makeResampler(&swrCtx, codecCtx, outRate)) {
        lastError = "cannot convert audio format";
        close();
        return false;
    }
    packet = av_packet_alloc();
    frame = av_frame_alloc();
    if (!packet || !frame) {
        lastError = "out of memory";
        close();
        return false;
    }
    inputRate = codecCtx->sample_rate;
    inputChannels = codecCtx->ch_layout.nb_channels;
    duration = formatCtx->duration != AV_NOPTS_VALUE ? formatCtx->duration / static_cast<double>(AV_TIME_BASE) : 0.0;
    endOfStream = false;
    fifoFrame = 0;
    discardBefore = 0;
    nextFrame = 0;
    fifoPositionKnown = false;
    return true;
}

bool AudioSourceReader::seek(double seconds) {
    if (!isOpen()) return false;
    seconds = std::max(0.0, seconds);
    const AVStream* stream = formatCtx->streams[streamIndex];
    // Seek a little early: some demuxers land after the requested packet.
    const double seekSeconds = std::max(0.0, seconds - 0.05);
    const int64_t target = av_rescale_q(static_cast<int64_t>(seekSeconds * AV_TIME_BASE), AVRational{1, AV_TIME_BASE}, stream->time_base);
    if (av_seek_frame(formatCtx, streamIndex, target, AVSEEK_FLAG_BACKWARD) < 0) {
        av_seek_frame(formatCtx, -1, 0, AVSEEK_FLAG_BACKWARD);
    }
    avcodec_flush_buffers(codecCtx);
    makeResampler(&swrCtx, codecCtx, outRate);
    fifo.clear();
    fifoRead = 0;
    endOfStream = false;
    fifoPositionKnown = false;
    discardBefore = static_cast<int64_t>(std::llround(seconds * outRate));
    nextFrame = discardBefore;
    return true;
}

void AudioSourceReader::appendConverted(const AVFrame* decoded) {
    if (!fifoPositionKnown) {
        // Anchor the output position on the first decoded frame after a seek.
        const AVStream* stream = formatCtx->streams[streamIndex];
        int64_t pts = decoded->best_effort_timestamp;
        if (pts == AV_NOPTS_VALUE) pts = decoded->pts;
        double start = 0.0;
        if (pts != AV_NOPTS_VALUE) {
            start = pts * av_q2d(stream->time_base);
            if (stream->start_time != AV_NOPTS_VALUE) start -= stream->start_time * av_q2d(stream->time_base);
        }
        fifoFrame = static_cast<int64_t>(std::llround(std::max(0.0, start) * outRate));
        fifoPositionKnown = true;
    }
    const int capacity = swr_get_out_samples(swrCtx, decoded->nb_samples);
    if (capacity <= 0) return;
    const size_t pending = fifo.size() - fifoRead;
    if (fifoRead > 0 && fifoRead >= pending) {
        // Compact before growing so the buffer stays small.
        std::memmove(fifo.data(), fifo.data() + fifoRead, pending * sizeof(float));
        fifo.resize(pending);
        fifoRead = 0;
    }
    const size_t oldSize = fifo.size();
    fifo.resize(oldSize + static_cast<size_t>(capacity) * 2);
    uint8_t* out[1] = { reinterpret_cast<uint8_t*>(fifo.data() + oldSize) };
    const int converted = swr_convert(swrCtx, out, capacity, const_cast<const uint8_t**>(decoded->extended_data), decoded->nb_samples);
    fifo.resize(oldSize + static_cast<size_t>(std::max(0, converted)) * 2);
}

bool AudioSourceReader::decodeMore() {
    if (endOfStream) return false;
    for (;;) {
        const int received = avcodec_receive_frame(codecCtx, frame);
        if (received == 0) {
            appendConverted(frame);
            av_frame_unref(frame);
            return true;
        }
        if (received == AVERROR_EOF) {
            endOfStream = true;
            return false;
        }
        const int readResult = av_read_frame(formatCtx, packet);
        if (readResult < 0) {
            avcodec_send_packet(codecCtx, nullptr); // drain
            continue;
        }
        if (packet->stream_index == streamIndex) {
            avcodec_send_packet(codecCtx, packet);
        }
        av_packet_unref(packet);
    }
}

int AudioSourceReader::read(float* stereoOut, int frames) {
    if (frames <= 0) return 0;
    int written = 0;
    while (isOpen() && written < frames) {
        size_t available = (fifo.size() - fifoRead) / 2;
        if (available == 0) {
            if (!decodeMore()) break;
            continue;
        }
        // Drop decoded audio that lies before the seek target.
        if (fifoFrame < discardBefore) {
            const size_t drop = static_cast<size_t>(std::min<int64_t>(discardBefore - fifoFrame, static_cast<int64_t>(available)));
            fifoRead += drop * 2;
            fifoFrame += static_cast<int64_t>(drop);
            continue;
        }
        // The first decoded frame after a seek can start after the target
        // (packet boundaries): fill that gap with silence to stay in sync.
        if (fifoFrame > nextFrame) {
            const int gap = static_cast<int>(std::min<int64_t>(fifoFrame - nextFrame, frames - written));
            std::fill(stereoOut + written * 2, stereoOut + (written + gap) * 2, 0.0f);
            written += gap;
            nextFrame += gap;
            continue;
        }
        const int count = static_cast<int>(std::min<size_t>(available, static_cast<size_t>(frames - written)));
        std::memcpy(stereoOut + written * 2, fifo.data() + fifoRead, static_cast<size_t>(count) * 2 * sizeof(float));
        fifoRead += static_cast<size_t>(count) * 2;
        fifoFrame += count;
        nextFrame += count;
        written += count;
    }
    const int decoded = written;
    if (written < frames) {
        std::fill(stereoOut + written * 2, stereoOut + frames * 2, 0.0f);
        nextFrame += frames - written;
    }
    return decoded;
}
