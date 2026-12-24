// sandboxed plugins: the bundled example, modules that try to misbehave and
// the sdk built from source when a wasm32 clang is around
#include "engine/sandboxplugins.h"
#include "test_checks.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#ifdef Z_SANDBOX_PLUGINS
#include <wasmtime.h>

namespace {

QTemporaryDir* scratch = nullptr;

std::string writeModule(const char* name, const std::string& wat) {
    wasm_byte_vec_t bytes;
    if (wasmtime_error_t* error = wasmtime_wat2wasm(wat.data(), wat.size(), &bytes)) {
        wasm_name_t text;
        wasmtime_error_message(error, &text);
        std::fprintf(stderr, "bad test module %s: %.*s\n", name, int(text.size), text.data);
        wasm_byte_vec_delete(&text);
        wasmtime_error_delete(error);
        std::abort();
    }
    const QString path = scratch->filePath(QString::fromUtf8(name) + ".wasm");
    QFile file(path);
    Z_REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(bytes.data, qint64(bytes.size));
    wasm_byte_vec_delete(&bytes);
    return path.toStdString();
}

struct Wat {
    std::string imports;
    std::string pages = "4";
    std::string abi = "(i32.const 1)";
    std::string describe = "(i32.const 16)";
    std::string frame = "(i32.const 4096)";
    // paints row 0 red, then the amount, the time and a call counter into pixels 1 and 2
    std::string process = R"(
        (local $x i32)
        (global.set $calls (i32.add (global.get $calls) (i32.const 1)))
        (block $done
          (loop $row
            (br_if $done (i32.ge_u (local.get $x) (local.get $w)))
            (i32.store (i32.add (i32.const 4096) (i32.shl (local.get $x) (i32.const 2))) (i32.const 0xff0000ff))
            (local.set $x (i32.add (local.get $x) (i32.const 1)))
            (br $row)))
        (i32.store8 (i32.const 4101) (i32.trunc_f32_u (f32.mul (global.get $amount) (f32.const 200))))
        (i32.store8 (i32.const 4102) (i32.trunc_f64_u (local.get $t)))
        (i32.store8 (i32.const 4104) (global.get $calls))
        (i32.const 0))";
    std::string extra;

    std::string text() const {
        return "(module\n" + imports + "\n(memory (export \"memory\") " + pages + ")\n" +
               "(data (i32.const 16) \"@name Test Plugin\\0a@param amount Amount 0 1 0.5\\00\")\n" +
               "(global $amount (mut f32) (f32.const 0))\n" +
               "(global $calls (mut i32) (i32.const 0))\n" +
               "(func (export \"z_abi_version\") (result i32) " + abi + ")\n" +
               "(func (export \"z_describe\") (result i32) " + describe + ")\n" +
               "(func (export \"z_frame\") (param $w i32) (param $h i32) (result i32) " + frame + ")\n" +
               "(func (export \"z_set_param\") (param $i i32) (param $v f32)\n"
               "  (if (i32.eqz (local.get $i)) (then (global.set $amount (local.get $v)))))\n" +
               "(func $process (export \"z_process\") (param $w i32) (param $h i32) (param $t f64) (result i32)\n" +
               process + ")\n" + extra + "\n)";
    }
};

std::vector<uint8_t> blankFrame(int w, int h) {
    return std::vector<uint8_t>(size_t(w) * h * 4, 10);
}

bool run(const std::string& path, std::vector<uint8_t>& pixels, int w, int h, const std::string& key = "a",
         std::string* error = nullptr, bool bottomUp = false, int budgetMs = 1000, float amount = 0.5f,
         double time = 42.0) {
    SandboxPlugins::Frame frame;
    frame.rgba = pixels.data();
    frame.width = w;
    frame.height = h;
    frame.bottomUp = bottomUp;
    return SandboxPlugins::process(path, key, frame, {amount}, time, budgetMs, error);
}

const uint8_t* pixel(const std::vector<uint8_t>& pixels, int w, int x, int y) {
    return &pixels[(size_t(y) * w + x) * 4];
}

void testWellBehaved() {
    const std::string path = writeModule("good", Wat{}.text());
    std::string header, error;
    Z_REQUIRE(SandboxPlugins::describe(path, header, error));
    Z_REQUIRE(header == "@name Test Plugin\n@param amount Amount 0 1 0.5");

    auto pixels = blankFrame(8, 8);
    Z_REQUIRE(run(path, pixels, 8, 8, "a", &error));
    const uint8_t* first = pixel(pixels, 8, 0, 0);
    Z_REQUIRE(first[0] == 255 && first[1] == 0 && first[2] == 0 && first[3] == 255);
    Z_REQUIRE(pixel(pixels, 8, 1, 0)[1] == 100 && pixel(pixels, 8, 1, 0)[2] == 42);
    Z_REQUIRE(pixel(pixels, 8, 0, 7)[0] == 10);

    // gl hands frames over bottom-up, the plugin still paints the top row
    auto flipped = blankFrame(8, 8);
    Z_REQUIRE(run(path, flipped, 8, 8, "a", &error, true));
    Z_REQUIRE(pixel(flipped, 8, 0, 7)[0] == 255 && pixel(flipped, 8, 0, 0)[0] == 10);

    // every instance key has its own state
    for (int i = 0; i < 2; ++i) Z_REQUIRE(run(path, pixels, 8, 8, "a"));
    Z_REQUIRE(pixel(pixels, 8, 2, 0)[0] == 4);
    Z_REQUIRE(run(path, pixels, 8, 8, "b"));
    Z_REQUIRE(pixel(pixels, 8, 2, 0)[0] == 1);
    // a different size reuses the instance
    auto wide = blankFrame(32, 2);
    Z_REQUIRE(run(path, wide, 32, 2, "a"));
    Z_REQUIRE(pixel(wide, 32, 31, 0)[0] == 255 && pixel(wide, 32, 2, 0)[0] == 5);
    Z_REQUIRE(SandboxPlugins::failure(path).empty());
    std::printf("[PASS] well behaved module: header, frames, flips, params, time and per-instance state\n");
}

void expectStopped(const char* name, const std::string& path, const char* reason, int budgetMs = 1000) {
    auto pixels = blankFrame(8, 8);
    const auto before = pixels;
    std::string error;
    QElapsedTimer timer;
    timer.start();
    const bool changed = run(path, pixels, 8, 8, "a", &error, false, budgetMs);
    const qint64 elapsed = timer.elapsed();
    std::printf("  %s: %s (%lld ms)\n", name, error.c_str(), static_cast<long long>(elapsed));
    Z_REQUIRE(!changed);
    Z_REQUIRE(pixels == before);
    Z_REQUIRE(error.find(reason) != std::string::npos);
    Z_REQUIRE(SandboxPlugins::failure(path) == error);
    Z_REQUIRE(elapsed < budgetMs + 1000);
    // stays off without trying again
    std::string again;
    timer.restart();
    Z_REQUIRE(!run(path, pixels, 8, 8, "a", &again, false, budgetMs) && again.empty());
    Z_REQUIRE(timer.elapsed() < 50);
}

void expectRefused(const char* name, const std::string& path, const char* reason, bool refusesFrames = true) {
    std::string header, error;
    QElapsedTimer timer;
    timer.start();
    const bool described = SandboxPlugins::describe(path, header, error);
    std::printf("  %s: %s (%lld ms)\n", name, error.c_str(), static_cast<long long>(timer.elapsed()));
    Z_REQUIRE(!described);
    Z_REQUIRE(error.find(reason) != std::string::npos);
    Z_REQUIRE(timer.elapsed() < 6000);
    if (!refusesFrames) return;
    auto pixels = blankFrame(8, 8);
    const auto before = pixels;
    Z_REQUIRE(!run(path, pixels, 8, 8) && pixels == before);
}

void testHostile() {
    Wat loop;
    loop.process = "(loop $forever (br $forever)) (i32.const 0)";
    expectStopped("endless loop", writeModule("loop", loop.text()), "took longer than 200 ms", 200);

    Wat outsideFrame;
    outsideFrame.frame = "(i32.const 262000)";
    expectStopped("frame outside memory", writeModule("outside_frame", outsideFrame.text()), "outside");

    Wat wildWrite;
    wildWrite.process = "(i32.store (i32.const -16) (i32.const 1)) (i32.const 0)";
    expectStopped("wild write", writeModule("wild_write", wildWrite.text()), "out of bounds");

    Wat divides;
    divides.process = "(drop (i32.div_u (local.get $w) (i32.sub (local.get $h) (local.get $h)))) (i32.const 0)";
    expectStopped("division by zero", writeModule("divides", divides.text()), "divided by zero");

    Wat recursion;
    recursion.process = "(drop (call $process (local.get $w) (local.get $h) (local.get $t))) (i32.const 0)";
    expectStopped("endless recursion", writeModule("recursion", recursion.text()), "stack");

    Wat exits;
    exits.imports = R"((import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32))))";
    exits.process = "(call $exit (i32.const 3)) (i32.const 0)";
    expectStopped("exit()", writeModule("exits", exits.text()), "called exit(3)");

    Wat system;
    system.imports = R"((import "env" "system" (func $system (param i32) (result i32))))";
    expectRefused("host import", writeModule("system", system.text()), "imports env.system");

    expectRefused("imported memory",
        writeModule("memory_import", R"((module (import "wasi_snapshot_preview1" "memory" (memory 1))))"), "imports");

    Wat huge;
    huge.pages = "9000";
    expectRefused("590 MB of memory", writeModule("huge", huge.text()), "could not start");

    Wat startLoop;
    startLoop.extra = "(func $spin (loop $l (br $l))) (start $spin)";
    expectRefused("endless start function", writeModule("start_loop", startLoop.text()), "took longer");

    Wat unterminated;
    unterminated.pages = "1";
    unterminated.describe = "(i32.const 65535)";
    unterminated.extra = R"((data (i32.const 65535) "x"))";
    // only the header is broken, the library never lists it
    expectRefused("unterminated header", writeModule("unterminated", unterminated.text()), "no end", false);

    Wat wrongAbi;
    wrongAbi.abi = "(i32.const 2)";
    expectRefused("abi version 2", writeModule("abi2", wrongAbi.text()), "version 2");

    const std::string missing = writeModule("missing",
        R"((module (memory (export "memory") 1)
             (func (export "z_abi_version") (result i32) (i32.const 1))
             (func (export "z_describe") (result i32) (i32.const 0))
             (func (export "z_frame") (param f32 i32) (result i32) (i32.const 0))))");
    expectRefused("missing and mistyped exports", missing, "z_frame");

    {
        const QString garbage = scratch->filePath("garbage.wasm");
        QFile file(garbage);
        Z_REQUIRE(file.open(QIODevice::WriteOnly));
        file.write("this is not webassembly");
        file.close();
        expectRefused("not a module", garbage.toStdString(), "not a WebAssembly module");
    }

    // growing past the limit fails inside the plugin instead of taking the editor down
    Wat greedy;
    greedy.frame = "(drop (memory.grow (i32.const 10000))) (drop (memory.grow (i32.const 100))) (i32.const 4096)";
    const std::string greedyPath = writeModule("greedy", greedy.text());
    auto pixels = blankFrame(8, 8);
    Z_REQUIRE(run(greedyPath, pixels, 8, 8) && pixel(pixels, 8, 0, 0)[0] == 255);

    // wasi stubs: stdout goes to the log, everything else says not supported
    Wat wasi;
    wasi.imports = R"(
        (import "wasi_snapshot_preview1" "fd_write" (func $write (param i32 i32 i32 i32) (result i32)))
        (import "wasi_snapshot_preview1" "random_get" (func $random (param i32 i32) (result i32))))";
    wasi.extra = R"((data (i32.const 1024) "\00\08\00\00\05\00\00\00") (data (i32.const 2048) "hello"))";
    wasi.process = R"(
        (i32.store8 (i32.const 4096) (call $write (i32.const 1) (i32.const 1024) (i32.const 1) (i32.const 1100)))
        (i32.store8 (i32.const 4097) (call $random (i32.const 3000) (i32.const 16)))
        (i32.store8 (i32.const 4098) (i32.load8_u (i32.const 1100)))
        (i32.store8 (i32.const 4099) (call $write (i32.const 7) (i32.const 1024) (i32.const 1) (i32.const 1100)))
        (i32.const 0))";
    const std::string wasiPath = writeModule("wasi", wasi.text());
    pixels = blankFrame(8, 8);
    Z_REQUIRE(run(wasiPath, pixels, 8, 8));
    const uint8_t* results = pixel(pixels, 8, 0, 0);
    Z_REQUIRE(results[0] == 0 && results[1] == 52 && results[2] == 5 && results[3] == 8);

    // a plugin may decline a frame without being switched off
    Wat declines;
    declines.process = "(i32.const 1)";
    const std::string declinesPath = writeModule("declines", declines.text());
    pixels = blankFrame(8, 8);
    std::string error;
    Z_REQUIRE(!run(declinesPath, pixels, 8, 8, "a", &error) && error.empty());
    Z_REQUIRE(SandboxPlugins::failure(declinesPath).empty() && pixels == blankFrame(8, 8));

    // reloading the library gives stopped plugins another go
    const std::string loopPath = scratch->filePath("loop.wasm").toStdString();
    Z_REQUIRE(!SandboxPlugins::failure(loopPath).empty());
    SandboxPlugins::unloadAll();
    Z_REQUIRE(SandboxPlugins::failure(loopPath).empty());
    std::printf("[PASS] hostile modules are refused or switched off and the frame is left alone\n");
}

int luma(const uint8_t* p) {
    return (54 * p[0] + 183 * p[1] + 19 * p[2]) >> 8;
}

std::vector<uint8_t> noiseFrame(int w, int h, unsigned seed, int lowLuma, int highLuma) {
    std::mt19937 random(seed);
    std::uniform_int_distribution<int> level(lowLuma, highLuma);
    std::uniform_int_distribution<int> tint(-6, 6);
    std::vector<uint8_t> pixels(size_t(w) * h * 4);
    for (size_t i = 0; i < pixels.size(); i += 4) {
        const int v = level(random);
        pixels[i] = uint8_t(std::clamp(v + tint(random), 0, 255));
        pixels[i + 1] = uint8_t(v);
        pixels[i + 2] = uint8_t(std::clamp(v + tint(random), 0, 255));
        pixels[i + 3] = 255;
    }
    return pixels;
}

bool runSort(const std::string& path, std::vector<uint8_t>& pixels, int w, int h, std::vector<float> params) {
    SandboxPlugins::Frame frame;
    frame.rgba = pixels.data();
    frame.width = w;
    frame.height = h;
    return SandboxPlugins::process(path, "sort", frame, params, 0.0, 5000);
}

std::vector<uint32_t> sortedPixels(const uint8_t* start, int count, int stride) {
    std::vector<uint32_t> values;
    for (int i = 0; i < count; ++i) {
        uint32_t v;
        std::memcpy(&v, start + size_t(i) * stride, 4);
        values.push_back(v);
    }
    std::sort(values.begin(), values.end());
    return values;
}

void testSpanSort(const std::string& path) {
    std::string header, error;
    Z_REQUIRE(SandboxPlugins::describe(path, header, error));
    Z_REQUIRE(header.find("@name Span Sort") != std::string::npos);
    Z_REQUIRE(std::count(header.begin(), header.end(), '@') == 7);

    const int w = 64, h = 16;
    const auto source = noiseFrame(w, h, 7, 100, 180);
    for (const bool vertical : {false, true}) {
        for (const bool brightFirst : {false, true}) {
            auto pixels = source;
            Z_REQUIRE(runSort(path, pixels, w, h, {0.25f, 0.8f, 1.0f, vertical ? 1.0f : 0.0f, brightFirst ? 1.0f : 0.0f}));
            const int lines = vertical ? w : h;
            const int length = vertical ? h : w;
            const int step = vertical ? w * 4 : 4;
            for (int n = 0; n < lines; ++n) {
                const size_t start = vertical ? size_t(n) * 4 : size_t(n) * w * 4;
                for (int i = 1; i < length; ++i) {
                    const int a = luma(&pixels[start + size_t(i - 1) * step]);
                    const int b = luma(&pixels[start + size_t(i) * step]);
                    Z_REQUIRE(brightFirst ? a >= b : a <= b);
                }
                Z_REQUIRE(sortedPixels(&pixels[start], length, step) == sortedPixels(&source[start], length, step));
            }
        }
    }
    // pixels outside the band stay where they are
    auto banded = noiseFrame(w, h, 9, 0, 255);
    const auto original = banded;
    Z_REQUIRE(runSort(path, banded, w, h, {0.4f, 0.6f, 1.0f, 0.0f, 0.0f}));
    for (size_t i = 0; i < banded.size(); i += 4) {
        const int v = luma(&original[i]);
        if (v < 102 || v > 153) Z_REQUIRE(std::memcmp(&banded[i], &original[i], 4) == 0);
    }

    // a real frame size, for the performance report
    const int fw = 1920, fh = 1080;
    auto big = noiseFrame(fw, fh, 3, 0, 255);
    Z_REQUIRE(runSort(path, big, fw, fh, {0.25f, 0.8f, 1.0f, 0.0f, 0.0f}));
    // noise is the worst case (hundreds of tiny runs a row), a gradient the easy one
    std::vector<uint8_t> gradient(size_t(fw) * fh * 4);
    for (int y = 0; y < fh; ++y) {
        for (int x = 0; x < fw; ++x) {
            uint8_t* p = &gradient[(size_t(y) * fw + x) * 4];
            p[0] = uint8_t((x * 255) / fw);
            p[1] = uint8_t(255 - (x * 255) / fw);
            p[2] = uint8_t((y * 255) / fh);
            p[3] = 255;
        }
    }
constexpr int kRounds = 10;
    const auto timeFrames = [&](const std::vector<uint8_t>& source, bool vertical) {
        qint64 total = 0;
        for (int i = 0; i < kRounds; ++i) {
            auto frame = source;
            QElapsedTimer timer;
            timer.start();
            Z_REQUIRE(runSort(path, frame, fw, fh, {0.25f, 0.8f, 1.0f, vertical ? 1.0f : 0.0f, 0.0f}));
            total += timer.nsecsElapsed();
        }
        return double(total) / kRounds / 1e6;
    };
    // the same frame through a plugin that does nothing: copies in and out and the calls
    Wat idle;
    idle.pages = "160";
    idle.process = "(i32.const 0)";
    const std::string idlePath = writeModule("idle", idle.text());
    qint64 idleTotal = 0;
    for (int i = 0; i < kRounds; ++i) {
        auto frame = big;
        SandboxPlugins::Frame view;
        view.rgba = frame.data();
        view.width = fw;
        view.height = fh;
        view.bottomUp = true;
        QElapsedTimer timer;
        timer.start();
        Z_REQUIRE(SandboxPlugins::process(idlePath, "idle", view, {0.5f}, 0.0, 5000));
        idleTotal += timer.nsecsElapsed();
    }
    std::printf("  host overhead for a 1080p frame: %.2f ms\n", double(idleTotal) / kRounds / 1e6);
    std::printf("[PASS] span sort sorts every run, keeps the rest. 1080p rows/columns: noise %.1f/%.1f ms, "
                "gradient %.1f/%.1f ms\n", timeFrames(big, false), timeFrames(big, true),
                timeFrames(gradient, false), timeFrames(gradient, true));
}

std::vector<uint8_t> runFile(const std::string& path, int w, int h, unsigned seed) {
    auto pixels = noiseFrame(w, h, seed, 0, 255);
    Z_REQUIRE(runSort(path, pixels, w, h, {0.2f, 0.9f, 0.5f, 1.0f, 1.0f}));
    return pixels;
}

void testSdk() {
#ifndef Z_WASM_CLANG
    std::printf("[SKIP] no clang to rebuild the sdk example with\n");
#else
    const QString sdk = QStringLiteral(Z_SOURCE_PLUGINS_DIR) + "/sdk";
    const auto compile = [&](const QString& source, const QString& output, QString& log) {
        QProcess clang;
        clang.setProcessChannelMode(QProcess::MergedChannels);
        clang.start(QStringLiteral(Z_WASM_CLANG), {
            "--target=wasm32", "-O2", "-std=c++20", "-nostdlib", "-ffreestanding", "-fno-exceptions",
            "-fno-rtti", "-fno-threadsafe-statics", "-mbulk-memory", "-Wl,--no-entry", "-Wl,--strip-all",
            "-Wl,-z,stack-size=1048576", "-I", sdk, source, "-o", output});
        if (!clang.waitForFinished(120000)) return false;
        log = QString::fromLocal8Bit(clang.readAll());
        return clang.exitStatus() == QProcess::NormalExit && clang.exitCode() == 0;
    };
    // a toolchain without the wasm32 target or wasm-ld is not an sdk bug
    QString log;
    const QString probe = scratch->filePath("probe.cpp");
    {
        QFile file(probe);
        Z_REQUIRE(file.open(QIODevice::WriteOnly));
        file.write("extern \"C\" __attribute__((export_name(\"f\"))) int f() { return 1; }\n");
    }
    if (!compile(probe, scratch->filePath("probe.wasm"), log)) {
        std::printf("[SKIP] %s can't build wasm32 modules here: %s\n", Z_WASM_CLANG, qPrintable(log.left(300)));
        return;
    }

    const QString rebuilt = scratch->filePath("span_sort_rebuilt.wasm");
    if (!compile(sdk + "/examples/span_sort.cpp", rebuilt, log)) {
        std::printf("%s\n", qPrintable(log));
        Z_REQUIRE(false);
    }
    const std::string bundled = std::string(Z_SOURCE_PLUGINS_DIR) + "/Glitch/span_sort.wasm";
    for (unsigned seed : {1u, 2u}) {
        Z_REQUIRE(runFile(rebuilt.toStdString(), 97, 31, seed) == runFile(bundled, 97, 31, seed));
    }

    const QString check = scratch->filePath("sdk_check.wasm");
    if (!compile(QStringLiteral(Z_SANDBOX_TEST_DIR) + "/sdk_check.cpp", check, log)) {
        std::printf("%s\n", qPrintable(log));
        Z_REQUIRE(false);
    }
    std::string header, error;
    Z_REQUIRE(SandboxPlugins::describe(check.toStdString(), header, error));
    std::vector<uint8_t> pixels(64 * 4, 0);
    SandboxPlugins::Frame frame;
    frame.rgba = pixels.data();
    frame.width = 64;
    frame.height = 1;
    Z_REQUIRE(SandboxPlugins::process(check.toStdString(), "check", frame, {}, 0.0, 5000, &error));
    std::vector<float> out(64);
    std::memcpy(out.data(), pixels.data(), pixels.size());
    int n = 0;
    double worst = 0.0;
    const auto near = [&](double got, double want) {
        const double error = std::abs(got - want) / std::max(1.0, std::abs(want));
        worst = std::max(worst, error);
        return error < 4e-6;
    };
    for (const float x : {-10.0f, -3.0f, -1.0f, -0.25f, 0.0f, 0.5f, 2.0f, 7.5f}) {
        Z_REQUIRE(near(out[n++], std::sin(double(x))));
        Z_REQUIRE(near(out[n++], std::cos(double(x))));
        Z_REQUIRE(near(out[n++], std::exp(double(x))));
    }
    for (const float x : {1e-30f, 0.001f, 0.5f, 1.0f, 2.7f, 12345.0f}) Z_REQUIRE(near(out[n++], std::log(double(x))));
    Z_REQUIRE(near(out[n++], 1024.0) && near(out[n++], 3.0) && near(out[n++], -8.0));
    Z_REQUIRE(out[n++] == 1.0f);
    Z_REQUIRE(out[n++] == 7.0f);
    Z_REQUIRE(out[n++] == 1.0f);
    std::printf("[PASS] sdk: example rebuilds to the bundled module, math within %.1e, allocator, new/delete, constructors\n",
                worst);
#endif
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    Z_REQUIRE(dir.isValid());
    scratch = &dir;
    Z_REQUIRE(SandboxPlugins::available());
    testWellBehaved();
    testHostile();
    testSpanSort(std::string(Z_SOURCE_PLUGINS_DIR) + "/Glitch/span_sort.wasm");
    testSdk();
    SandboxPlugins::shutdown();
    std::printf("sandboxed plugin tests passed\n");
    return 0;
}

#else

int main() {
    Z_REQUIRE(!SandboxPlugins::available());
    std::string header, error;
    Z_REQUIRE(!SandboxPlugins::describe(std::string(Z_SOURCE_PLUGINS_DIR) + "/Glitch/span_sort.wasm", header, error));
    std::printf("[SKIP] built without wasmtime, sandboxed plugins are off\n");
    return 0;
}

#endif
