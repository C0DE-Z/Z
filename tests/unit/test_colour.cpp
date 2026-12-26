#include "engine/colourspace.h"
#include "engine/compositing.h"
#include "engine/videodecoder.h"
#include "engine/framepool.h"

#include <QCoreApplication>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <array>
#include "test_checks.h"
#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

extern "C" {
#include <libswscale/swscale.h>
}

namespace {

struct Patch {
    const char* name;
    std::array<int, 3> rgb;
};

const Patch kPatches[] = {
    {"red", {200, 40, 40}}, {"green", {40, 200, 40}}, {"blue", {40, 40, 200}},
    {"yellow", {220, 200, 40}}, {"cyan", {40, 200, 220}}, {"magenta", {200, 40, 200}},
    {"white", {235, 235, 235}}, {"grey", {128, 128, 128}}, {"dark", {20, 20, 20}},
    {"skin", {224, 172, 105}},
};
constexpr int kCols = 5;
constexpr int kRows = 2;

std::vector<uint8_t> patchFrame(int width, int height) {
    std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int index = (y * kRows / height) * kCols + (x * kCols / width);
            for (int c = 0; c < 3; ++c) rgb[(static_cast<size_t>(y) * width + x) * 3 + c] = kPatches[index].rgb[c];
        }
    }
    return rgb;
}

bool ffmpeg(const QStringList& args) {
    QProcess process;
    process.start("ffmpeg", QStringList{"-v", "error", "-y"} + args);
    return process.waitForStarted(5000) && process.waitForFinished(60000) &&
        process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

// largest per-channel error at the patch centres of a decoded (bottom-up rgb) frame
int maxPatchError(const DecodedVideoFrame& frame, std::string* worst = nullptr) {
    int maxError = 0;
    for (int i = 0; i < kCols * kRows; ++i) {
        const int cx = (i % kCols) * frame.width / kCols + frame.width / (2 * kCols);
        const int cy = (i / kCols) * frame.height / kRows + frame.height / (2 * kRows);
        const int row = frame.height - 1 - cy; // decoder output is bottom-up
        const uint8_t* px = &frame.rgbData[(static_cast<size_t>(row) * frame.width + cx) * 3];
        for (int c = 0; c < 3; ++c) {
            const int error = std::abs(int(px[c]) - kPatches[i].rgb[c]);
            if (error > maxError) {
                maxError = error;
                if (worst) {
                    *worst = std::string(kPatches[i].name) + " got " + std::to_string(px[0]) + "," +
                        std::to_string(px[1]) + "," + std::to_string(px[2]);
                }
            }
        }
    }
    return maxError;
}

struct Variant {
    const char* name;
    int width;
    int height;
    const char* matrix;     // matrix used to make the yuv
    const char* range;      // tv / pc
    const char* tag;        // nullptr: leave colour description unspecified
    bool expectMatch;       // false: documented limitation (untagged, unconventional)
};

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    Z_REQUIRE(dir.isValid());

    // pure coefficient checks (no FFmpeg needed)
    {
        const YuvCoefficients bt601 = yuvCoefficients(YuvMatrix::Bt601);
        Z_REQUIRE(std::abs(bt601.y[0] - 65.481f) < 0.001f && std::abs(bt601.y[1] - 128.553f) < 0.001f);
        Z_REQUIRE(std::abs(bt601.u[0] + 37.797f) < 0.001f && std::abs(bt601.v[1] + 93.786f) < 0.001f);
        const YuvCoefficients bt709 = yuvCoefficients(YuvMatrix::Bt709);
        Z_REQUIRE(std::abs(bt709.y[0] - 46.559f) < 0.001f && std::abs(bt709.y[1] - 156.629f) < 0.001f);
        Z_REQUIRE(std::abs(bt709.u[1] + 86.336f) < 0.01f && std::abs(bt709.v[1] + 101.730f) < 0.01f);
        Z_REQUIRE(exportMatrixForSize(1280, 720) == YuvMatrix::Bt709);
        Z_REQUIRE(exportMatrixForSize(720, 480) == YuvMatrix::Bt601);
        const YuvInterpretation untaggedHd = ColourSpace::interpret(AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED,
            AVCOL_TRC_UNSPECIFIED, AV_PIX_FMT_YUV420P, 1920, 1080);
        Z_REQUIRE(untaggedHd.swsColorspace == SWS_CS_ITU709 && !untaggedHd.fullRange && !untaggedHd.matrixFromStream);
        const YuvInterpretation untaggedSd = ColourSpace::interpret(AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED,
            AVCOL_TRC_UNSPECIFIED, AV_PIX_FMT_YUV420P, 720, 576);
        Z_REQUIRE(untaggedSd.swsColorspace == SWS_CS_ITU601);
        const YuvInterpretation jpeg = ColourSpace::interpret(AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED,
            AVCOL_TRC_UNSPECIFIED, AV_PIX_FMT_YUVJ420P, 640, 480);
        Z_REQUIRE(jpeg.fullRange);
        const YuvInterpretation taggedSdAsHd = ColourSpace::interpret(AVCOL_SPC_BT709, AVCOL_RANGE_MPEG,
            AVCOL_TRC_BT709, AV_PIX_FMT_YUV420P, 720, 480);
        Z_REQUIRE(taggedSdAsHd.swsColorspace == SWS_CS_ITU709 && taggedSdAsHd.matrixFromStream);
        const YuvInterpretation pq = ColourSpace::interpret(AVCOL_SPC_BT2020_NCL, AVCOL_RANGE_MPEG,
            AVCOL_TRC_SMPTE2084, AV_PIX_FMT_YUV420P10LE, 3840, 2160);
        Z_REQUIRE(pq.unsupportedTransfer && pq.swsColorspace == SWS_CS_BT2020);
        std::cout << "[PASS] Colour interpretation rules\n";
    }

    // cpu export conversion: rgb -> i420 (bt.709) -> rgb with an independent
    // libswscale decode reproduces the patches
    {
        const int w = 320;
        const int h = 180;
        const std::vector<uint8_t> rgb = patchFrame(w, h);
        std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
        for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
            rgba[i * 4 + 0] = rgb[i * 3 + 0];
            rgba[i * 4 + 1] = rgb[i * 3 + 1];
            rgba[i * 4 + 2] = rgb[i * 3 + 2];
            rgba[i * 4 + 3] = 255;
        }
        for (const YuvMatrix matrix : {YuvMatrix::Bt601, YuvMatrix::Bt709}) {
            std::vector<uint8_t> i420(static_cast<size_t>(w) * h * 3 / 2);
            rgbaToI420(rgba.data(), w, h, i420.data(), matrix);
            SwsContext* ctx = sws_getContext(w, h, AV_PIX_FMT_YUV420P, w, h, AV_PIX_FMT_RGB24, SWS_POINT, nullptr, nullptr, nullptr);
            Z_REQUIRE(ctx);
            sws_setColorspaceDetails(ctx, sws_getCoefficients(matrix == YuvMatrix::Bt709 ? SWS_CS_ITU709 : SWS_CS_ITU601), 0,
                sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
            const uint8_t* src[3] = {i420.data(), i420.data() + w * h, i420.data() + w * h + (w / 2) * (h / 2)};
            const int srcStride[3] = {w, w / 2, w / 2};
            DecodedVideoFrame decoded;
            decoded.width = w;
            decoded.height = h;
            decoded.rgbData.resize(static_cast<size_t>(w) * h * 3);
            uint8_t* dst[1] = {decoded.rgbData.data() + static_cast<size_t>(w) * 3 * (h - 1)};
            const int dstStride[1] = {-w * 3}; // bottom-up, like the decoder
            sws_scale(ctx, src, srcStride, 0, h, dst, dstStride);
            sws_freeContext(ctx);
            std::string worst;
            const int error = maxPatchError(decoded, &worst);
            std::printf("export I420 %s round trip max error %d (%s)\n",
                matrix == YuvMatrix::Bt709 ? "BT.709" : "BT.601", error, worst.c_str());
            Z_REQUIRE(error <= 2);
        }
        std::cout << "[PASS] Export conversion round trip (BT.601 and BT.709)\n";
    }

    // decoder: clips made by FFmpeg with known matrices, ranges and tags
    const int hdW = 1280, hdH = 720, sdW = 720, sdH = 480;
    for (const auto& [w, h] : {std::pair{hdW, hdH}, std::pair{sdW, sdH}}) {
        QFile raw(dir.filePath(QString("patches_%1x%2.rgb").arg(w).arg(h)));
        Z_REQUIRE(raw.open(QIODevice::WriteOnly));
        const auto frame = patchFrame(w, h);
        raw.write(reinterpret_cast<const char*>(frame.data()), static_cast<qint64>(frame.size()));
    }
    if (!ffmpeg({"-f", "lavfi", "-i", "color=c=black:s=64x64:d=0.1", "-frames:v", "1", "-f", "null", "-"})) {
        std::cout << "[SKIP] Decoder colour tests (FFmpeg CLI unavailable)\n";
        return 0;
    }
    const Variant variants[] = {
        {"hd_bt709_tv", hdW, hdH, "bt709", "tv", "bt709", true},
        {"hd_bt601_tv", hdW, hdH, "bt601", "tv", "smpte170m", true},
        {"hd_bt709_pc", hdW, hdH, "bt709", "pc", "bt709", true},
        {"hd_bt709_untagged", hdW, hdH, "bt709", "tv", nullptr, true},
        {"sd_bt601_untagged", sdW, sdH, "bt601", "tv", nullptr, true},
        {"sd_bt601_tv", sdW, sdH, "bt601", "tv", "smpte170m", true},
        {"sd_bt709_tv", sdW, sdH, "bt709", "tv", "bt709", true},
        // untagged hd made with bt.601 cannot be identified from the stream;
        // it is decoded as bt.709 like other players do. reported, not asserted
        {"hd_bt601_untagged", hdW, hdH, "bt601", "tv", nullptr, false},
    };
    int failures = 0;
    for (const Variant& v : variants) {
        const QString raw = dir.filePath(QString("patches_%1x%2.rgb").arg(v.width).arg(v.height));
        const QString out = dir.filePath(QString("%1.mp4").arg(v.name));
        QStringList args{"-f", "rawvideo", "-pix_fmt", "rgb24", "-s", QString("%1x%2").arg(v.width).arg(v.height),
            "-r", "30", "-i", raw,
            "-vf", QString("scale=out_color_matrix=%1:out_range=%2:flags=accurate_rnd+full_chroma_int,format=yuv420p").arg(v.matrix, v.range),
            "-frames:v", "3", "-c:v", "libx264", "-qp", "0", "-preset", "veryfast"};
        if (v.tag) {
            args << "-colorspace" << v.tag << "-color_primaries" << v.tag << "-color_trc" << v.tag << "-color_range" << v.range;
        } else {
            args << "-bsf:v" << "h264_metadata=colour_primaries=2:transfer_characteristics=2:matrix_coefficients=2";
        }
        args << out;
        if (!ffmpeg(args)) {
            std::cout << "[SKIP] " << v.name << " (could not encode test clip)\n";
            continue;
        }
        VideoDecoder decoder;
        Z_REQUIRE(decoder.openFile(out.toStdString(), false, false));
        DecodedVideoFrame frame;
        Z_REQUIRE(decoder.decodeFrameAt(0.0, frame));
        std::string worst;
        const int error = maxPatchError(frame, &worst);
        std::printf("%-20s %-48s max error %3d %s\n", v.name, decoder.colourDescription().c_str(), error,
            error > 3 ? worst.c_str() : "");
        if (v.expectMatch && error > 3) ++failures;
    }
    // 10-bit hevc (when libx265 is available)
    {
        const QString raw = dir.filePath(QString("patches_%1x%2.rgb").arg(hdW).arg(hdH));
        const QString out = dir.filePath("hd_bt709_tv_10bit.mkv");
        if (ffmpeg({"-f", "rawvideo", "-pix_fmt", "rgb24", "-s", QString("%1x%2").arg(hdW).arg(hdH), "-r", "30", "-i", raw,
                "-vf", "scale=out_color_matrix=bt709:out_range=tv:flags=accurate_rnd+full_chroma_int,format=yuv420p10le",
                "-frames:v", "3", "-c:v", "libx265", "-x265-params", "lossless=1:log-level=error",
                "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv", out})) {
            VideoDecoder decoder;
            Z_REQUIRE(decoder.openFile(out.toStdString(), false, false));
            DecodedVideoFrame frame;
            Z_REQUIRE(decoder.decodeFrameAt(0.0, frame));
            const int error = maxPatchError(frame);
            std::printf("%-20s %-48s max error %3d\n", "hd_bt709_10bit_hevc", decoder.colourDescription().c_str(), error);
            if (error > 3) ++failures;
        } else {
            std::cout << "[SKIP] 10-bit HEVC (libx265 unavailable)\n";
        }
    }
    Z_REQUIRE(failures == 0);
    std::cout << "[PASS] Decoder colour interpretation\n";

    // requesting the same frame twice must not advance the decoder output
    {
        const QString clip = dir.filePath("identity.mp4");
        if (ffmpeg({"-f", "lavfi", "-i", "testsrc2=size=320x180:rate=30", "-frames:v", "90",
                "-c:v", "libx264", "-g", "30", "-preset", "veryfast", clip})) {
            VideoDecoder decoder;
            Z_REQUIRE(decoder.openFile(clip.toStdString(), false, false));
            DecodedVideoFrame frame;
            const double fps = decoder.getFps();
            for (const double t : {1.0, 1.0, 1.0 + 0.5 / fps, 1.0 + 1.0 / fps, 1.0, 2.5, 2.5 + 0.2 / fps}) {
                Z_REQUIRE(decoder.decodeFrameAt(t, frame));
                const bool covers = t >= frame.timestamp - 0.0005 && t < frame.timestamp + 1.0 / fps - 0.0005;
                if (!covers) {
                    std::printf("request %.4f returned frame %.4f\n", t, frame.timestamp);
                }
                Z_REQUIRE(covers);
            }
            Z_REQUIRE(!decoder.canDecodeWithoutSeek(2.5)); // the frame just returned
            Z_REQUIRE(decoder.canDecodeWithoutSeek(2.5 + 1.0 / fps));
            std::cout << "[PASS] Repeated and sub-frame requests return the covering frame\n";

            // the last frames of a clip: sequentially, by seeking, and the
            // last frame requested again (the decoder has already drained)
            const double last = 89.0 / fps;
            const std::vector<double> endRequests = {last - 2.0 / fps, last - 1.0 / fps, last, last,
                                                     last + 0.9 / fps, last - 1.0 / fps, last};
            for (const double t : endRequests) {
                const bool ok = decoder.decodeFrameAt(t, frame);
                const bool covers = ok && t >= frame.timestamp - 0.0005 && t < frame.timestamp + 1.0 / fps - 0.0005;
                if (!covers) {
                    std::printf("end-of-clip request %.4f: ok=%d frame %.4f\n", t, ok ? 1 : 0, ok ? frame.timestamp : -1.0);
                }
                Z_REQUIRE(covers);
            }
            VideoDecoder fresh;
            Z_REQUIRE(fresh.openFile(clip.toStdString(), false, false));
            Z_REQUIRE(fresh.decodeFrameAt(last, frame) && std::abs(frame.timestamp - last) < 0.001);
            std::cout << "[PASS] Last frames of a clip decode (sequential, seek, repeated)\n";
        } else {
            std::cout << "[SKIP] Frame identity (could not encode test clip)\n";
        }
    }

    // slice threads and recycled buffers are only an optimisation: the pixels must not change
    {
        struct Source { const char* name; QStringList format; };
        const Source sources[] = {
            {"threads_8bit.mp4", {"-pix_fmt", "yuv420p", "-c:v", "libx264", "-preset", "veryfast"}},
            // ten bit goes through swscale's general scaler instead of its fast 4:2:0 path
            {"threads_10bit.mp4", {"-pix_fmt", "yuv420p10le", "-c:v", "libx264", "-preset", "veryfast"}},
            {"threads_alpha.mov", {"-pix_fmt", "yuva444p10le", "-c:v", "prores_ks", "-profile:v", "4444"}},
        };
        const auto decode = [](const QString& clip, const char* threads, int divisor) {
            qputenv("Z_CONVERT_THREADS", threads);
            VideoDecoder decoder;
            Z_REQUIRE(decoder.openFile(clip.toStdString(), false, false));
            decoder.setPlaybackQuality(divisor);
            DecodedVideoFrame frame;
            Z_REQUIRE(decoder.decodeFrameAt(0.2, frame) && !frame.rgbData.empty());
            return frame;
        };
        int compared = 0;
        for (const Source& source : sources) {
            const QString clip = dir.filePath(source.name);
            if (!ffmpeg(QStringList{"-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30", "-frames:v", "12"} +
                        source.format + QStringList{clip})) {
                std::cout << "[SKIP] Threaded conversion for " << source.name << " (could not encode it)\n";
                continue;
            }
            for (const int divisor : {1, 2}) {
                const DecodedVideoFrame single = decode(clip, "1", divisor);
                // a spare of the right size full of junk: every byte has to be written again
                FramePool::release(std::vector<uint8_t>(single.rgbData.size(), 0xAB));
                for (const char* threads : {"2", "5", "8"}) {
                    const DecodedVideoFrame sliced = decode(clip, threads, divisor);
                    Z_REQUIRE(sliced.width == single.width && sliced.height == single.height);
                    Z_REQUIRE(sliced.rgbData == single.rgbData);
                    Z_REQUIRE(sliced.hasAlpha == single.hasAlpha && sliced.alphaData == single.alphaData);
                    ++compared;
                }
            }
        }
        qunsetenv("Z_CONVERT_THREADS");
        FramePool::clear();
        if (compared) std::cout << "[PASS] Threaded conversion matches single threaded (" << compared << " comparisons)\n";
    }

    // an idle decoder lets go of the file, its codec and its threads, and nobody can tell afterwards
    {
        const QString clip = dir.filePath("sleeper.mp4");
        if (ffmpeg({"-f", "lavfi", "-i", "testsrc2=size=320x180:rate=30", "-frames:v", "60",
                "-c:v", "libx264", "-g", "30", "-preset", "veryfast", clip})) {
            const auto pixelsAt = [](VideoDecoder& decoder, double time) {
                DecodedVideoFrame frame;
                Z_REQUIRE(decoder.decodeFrameAt(time, frame));
                return std::pair{frame.timestamp, frame.rgbData};
            };
            VideoDecoder decoder;
            Z_REQUIRE(decoder.openFile(clip.toStdString(), false, false) && decoder.isAwake());
            const auto first = pixelsAt(decoder, 0.5);
            const auto next = pixelsAt(decoder, 0.5 + 1.0 / 30.0);
            const double duration = decoder.getDuration();

            decoder.sleep();
            Z_REQUIRE(!decoder.isAwake());
            Z_REQUIRE(decoder.getWidth() == 320 && decoder.getHeight() == 180 && decoder.getDuration() == duration);
            // nothing holds the file while it sleeps, so it can be moved out of the way and back
            const QString moved = dir.filePath("sleeper-moved.mp4");
            Z_REQUIRE(QFile::rename(clip, moved) && QFile::rename(moved, clip));
            Z_REQUIRE(pixelsAt(decoder, 0.5) == first && decoder.isAwake());
            Z_REQUIRE(pixelsAt(decoder, 0.5 + 1.0 / 30.0) == next);
            // recently used: a sweep that asks for 10 idle seconds leaves it alone
            decoder.sleep(10000);
            Z_REQUIRE(decoder.isAwake());

            // the engine opens every cursor this way: asleep until its first frame
            VideoDecoder probed;
            Z_REQUIRE(probed.probeFile(clip.toStdString(), false) && !probed.isAwake());
            Z_REQUIRE(probed.getWidth() == 320 && probed.getHeight() == 180 && probed.getDuration() == duration);
            Z_REQUIRE(probed.getFps() == decoder.getFps() && probed.hasAudioStream() == decoder.hasAudioStream());
            const auto clone = probed.cloneAsleep(false);
            Z_REQUIRE(clone && !clone->isAwake() && clone->getWidth() == 320 && clone->getDuration() == duration);
            Z_REQUIRE(pixelsAt(*clone, 0.5) == first && clone->isAwake() && !probed.isAwake());
            Z_REQUIRE(pixelsAt(probed, 0.5 + 1.0 / 30.0) == next);

            // a source that vanishes while every cursor sleeps fails the decode, it does not crash
            decoder.sleep();
            probed.sleep();
            clone->sleep();
            Z_REQUIRE(QFile::remove(clip));
            DecodedVideoFrame missing;
            Z_REQUIRE(!decoder.decodeFrameAt(0.5, missing) && !decoder.decodeFrameAt(0.6, missing));
            Z_REQUIRE(!VideoDecoder().probeFile(clip.toStdString(), false));
            std::cout << "[PASS] Sleeping decoders release the file and wake to the same frames\n";
        } else {
            std::cout << "[SKIP] Sleeping decoders (could not encode test clip)\n";
        }
    }

    // pictures: one frame for every time, no length of their own, gif and apng as animations
    {
        const QString png = dir.filePath("still.png");
        const QString alpha = dir.filePath("alpha.png");
        const QString jpeg = dir.filePath("plain.jpg");
        const QString gif = dir.filePath("anim.gif");
        const QString oneFrameGif = dir.filePath("single.gif");
        const QString apng = dir.filePath("anim.apng");
        const QString wide = dir.filePath("wide.png");
        const QString tone = dir.filePath("tone.mp3");
        const QString cover = dir.filePath("cover.mp3");
        const bool made =
            ffmpeg({"-f", "lavfi", "-i", "testsrc2=size=640x360", "-frames:v", "1", png}) &&
            ffmpeg({"-f", "lavfi", "-i", "color=c=red@0.5:size=320x240,format=rgba", "-frames:v", "1", alpha}) &&
            ffmpeg({"-f", "lavfi", "-i", "color=c=red:size=400x200,drawbox=x=0:y=0:w=100:h=50:color=green:t=fill",
                    "-frames:v", "1", "-q:v", "2", jpeg}) &&
            ffmpeg({"-f", "lavfi", "-i", "testsrc2=size=320x180:rate=10", "-t", "2", gif}) &&
            ffmpeg({"-f", "lavfi", "-i", "testsrc2=size=320x180:rate=10", "-frames:v", "1", oneFrameGif}) &&
            ffmpeg({"-f", "lavfi", "-i", "testsrc2=size=320x180:rate=10", "-t", "2", "-f", "apng", apng}) &&
            ffmpeg({"-f", "lavfi", "-i", "color=c=blue:size=9000x100", "-frames:v", "1", wide}) &&
            ffmpeg({"-f", "lavfi", "-i", "sine=f=440:d=2", tone}) &&
            ffmpeg({"-i", tone, "-i", png, "-map", "0", "-map", "1", "-c", "copy", "-id3v2_version", "3",
                    "-disposition:v:0", "attached_pic", cover});
        if (made) {
            const auto decodeAt = [](VideoDecoder& decoder, double time) {
                DecodedVideoFrame frame;
                Z_REQUIRE(decoder.decodeFrameAt(time, frame));
                return frame;
            };

            VideoDecoder still;
            Z_REQUIRE(still.probeFile(png.toStdString(), false) && still.isStill() && still.hasVideoStream());
            Z_REQUIRE(still.getDuration() == 0.0 && still.getWidth() == 640 && still.getHeight() == 360);
            const auto early = decodeAt(still, 0.0);
            const auto late = decodeAt(still, 123.4);
            const auto before = decodeAt(still, -3.0);
            Z_REQUIRE(early.width == 640 && early.rgbData == late.rgbData && early.rgbData == before.rgbData);
            Z_REQUIRE(early.timestamp == 0.0 && std::isinf(early.presentationEnd));
            // another preview size reads the file again from the top
            still.setPlaybackQuality(2);
            const auto half = decodeAt(still, 5.0);
            Z_REQUIRE(half.width == 320 && half.height == 180);
            still.setPlaybackQuality(1);
            Z_REQUIRE(decodeAt(still, 9.0).rgbData == early.rgbData);
            // a clone and a sleep wake to the same picture
            const auto clone = still.cloneAsleep(false);
            Z_REQUIRE(clone && clone->isStill() && decodeAt(*clone, 2.0).rgbData == early.rgbData);
            still.sleep();
            Z_REQUIRE(decodeAt(still, 7.0).rgbData == early.rgbData);

            VideoDecoder seeThrough;
            Z_REQUIRE(seeThrough.probeFile(alpha.toStdString(), false) && seeThrough.isStill() && seeThrough.mayHaveAlpha());
            const auto glass = decodeAt(seeThrough, 1.0);
            Z_REQUIRE(glass.hasAlpha && !glass.alphaData.empty() && std::abs(int(glass.alphaData[0]) - 128) <= 2);

            // exif orientation 6: stored 400x200 with green at the top left, shown 200x400 with green at the top right
            QFile file(jpeg);
            Z_REQUIRE(file.open(QIODevice::ReadOnly));
            QByteArray bytes = file.readAll();
            file.close();
            const char exif[] = {'\xFF', '\xE1', 0x00, 0x22, 'E', 'x', 'i', 'f', 0, 0,
                                 'I', 'I', 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00,
                                 0x01, 0x00, 0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
                                 0x00, 0x00, 0x00, 0x00};
            bytes.insert(2, QByteArray(exif, sizeof(exif)));
            const QString turnedPath = dir.filePath("turned.jpg");
            QFile turnedFile(turnedPath);
            Z_REQUIRE(turnedFile.open(QIODevice::WriteOnly) && turnedFile.write(bytes) == bytes.size());
            turnedFile.close();
            VideoDecoder plain;
            Z_REQUIRE(plain.probeFile(jpeg.toStdString(), false) && plain.isStill() && plain.getWidth() == 400);
            VideoDecoder turned;
            Z_REQUIRE(turned.probeFile(turnedPath.toStdString(), false) && turned.getWidth() == 200 && turned.getHeight() == 400);
            const auto upright = decodeAt(turned, 0.0);
            const auto pixel = [](const DecodedVideoFrame& frame, int x, int topDownY) {
                const size_t at = (static_cast<size_t>(frame.height - 1 - topDownY) * frame.width + x) * 3;
                return std::array<int, 3>{frame.rgbData[at], frame.rgbData[at + 1], frame.rgbData[at + 2]};
            };
            Z_REQUIRE(upright.width == 200 && upright.height == 400);
            const auto corner = pixel(upright, 190, 10);
            const auto other = pixel(upright, 10, 10);
            Z_REQUIRE(corner[1] > corner[0] + 40 && other[0] > other[1] + 80);
            std::cout << "[PASS] Stills: one picture at any time, alpha, preview sizes and exif orientation\n";

            // bigger than any video frame: shrunk instead of refused
            VideoDecoder panorama;
            Z_REQUIRE(panorama.probeFile(wide.toStdString(), false) && panorama.isStill());
            Z_REQUIRE(panorama.getWidth() <= 8192 && panorama.getWidth() >= 8000 && decodeAt(panorama, 0.0).width == panorama.getWidth());

            VideoDecoder single;
            Z_REQUIRE(single.probeFile(oneFrameGif.toStdString(), false) && single.isStill());

            // an animated gif plays: any order of requests gives the frames a straight run gives
            VideoDecoder straight;
            Z_REQUIRE(straight.probeFile(gif.toStdString(), false) && !straight.isStill() && straight.isAnimatedPicture());
            Z_REQUIRE(std::abs(straight.getDuration() - 2.0) < 0.05);
            std::vector<std::vector<uint8_t>> frames;
            for (int i = 0; i < 20; ++i) frames.push_back(decodeAt(straight, i * 0.1 + 0.02).rgbData);
            Z_REQUIRE(frames[0] != frames[10]);
            VideoDecoder jumping;
            Z_REQUIRE(jumping.probeFile(gif.toStdString(), false));
            for (const int i : {15, 3, 19, 0, 7, 12, 12, 2}) Z_REQUIRE(decodeAt(jumping, i * 0.1 + 0.02).rgbData == frames[i]);

            VideoDecoder animatedPng;
            Z_REQUIRE(animatedPng.probeFile(apng.toStdString(), false) && !animatedPng.isStill() && animatedPng.isAnimatedPicture());
            Z_REQUIRE(std::abs(animatedPng.getDuration() - 2.0) < 0.15);
            Z_REQUIRE(decodeAt(animatedPng, 1.5).width == 320);
            std::cout << "[PASS] Animated gif and apng: length from the file, frames match in any order\n";

            // cover art in a music file is not a picture to edit
            VideoDecoder music;
            Z_REQUIRE(music.probeFile(cover.toStdString(), false) && !music.hasVideoStream() && music.hasAudioStream());
            Z_REQUIRE(std::abs(music.getDuration() - 2.0) < 0.1);
            std::cout << "[PASS] Sound files with cover art open as sound only\n";
        } else {
            std::cout << "[SKIP] Pictures and animations (could not make the test files)\n";
        }
    }
    return 0;
}
