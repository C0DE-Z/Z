#include "engine/glwidget.h"
#include "engine/compositing.h"
#include "engine/pluginmanager.h"
#include "engine/sandboxplugins.h"
#include "engine/videoengine.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QKeyEvent>
#include <QMouseEvent>
#include "test_checks.h"
#include <cmath>
#include <cstdio>
#include <iostream>
#include <memory>

namespace {

constexpr int kSourceW = 320;
constexpr int kSourceH = 180;
constexpr uint8_t kGrey = 40;

DecodedVideoFrame greyFrame() {
    DecodedVideoFrame frame;
    frame.width = kSourceW;
    frame.height = kSourceH;
    frame.rgbData.assign(static_cast<size_t>(kSourceW) * kSourceH * 3, kGrey);
    return frame;
}

std::vector<uint8_t> render(GLWidget& widget, int w, int h) {
    std::vector<uint8_t> rgba;
    const bool ok = widget.renderExportFrame(w, h, rgba);
    Z_REQUIRE(ok);
    return rgba;
}

// normalize to a common sample grid before comparing renders
template <typename Predicate>
std::vector<uint8_t> sampleGrid(const std::vector<uint8_t>& rgba, int w, int h, Predicate predicate) {
    constexpr int gw = 64;
    constexpr int gh = 36;
    std::vector<uint8_t> grid(gw * gh);
    for (int gy = 0; gy < gh; ++gy) {
        for (int gx = 0; gx < gw; ++gx) {
            const int x = std::min(w - 1, static_cast<int>((gx + 0.5) * w / gw));
            const int y = std::min(h - 1, static_cast<int>((gy + 0.5) * h / gh));
            grid[gy * gw + gx] = predicate(&rgba[(static_cast<size_t>(y) * w + x) * 4]) ? 1 : 0;
        }
    }
    return grid;
}

double fraction(const std::vector<uint8_t>& grid) {
    size_t on = 0;
    for (uint8_t v : grid) on += v;
    return static_cast<double>(on) / grid.size();
}

double mismatch(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    size_t differ = 0;
    for (size_t i = 0; i < a.size(); ++i) differ += a[i] != b[i];
    return static_cast<double>(differ) / a.size();
}

const auto inverted = [](const uint8_t* px) { return px[0] > 128; };
const auto opaque = [](const uint8_t* px) { return px[3] > 128; };

} // namespace


namespace {
void sendMouse(QWidget& w, QEvent::Type type, QPointF pos, Qt::KeyboardModifiers modifiers = Qt::NoModifier,
    Qt::MouseButton button = Qt::LeftButton) {
    const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(button);
    QMouseEvent event(type, pos, w.mapToGlobal(pos), type == QEvent::MouseMove ? Qt::NoButton : button,
        held, modifiers);
    QApplication::sendEvent(&w, &event);
}

bool sendKey(QWidget& w, int key) {
    QKeyEvent override(QEvent::ShortcutOverride, key, Qt::NoModifier);
    QApplication::sendEvent(&w, &override);
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(&w, &press);
    return override.isAccepted();
}

void testPreviewEditing(GLWidget& widget) {
    // 400x400 widget: with no rotation/scale, normalized vertex (x, y) sits at (400x, 400y)
    ClipMask mask = MaskGenerator::createPolygonMask("edit", MaskPath::rectanglePoints());
    widget.setClipMasks({mask}, 0.0);
    widget.setActiveEditMask(&mask);

    int started = 0;
    std::vector<MaskPoint> lastPath;
    bool lastCurved = false;
    int insertedSegment = -1;
    float insertedT = -1.0f;
    int removedIndex = -1;
    std::vector<MaskPoint> drawn;
    MaskShapeType drawnShape = MaskShapeType::Rectangle;
    QObject::connect(&widget, &GLWidget::maskEditStarted, [&] { ++started; });
    QObject::connect(&widget, &GLWidget::maskPathEdited, [&](const std::vector<MaskPoint>& p, bool, bool curved) {
        lastPath = p;
        lastCurved = curved;
    });
    QObject::connect(&widget, &GLWidget::maskVertexInserted, [&](int segment, float t) {
        insertedSegment = segment;
        insertedT = t;
    });
    QObject::connect(&widget, &GLWidget::maskVertexRemoved, [&](int index) { removedIndex = index; });
    QObject::connect(&widget, &GLWidget::maskPathDrawn, [&](const std::vector<MaskPoint>& p, MaskShapeType shape) {
        drawn = p;
        drawnShape = shape;
    });

    // drag vertex 0
    sendMouse(widget, QEvent::MouseButtonPress, {100, 100});
    sendMouse(widget, QEvent::MouseMove, {120, 110});
    sendMouse(widget, QEvent::MouseButtonRelease, {120, 110});
    Z_REQUIRE(started == 1 && lastPath.size() == 4);
    Z_REQUIRE(std::abs(lastPath[0].x - 0.30f) < 0.005f && std::abs(lastPath[0].y - 0.275f) < 0.005f);
    Z_REQUIRE(widget.selectedMaskVertex() == 0);

    // ctrl-click the middle of the top edge inserts a vertex on segment 0
    sendMouse(widget, QEvent::MouseButtonPress, {200, 100}, Qt::ControlModifier);
    sendMouse(widget, QEvent::MouseButtonRelease, {200, 100}, Qt::ControlModifier);
    Z_REQUIRE(insertedSegment == 0 && std::abs(insertedT - 0.5f) < 0.05f);

    // select vertex 2 and press delete: the preview claims the key (so the
    // window's "delete clip" shortcut does not fire) and removes the point
    widget.setActiveEditMask(&mask);
    sendMouse(widget, QEvent::MouseButtonPress, {300, 300});
    sendMouse(widget, QEvent::MouseButtonRelease, {300, 300});
    Z_REQUIRE(widget.selectedMaskVertex() == 2);
    Z_REQUIRE(sendKey(widget, Qt::Key_Delete));
    Z_REQUIRE(removedIndex == 2);

    // alt-click toggles a corner into a smooth point and asks for a curved path
    sendMouse(widget, QEvent::MouseButtonPress, {100, 300}, Qt::AltModifier);
    sendMouse(widget, QEvent::MouseButtonRelease, {100, 300}, Qt::AltModifier);
    Z_REQUIRE(lastCurved && MaskPath::isSmooth(lastPath[3]));

    // clicking empty space edits nothing and creates nothing
    const int before = started;
    sendMouse(widget, QEvent::MouseButtonPress, {395, 20});
    sendMouse(widget, QEvent::MouseButtonRelease, {395, 20});
    Z_REQUIRE(started == before && drawn.empty() && widget.selectedMaskVertex() == -1);
    // without a selected vertex the preview leaves delete to the window
    Z_REQUIRE(!sendKey(widget, Qt::Key_Delete));

    // polygon tool: click three corners, enter closes
    widget.beginMaskDrawing(MaskShapeType::Polygon);
    for (const QPointF point : {QPointF(50, 50), QPointF(150, 50), QPointF(100, 150)}) {
        sendMouse(widget, QEvent::MouseButtonPress, point);
        sendMouse(widget, QEvent::MouseButtonRelease, point);
    }
    Z_REQUIRE(drawn.empty());
    Z_REQUIRE(sendKey(widget, Qt::Key_Return));
    Z_REQUIRE(drawn.size() == 3 && drawnShape == MaskShapeType::Polygon && !widget.isDrawingMask());
    Z_REQUIRE(std::abs(drawn[1].x - 0.375f) < 0.003f);

    // pen tool: dragging while placing a point makes it smooth; clicking the
    // first point closes the path
    drawn.clear();
    widget.beginMaskDrawing(MaskShapeType::Bezier);
    sendMouse(widget, QEvent::MouseButtonPress, {50, 50});
    sendMouse(widget, QEvent::MouseButtonRelease, {50, 50});
    sendMouse(widget, QEvent::MouseButtonPress, {200, 60});
    sendMouse(widget, QEvent::MouseMove, {240, 60});
    sendMouse(widget, QEvent::MouseButtonRelease, {240, 60});
    sendMouse(widget, QEvent::MouseButtonPress, {120, 200});
    sendMouse(widget, QEvent::MouseButtonRelease, {120, 200});
    sendMouse(widget, QEvent::MouseButtonPress, {52, 52});
    Z_REQUIRE(drawn.size() == 3 && drawnShape == MaskShapeType::Bezier);
    Z_REQUIRE(!MaskPath::isSmooth(drawn[0]) && MaskPath::isSmooth(drawn[1]));
    sendMouse(widget, QEvent::MouseButtonRelease, {52, 52});

    // freehand: a dragged circle becomes a simplified closed polygon
    drawn.clear();
    widget.beginMaskDrawing(MaskShapeType::Polygon, true);
    sendMouse(widget, QEvent::MouseButtonPress, {300, 200});
    for (int i = 1; i <= 120; ++i) {
        const double angle = 2.0 * 3.14159265 * i / 120.0;
        sendMouse(widget, QEvent::MouseMove, {200 + 100 * std::cos(angle), 200 + 100 * std::sin(angle)});
    }
    sendMouse(widget, QEvent::MouseButtonRelease, {300, 200});
    Z_REQUIRE(drawn.size() >= 8 && drawn.size() <= 96 && drawnShape == MaskShapeType::Polygon);

    // escape cancels drawing without creating a mask
    drawn.clear();
    widget.beginMaskDrawing(MaskShapeType::Bezier);
    sendMouse(widget, QEvent::MouseButtonPress, {50, 50});
    sendMouse(widget, QEvent::MouseButtonRelease, {50, 50});
    Z_REQUIRE(sendKey(widget, Qt::Key_Escape));
    Z_REQUIRE(drawn.empty() && !widget.isDrawingMask());

    // the edit copy is owned by the widget: destroying the source mask is safe
    {
        auto temporary = std::make_unique<ClipMask>(mask);
        widget.setActiveEditMask(temporary.get());
    }
    widget.renderFrameNow();
    widget.setActiveEditMask(nullptr);
    std::cout << "[PASS] Preview mask editing\n";
}
void testSequentialFrameSelection() {
    QTemporaryDir dir;
    Z_REQUIRE(dir.isValid());
    for (const int rate : {30, 60}) {
        const QString path = dir.filePath(QString("seq_%1.mp4").arg(rate));
        QProcess ffmpeg;
        ffmpeg.start("ffmpeg", {"-v", "error", "-y", "-f", "lavfi",
            "-i", QString("testsrc2=size=160x90:rate=%1").arg(rate),
            "-frames:v", "90", "-c:v", "mpeg4", "-q:v", "3", path});
        if (!ffmpeg.waitForStarted(5000) || !ffmpeg.waitForFinished(30000) || ffmpeg.exitCode() != 0) {
            std::cout << "[SKIP] Sequential frame selection (ffmpeg CLI unavailable)\n";
            return;
        }
        auto& engine = VideoEngine::instance();
        const std::string clipId = "seq-test-" + std::to_string(rate);
        Z_REQUIRE(engine.loadVideo(clipId, path.toStdString()));
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < 90; ++i) {
                const double requested = static_cast<double>(i) / rate;
                // pass 1 also samples mid-frame times, as preview playback does
                const double t = pass == 0 ? requested : requested + 0.45 / rate;
                DecodedVideoFrame frame;
                Z_REQUIRE(engine.getFrame(clipId, t, frame));
                if (std::abs(frame.timestamp - requested) > 1e-3) {
                    std::cerr << "rate " << rate << " frame " << i << " pass " << pass
                              << ": got pts " << frame.timestamp << " expected " << requested << "\n";
                    Z_REQUIRE(false);
                }
            }
        }
    }
    std::cout << "[PASS] Sequential frame selection (30/60 fps, no dup/drop)\n";
}

// an export waits for the decode-ahead worker instead of decoding every frame a second time
void testExportFramesComeFromTheWorker() {
    QTemporaryDir dir;
    Z_REQUIRE(dir.isValid());
    const QString path = dir.filePath("worker.mp4");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=30",
        "-frames:v", "90", "-c:v", "mpeg4", "-q:v", "3", path});
    if (!ffmpeg.waitForStarted(5000) || !ffmpeg.waitForFinished(30000) || ffmpeg.exitCode() != 0) {
        std::cout << "[SKIP] Export frames from the worker (ffmpeg CLI unavailable)\n";
        return;
    }
    auto& engine = VideoEngine::instance();
    const std::string clipId = "worker-test";
    constexpr int frames = 60;
    Z_REQUIRE(engine.loadVideo(clipId, path.toStdString()));
    std::vector<std::vector<uint8_t>> reference;
    for (int i = 0; i < frames; ++i) {
        DecodedVideoFrame frame;
        Z_REQUIRE(engine.getFrame(clipId, i / 30.0, frame));
        reference.push_back(std::move(frame.rgbData));
    }

    // loading again drops the cached frames, so everything below has to be decoded afresh
    Z_REQUIRE(engine.loadVideo(clipId, path.toStdString()));
    Z_REQUIRE(!engine.waitForFrame(clipId, 0.0, 50)); // nothing is decoding ahead yet
    engine.setExportPrefetch(true);
    engine.setAsyncDecodeEnabled(true);
    for (int i = 0; i < frames; ++i) {
        const double t = i / 30.0;
        auto frame = engine.tryGetCachedFramePtr(clipId, t);
        if (!frame) frame = engine.waitForFrame(clipId, t, 5000);
        Z_REQUIRE(frame && frame->rgbData == reference[static_cast<size_t>(i)]);
        engine.requestFrameAsync(clipId, t);
    }
    // nothing to wait for: these have to come back at once, not after the timeout
    QElapsedTimer prompt;
    prompt.start();
    Z_REQUIRE(!engine.waitForFrame("no-such-clip", 0.0, 5000));
    Z_REQUIRE(!engine.waitForFrame(clipId, 60.0, 5000)); // past the end of the clip
    Z_REQUIRE(prompt.elapsed() < 1000);
    engine.setAsyncDecodeEnabled(false);
    engine.setExportPrefetch(false);
    std::cout << "[PASS] Export frames come from the decode-ahead worker and match a direct decode\n";
}

// a picture is one frame for the whole timeline: every time gets the same cached frame
void testPictureThroughEngine() {
    QTemporaryDir dir;
    Z_REQUIRE(dir.isValid());
    const QString path = dir.filePath("picture.png");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=320x180", "-frames:v", "1", path});
    if (!ffmpeg.waitForStarted(5000) || !ffmpeg.waitForFinished(30000) || ffmpeg.exitCode() != 0) {
        std::cout << "[SKIP] Pictures through the engine (ffmpeg CLI unavailable)\n";
        return;
    }
    auto& engine = VideoEngine::instance();
    Z_REQUIRE(engine.loadVideo("picture", path.toStdString()));
    Z_REQUIRE(engine.isStill("picture") && engine.isPicture("picture") && engine.hasVideoStream("picture"));
    Z_REQUIRE(engine.getDuration("picture") == 0.0);
    const auto first = engine.getFramePtr("picture", 0.0);
    const auto later = engine.getFramePtr("picture", 42.0);
    const auto before = engine.getFramePtr("picture", -1.5);
    Z_REQUIRE(first && first == later && first == before && first->width == 320);
    Z_REQUIRE(engine.tryGetCachedFramePtr("picture", 1000.0) == first);
    engine.clear();
    std::cout << "[PASS] A picture is one cached frame for every time\n";
}

// a small project has its sources open before the first frame is asked for. a big one leaves the rest asleep
void testFirstSourcesWarmUp() {
    QTemporaryDir dir;
    Z_REQUIRE(dir.isValid());
    const QString path = dir.filePath("warm.mp4");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=160x90:rate=30",
        "-frames:v", "30", "-c:v", "mpeg4", "-q:v", "3", path});
    if (!ffmpeg.waitForStarted(5000) || !ffmpeg.waitForFinished(30000) || ffmpeg.exitCode() != 0) {
        std::cout << "[SKIP] Source warm up (ffmpeg CLI unavailable)\n";
        return;
    }
    auto& engine = VideoEngine::instance();
    engine.clear();
    for (int i = 0; i < 6; ++i) Z_REQUIRE(engine.loadVideo("warm-" + std::to_string(i), path.toStdString()));
    // four sources, each with a cursor for the ui and one for the decode-ahead worker
    QElapsedTimer wait;
    wait.start();
    while (engine.awakeDecoderCount() < 8 && wait.elapsed() < 10000) QThread::msleep(10);
    QThread::msleep(150);
    Z_REQUIRE(engine.awakeDecoderCount() == 8);
    // the sweep leaves alone what the editor says is on screen
    engine.keepAwake({"warm-0"});
    Z_REQUIRE(engine.sleepIdleDecoders(100) == 6 && engine.awakeDecoderCount() == 2);
    Z_REQUIRE(engine.sleepIdleDecoders(0) == 2 && engine.awakeDecoderCount() == 0);
    DecodedVideoFrame frame;
    Z_REQUIRE(engine.getFrame("warm-5", 0.0, frame) && frame.width == 160);
    Z_REQUIRE(engine.awakeDecoderCount() >= 1);
    engine.clear();
    Z_REQUIRE(engine.awakeDecoderCount() == 0);
    std::cout << "[PASS] The first sources warm up in the background, the rest sleep until used\n";
}
} // namespace

// a sandboxed c++ plugin sees row 0 at the top, runs at its own place in the
// stack and goes through effect masks like a shader
static void testSandboxedEffect(GLWidget& widget) {
    if (!SandboxPlugins::available()) {
        std::cout << "[SKIP] Built without the WebAssembly runtime\n";
        return;
    }
    const ShaderPlugin* sort = PluginManager::instance().findPlugin("span_sort");
    const ShaderPlugin* invertPlugin = PluginManager::instance().findPlugin("invert");
    Z_REQUIRE(sort && sort->sandboxed && invertPlugin && !invertPlugin->sandboxed);
    widget.setClipMasks({}, 0.0);
    // one half bright, one half dark, both inside the default sort band
    DecodedVideoFrame halves = greyFrame();
    const auto fillHalves = [&](bool brightFirstRows) {
        for (int y = 0; y < kSourceH; ++y) {
            const bool bright = (y < kSourceH / 2) == brightFirstRows;
            std::fill_n(&halves.rgbData[static_cast<size_t>(y) * kSourceW * 3], kSourceW * 3, bright ? 180 : 90);
        }
    };
    fillHalves(true);
    const auto draw = [&](std::vector<AppliedEffect> effects) {
        widget.setActiveEffects(effects);
        widget.updateFrame(halves);
        return render(widget, kSourceW, kSourceH);
    };
    const auto rowLevel = [](const std::vector<uint8_t>& rgba, int y) {
        int sum = 0;
        for (int x = 40; x < kSourceW - 40; ++x) sum += rgba[(static_cast<size_t>(y) * kSourceW + x) * 4 + 1];
        return sum / (kSourceW - 80);
    };
    const int top = 4, bottom = kSourceH - 5;
    auto plain = draw({});
    // whichever way frames are stored, the bright half has to be at the top of the picture
    if (rowLevel(plain, top) < rowLevel(plain, bottom)) {
        fillHalves(false);
        plain = draw({});
    }
    Z_REQUIRE(rowLevel(plain, top) > rowLevel(plain, bottom) + 60);

    AppliedEffect columns;
    columns.instanceId = "fx-span-sort";
    columns.pluginId = "span_sort";
    columns.parameters = sort->parameters;
    for (auto& param : columns.parameters) {
        if (param.name == "vertical") param.currentVal = 1.0;
    }
    AppliedEffect invert;
    invert.instanceId = "fx-invert-bundled";
    invert.pluginId = "invert";
    invert.parameters = invertPlugin->parameters;

    // columns sorted dark first put the dark half at the top of the picture
    const auto sorted = draw({columns});
    Z_REQUIRE(rowLevel(sorted, top) + 60 < rowLevel(sorted, bottom));
    // the stack order holds: inverting first leaves dark on top, inverting after flips it
    const auto invertThenSort = draw({invert, columns});
    const auto sortThenInvert = draw({columns, invert});
    Z_REQUIRE(rowLevel(invertThenSort, top) + 60 < rowLevel(invertThenSort, bottom));
    Z_REQUIRE(rowLevel(sortThenInvert, top) > rowLevel(sortThenInvert, bottom) + 60);

    // the default rectangle mask keeps the corners untouched
    AppliedEffect masked = columns;
    masked.instanceId = "fx-span-sort-masked";
    masked.maskRefs = {{"rect", false}};
    ClipMask rect = MaskGenerator::createRectangleMask("rect");
    rect.feather = 0.0;
    widget.setClipMasks({rect}, 0.0);
    const auto inside = draw({masked});
    widget.setClipMasks({}, 0.0);
    const auto at = [](const std::vector<uint8_t>& rgba, int x, int y) {
        return int(rgba[(static_cast<size_t>(y) * kSourceW + x) * 4 + 1]);
    };
    const int nearMiddle = kSourceH / 2 - 12;
    Z_REQUIRE(std::abs(at(inside, 3, 3) - at(plain, 3, 3)) <= 2);
    Z_REQUIRE(std::abs(at(inside, kSourceW / 2, nearMiddle) - at(sorted, kSourceW / 2, nearMiddle)) <= 2);
    Z_REQUIRE(std::abs(at(sorted, kSourceW / 2, nearMiddle) - at(plain, kSourceW / 2, nearMiddle)) > 60);
    widget.setActiveEffects({});
    Z_REQUIRE(SandboxPlugins::failure(sort->filePath).empty());
    std::cout << "[PASS] Sandboxed plugin: orientation, stack order and masks\n";
}

static void testMaskedLogic(GLWidget& widget) {
    const auto logic = [](const std::string& id) {
        AppliedEffect e;
        e.instanceId = id;
        e.pluginId = id;
        e.parameters = {{"bits", "Mask", 0, 1, 1, 1, false, AnimationCurve(1)}};
        return e;
    };
    const auto draw = [&](int i, uint8_t intensity) {
        auto f = greyFrame();
        f.timestamp = i / 30.0;
        std::fill(f.rgbData.begin(), f.rgbData.end(), intensity);
        widget.setPlaybackTime(f.timestamp);
        widget.updateFrame(std::move(f));
        return render(widget, kSourceW, kSourceH);
    };
    constexpr int centre = (kSourceW * (kSourceH / 2) + kSourceW / 2) * 4;
    constexpr int left = (kSourceW * (kSourceH / 2) + 10) * 4;
    constexpr int right = (kSourceW * (kSourceH / 2) + kSourceW - 10) * 4;
    ClipMask shape = MaskGenerator::createRectangleMask("matte");
    shape.feather = 0;
    widget.setClipMasks({shape}, 0);
    auto inside = logic("cpu_xor");
    inside.maskRefs = {{"matte", false}};
    auto outside = logic("cpu_nand");
    outside.maskRefs = {{"matte", true}};
    widget.setActiveEffects({inside, outside}, SIZE_MAX, "shared-matte");
    for (int i = 0; i < 8; ++i) {
        const auto still = draw(i, 170);
        Z_REQUIRE(still[centre] == 0 && still[left] == 85);
        Z_REQUIRE(render(widget, kSourceW, kSourceH) == still);
    }
    widget.setClipMasks({}, 0);
    widget.setMaskEnabled(true);
    widget.setMaskInverted(false);
    widget.setMaskData(2, 1, {255, 0});
    auto masked = logic("cpu_or");
    masked.maskRefs = {{"@tracked", false}};
    widget.setActiveEffects({masked}, SIZE_MAX, "person");
    draw(0, 170);
    const auto next = draw(1, 17);
    Z_REQUIRE(next[left] == 187 && next[right] == 17);
    Z_REQUIRE(next == draw(1, 17));
    widget.setMaskInverted(true);
    const auto inverted = draw(1, 17);
    Z_REQUIRE(inverted[left] == 17 && inverted[right] == 187);
    widget.setMaskInverted(false);
    widget.setMaskData(0, 0, {});
    const auto missing = draw(1, 17);
    Z_REQUIRE(missing[left] == 17 && missing[right] == 17);
    widget.setMaskData(2, 1, {255, 0});
    widget.setActiveEffects({masked}, SIZE_MAX, "another-clip");
    const auto fresh = draw(2, 32);
    Z_REQUIRE(fresh[left] == 32 && fresh[right] == 32);
    masked.pluginId = "gpu_or";
    masked.parameters = PluginManager::instance().findPlugin(masked.pluginId)->parameters;
    widget.setActiveEffects({masked});
    const auto gpu = draw(3, 17);
    Z_REQUIRE(gpu[left] == 81 && gpu[right] == 17);
    widget.setMaskData(0, 0, {});
    const auto noSubject = draw(4, 17);
    Z_REQUIRE(noSubject[left] == 17 && noSubject[right] == 17);
    widget.setMaskEnabled(false);
    for (const auto& plugin : PluginManager::instance().getPlugins()) {
        if (plugin.category != "Bitwise Logic") continue;
        AppliedEffect e;
        e.pluginId = plugin.id;
        e.parameters = plugin.parameters;
        widget.setActiveEffects({e}, SIZE_MAX, plugin.id);
        const auto still = draw(0, 170);
        for (int i = 1; i <= 6; ++i) Z_REQUIRE(still == draw(i, 170));
    }
    widget.setActiveEffects({});
    widget.releaseExportTargets();
    std::cout << "[PASS] Masked CPU/GPU logic, missing subjects, stable stills and repeated PTS\n";
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir pluginDir;
    Z_REQUIRE(pluginDir.isValid());
    {
        QFile frag(pluginDir.filePath("test_invert.frag"));
        Z_REQUIRE(frag.open(QIODevice::WriteOnly));
        frag.write("#version 330 core\n// @name Test Invert\nin vec2 TexCoord;\nout vec4 FragColor;\n"
                   "uniform sampler2D videoTexture;\n"
                   "void main() { vec4 c = texture(videoTexture, TexCoord); FragColor = vec4(1.0 - c.rgb, c.a); }\n");
    }
    {
        // half the current frame, half the previous output: the result
        // depends on the feedback history
        QFile frag(pluginDir.filePath("test_feedback.frag"));
        Z_REQUIRE(frag.open(QIODevice::WriteOnly));
        frag.write("#version 330 core\n// @name Test Feedback\nin vec2 TexCoord;\nout vec4 FragColor;\n"
                   "uniform sampler2D videoTexture;\nuniform sampler2D feedbackTexture;\n"
                   "void main() { vec4 c = texture(videoTexture, TexCoord); vec4 p = texture(feedbackTexture, TexCoord);"
                   " FragColor = vec4(mix(c.rgb, p.rgb, 0.5), 1.0); }\n");
    }
    {
        QFile frag(pluginDir.filePath("test_blue.frag"));
        Z_REQUIRE(frag.open(QIODevice::WriteOnly));
        frag.write("#version 330 core\n// @name Test Blue\nin vec2 TexCoord;\nout vec4 FragColor;\n"
                   "uniform sampler2D videoTexture;\n"
                   "void main() { vec4 c = texture(videoTexture, TexCoord); FragColor = vec4(c.rg, 1.0, c.a); }\n");
    }
    PluginManager::instance().scanPluginsDir(pluginDir.path().toStdString());
    Z_REQUIRE(PluginManager::instance().findPlugin("test_invert"));

    GLWidget widget;
    widget.resize(400, 400); // deliberately not the source's 16:9 shape
    widget.show();
    QElapsedTimer timer;
    timer.start();
    while (!widget.context() && timer.elapsed() < 5000) app.processEvents();
    app.processEvents();
    if (!widget.context() || !widget.context()->isValid()) {
        std::cout << "[SKIP] No OpenGL context available\n";
        return 0;
    }
    widget.updateFrame(greyFrame());
    std::vector<uint8_t> probe;
    if (!widget.renderExportFrame(kSourceW, kSourceH, probe)) {
        std::cout << "[SKIP] Renderer unavailable (OpenGL 3.3 shaders failed)\n";
        return 0;
    }

    // referenced mask
    AppliedEffect invert;
    invert.instanceId = "fx-invert";
    invert.pluginId = "test_invert";
    invert.maskRefs = {{"rect", false}};
    widget.setActiveEffects({invert});
    ClipMask rect = MaskGenerator::createRectangleMask("rect");
    rect.feather = 0.0;
    rect.rotation = 30.0;
    rect.expansion = 40.0;
    widget.setClipMasks({rect}, 0.0);

    widget.updateFrame(greyFrame());
    const auto small = sampleGrid(render(widget, 320, 180), 320, 180, inverted);
    widget.updateFrame(greyFrame());
    const auto large = sampleGrid(render(widget, 1280, 720), 1280, 720, inverted);
    widget.updateFrame(greyFrame());
    const auto squareOut = sampleGrid(render(widget, 480, 480), 480, 480, inverted);
    std::printf("effect mask coverage %.3f / %.3f / %.3f, mismatch %.3f %.3f\n",
        fraction(small), fraction(large), fraction(squareOut), mismatch(small, large), mismatch(small, squareOut));
    Z_REQUIRE(fraction(small) > 0.2 && fraction(small) < 0.6);
    Z_REQUIRE(mismatch(small, large) < 0.02);      // export size does not change the mask
    Z_REQUIRE(mismatch(small, squareOut) < 0.02);  // nor does a different output aspect

    // the preview (widget-sized, square) matches the export too
    widget.updateFrame(greyFrame());
    widget.renderFrameNow();
    const QImage preview = widget.grabRenderedFrame().convertToFormat(QImage::Format_RGBA8888);
    Z_REQUIRE(!preview.isNull());
    std::vector<uint8_t> previewPixels(preview.constBits(), preview.constBits() + preview.sizeInBytes());
    const auto previewGrid = sampleGrid(previewPixels, preview.width(), preview.height(), inverted);
    const auto previewGridFlipped = [&] {
        // grabRenderedFrame returns a top-down image; guard against either orientation
        std::vector<uint8_t> flipped(previewGrid.size());
        for (int y = 0; y < 36; ++y) std::copy_n(&previewGrid[(35 - y) * 64], 64, &flipped[y * 64]);
        return flipped;
    }();
    const double previewMismatch = std::min(mismatch(small, previewGrid), mismatch(small, previewGridFlipped));
    std::printf("preview vs export mismatch %.3f\n", previewMismatch);
    Z_REQUIRE(previewMismatch < 0.02);

    // unreferenced mask
    AppliedEffect unmasked = invert;
    unmasked.maskRefs.clear();
    widget.setActiveEffects({unmasked});
    widget.setClipMasks({rect}, 0.0);
    widget.updateFrame(greyFrame());
    Z_REQUIRE(fraction(sampleGrid(render(widget, 320, 180), 320, 180, inverted)) > 0.99);

    // opaque exports must flatten cutouts over black
    widget.setActiveEffects({});
    ClipMask ellipse = MaskGenerator::createEllipseMask("cut");
    ellipse.feather = 0.0;
    ellipse.maskSourceClip = true;
    widget.setClipMasks({ellipse}, 0.0);
    widget.updateFrame(greyFrame());
    auto cut = render(widget, 640, 360);
    const double alphaCoverage = fraction(sampleGrid(cut, 640, 360, opaque));
    std::printf("clip cut-out alpha coverage %.3f (ellipse area %.3f)\n", alphaCoverage, 3.14159265 * 0.0625);
    Z_REQUIRE(std::abs(alphaCoverage - 3.14159265 * 0.0625) < 0.03);
    flattenRgbaOntoBlack(cut.data(), cut.size() / 4);
    Z_REQUIRE(cut[0] == 0 && cut[3] == 255);                              // corner: masked out -> black
    const size_t centre = (static_cast<size_t>(180) * 640 + 320) * 4;
    Z_REQUIRE(cut[centre] == kGrey && cut[centre + 3] == 255);            // centre: untouched footage

    // remove inside
    ellipse.excludeRegion = true;
    widget.setClipMasks({ellipse}, 0.0);
    widget.updateFrame(greyFrame());
    const double holeCoverage = fraction(sampleGrid(render(widget, 640, 360), 640, 360, opaque));
    std::printf("clip remove-inside alpha coverage %.3f\n", holeCoverage);
    Z_REQUIRE(std::abs(holeCoverage - (1.0 - 3.14159265 * 0.0625)) < 0.03);
    ellipse.excludeRegion = false;

    // outside reference
    AppliedEffect outsideBlock = invert;
    outsideBlock.maskRefs = {{"block", true}};
    widget.setActiveEffects({outsideBlock});
    ClipMask block = MaskGenerator::createEllipseMask("block");
    block.feather = 0.0;
    widget.setClipMasks({block}, 0.0);
    widget.updateFrame(greyFrame());
    const double effectCoverage = fraction(sampleGrid(render(widget, 640, 360), 640, 360, inverted));
    std::printf("effects-off coverage %.3f\n", effectCoverage);
    Z_REQUIRE(std::abs(effectCoverage - (1.0 - 3.14159265 * 0.0625)) < 0.03);
    widget.setActiveEffects({});

    {
        AppliedEffect blue;
        blue.instanceId = "layer-blue";
        blue.pluginId = "test_blue";
        blue.maskRefs = {{"layer-rect", false}};
        AppliedEffect clipInvert = invert;
        clipInvert.maskRefs = {{"clip-ellipse", false}};
        widget.setActiveEffects({clipInvert, blue}, 1);
        ClipMask clipEllipse = MaskGenerator::createEllipseMask("clip-ellipse");
        clipEllipse.feather = 0.0;
        ClipMask layerRect = MaskGenerator::createRectangleMask("layer-rect");
        layerRect.feather = 0.0;
        layerRect.posX = 0.25;            // left quarter centre
        layerRect.posXCurve.insertKeyframe(100.0, 0.25); // timeline-time key
        layerRect.posXCurve.insertKeyframe(110.0, 0.75);
        widget.setClipMasks({clipEllipse}, 0.0);
        widget.setLayerMasks({layerRect}, 100.0);
        widget.updateFrame(greyFrame());
        auto layered = render(widget, 640, 360);
        const auto blueGrid = sampleGrid(layered, 640, 360, [](const uint8_t* px) { return px[2] == 255; });
        const auto invertGrid = sampleGrid(layered, 640, 360, inverted);
        std::printf("layer effect coverage %.3f (rect 0.250), clip effect coverage %.3f (ellipse 0.196)\n",
            fraction(blueGrid), fraction(invertGrid));
        Z_REQUIRE(std::abs(fraction(blueGrid) - 0.25) < 0.03);
        Z_REQUIRE(std::abs(fraction(invertGrid) - 3.14159265 * 0.0625) < 0.03);
        // left-centre is blue (layer mask), frame centre is inverted (clip mask)
        Z_REQUIRE(blueGrid[18 * 64 + 16] == 1 && blueGrid[18 * 64 + 48] == 0);
        Z_REQUIRE(invertGrid[18 * 64 + 32] == 1);

        // layer masks follow the layer time: at 110 s the rectangle is on the right
        widget.setLayerMasks({layerRect}, 110.0);
        widget.updateFrame(greyFrame());
        const auto blueLater = sampleGrid(render(widget, 640, 360), 640, 360, [](const uint8_t* px) { return px[2] == 255; });
        Z_REQUIRE(blueLater[18 * 64 + 48] == 1 && blueLater[18 * 64 + 16] == 0);

        // layer cut-out stacks on the clip cut-out: clip keeps the ellipse,
        // the layer removes a small rectangle from its centre
        widget.setActiveEffects({});
        ClipMask clipCut = MaskGenerator::createEllipseMask("clip-cut");
        clipCut.feather = 0.0;
        clipCut.maskSourceClip = true;
        ClipMask layerHole = MaskGenerator::createRectangleMask("layer-hole");
        layerHole.feather = 0.0;
        layerHole.maskSourceClip = true;
        layerHole.excludeRegion = true;
        layerHole.scaleX = layerHole.scaleY = 0.2;
        widget.setClipMasks({clipCut}, 0.0);
        widget.setLayerMasks({layerHole}, 0.0);
        widget.updateFrame(greyFrame());
        const auto alphaGrid = sampleGrid(render(widget, 640, 360), 640, 360, opaque);
        const double expected = 3.14159265 * 0.0625 - 0.1 * 0.1;
        std::printf("clip cut-out minus layer hole: %.3f (expected %.3f)\n", fraction(alphaGrid), expected);
        Z_REQUIRE(std::abs(fraction(alphaGrid) - expected) < 0.03);
        Z_REQUIRE(alphaGrid[18 * 64 + 32] == 0);   // centre removed by the layer
        Z_REQUIRE(alphaGrid[18 * 64 + 24] == 1);   // rest of the clip ellipse kept
        widget.setLayerMasks({}, 0.0);
        widget.setClipMasks({}, 0.0);
    }

    // 3d2. one mask, two effects on opposite sides: invert inside the
    // ellipse, blue outside it (per-effect references, not per mask)
    {
        AppliedEffect inside = invert;
        inside.maskRefs = {{"shared", false}};
        AppliedEffect outside;
        outside.instanceId = "fx-blue";
        outside.pluginId = "test_blue";
        outside.maskRefs = {{"shared", true}};
        widget.setActiveEffects({inside, outside});
        ClipMask shared = MaskGenerator::createEllipseMask("shared");
        shared.feather = 0.0;
        widget.setClipMasks({shared}, 0.0);
        widget.setLayerMasks({}, 0.0);
        widget.updateFrame(greyFrame());
        const auto pixels = render(widget, 640, 360);
        const auto blueGrid = sampleGrid(pixels, 640, 360, [](const uint8_t* px) { return px[2] == 255; });
        const auto invertGrid = sampleGrid(pixels, 640, 360, inverted);
        std::printf("shared mask: inside effect %.3f, outside effect %.3f (ellipse %.3f)\n",
            fraction(invertGrid), fraction(blueGrid), 3.14159265 * 0.0625);
        Z_REQUIRE(std::abs(fraction(invertGrid) - 3.14159265 * 0.0625) < 0.03);
        Z_REQUIRE(std::abs(fraction(blueGrid) - (1.0 - 3.14159265 * 0.0625)) < 0.03);
        Z_REQUIRE(invertGrid[18 * 64 + 32] == 1 && blueGrid[18 * 64 + 32] == 0);   // centre
        Z_REQUIRE(invertGrid[1 * 64 + 1] == 0 && blueGrid[1 * 64 + 1] == 1);       // corner
        widget.setActiveEffects({});
        widget.setClipMasks({}, 0.0);
    }

    // 3d3. the tracked-subject (detection) mask limits only effects that
    // reference it; an outside reference takes the rest of the frame
    {
        std::vector<uint8_t> subject(64 * 36, 0);
        for (int y = 0; y < 36; ++y) {
            for (int x = 0; x < 32; ++x) subject[static_cast<size_t>(y) * 64 + x] = 255; // left half
        }
        widget.setMaskEnabled(true);
        widget.setMaskInverted(false);
        widget.setMaskData(64, 36, subject);
        AppliedEffect tracked = invert;
        tracked.maskRefs = {{"@tracked", false}};
        widget.setActiveEffects({tracked});
        widget.updateFrame(greyFrame());
        const double insideShare = fraction(sampleGrid(render(widget, 640, 360), 640, 360, inverted));
        tracked.maskRefs = {{"@tracked", true}};
        widget.setActiveEffects({tracked});
        widget.updateFrame(greyFrame());
        const auto outsideGrid = sampleGrid(render(widget, 640, 360), 640, 360, inverted);
        widget.setActiveEffects({unmasked});
        widget.updateFrame(greyFrame());
        const double unreferenced = fraction(sampleGrid(render(widget, 640, 360), 640, 360, inverted));
        std::printf("tracked subjects: inside %.3f, outside %.3f, unreferenced %.3f\n",
            insideShare, fraction(outsideGrid), unreferenced);
        Z_REQUIRE(std::abs(insideShare - 0.5) < 0.04);
        Z_REQUIRE(std::abs(fraction(outsideGrid) - 0.5) < 0.04);
        Z_REQUIRE(outsideGrid[18 * 64 + 48] != outsideGrid[18 * 64 + 16]); // one side only
        Z_REQUIRE(unreferenced > 0.99);
        widget.setMaskEnabled(false);
        widget.setMaskData(0, 0, {});
        widget.setActiveEffects({});
    }

    // compare gpu conversion with the cpu reference
    {
        widget.setActiveEffects({});
        widget.setClipMasks({}, 0.0);
        DecodedVideoFrame gradient = greyFrame();
        for (int y = 0; y < kSourceH; ++y) {
            for (int x = 0; x < kSourceW; ++x) {
                uint8_t* px = &gradient.rgbData[(static_cast<size_t>(y) * kSourceW + x) * 3];
                px[0] = static_cast<uint8_t>(x * 255 / kSourceW);
                px[1] = static_cast<uint8_t>(y * 255 / kSourceH);
                px[2] = static_cast<uint8_t>((x ^ y) & 0xFF);
            }
        }
        widget.updateFrame(gradient);
        std::vector<uint8_t> rgbaOut;
        Z_REQUIRE(widget.renderExportFrame(kSourceW, kSourceH, rgbaOut));
        std::vector<uint8_t> cpu(static_cast<size_t>(kSourceW) * kSourceH * 3 / 2);
        rgbaToI420(rgbaOut.data(), kSourceW, kSourceH, cpu.data());
        widget.updateFrame(gradient);
        std::vector<uint8_t> gpu;
        Z_REQUIRE(widget.renderExportFrameYuv420(kSourceW, kSourceH, gpu));
        Z_REQUIRE(gpu.size() == cpu.size());
        int maxDiff = 0;
        for (size_t i = 0; i < gpu.size(); ++i) maxDiff = std::max(maxDiff, std::abs(int(gpu[i]) - int(cpu[i])));
        std::printf("GPU vs CPU I420 max difference: %d\n", maxDiff);
        Z_REQUIRE(maxDiff <= 1);
        // orientation matches the rgba export path (top-down rows) because the
        // reference above was computed from renderExportFrame's output

        // pipelined readback must preserve byte order with one frame of delay
        std::vector<DecodedVideoFrame> sequence;
        for (int k = 0; k < 4; ++k) {
            DecodedVideoFrame f = gradient;
            for (size_t i = 0; i < f.rgbData.size(); i += 3) f.rgbData[i] = static_cast<uint8_t>(f.rgbData[i] + 50 * k);
            sequence.push_back(std::move(f));
        }
        std::vector<std::vector<uint8_t>> expected;
        for (const auto& f : sequence) {
            widget.updateFrame(f);
            std::vector<uint8_t> ref;
            Z_REQUIRE(widget.renderExportFrameYuv420(kSourceW, kSourceH, ref));
            expected.push_back(std::move(ref));
        }
        std::vector<std::vector<uint8_t>> received;
        widget.resetExportYuv420Pipeline();
        for (const auto& f : sequence) {
            widget.updateFrame(f);
            std::vector<uint8_t> out;
            bool hasOutput = false;
            Z_REQUIRE(widget.renderExportFrameYuv420Pipelined(kSourceW, kSourceH, out, hasOutput));
            if (hasOutput) received.push_back(out);
        }
        std::vector<uint8_t> last;
        bool hasLast = false;
        Z_REQUIRE(widget.finishExportYuv420Pipeline(last, hasLast));
        Z_REQUIRE(hasLast);
        received.push_back(last);
        Z_REQUIRE(received.size() == expected.size());
        for (size_t k = 0; k < expected.size(); ++k) Z_REQUIRE(received[k] == expected[k]);
        bool hasExtra = true;
        std::vector<uint8_t> extra;
        Z_REQUIRE(widget.finishExportYuv420Pipeline(extra, hasExtra) && !hasExtra);
        std::cout << "[PASS] Pipelined YUV readback matches synchronous readback\n";
    }

    // disabled masks
    ellipse.enabled = false;
    widget.setClipMasks({ellipse}, 0.0);
    widget.updateFrame(greyFrame());
    Z_REQUIRE(fraction(sampleGrid(render(widget, 320, 180), 320, 180, opaque)) > 0.99);

    // optional visual check of the editing overlay (not asserted)
    const QString snapshotDir = qEnvironmentVariable("Z_TEST_SNAPSHOT_DIR");
    if (!snapshotDir.isEmpty()) {
        DecodedVideoFrame gradient = greyFrame();
        for (int y = 0; y < kSourceH; ++y) {
            for (int x = 0; x < kSourceW; ++x) {
                uint8_t* px = &gradient.rgbData[(static_cast<size_t>(y) * kSourceW + x) * 3];
                px[0] = static_cast<uint8_t>(40 + 180 * x / kSourceW);
                px[1] = static_cast<uint8_t>(60 + 120 * y / kSourceH);
                px[2] = 150;
            }
        }
        widget.resize(640, 360);
        app.processEvents();
        AppliedEffect fx;
        fx.instanceId = "fx-invert";
        fx.pluginId = "test_invert";
        widget.setActiveEffects({fx});
        ClipMask pen = MaskGenerator::createEllipseMask("pen", "Pen 1");
        MaskGenerator::convertToPath(pen);
        pen.points[1].x += 0.08f;
        pen.feather = 30.0;
        pen.expansion = 12.0;
        pen.rotation = 12.0;
        ClipMask hole = MaskGenerator::createRectangleMask("hole");
        hole.mode = MaskMode::Subtract;
        hole.scaleX = 0.35;
        hole.scaleY = 0.35;
        hole.feather = 0.0;
        widget.setClipMasks({pen, hole}, 0.0);
        widget.setActiveEditMask(&pen);
        widget.updateFrame(gradient);
        // select vertex 1 so its tangent handles show
        const QPointF v1(widget.width() * 0.83, widget.height() * 0.5);
        Q_UNUSED(v1);
        widget.renderFrameNow();
        widget.grab().save(snapshotDir + "/mask_overlay.png");
        widget.setActiveEditMask(nullptr);
        widget.resize(400, 400);
        app.processEvents();
        widget.setActiveEffects({});
    }

    // preview repaints must not alter export feedback history
    {
        widget.setClipMasks({}, 0.0);
        AppliedEffect feedback;
        feedback.instanceId = "fx-feedback";
        feedback.pluginId = "test_feedback";
        widget.setActiveEffects({feedback});
        std::vector<DecodedVideoFrame> frames;
        for (int k = 0; k < 4; ++k) {
            DecodedVideoFrame f = greyFrame();
            std::fill(f.rgbData.begin(), f.rgbData.end(), static_cast<uint8_t>(k % 2 ? 230 : 20));
            frames.push_back(std::move(f));
        }
        auto exportSequence = [&](bool previewRepaints) {
            widget.releaseExportTargets(); // each export starts from cleared targets
            std::vector<std::vector<uint8_t>> out;
            for (const auto& f : frames) {
                widget.updateFrame(f);
                std::vector<uint8_t> rgba;
                Z_REQUIRE(widget.renderExportFrame(320, 180, rgba));
                out.push_back(std::move(rgba));
                if (previewRepaints) {
                    widget.updateFrame(f);
                    widget.renderFrameNow(); // preview paint at the widget's 400x400
                }
            }
            return out;
        };
        const auto undisturbed = exportSequence(false);
        const auto withPreview = exportSequence(true);
        Z_REQUIRE(undisturbed.size() == withPreview.size());
        for (size_t k = 0; k < undisturbed.size(); ++k) Z_REQUIRE(undisturbed[k] == withPreview[k]);
        // the feedback really is in play: frame 2 mixes in earlier frames
        Z_REQUIRE(undisturbed[1] != undisturbed[3] || undisturbed[0] != undisturbed[2]);
        widget.setActiveEffects({});
        widget.releaseExportTargets();
        std::cout << "[PASS] Export frames are independent of preview repaints (feedback effects)\n";
    }

    widget.setClipMasks({}, 0.0);
    testPreviewEditing(widget);
    testSequentialFrameSelection();
    testExportFramesComeFromTheWorker();
    testFirstSourcesWarmUp();
    testPictureThroughEngine();

    {
        widget.setClipMasks({}, 0.0);
        PluginManager::instance().scanPluginsDir(Z_SOURCE_PLUGINS_DIR);
        int compiled = 0;
        std::vector<std::string> failed;
        for (const auto& bundled : PluginManager::instance().getPlugins()) {
            if (QString::fromStdString(bundled.category).startsWith("Transitions") || bundled.id == "object_mask") {
                continue;
            }
            AppliedEffect effect;
            effect.instanceId = "bundled-" + bundled.id;
            effect.pluginId = bundled.id;
            effect.parameters = bundled.parameters;
            widget.setActiveEffects({effect});
            widget.updateFrame(greyFrame());
            std::vector<uint8_t> out;
            Z_REQUIRE(widget.renderExportFrame(160, 90, out));
            const ShaderPlugin* compiledPlugin = PluginManager::instance().findPlugin(bundled.id);
            if (compiledPlugin && compiledPlugin->isCompiled) {
                ++compiled;
            } else {
                failed.push_back(bundled.id);
            }
        }
        for (const auto& id : failed) std::printf("bundled shader failed to compile: %s\n", id.c_str());
        Z_REQUIRE(failed.empty() && compiled > 50);
        widget.setActiveEffects({});
        std::printf("[PASS] All %d bundled effect shaders compile and render\n", compiled);
    }

    testSandboxedEffect(widget);
    testMaskedLogic(widget);

    // compare premultiplied pixels so changes in alpha count
    {
        widget.setClipMasks({}, 0.0);
        // not a whole second: time-driven effects (wave speed) must not land
        // on the same phase for every setting
        widget.setPlaybackTime(1.37);
        PluginManager::instance().scanPluginsDir(Z_SOURCE_PLUGINS_DIR);
        // gradients, a checkerboard and fine noise, so blurs, edge and noise
        // filters all have something to act on
        DecodedVideoFrame textured = greyFrame();
        uint32_t noiseState = 12345u;
        for (int y = 0; y < kSourceH; ++y) {
            for (int x = 0; x < kSourceW; ++x) {
                uint8_t* p = &textured.rgbData[(static_cast<size_t>(y) * kSourceW + x) * 3];
                noiseState = noiseState * 1664525u + 1013904223u;
                const int noise = static_cast<int>((noiseState >> 24) % 41) - 20;
                p[0] = static_cast<uint8_t>(std::clamp(30 + 200 * x / kSourceW + noise, 0, 255));
                p[1] = static_cast<uint8_t>(std::clamp((((x / 16 + y / 16) % 2) ? 200 : 40) + noise, 0, 255));
                p[2] = static_cast<uint8_t>(std::clamp(40 + 160 * y / kSourceH - noise, 0, 255));
            }
        }
        constexpr int kStrictW = 480;
        constexpr int kStrictH = 270;
        const auto premultiplied = [](std::vector<uint8_t> px) {
            for (size_t i = 0; i + 3 < px.size(); i += 4) {
                const unsigned a = px[i + 3];
                for (int c = 0; c < 3; ++c) px[i + c] = static_cast<uint8_t>((px[i + c] * a + 127) / 255);
            }
            return px;
        };
        const auto difference = [](const std::vector<uint8_t>& x, const std::vector<uint8_t>& y) {
            double sum = 0.0;
            size_t n = 0;
            for (size_t i = 0; i < x.size() && i < y.size(); ++i) {
                if (i % 4 == 3) continue;
                sum += std::abs(int(x[i]) - int(y[i]));
                ++n;
            }
            return n ? sum / n : 1e9;
        };
        const auto renderEffect = [&](const ShaderPlugin& plugin, const std::vector<ShaderParameter>& parameters) {
            AppliedEffect effect;
            effect.instanceId = "strict-" + plugin.id;
            effect.pluginId = plugin.id;
            effect.parameters = parameters;
            widget.setActiveEffects({effect});
            widget.updateFrame(textured);
            std::vector<uint8_t> out;
            Z_REQUIRE(widget.renderExportFrame(kStrictW, kStrictH, out));
            return premultiplied(out);
        };
        widget.setActiveEffects({});
        widget.updateFrame(textured);
        std::vector<uint8_t> plainOut;
        Z_REQUIRE(widget.renderExportFrame(kStrictW, kStrictH, plainOut));
        const auto plain = premultiplied(plainOut);
        int strictCount = 0;
        std::vector<std::string> problems;
        int analogCount = 0;
        for (const auto& plugin : PluginManager::instance().getPlugins()) {
            if (plugin.category != "Analog & FPV") continue;
            const auto enabled = renderEffect(plugin, plugin.parameters);
            auto params = plugin.parameters;
            for (auto& param : params) {
                if (param.name == "active") param.currentVal = 0;
            }
            const auto bypassed = renderEffect(plugin, params);
            const double onDelta = difference(enabled, plain);
            const double offDelta = difference(bypassed, plain);
            std::printf("[ANALOG] %s on %.4f off %.4f\n", plugin.id.c_str(), onDelta, offDelta);
            if (onDelta < 0.25 || offDelta > 0.01) problems.push_back(plugin.id + ": no visible default or broken bypass");
            ++analogCount;
        }
        Z_REQUIRE(analogCount == 7);
        for (const auto& plugin : PluginManager::instance().getPlugins()) {
            QFile file(QString::fromStdString(plugin.filePath));
            if (!file.open(QIODevice::ReadOnly)) continue;
            const QByteArray source = file.readAll();
            if (!source.contains("// @strict")) continue;
            const auto base = renderEffect(plugin, plugin.parameters);
            const ShaderPlugin* compiledPlugin = PluginManager::instance().findPlugin(plugin.id);
            if (!compiledPlugin || !compiledPlugin->isCompiled) {
                problems.push_back(plugin.id + ": does not compile");
                continue;
            }
            if (const QString shots = qEnvironmentVariable("Z_TEST_SNAPSHOT_DIR"); !shots.isEmpty()) {
                QImage(base.data(), kStrictW, kStrictH, QImage::Format_RGBA8888).copy()
                    .save(shots + QString("/effect_%1.png").arg(QString::fromStdString(plugin.id)));
            }
            const double fromPlain = difference(base, plain);
            if (source.contains("// @identity") && fromPlain > 1.5) {
                problems.push_back(plugin.id + ": changes the picture at its defaults (" + std::to_string(fromPlain) + ")");
            }
            if (!source.contains("// @identity") && plugin.parameters.empty() && fromPlain < 0.3) {
                problems.push_back(plugin.id + ": does nothing");
            }
            for (size_t i = 0; i < plugin.parameters.size(); ++i) {
                const auto& p = plugin.parameters[i];
                const std::vector<double> candidates = p.isBool ? std::vector<double>{p.defaultVal >= 0.5 ? 0.0 : 1.0}
                                                                : std::vector<double>{p.minVal, p.maxVal, 0.5 * (p.minVal + p.maxVal)};
                double strongest = 0.0;
                for (double candidate : candidates) {
                    auto changed = plugin.parameters;
                    changed[i].currentVal = candidate;
                    changed[i].curve = AnimationCurve(candidate);
                    strongest = std::max(strongest, difference(base, renderEffect(plugin, changed)));
                }
                if (strongest < 0.3) {
                    problems.push_back(plugin.id + ": parameter '" + p.name + "' has no visible effect (" + std::to_string(strongest) + ")");
                }
            }
            ++strictCount;
        }
        for (const auto& problem : problems) std::printf("effect problem: %s\n", problem.c_str());
        Z_REQUIRE(problems.empty() && strictCount >= 40);
        widget.setActiveEffects({});
        widget.setPlaybackTime(0.0);
        std::printf("[PASS] %d standard effects: every parameter visible, identities exact\n", strictCount);
    }

    // check transition endpoints and parameter sensitivity
    {
        widget.setActiveEffects({});
        widget.setClipMasks({}, 0.0);
        PluginManager::instance().scanPluginsDir(Z_SOURCE_PLUGINS_DIR);
        DecodedVideoFrame frameA = greyFrame();
        DecodedVideoFrame frameB = greyFrame();
        for (int y = 0; y < kSourceH; ++y) {
            for (int x = 0; x < kSourceW; ++x) {
                uint8_t* a = &frameA.rgbData[(static_cast<size_t>(y) * kSourceW + x) * 3];
                uint8_t* b = &frameB.rgbData[(static_cast<size_t>(y) * kSourceW + x) * 3];
                a[0] = static_cast<uint8_t>(30 + 200 * x / kSourceW);
                a[1] = static_cast<uint8_t>(((x / 16 + y / 16) % 2) ? 200 : 40);
                a[2] = 60;
                b[0] = 20;
                b[1] = static_cast<uint8_t>(40 + 180 * y / kSourceH);
                b[2] = static_cast<uint8_t>(((x / 24) % 2) ? 230 : 90);
            }
        }
        const auto renderTransition = [&](const std::string& id, double progress, const std::vector<std::pair<std::string, float>>& params) {
            // a moves with time (columns rotate) so temporal transitions have history to show
            DecodedVideoFrame movingA = frameA;
            const int shift = static_cast<int>(progress * 200.0) * 3;
            for (int y = 0; y < kSourceH; ++y) {
                uint8_t* row = &movingA.rgbData[static_cast<size_t>(y) * kSourceW * 3];
                std::rotate(row, row + (shift % (kSourceW * 3)), row + kSourceW * 3);
            }
            widget.updateTransitionFrames(progress <= 0.0 ? frameA : movingA, frameB, progress, id, params);
            std::vector<uint8_t> out;
            Z_REQUIRE(widget.renderExportFrame(160, 90, out));
            return out;
        };
        const auto renderPlain = [&](const DecodedVideoFrame& frame) {
            widget.updateFrame(frame);
            std::vector<uint8_t> out;
            Z_REQUIRE(widget.renderExportFrame(160, 90, out));
            return out;
        };
        const auto meanDiff = [](const std::vector<uint8_t>& x, const std::vector<uint8_t>& y) {
            double sum = 0.0;
            size_t n = 0;
            for (size_t i = 0; i < x.size() && i < y.size(); ++i) {
                if (i % 4 == 3) continue;
                sum += std::abs(int(x[i]) - int(y[i]));
                ++n;
            }
            return n ? sum / n : 1e9;
        };
        const auto plainA = renderPlain(frameA);
        const auto plainB = renderPlain(frameB);
        int checked = 0;
        std::vector<std::string> problems;
        for (const auto& plugin : PluginManager::instance().getPlugins()) {
            if (!QString::fromStdString(plugin.category).startsWith("Transitions") || plugin.codecTransition) continue;
            std::vector<std::pair<std::string, float>> defaults;
            for (const auto& p : plugin.parameters) defaults.emplace_back(p.name, static_cast<float>(p.defaultVal));
            const auto start = renderTransition(plugin.id, 0.0, defaults);
            const ShaderPlugin* compiledPlugin = PluginManager::instance().findPlugin(plugin.id);
            if (!compiledPlugin || !compiledPlugin->isCompiled) {
                problems.push_back(plugin.id + ": does not compile");
                continue;
            }
            const auto middle = renderTransition(plugin.id, 0.5, defaults);
            if (const QString shots = qEnvironmentVariable("Z_TEST_SNAPSHOT_DIR"); !shots.isEmpty()) {
                for (double progress : {0.25, 0.5, 0.75}) {
                    const auto pixels = renderTransition(plugin.id, progress, defaults);
                    QImage(pixels.data(), 160, 90, QImage::Format_RGBA8888).copy()
                        .save(shots + QString("/transition_%1_%2.png").arg(QString::fromStdString(plugin.id)).arg(qRound(progress * 100)));
                }
            }
            const auto end = renderTransition(plugin.id, 1.0, defaults);
            const double dStart = meanDiff(start, plainA);
            const double dEnd = meanDiff(end, plainB);
            const double dMiddle = std::min(meanDiff(middle, plainA), meanDiff(middle, plainB));
            std::printf("transition %-22s start-A %.2f end-B %.2f middle %.2f\n", plugin.id.c_str(), dStart, dEnd, dMiddle);
            if (dStart > 3.0) problems.push_back(plugin.id + ": progress 0 is not the outgoing clip");
            if (dEnd > 3.0) problems.push_back(plugin.id + ": progress 1 is not the incoming clip");
            if (dMiddle < 1.0) problems.push_back(plugin.id + ": nothing happens mid-transition");
            for (size_t i = 0; i < plugin.parameters.size(); ++i) {
                const auto& p = plugin.parameters[i];
                // try the range ends and the middle (an angle's ends are the same direction)
                std::vector<double> candidates = p.isBool ? std::vector<double>{p.defaultVal >= 0.5 ? 0.0 : 1.0}
                                                          : std::vector<double>{p.minVal, p.maxVal, 0.5 * (p.minVal + p.maxVal)};
                double effect = 0.0;
                const bool temporal = [&] {
                    QFile f(QString::fromStdString(plugin.filePath));
                    return f.open(QIODevice::ReadOnly) && f.readAll().contains("feedbackTexture");
                }();
                // temporal transitions depend on history: compare after a run of frames
                const auto runFrom = [&](const std::vector<std::pair<std::string, float>>& params, double progress) {
                    std::vector<uint8_t> last;
                    for (int k = 0; k <= 8; ++k) last = renderTransition(plugin.id, progress - 0.2 + 0.025 * k, params);
                    return last;
                };
                for (double candidate : candidates) {
                    auto changed = defaults;
                    changed[i].second = static_cast<float>(candidate);
                    for (double progress : {0.3, 0.5, 0.7}) {
                        effect = std::max(effect, temporal
                            ? meanDiff(runFrom(defaults, progress), runFrom(changed, progress))
                            : meanDiff(renderTransition(plugin.id, progress, defaults), renderTransition(plugin.id, progress, changed)));
                    }
                }
                if (effect < 0.3) problems.push_back(plugin.id + ": parameter '" + p.name + "' has no visible effect");
            }
            ++checked;
        }
        for (const auto& problem : problems) std::printf("transition problem: %s\n", problem.c_str());
        Z_REQUIRE(problems.empty() && checked >= 20);
        std::printf("[PASS] All %d bundled transitions: endpoints, motion and every parameter verified\n", checked);
    }
    SandboxPlugins::shutdown();
    std::cout << "[PASS] Render mask tests\n";
    return 0;
}
