// Playback performance benchmark (not a test). Times each stage of the
// decode -> convert -> mask path on a real clip:
//   bench_playback <video file>
#include "engine/videodecoder.h"
#include "engine/maskgenerator.h"
#include <QGuiApplication>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif
extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace {
using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
double privateMb() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
    return counters.PrivateUsage / (1024.0 * 1024.0);
#else
    return 0.0;
#endif
}

void benchDecode(const char* path, bool hardware, int frames) {
    const double before = privateMb();
    VideoDecoder decoder;
    if (!decoder.openFile(path, false, hardware)) {
        std::printf("  open failed\n");
        return;
    }
    const double fps = decoder.getFps() > 0 ? decoder.getFps() : 30.0;
    DecodedVideoFrame frame;
    decoder.decodeFrameAt(0.0, frame); // warm-up (opens threads, first keyframe)
    const auto start = Clock::now();
    int decoded = 0;
    for (int i = 1; i <= frames; ++i) {
        if (decoder.decodeFrameAt(i / fps, frame)) ++decoded;
    }
    const double ms = msSince(start);
    std::printf("  %-8s %dx%d: %.2f ms/frame (%.0f fps max), +%.0f MB private for one decoder\n",
        hardware ? "hw" : "software", frame.width, frame.height, ms / std::max(1, decoded),
        1000.0 * decoded / ms, privateMb() - before);
}

void benchConvert(int w, int h) {
    AVFrame* src = av_frame_alloc();
    src->format = AV_PIX_FMT_NV12;
    src->width = w;
    src->height = h;
    av_frame_get_buffer(src, 32);
    for (int p = 0; p < 2; ++p) {
        for (int y = 0; y < (p ? h / 2 : h); ++y) {
            std::fill_n(src->data[p] + y * src->linesize[p], w, static_cast<uint8_t>(60 + y % 100));
        }
    }
    const auto run = [&](const char* label, AVPixelFormat format, int bytes, bool flipped, int threads) {
        SwsContext* ctx = sws_alloc_context();
        av_opt_set_int(ctx, "srcw", w, 0);
        av_opt_set_int(ctx, "srch", h, 0);
        av_opt_set_int(ctx, "src_format", AV_PIX_FMT_NV12, 0);
        av_opt_set_int(ctx, "dstw", w, 0);
        av_opt_set_int(ctx, "dsth", h, 0);
        av_opt_set_int(ctx, "dst_format", format, 0);
        av_opt_set_int(ctx, "sws_flags", SWS_BILINEAR, 0);
        av_opt_set_int(ctx, "threads", threads, 0);
        if (sws_init_context(ctx, nullptr, nullptr) < 0) {
            std::printf("    %s: init failed\n", label);
            return;
        }
        std::vector<uint8_t> out(static_cast<size_t>(w) * h * bytes);
        uint8_t* dest[4] = {out.data(), nullptr, nullptr, nullptr};
        int stride[4] = {w * bytes, 0, 0, 0};
        if (flipped) {
            dest[0] += stride[0] * (h - 1);
            stride[0] = -stride[0];
        }
        sws_scale(ctx, src->data, src->linesize, 0, h, dest, stride);
        const int reps = 60;
        const auto start = Clock::now();
        for (int i = 0; i < reps; ++i) sws_scale(ctx, src->data, src->linesize, 0, h, dest, stride);
        std::printf("    %-34s %.2f ms\n", label, msSince(start) / reps);
        sws_freeContext(ctx);
    };
    std::printf("  NV12 -> RGB at %dx%d (per frame):\n", w, h);
    run("RGB24, flipped rows (current)", AV_PIX_FMT_RGB24, 3, true, 1);
    run("RGB24, normal rows", AV_PIX_FMT_RGB24, 3, false, 1);
    run("RGBA, normal rows", AV_PIX_FMT_RGBA, 4, false, 1);
    run("RGB24, normal rows, 8 threads", AV_PIX_FMT_RGB24, 3, false, 8);
    run("RGBA, normal rows, 8 threads", AV_PIX_FMT_RGBA, 4, false, 8);
    av_frame_free(&src);
}

void benchMask(int w, int h) {
    const auto run = [&](const char* label, double feather, double expansion) {
        ClipMask mask = MaskGenerator::createEllipseMask("bench");
        mask.feather = feather;
        mask.expansion = expansion;
        const int reps = 20;
        const auto start = Clock::now();
        for (int i = 0; i < reps; ++i) {
            mask.posX = 0.4 + i * 0.001; // animated: defeats any cache
            auto pixels = MaskGenerator::renderMask(w, h, {mask}, 0.0, "", false, "", h / 1080.0);
        }
        std::printf("  mask %dx%d %-24s %.2f ms\n", w, h, label, msSince(start) / reps);
    };
    {
        std::vector<uint8_t> buffer(static_cast<size_t>(w) * h, 0);
        for (size_t i = buffer.size() / 3; i < buffer.size() * 2 / 3; ++i) buffer[i] = 255;
        const int reps = 30;
        const auto start = Clock::now();
        for (int i = 0; i < reps; ++i) MaskGenerator::applyFeather(buffer.data(), w, h, 13.0f);
        std::printf("  applyFeather alone %dx%d             %.2f ms\n", w, h, msSince(start) / reps);
    }
    run("shape only", 0.0, 0.0);
    run("feather 20", 20.0, 0.0);
    run("expansion 10", 0.0, 10.0);
    run("feather 20 + expansion 10", 20.0, 10.0);
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    if (argc < 2) {
        std::printf("usage: bench_playback <video>\n");
        return 1;
    }
    const bool masksOnly = argc > 2 && std::string(argv[2]) == "--masks";
    if (!masksOnly) {
        std::printf("Decode (sequential playback, includes RGB conversion):\n");
        benchDecode(argv[1], true, 240);
        benchDecode(argv[1], false, 240);
        benchConvert(1280, 720);
        benchConvert(1920, 1080);
        benchConvert(3840, 2160);
    }
    std::printf("Masks:\n");
    benchMask(1280, 720);
    benchMask(1920, 1080);
    return 0;
}
