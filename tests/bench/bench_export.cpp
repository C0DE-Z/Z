// Export / effect benchmark harness. Drives the same components the editor
// uses (VideoEngine decode, GLWidget render + readback, FFmpeg pipe with the
// exporter's arguments) and prints CSV rows with per-stage timings.
//
//   bench_export decode  <video> <frames> <startSec>
//   bench_export encode  <frames> <w> <h> <outDir>
//   bench_export export  <video> <frames> <startSec> <outDir> [audio] [effect ...]
//   bench_export effects <video> <pluginsDir>
//   bench_export cpufx   <video>
#include "engine/glwidget.h"
#include "engine/videoengine.h"
#include "engine/pluginmanager.h"
#include "engine/cpueffects.h"
#include "engine/compositing.h"
#include "media/exportencoder.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QStandardPaths>
#include <QProcess>
#include <QStringList>
#include <algorithm>
#include <cstdio>
#include <numeric>
#include <string>
#include <vector>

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

QString ffmpegPath() {
    const QString local = QDir(QCoreApplication::applicationDirPath()).filePath("ffmpeg.exe");
    return QFileInfo(local).isFile() ? local : QStringLiteral("ffmpeg");
}

// Identical to MediaExporter's opaque H.264 arguments (CRF 18 default).
QStringList exportArgs(int w, int h, double fps, const QString& out, const QString& audioSource, double start, double duration) {
    QStringList a;
    a << "-y" << "-loglevel" << "error" << "-nostats" << "-f" << "rawvideo" << "-pix_fmt" << "rgba"
      << "-s" << QString("%1x%2").arg(w).arg(h) << "-r" << QString::number(fps) << "-i" << "pipe:0";
    if (!audioSource.isEmpty()) {
        a << "-ss" << QString::number(start, 'f', 3) << "-t" << QString::number(duration, 'f', 3)
          << "-i" << audioSource << "-map" << "0:v:0" << "-map" << "1:a:0?" << "-c:a" << "aac" << "-b:a" << "192k";
    } else {
        a << "-map" << "0:v:0";
    }
    if (qEnvironmentVariableIsSet("Z_BENCH_NULL_ENCODER")) {
        a << "-f" << "null" << "-"; // diagnostic: measure the pipeline without the encoder
        return a;
    }
    a << "-c:v" << "libx264" << "-preset" << "medium" << "-crf" << "18" << "-pix_fmt" << "yuv420p"
      << "-threads" << "0" << "-movflags" << "+faststart" << out;
    return a;
}

bool writeAll(QProcess& proc, const std::vector<uint8_t>& frame) {
    const qint64 bytes = static_cast<qint64>(frame.size());
    qint64 offset = 0;
    while (offset < bytes) {
        const qint64 accepted = proc.write(reinterpret_cast<const char*>(frame.data() + offset),
            std::min<qint64>(bytes - offset, 4 * 1024 * 1024));
        if (accepted < 0) return false;
        if (accepted == 0) { proc.waitForBytesWritten(50); continue; }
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

int runDecode(const std::string& path, int frames, double start) {
    auto& engine = VideoEngine::instance();
    if (!engine.loadVideo("clip", path)) return 2;
    const double fps = engine.getFps("clip");
    DecodedVideoFrame frame;
    engine.getFrame("clip", start, frame);
    Stats s;
    QElapsedTimer total;
    total.start();
    for (int i = 1; i <= frames; ++i) {
        QElapsedTimer t;
        t.start();
        engine.getFrame("clip", start + i / fps, frame);
        s.add(msOf(t));
    }
    const double sec = msOf(total) / 1000.0;
    std::printf("decode,%dx%d,%d,%.2f,%.3f,%.3f,%.3f\n", frame.width, frame.height, frames, frames / sec, s.avg(), s.pct(0.5), s.pct(0.95));
    return 0;
}

int runEncode(int frames, int w, int h, const QString& outDir) {
    std::vector<uint8_t> frame(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < frame.size(); ++i) frame[i] = static_cast<uint8_t>((i * 7) ^ (i >> 11));
    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    proc.start(ffmpegPath(), exportArgs(w, h, 30.0, outDir + "/encode_only.mp4", {}, 0, 0));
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
    engine.getFrame("clip", start, probe);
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
    spec.useNvenc = options.nvenc;
    spec.input = options.yuv ? ExportPixelInput::Yuv420 : ExportPixelInput::Rgba;
    spec.matrix = exportMatrixForSize(w, h);
    widget.setExportYuvMatrix(spec.matrix);
    spec.outputPath = out;
    if (audio) {
        spec.audioSource = QString::fromStdString(path);
        spec.audioStart = start;
        spec.duration = frames / fps;
    }
    QStringList args = ExportEncoding::buildArguments(spec);
    if (qEnvironmentVariableIsSet("Z_BENCH_NULL_ENCODER")) {
        args = args.mid(0, args.indexOf("-map"));
        args << "-f" << "null" << "-";
    }
    proc.start(ExportEncoding::ffmpegExecutable(), args);
    if (!proc.waitForStarted()) return 3;
    std::vector<uint8_t> yuv;

    Stats decode, upload, render, flatten, write;
    std::vector<uint8_t> rgba;
    QElapsedTimer total;
    total.start();
    if (options.prefetch) {
        // Same path as MainWindow during export: exact cache hits from the
        // async worker, synchronous decode on a miss.
        engine.setExportPrefetch(true);
        engine.setAsyncDecodeEnabled(true);
    }
    int cacheHits = 0;
    for (int i = 0; i < frames; ++i) {
        const double t = start + i / fps;
        QElapsedTimer s;
        s.start();
        std::shared_ptr<const DecodedVideoFrame> cached;
        DecodedVideoFrame frame;
        if (options.prefetch) {
            cached = engine.tryGetCachedFramePtr("clip", t);
            if (cached) {
                ++cacheHits;
            } else {
                QElapsedTimer missTimer;
                missTimer.start();
                engine.getFrame("clip", t, frame);
                if (qEnvironmentVariableIsSet("Z_BENCH_LOG_MISSES")) {
                    std::fprintf(stderr, "miss %d %.2f ms\n", i, msOf(missTimer));
                }
            }
            engine.requestFrameAsync("clip", t);
        } else {
            engine.getFrame("clip", t, frame);
        }
        decode.add(msOf(s));
        s.restart();
        widget.setPlaybackTime(t - start);
        if (cached) widget.updateFrame(std::move(cached));
        else widget.updateFrame(std::move(frame));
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
    engine.getFrame("clip", 120.0, frame);
    const int w = frame.width;
    const int h = frame.height;
    std::vector<uint8_t> rgba;
    const auto timeRenders = [&](int reps) {
        Stats s;
        for (int i = 0; i < reps; ++i) {
            QElapsedTimer t;
            t.start();
            widget.renderExportFrame(w, h, rgba);
            s.add(msOf(t));
        }
        return s;
    };
    widget.setActiveEffects({});
    widget.updateFrame(frame);
    timeRenders(10);
    const Stats base = timeRenders(60);
    std::printf("effect,none,0,%.4f,%.4f,%.4f\n", base.avg(), base.pct(0.5), 0.0);
    std::vector<ShaderPlugin> plugins = PluginManager::instance().getPlugins();
    std::sort(plugins.begin(), plugins.end(), [](const ShaderPlugin& a, const ShaderPlugin& b) { return a.id < b.id; });
    for (const auto& plugin : plugins) {
        if (QString::fromStdString(plugin.category).startsWith("Transitions", Qt::CaseInsensitive)) continue;
        widget.setActiveEffects({effectFor(plugin)});
        widget.updateFrame(frame);
        QElapsedTimer compile;
        compile.start();
        widget.renderExportFrame(w, h, rgba);
        const double firstMs = msOf(compile);
        timeRenders(5);
        const Stats s = timeRenders(60);
        const bool compiled = PluginManager::instance().findPlugin(plugin.id)->isCompiled;
        std::printf("effect,%s,%d,%.4f,%.4f,%.4f\n", plugin.id.c_str(), compiled ? 1 : 0, s.avg(), s.pct(0.5), firstMs);
    }
    return 0;
}

// Renders pre-decoded frames back to back: GPU upload/render/readback cost
// without decode running in between.
int runRenderLoop(QApplication& app, const std::string& path, int frames) {
    GLWidget widget;
    if (!waitForContext(app, widget)) return 5;
    auto& engine = VideoEngine::instance();
    if (!engine.loadVideo("clip", path)) return 2;
    const double fps = engine.getFps("clip");
    std::vector<DecodedVideoFrame> cache(120);
    for (size_t i = 0; i < cache.size(); ++i) engine.getFrame("clip", 60.0 + i / fps, cache[i]);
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
        widget.renderExportFrame(w, h, rgba);
        render.add(msOf(t));
    }
    std::printf("renderloop,%dx%d,%d,%.3f,%.3f,%.3f\n", w, h, frames, upload.avg(), render.avg(), render.pct(0.95));
    return 0;
}

int runCpuEffects(const std::string& path) {
    auto& engine = VideoEngine::instance();
    if (!engine.loadVideo("clip", path)) return 2;
    DecodedVideoFrame a, b;
    engine.getFrame("clip", 120.0, a);
    engine.getFrame("clip", 120.5, b);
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

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName("z-bench");
    if (argc < 2) return 1;
    const std::string mode = argv[1];
    if (mode == "decode" && argc >= 5) return runDecode(argv[2], std::atoi(argv[3]), std::atof(argv[4]));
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
