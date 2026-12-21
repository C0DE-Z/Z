// decode <video> <frames> <startSec> [previewDivisor] | encode <frames> <w> <h> <outDir> | cpufx <video>
// export <video> <frames> <startSec> <outDir> [audio] [effects...] | effects <video> <pluginsDir>
#include "engine/glwidget.h"
#include "engine/videoengine.h"
#include "engine/pluginmanager.h"
#include "engine/cpueffects.h"
#include "engine/compositing.h"
#include "media/exportencoder.h"
#include "media/ffmpegprocess.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QStandardPaths>
#include <QProcess>
#include <QStringList>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <numeric>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace {
struct Stats {
    std::vector<double> ms;
    void add(double v) { ms.push_back(v); }
    double avg() const { return ms.empty() ? 0.0 : std::accumulate(ms.begin(), ms.end(), 0.0) / ms.size(); }
    double pct(double p) const {
        if (ms.empty()) return 0.0;
        std::vector<double> s = ms;
        std::sort(s.begin(), s.end());
        return s[std::min(s.size() - 1, static_cast<size_t>(p * (s.size() - 1) + 0.5))];
    }
};
double msOf(const QElapsedTimer& t) { return t.nsecsElapsed() / 1.0e6; }

void startEncoder(QProcess& proc, const EncoderSpec& spec) {
    QStringList args = ExportEncoding::buildArguments(spec);
    if (qEnvironmentVariableIsSet("Z_BENCH_NULL_ENCODER")) {
        args = args.mid(0, args.indexOf("-map"));
        args << "-f" << "null" << "-";
    }
    proc.setProcessEnvironment(FFmpegProcess::environment());
    proc.start(FFmpegProcess::executable(), args);
}

bool writeAll(QProcess& proc, const std::vector<uint8_t>& frame) {
    const qint64 bytes = static_cast<qint64>(frame.size());
    qint64 offset = 0;
    while (offset < bytes) {
        const qint64 accepted = proc.write(reinterpret_cast<const char*>(frame.data() + offset),
            std::min<qint64>(bytes - offset, 4 * 1024 * 1024));
        if (accepted < 0) return false;
        if (accepted == 0) {
            proc.waitForBytesWritten(50);
            if (proc.state() == QProcess::NotRunning) return false;
            continue;
        }
        offset += accepted;
    }
    while (proc.bytesToWrite() > bytes * 3) {
        proc.waitForBytesWritten(50);
        if (proc.state() == QProcess::NotRunning) return false;
    }
    return true;
}

bool waitForContext(QApplication& app, GLWidget& widget) {
    widget.resize(320, 180);
    widget.show();
    QElapsedTimer t;
    t.start();
    while (!widget.context() && t.elapsed() < 5000) app.processEvents();
    app.processEvents();
    return widget.context() && widget.context()->isValid();
}

AppliedEffect effectFor(const ShaderPlugin& plugin) {
    AppliedEffect e;
    e.instanceId = "bench-" + plugin.id;
    e.pluginId = plugin.id;
    e.parameters = plugin.parameters;
    return e;
}

bool readFrame(VideoEngine& engine, double t, DecodedVideoFrame& frame) {
    if (engine.getFrame("clip", t, frame) && frame.width > 0 && frame.height > 0 && !frame.rgbData.empty()) return true;
    std::fprintf(stderr, "No decoded frame at %.6f s; check the benchmark range.\n", t);
    return false;
}

// the editor's own synchronous path: the frame is shared with the cache, not copied
std::shared_ptr<const DecodedVideoFrame> readShared(VideoEngine& engine, double t) {
    auto frame = engine.getFramePtr("clip", t);
    if (frame && frame->width > 0 && frame->height > 0 && !frame->rgbData.empty()) return frame;
    std::fprintf(stderr, "No decoded frame at %.6f s; check the benchmark range.\n", t);
    return nullptr;
}

int runDecode(const std::string& path, int frames, double start, int divisor) {
    if (frames <= 0 || start < 0 || !std::isfinite(start)) return 1;
    auto& engine = VideoEngine::instance();
    if (!engine.loadVideo("clip", path)) return 2;
    engine.setPlaybackQuality(divisor);
    const double fps = engine.getFps("clip");
    auto frame = readShared(engine, start);
    if (!frame) return 2;
    Stats s;
    QElapsedTimer total;
    total.start();
    for (int i = 1; i <= frames; ++i) {
        QElapsedTimer t;
        t.start();
        frame = readShared(engine, start + i / fps);
        if (!frame) return 2;
        s.add(msOf(t));
    }
    const double sec = msOf(total) / 1000.0;
    std::printf("decode,%dx%d,%d,%.2f,%.3f,%.3f,%.3f\n", frame->width, frame->height, frames, frames / sec, s.avg(), s.pct(0.5), s.pct(0.95));
    return 0;
}

#ifdef _WIN32
int threadCount() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    int count = 0;
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID == GetCurrentProcessId()) ++count;
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return count;
}
#else
int threadCount() { return 0; }
#endif

// what a project with many sources costs before anything plays: every source is loaded,
// then one frame of one of them is shown
int runIdle(const std::string& path, int count) {
    if (count <= 0) return 1;
    auto& engine = VideoEngine::instance();
    QElapsedTimer t;
    t.start();
    for (int i = 0; i < count; ++i) {
        if (!engine.loadVideo("clip" + std::to_string(i), path)) return 2;
    }
    const double loadMs = msOf(t);
    DecodedVideoFrame frame;
    t.restart();
    if (!engine.getFrame("clip0", 0.0, frame)) return 2;
    std::printf("idle,%d,%.1f,%.2f,%d\n", count, loadMs, msOf(t), threadCount());
    return 0;
}
int runEncode(int frames, int w, int h, const QString& outDir) {
    if (frames <= 0 || w <= 0 || h <= 0 || w > 16384 || h > 16384) return 1;
    std::vector<uint8_t> frame(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < frame.size(); ++i) frame[i] = static_cast<uint8_t>((i * 7) ^ (i >> 11));
    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    EncoderSpec spec;
    spec.width = w;
    spec.height = h;
    spec.crf = 18;
    spec.matrix = exportMatrixForSize(w, h);
    spec.outputPath = outDir + "/encode_only.mp4";
    startEncoder(proc, spec);
    if (!proc.waitForStarted()) return 3;
    QElapsedTimer total;
    total.start();
    for (int i = 0; i < frames; ++i) {
        frame[static_cast<size_t>(i) * 97 % frame.size()] ^= 0xFF; // vary content slightly
        if (!writeAll(proc, frame)) return 4;
    }
    proc.closeWriteChannel();
    proc.waitForFinished(-1);
    const double sec = msOf(total) / 1000.0;
    std::printf("encode_only,%dx%d,%d,%.2f\n", w, h, frames, frames / sec);
    return proc.exitCode();
}

struct ExportOptions {
    bool audio = false;
    bool nvenc = false;
    bool yuv = false;
    bool prefetch = false;
    bool pipeline = false;
};

int runExport(QApplication& app, const std::string& path, int frames, double start, const QString& outDir,
    const ExportOptions& options, const std::vector<std::string>& effects) {
    const bool audio = options.audio;
    GLWidget widget;
    if (!waitForContext(app, widget)) return 5;
    auto& engine = VideoEngine::instance();
    if (!engine.loadVideo("clip", path)) return 2;
    const double fps = engine.getFps("clip");
    std::vector<AppliedEffect> active;
    for (const auto& id : effects) {
        if (auto* plugin = PluginManager::instance().findPlugin(id)) active.push_back(effectFor(*plugin));
    }
    widget.setActiveEffects(active);
    DecodedVideoFrame probe;
    if (frames <= 0 || !readFrame(engine, start, probe)) return 2;
    const int w = probe.width;
    const int h = probe.height;

    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    const QString tag = QString("%1_%2_%3%4").arg(effects.empty() ? "none" : QString::fromStdString(effects.front()),
        options.nvenc ? "nvenc" : "x264", options.yuv ? "yuv" : "rgba", QString(options.prefetch ? "_prefetch" : "") + (options.pipeline ? "_pipeline" : ""));
    const QString out = outDir + QString("/export_%1_%2.mp4").arg(tag).arg(frames);
    EncoderSpec spec;
    spec.width = w;
    spec.height = h;
    spec.fps = fps;
    spec.crf = 18;
    spec.encoder = options.nvenc ? ExportEncoder::Nvenc : ExportEncoder::X264;
    spec.input = options.yuv ? ExportPixelInput::Yuv420 : ExportPixelInput::Rgba;
    spec.matrix = exportMatrixForSize(w, h);
    widget.setExportYuvMatrix(spec.matrix);
    spec.outputPath = out;
    if (audio) {
        spec.audioSource = QString::fromStdString(path);
        spec.audioStart = start;
        spec.duration = frames / fps;
    }
    startEncoder(proc, spec);
    if (!proc.waitForStarted()) return 3;
    std::vector<uint8_t> yuv;

    Stats decode, upload, render, flatten, write;
    std::vector<uint8_t> rgba;
    QElapsedTimer total;
    total.start();
    if (options.prefetch) {
        // same path as MainWindow during export: exact cache hits from the
        // async worker, synchronous decode on a miss
        engine.setExportPrefetch(true);
        engine.setAsyncDecodeEnabled(true);
    }
    int cacheHits = 0;
    for (int i = 0; i < frames; ++i) {
        const double t = start + i / fps;
        QElapsedTimer s;
        s.start();
        std::shared_ptr<const DecodedVideoFrame> cached;
        if (options.prefetch) {
            cached = engine.tryGetCachedFramePtr("clip", t);
            if (cached) {
                ++cacheHits;
            } else {
                QElapsedTimer missTimer;
                missTimer.start();
                // same as the editor's export: wait on the worker, decode here only if it cant deliver
                cached = engine.waitForFrame("clip", t, 500);
                if (cached) ++cacheHits;
                else cached = readShared(engine, t);
                if (!cached) return 2;
                if (qEnvironmentVariableIsSet("Z_BENCH_LOG_MISSES")) {
                    std::fprintf(stderr, "miss %d %.2f ms\n", i, msOf(missTimer));
                }
            }
            engine.requestFrameAsync("clip", t);
        } else {
            cached = readShared(engine, t);
            if (!cached) return 2;
        }
        decode.add(msOf(s));
        s.restart();
        widget.setPlaybackTime(t - start);
        widget.updateFrame(std::move(cached));
        upload.add(msOf(s));
        s.restart();
        bool haveFrame = true;
        if (options.yuv && options.pipeline) {
            if (!widget.renderExportFrameYuv420Pipelined(w, h, yuv, haveFrame)) return 6;
            render.add(msOf(s));
            flatten.add(0.0);
        } else if (options.yuv) {
            if (!widget.renderExportFrameYuv420(w, h, yuv)) return 6;
            render.add(msOf(s));
            flatten.add(0.0);
        } else {
            if (!widget.renderExportFrame(w, h, rgba)) return 6;
            render.add(msOf(s));
            s.restart();
            flattenRgbaOntoBlack(rgba.data(), rgba.size() / 4);
            flatten.add(msOf(s));
        }
        s.restart();
        if (haveFrame && !writeAll(proc, options.yuv ? yuv : rgba)) return 4;
        write.add(msOf(s));
    }
    if (options.yuv && options.pipeline) {
        bool haveLast = false;
        if (!widget.finishExportYuv420Pipeline(yuv, haveLast)) return 6;
        if (haveLast && !writeAll(proc, yuv)) return 4;
    }
    QElapsedTimer tail;
    tail.start();
    proc.closeWriteChannel();
    proc.waitForFinished(-1);
    const double tailMs = msOf(tail);
    const double sec = msOf(total) / 1000.0;
    if (options.prefetch) {
        engine.setAsyncDecodeEnabled(false);
        engine.setExportPrefetch(false);
    }
    std::printf("export,%s,%dx%d,%d,%s,%.2f,%.3f,%.3f,%.3f,%.3f,%.3f,%.1f,%.3f\n",
        tag.toStdString().c_str(), w, h, frames, audio ? "audio" : "noaudio", frames / sec,
        decode.avg(), upload.avg(), render.avg(), flatten.avg(), write.avg(), tailMs,
        static_cast<double>(cacheHits) / std::max(1, frames));
    return proc.exitCode();
}

int runEffects(QApplication& app, const std::string& path) {
    GLWidget widget;
    if (!waitForContext(app, widget)) return 5;
    auto& engine = VideoEngine::instance();
    if (!engine.loadVideo("clip", path)) return 2;
    DecodedVideoFrame frame;
    const double sample = std::clamp(engine.getDuration("clip") * 0.5, 0.0, 120.0);
    if (!readFrame(engine, sample, frame)) return 2;
    const int w = frame.width;
    const int h = frame.height;
    std::vector<uint8_t> rgba;
    const auto timeRenders = [&](int reps, Stats& s) {
        for (int i = 0; i < reps; ++i) {
            QElapsedTimer t;
            t.start();
            if (!widget.renderExportFrame(w, h, rgba)) return false;
            s.add(msOf(t));
        }
        return true;
    };
    widget.setActiveEffects({});
    widget.updateFrame(frame);
    Stats warmup, base;
    if (!timeRenders(10, warmup) || !timeRenders(60, base)) return 6;
    std::printf("effect,none,0,%.4f,%.4f,%.4f\n", base.avg(), base.pct(0.5), 0.0);
    std::vector<ShaderPlugin> plugins = PluginManager::instance().getPlugins();
    std::sort(plugins.begin(), plugins.end(), [](const ShaderPlugin& a, const ShaderPlugin& b) { return a.id < b.id; });
    for (const auto& plugin : plugins) {
        if (QString::fromStdString(plugin.category).startsWith("Transitions", Qt::CaseInsensitive)) continue;
        widget.setActiveEffects({effectFor(plugin)});
        widget.updateFrame(frame);
        QElapsedTimer compile;
        compile.start();
        if (!widget.renderExportFrame(w, h, rgba)) return 6;
        const double firstMs = msOf(compile);
        Stats s;
        if (!timeRenders(5, warmup) || !timeRenders(60, s)) return 6;
        const bool compiled = PluginManager::instance().findPlugin(plugin.id)->isCompiled;
        std::printf("effect,%s,%d,%.4f,%.4f,%.4f\n", plugin.id.c_str(), compiled ? 1 : 0, s.avg(), s.pct(0.5), firstMs);
    }
    return 0;
}

// renders pre-decoded frames back to back: gpu upload/render/readback cost
// without decode running in between
int runRenderLoop(QApplication& app, const std::string& path, int frames) {
    GLWidget widget;
    if (!waitForContext(app, widget)) return 5;
    auto& engine = VideoEngine::instance();
    if (!engine.loadVideo("clip", path)) return 2;
    const double fps = engine.getFps("clip");
    if (frames <= 0 || !(fps > 0.0)) return 1;
    const double duration = engine.getDuration("clip");
    const double start = duration >= 60.0 + 120.0 / fps ? 60.0 : 0.0;
    const auto count = static_cast<size_t>(std::clamp(std::floor(duration * fps), 1.0, 120.0));
    std::vector<DecodedVideoFrame> cache(count);
    for (size_t i = 0; i < cache.size(); ++i) {
        if (!readFrame(engine, start + i / fps, cache[i])) return 2;
    }
    const int w = cache[0].width;
    const int h = cache[0].height;
    std::vector<uint8_t> rgba;
    Stats upload, render;
    for (int i = 0; i < frames; ++i) {
        QElapsedTimer t;
        t.start();
        widget.updateFrame(cache[static_cast<size_t>(i) % cache.size()]);
        upload.add(msOf(t));
        t.restart();
        if (!widget.renderExportFrame(w, h, rgba)) return 6;
        render.add(msOf(t));
    }
    std::printf("renderloop,%dx%d,%d,%.3f,%.3f,%.3f\n", w, h, frames, upload.avg(), render.avg(), render.pct(0.95));
    return 0;
}

int runCpuEffects(const std::string& path) {
    auto& engine = VideoEngine::instance();
    if (!engine.loadVideo("clip", path)) return 2;
    DecodedVideoFrame a, b;
    const double duration = engine.getDuration("clip");
    const double start = duration > 120.5 ? 120.0 : 0.0;
    const double step = std::clamp(duration * 0.5, 0.0, 0.5);
    if (!readFrame(engine, start, a) || !readFrame(engine, start + step, b) ||
        a.rgbData.size() != b.rgbData.size() || a.timestamp == b.timestamp) {
        std::fprintf(stderr, "CPU effects require two distinct video frames of the same size.\n");
        return 2;
    }
    const auto bench = [&](const char* name, auto fn) {
        std::vector<uint8_t> work = a.rgbData;
        fn(work); // warm
        Stats s;
        for (int i = 0; i < 60; ++i) {
            work = a.rgbData;
            QElapsedTimer t;
            t.start();
            fn(work);
            s.add(msOf(t));
        }
        unsigned long long hash = 1469598103934665603ull;
        for (uint8_t v : work) hash = (hash ^ v) * 1099511628211ull;
        std::printf("cpufx,%s,%dx%d,%.4f,%.4f,%016llx\n", name, a.width, a.height, s.avg(), s.pct(0.5), hash);
    };
    bench("optical_smear", [&](std::vector<uint8_t>& f) { CpuEffects::blendWithPreviousFrame(f, b.rgbData, 0.25, 0.1, 0.25, 0.2); });
    bench("cpu_xor", [&](std::vector<uint8_t>& f) { CpuEffects::cpuXorWithPreviousFrame(f, b.rgbData, 0.5, 1.0); });
    bench("cpu_or", [&](std::vector<uint8_t>& f) { CpuEffects::cpuOrWithPreviousFrame(f, b.rgbData, 0.5, 1.0); });
    bench("cpu_and", [&](std::vector<uint8_t>& f) { CpuEffects::cpuAndWithPreviousFrame(f, b.rgbData, 1.0, 1.0); });
    bench("cpu_xnor", [&](std::vector<uint8_t>& f) { CpuEffects::cpuXnorWithPreviousFrame(f, b.rgbData, 0.5, 1.0); });
    bench("cpu_nand", [&](std::vector<uint8_t>& f) { CpuEffects::cpuNandWithPreviousFrame(f, b.rgbData, 0.5, 1.0); });
    bench("cpu_xor_half", [&](std::vector<uint8_t>& f) { CpuEffects::cpuXorWithPreviousFrame(f, b.rgbData, 0.5, 0.5); });
    bench("optical_smear_full", [&](std::vector<uint8_t>& f) { CpuEffects::blendWithPreviousFrame(f, b.rgbData, 1.0, 1.0, 1.0, 1.0); });
    return 0;
}
} // namespace

int run(QApplication& app, int argc, char** argv) {
    if (argc < 2) return 1;
    const std::string mode = argv[1];
    if (mode == "decode" && argc >= 5) {
        return runDecode(argv[2], std::atoi(argv[3]), std::atof(argv[4]), argc > 5 ? std::atoi(argv[5]) : 1);
    }
    if (mode == "idle" && argc >= 4) return runIdle(argv[2], std::atoi(argv[3]));
    if (mode == "encode" && argc >= 6) return runEncode(std::atoi(argv[2]), std::atoi(argv[3]), std::atoi(argv[4]), argv[5]);
    if (mode == "cpufx" && argc >= 3) return runCpuEffects(argv[2]);
    if (mode == "renderloop" && argc >= 4) return runRenderLoop(app, argv[2], std::atoi(argv[3]));
    if (mode == "effects" && argc >= 4) {
        QElapsedTimer scan;
        scan.start();
        PluginManager::instance().scanPluginsDir(argv[3]);
        std::printf("plugins_scan,%.3f,%zu\n", msOf(scan), PluginManager::instance().getPlugins().size());
        std::printf("shader_cache,%s\n",
            QStandardPaths::writableLocation(QStandardPaths::CacheLocation).toStdString().c_str());
        return runEffects(app, argv[2]);
    }
    if (mode == "export" && argc >= 6) {
        ExportOptions options;
        std::vector<std::string> effects;
        for (int i = 6; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "audio") options.audio = true;
            else if (arg == "enc=nvenc") options.nvenc = true;
            else if (arg == "enc=x264") options.nvenc = false;
            else if (arg == "input=yuv") options.yuv = true;
            else if (arg == "input=rgba") options.yuv = false;
            else if (arg == "prefetch") options.prefetch = true;
            else if (arg == "pipeline") options.pipeline = true;
            else if (arg.rfind("plugins=", 0) == 0) PluginManager::instance().scanPluginsDir(arg.substr(8));
            else effects.push_back(arg);
        }
        return runExport(app, argv[2], std::atoi(argv[3]), std::atof(argv[4]), argv[5], options, effects);
    }
    return 1;
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName("z-bench");
    const int code = run(app, argc, argv);
    // join the decode threads before the statics go, see engine/shutdown.h
    VideoEngine::instance().shutdown();
    return code;
}
