#include "media/datamoshtransition.h"
#include "engine/ffmpeglock.h"
#include "media/exportencoder.h"
#include "media/mediaimporter.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}

namespace DatamoshTransition {

namespace {
constexpr int kRendererVersion = 1;

QProcessEnvironment ffmpegEnvironment() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifdef _WIN32
    env.insert("PATH", "C:\\msys64\\mingw64\\bin;C:\\msys64\\usr\\bin;" + env.value("PATH"));
#else
    env.insert("PATH", "/usr/local/bin:/opt/homebrew/bin:/usr/bin:" + env.value("PATH"));
#endif
    return env;
}

QString fileFingerprint(const QString& path) {
    const QFileInfo info(path);
    return info.absoluteFilePath() + "|" + QString::number(info.size()) + "|" +
        QString::number(info.lastModified().toMSecsSinceEpoch());
}

QString number(double value) {
    return QString::number(value, 'f', 6);
}

bool cancelled(const std::atomic_bool* cancel) {
    return cancel && cancel->load(std::memory_order_relaxed);
}

// Keeps libav objects tidy on every exit path.
struct Decoder {
    AVFormatContext* format = nullptr;
    AVCodecContext* codec = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    int stream = -1;
    ~Decoder() {
        if (frame) av_frame_free(&frame);
        if (packet) av_packet_free(&packet);
        if (codec) avcodec_free_context(&codec);
        if (format) avformat_close_input(&format);
    }
};

QStringList colourTags(const AVFrame* frame) {
    QStringList tags;
    if (!frame) return tags;
    if (frame->colorspace != AVCOL_SPC_UNSPECIFIED) {
        if (const char* name = av_color_space_name(frame->colorspace)) tags << "-colorspace" << name;
    }
    if (frame->color_primaries != AVCOL_PRI_UNSPECIFIED) {
        if (const char* name = av_color_primaries_name(frame->color_primaries)) tags << "-color_primaries" << name;
    }
    if (frame->color_trc != AVCOL_TRC_UNSPECIFIED) {
        if (const char* name = av_color_transfer_name(frame->color_trc)) tags << "-color_trc" << name;
    }
    if (frame->color_range != AVCOL_RANGE_UNSPECIFIED) {
        tags << "-color_range" << (frame->color_range == AVCOL_RANGE_JPEG ? "pc" : "tv");
    }
    return tags;
}

bool runProcess(QProcess& process, const std::atomic_bool* cancel, QString* error, const QString& what) {
    if (!process.waitForStarted(15000)) {
        if (error) *error = what + ": FFmpeg could not be started.";
        return false;
    }
    while (!process.waitForFinished(100)) {
        if (cancelled(cancel)) {
            process.kill();
            process.waitForFinished();
            return false;
        }
        if (process.state() == QProcess::NotRunning) break;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        if (error) *error = what + " failed: " + QString::fromUtf8(process.readAllStandardError()).trimmed().left(600);
        return false;
    }
    return true;
}
} // namespace

Plan plan(const Request& request) {
    Plan p;
    const double fps = std::max(1.0, request.fps);
    p.framesA = std::max(1, static_cast<int>(std::lround(request.leftDuration * fps)));
    p.framesB = std::max(2, static_cast<int>(std::lround(request.rightDuration * fps)));
    p.keyframeB = p.framesA;
    const int moshFrames = std::clamp(static_cast<int>(std::lround(std::clamp(request.moshLength, 0.0, 1.0) * p.framesB)), 1, p.framesB);
    p.recoveryKeyframe = moshFrames < p.framesB ? p.keyframeB + moshFrames : -1;
    if (request.style == Style::Bloom) {
        p.bloomFrames = std::clamp(static_cast<int>(std::lround(std::clamp(request.bloomLength, 0.0, 1.0) * p.framesB)), 1, moshFrames);
        // The bloom must leave at least one regular P-frame before recovery.
        p.bloomFrames = std::min(p.bloomFrames, std::max(1, moshFrames - 1));
    } else {
        p.holdFrames = std::clamp(request.holdOutgoing, 0, std::max(0, moshFrames - 1));
    }
    return p;
}

QString cacheDir() {
    const QString dir = MediaImporter::standardizedImportDir() + "/transitions";
    QDir().mkpath(dir);
    return dir;
}

QString cacheKey(const Request& r) {
    QString identity = QString("v%1|%2|%3|%4|%5|%6|%7|%8|%9|%10x%11|%12|%13|%14")
        .arg(kRendererVersion)
        .arg(r.style == Style::Bloom ? "bloom" : "melt")
        .arg(fileFingerprint(r.leftPath)).arg(number(r.leftSourceStart)).arg(number(r.leftDuration))
        .arg(fileFingerprint(r.rightPath)).arg(number(r.rightSourceStart)).arg(number(r.rightDuration))
        .arg(number(r.fps)).arg(r.width).arg(r.height)
        .arg(number(r.moshLength)).arg(number(r.bloomLength)).arg(r.holdOutgoing);
    // Retimed sources (older cache keys stay valid for 1x forward clips).
    if (std::abs(r.leftSpeed - 1.0) > 1e-9 || r.leftReverse || std::abs(r.rightSpeed - 1.0) > 1e-9 || r.rightReverse) {
        identity += QString("|speed %1 %2 %3 %4").arg(number(r.leftSpeed)).arg(r.leftReverse)
                        .arg(number(r.rightSpeed)).arg(r.rightReverse);
    }
    return QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha1).toHex().left(16));
}

QString cachePath(const Request& request) {
    return cacheDir() + "/datamosh_" + cacheKey(request) + ".mp4";
}

Result render(const Request& request, const ProgressCallback& progress, const std::atomic_bool* cancel) {
    Result result;
    result.path = cachePath(request);
    const auto report = [&](double value, const QString& stage) {
        if (progress) progress(std::clamp(value, 0.0, 1.0), stage);
    };
    if (QFileInfo(result.path).size() > 0 && MediaImporter::isUsableVideoFile(result.path)) {
        result.ok = true;
        report(1.0, "Cached");
        return result;
    }
    if (!QFileInfo::exists(request.leftPath) || !QFileInfo::exists(request.rightPath)) {
        result.error = "A source clip of the transition is missing.";
        return result;
    }
    const int width = std::max(16, request.width & ~1);
    const int height = std::max(16, request.height & ~1);
    const Plan p = plan(request);
    const double fps = std::max(1.0, request.fps);
    const QString ffmpeg = ExportEncoding::ffmpegExecutable();
    const QString bridgePath = cacheDir() + "/datamosh_" + cacheKey(request) + ".bridge.mp4";
    const QString partialPath = cacheDir() + "/datamosh_" + cacheKey(request) + ".partial.mp4";
    QFile::remove(bridgePath);
    QFile::remove(partialPath);

    // --- 1. Bridge encode: A tail + B head, keyframes only where we want them.
    report(0.02, "Encoding bridge stream");
    const QString fit = QString("fps=%1,scale=%2:%3:force_original_aspect_ratio=decrease:flags=bicubic,"
                                "pad=%2:%3:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1,format=yuv420p")
                            .arg(number(fps)).arg(width).arg(height);
    // tpad clones the last picture if a source has no more frames (the
    // transition reaches past the end of its media): never a black gap.
    // Retimed clips: the window's footage is played at the clip's speed
    // (and backwards when the clip is reversed) before the frame grid is set.
    const double leftSpeed = std::clamp(request.leftSpeed, 0.05, 20.0);
    const double rightSpeed = std::clamp(request.rightSpeed, 0.05, 20.0);
    const auto retime = [](double duration, double speed, bool reverse) {
        const QString span = number(duration * speed);
        QString chain = reverse ? QString("trim=duration=%1,setpts=PTS-STARTPTS,reverse,").arg(span)
                                : QString("setpts=PTS-STARTPTS,");
        if (std::abs(speed - 1.0) > 1e-9) chain += QString("setpts=PTS/%1,").arg(number(speed));
        return chain;
    };
    const QString filter = QString(
        "[0:v]%7tpad=stop_mode=clone:stop_duration=%1,%2,trim=end_frame=%3,setpts=N/(%4*TB)[a];"
        "[1:v]%8tpad=stop_mode=clone:stop_duration=%5,%2,trim=end_frame=%6,setpts=N/(%4*TB)[b];"
        "[a][b]concat=n=2:v=1:a=0[v]")
        .arg(number(request.leftDuration + 1.0)).arg(fit).arg(p.framesA).arg(number(fps))
        .arg(number(request.rightDuration + 1.0)).arg(p.framesB)
        .arg(retime(request.leftDuration, leftSpeed, request.leftReverse))
        .arg(retime(request.rightDuration, rightSpeed, request.rightReverse));
    // A's last picture is also a keyframe (frame_num 0): B's first P-frame
    // has frame_num 1, so once B's keyframe is removed the decoder sees an
    // unbroken frame_num sequence and predicts B's motion from A's picture
    // instead of discarding frames until the numbering lines up again.
    QString keyframes = QString("expr:eq(n,%1)+eq(n,%2)").arg(p.keyframeB - 1).arg(p.keyframeB);
    if (p.recoveryKeyframe > 0) keyframes += QString("+eq(n,%1)").arg(p.recoveryKeyframe);
    QStringList bridgeArgs;
    bridgeArgs << "-y" << "-hide_banner" << "-loglevel" << "error" << "-nostdin"
               << "-ss" << number(std::max(0.0, request.leftSourceStart)) << "-t" << number(request.leftDuration * leftSpeed + 0.5) << "-i" << request.leftPath
               << "-ss" << number(std::max(0.0, request.rightSourceStart)) << "-t" << number(request.rightDuration * rightSpeed + 0.5) << "-i" << request.rightPath
               << "-filter_complex" << filter << "-map" << "[v]" << "-an"
               << "-c:v" << "libx264" << "-preset" << "veryfast" << "-crf" << "14"
               << "-bf" << "0" << "-refs" << "1" << "-g" << "100000" << "-keyint_min" << "100000"
               << "-sc_threshold" << "0" << "-x264-params" << "open-gop=1:scenecut=0"
               << "-force_key_frames" << keyframes << "-frames:v" << QString::number(p.totalFrames())
               << "-r" << number(fps) << bridgePath;
    {
        QProcess bridge;
        bridge.setProcessEnvironment(ffmpegEnvironment());
        bridge.start(ffmpeg, bridgeArgs);
        if (!runProcess(bridge, cancel, &result.error, "Bridge encode")) {
            result.cancelled = cancelled(cancel);
            QFile::remove(bridgePath);
            return result;
        }
    }

    // --- 2. Packet surgery + software decode.
    report(0.35, "Moshing packets");
    Decoder decoder;
    const QByteArray bridgeUtf8 = bridgePath.toUtf8();
    std::unique_lock<std::recursive_mutex> openLock(FFmpegLock::openMutex());
    if (avformat_open_input(&decoder.format, bridgeUtf8.constData(), nullptr, nullptr) < 0 ||
        avformat_find_stream_info(decoder.format, nullptr) < 0) {
        result.error = "The bridge stream could not be read.";
        QFile::remove(bridgePath);
        return result;
    }
    const AVCodec* codec = nullptr;
    decoder.stream = av_find_best_stream(decoder.format, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (decoder.stream < 0 || !codec || codec->id != AV_CODEC_ID_H264) {
        result.error = "The bridge stream is not H.264.";
        QFile::remove(bridgePath);
        return result;
    }
    decoder.codec = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(decoder.codec, decoder.format->streams[decoder.stream]->codecpar);
    // One thread and low delay: one picture out per packet in, in order.
    // Corrupt pictures are the point, so they are output, not concealed away.
    decoder.codec->thread_count = 1;
    decoder.codec->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT | AV_CODEC_FLAG_LOW_DELAY;
    decoder.codec->flags2 |= AV_CODEC_FLAG2_SHOW_ALL;
    decoder.codec->err_recognition = 0;
    if (avcodec_open2(decoder.codec, codec, nullptr) < 0) {
        result.error = "The H.264 decoder could not be opened.";
        QFile::remove(bridgePath);
        return result;
    }
    openLock.unlock();
    decoder.packet = av_packet_alloc();
    decoder.frame = av_frame_alloc();

    // Read all packets (a few seconds of video): surgery needs random access.
    std::vector<AVPacket*> packets;
    struct PacketGuard {
        std::vector<AVPacket*>& list;
        ~PacketGuard() { for (AVPacket* pkt : list) av_packet_free(&pkt); }
    } packetGuard{packets};
    while (av_read_frame(decoder.format, decoder.packet) >= 0) {
        if (decoder.packet->stream_index == decoder.stream) packets.push_back(av_packet_clone(decoder.packet));
        av_packet_unref(decoder.packet);
    }
    if (static_cast<int>(packets.size()) < p.totalFrames() - 1 || packets.size() < 3) {
        result.error = QString("The bridge stream has %1 frames, expected %2.").arg(packets.size()).arg(p.totalFrames());
        QFile::remove(bridgePath);
        return result;
    }
    const bool keyAtB = p.keyframeB < static_cast<int>(packets.size()) && (packets[p.keyframeB]->flags & AV_PKT_FLAG_KEY);
    if (!keyAtB) {
        result.error = "The encoder did not place a keyframe at the cut; the transition can't be moshed.";
        QFile::remove(bridgePath);
        return result;
    }

    // The packet fed to the decoder for each output slot (nullptr: drop it,
    // the slot repeats the previous picture).
    const int total = std::min(p.totalFrames(), static_cast<int>(packets.size()));
    std::vector<AVPacket*> schedule(static_cast<size_t>(total), nullptr);
    for (int slot = 0; slot < total; ++slot) schedule[static_cast<size_t>(slot)] = packets[static_cast<size_t>(slot)];
    schedule[static_cast<size_t>(p.keyframeB)] = nullptr;           // the datamosh: B's keyframe is gone
    result.droppedPackets = 1;
    const int moshEnd = p.recoveryKeyframe >= 0 ? p.recoveryKeyframe : total;
    if (request.style == Style::Melt && p.holdFrames > 0) {
        // Hold: A's last picture (itself a keyframe) is decoded again for a
        // few slots, then B's P-frames follow, delayed by the hold. Packets
        // stay in a valid frame_num order, so every slot decodes.
        AVPacket* outgoingKey = packets[static_cast<size_t>(p.keyframeB - 1)];
        for (int slot = p.keyframeB + 1; slot < moshEnd; ++slot) {
            const int k = slot - p.keyframeB;
            schedule[static_cast<size_t>(slot)] = k <= p.holdFrames
                ? outgoingKey : packets[static_cast<size_t>(p.keyframeB + k - p.holdFrames)];
            if (k <= p.holdFrames) ++result.repeatedPackets;
        }
        result.droppedPackets += p.holdFrames; // B's last P-frames before recovery
    } else if (request.style == Style::Bloom && p.keyframeB + 1 < total) {
        // Bloom: B's first P-frame is applied again and again.
        AVPacket* bloom = packets[static_cast<size_t>(p.keyframeB + 1)];
        for (int k = 1; k <= p.bloomFrames && p.keyframeB + k < moshEnd; ++k) {
            schedule[static_cast<size_t>(p.keyframeB + k)] = bloom;
            if (k > 1) ++result.repeatedPackets;
        }
    }

    // --- 3. Encode the decoded pictures to the cache file.
    QProcess encoder;
    encoder.setProcessEnvironment(ffmpegEnvironment());
    encoder.setProcessChannelMode(QProcess::SeparateChannels);
    bool encoderStarted = false;
    QString encodeError;
    std::vector<uint8_t> lastPicture;
    std::vector<uint8_t> picture(static_cast<size_t>(width) * height * 3 / 2);
    const auto startEncoder = [&](const AVFrame* first) {
        QStringList args;
        const QStringList tags = colourTags(first);
        args << "-y" << "-hide_banner" << "-loglevel" << "error"
             << "-f" << "rawvideo" << "-pix_fmt" << "yuv420p" << "-s" << QString("%1x%2").arg(width).arg(height)
             << "-r" << number(fps) << tags << "-i" << "pipe:0"
             << "-c:v" << "libx264" << "-preset" << "medium" << "-crf" << "12" << "-pix_fmt" << "yuv420p"
             << "-g" << QString::number(std::max(1, static_cast<int>(std::lround(fps))))
             << tags << "-movflags" << "+faststart" << partialPath;
        encoder.start(ffmpeg, args);
        encoderStarted = encoder.waitForStarted(15000);
        if (!encoderStarted) encodeError = "The cache encoder could not be started.";
    };
    const auto writePicture = [&](const std::vector<uint8_t>& data) {
        if (!encoderStarted) return false;
        qint64 offset = 0;
        const qint64 size = static_cast<qint64>(data.size());
        while (offset < size) {
            const qint64 written = encoder.write(reinterpret_cast<const char*>(data.data()) + offset, size - offset);
            if (written < 0) return false;
            offset += written;
            if (!encoder.waitForBytesWritten(30000)) return false;
        }
        return true;
    };
    const auto copyFrame = [&](const AVFrame* frame) {
        // The bridge is yuv420p at width x height; copy the planes tightly.
        if (frame->width != width || frame->height != height || frame->format != AV_PIX_FMT_YUV420P) return false;
        uint8_t* dst = picture.data();
        for (int plane = 0; plane < 3; ++plane) {
            const int w = plane == 0 ? width : width / 2;
            const int h = plane == 0 ? height : height / 2;
            for (int y = 0; y < h; ++y) {
                std::copy_n(frame->data[plane] + static_cast<ptrdiff_t>(y) * frame->linesize[plane], w, dst);
                dst += w;
            }
        }
        return true;
    };

    int produced = 0;
    for (int slot = 0; slot < total; ++slot) {
        if (cancelled(cancel)) {
            result.cancelled = true;
            break;
        }
        bool gotPicture = false;
        if (AVPacket* pkt = schedule[static_cast<size_t>(slot)]) {
            AVPacket* copy = av_packet_clone(pkt);
            avcodec_send_packet(decoder.codec, copy);
            av_packet_free(&copy);
            while (avcodec_receive_frame(decoder.codec, decoder.frame) == 0) {
                if (!encoderStarted && encodeError.isEmpty()) startEncoder(decoder.frame);
                if (copyFrame(decoder.frame)) {
                    lastPicture = picture;
                    gotPicture = true;
                }
                av_frame_unref(decoder.frame);
            }
        }
        if (qEnvironmentVariableIsSet("Z_DATAMOSH_DEBUG")) {
            AVPacket* pkt = schedule[static_cast<size_t>(slot)];
            std::fprintf(stderr, "[Datamosh] slot %d packet %s size %d picture %d\n", slot,
                         pkt ? ((pkt->flags & AV_PKT_FLAG_KEY) ? "key" : "P") : "dropped", pkt ? pkt->size : 0, gotPicture ? 1 : 0);
        }
        if (!gotPicture) {
            // Dropped packet (or the decoder produced nothing): hold the last picture.
            if (lastPicture.empty()) continue;
            picture = lastPicture;
        }
        if (!writePicture(picture)) {
            encodeError = encodeError.isEmpty() ? QString("Writing to the cache encoder failed.") : encodeError;
            break;
        }
        ++produced;
        if (slot % 8 == 0) report(0.35 + 0.6 * slot / std::max(1, total), "Moshing packets");
    }
    if (encoderStarted) {
        encoder.closeWriteChannel();
        encoder.waitForFinished(120000);
    }
    QFile::remove(bridgePath);
    if (result.cancelled) {
        QFile::remove(partialPath);
        return result;
    }
    if (!encodeError.isEmpty() || !encoderStarted || encoder.exitStatus() != QProcess::NormalExit || encoder.exitCode() != 0) {
        result.error = !encodeError.isEmpty() ? encodeError
            : "Cache encode failed: " + QString::fromUtf8(encoder.readAllStandardError()).trimmed().left(600);
        QFile::remove(partialPath);
        return result;
    }
    if (produced != total) {
        result.error = QString("Only %1 of %2 transition frames were produced.").arg(produced).arg(total);
        QFile::remove(partialPath);
        return result;
    }
    QFile::remove(result.path);
    if (!QFile::rename(partialPath, result.path)) {
        result.error = "The rendered transition could not be saved to the cache.";
        QFile::remove(partialPath);
        return result;
    }
    result.frames = produced;
    result.ok = true;
    report(1.0, "Done");
    return result;
}

} // namespace DatamoshTransition
