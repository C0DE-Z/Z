// GPU render checks for clip masks: drives the real GLWidget pipeline that
// preview and export share. Requires an OpenGL 3.3 desktop context; the test
// reports SKIP (exit 0) when none is available, e.g. on a headless CI runner.
#include "engine/glwidget.h"
#include "engine/compositing.h"
#include "engine/pluginmanager.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QKeyEvent>
#include <QMouseEvent>
#include <cassert>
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
    assert(ok);
    return rgba;
}

// Binary map (on a 64x36 grid, nearest sample) of pixels matching `predicate`,
// so renders of different sizes and aspect ratios can be compared.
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
    // 400x400 widget: with no rotation/scale, normalized vertex (x, y) sits at (400x, 400y).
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

    // Drag vertex 0.
    sendMouse(widget, QEvent::MouseButtonPress, {100, 100});
    sendMouse(widget, QEvent::MouseMove, {120, 110});
    sendMouse(widget, QEvent::MouseButtonRelease, {120, 110});
    assert(started == 1 && lastPath.size() == 4);
    assert(std::abs(lastPath[0].x - 0.30f) < 0.005f && std::abs(lastPath[0].y - 0.275f) < 0.005f);
    assert(widget.selectedMaskVertex() == 0);

    // Ctrl-click the middle of the top edge inserts a vertex on segment 0.
    sendMouse(widget, QEvent::MouseButtonPress, {200, 100}, Qt::ControlModifier);
    sendMouse(widget, QEvent::MouseButtonRelease, {200, 100}, Qt::ControlModifier);
    assert(insertedSegment == 0 && std::abs(insertedT - 0.5f) < 0.05f);

    // Select vertex 2 and press Delete: the preview claims the key (so the
    // window's "delete clip" shortcut does not fire) and removes the point.
    widget.setActiveEditMask(&mask);
    sendMouse(widget, QEvent::MouseButtonPress, {300, 300});
    sendMouse(widget, QEvent::MouseButtonRelease, {300, 300});
    assert(widget.selectedMaskVertex() == 2);
    assert(sendKey(widget, Qt::Key_Delete));
    assert(removedIndex == 2);

    // Alt-click toggles a corner into a smooth point and asks for a curved path.
    sendMouse(widget, QEvent::MouseButtonPress, {100, 300}, Qt::AltModifier);
    sendMouse(widget, QEvent::MouseButtonRelease, {100, 300}, Qt::AltModifier);
    assert(lastCurved && MaskPath::isSmooth(lastPath[3]));

    // Clicking empty space edits nothing and creates nothing.
    const int before = started;
    sendMouse(widget, QEvent::MouseButtonPress, {395, 20});
    sendMouse(widget, QEvent::MouseButtonRelease, {395, 20});
    assert(started == before && drawn.empty() && widget.selectedMaskVertex() == -1);
    // Without a selected vertex the preview leaves Delete to the window.
    assert(!sendKey(widget, Qt::Key_Delete));

    // Polygon tool: click three corners, Enter closes.
    widget.beginMaskDrawing(MaskShapeType::Polygon);
    for (const QPointF point : {QPointF(50, 50), QPointF(150, 50), QPointF(100, 150)}) {
        sendMouse(widget, QEvent::MouseButtonPress, point);
        sendMouse(widget, QEvent::MouseButtonRelease, point);
    }
    assert(drawn.empty());
    assert(sendKey(widget, Qt::Key_Return));
    assert(drawn.size() == 3 && drawnShape == MaskShapeType::Polygon && !widget.isDrawingMask());
    assert(std::abs(drawn[1].x - 0.375f) < 0.003f);

    // Pen tool: dragging while placing a point makes it smooth; clicking the
    // first point closes the path.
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
    assert(drawn.size() == 3 && drawnShape == MaskShapeType::Bezier);
    assert(!MaskPath::isSmooth(drawn[0]) && MaskPath::isSmooth(drawn[1]));
    sendMouse(widget, QEvent::MouseButtonRelease, {52, 52});

    // Freehand: a dragged circle becomes a simplified closed polygon.
    drawn.clear();
    widget.beginMaskDrawing(MaskShapeType::Polygon, true);
    sendMouse(widget, QEvent::MouseButtonPress, {300, 200});
    for (int i = 1; i <= 120; ++i) {
        const double angle = 2.0 * 3.14159265 * i / 120.0;
        sendMouse(widget, QEvent::MouseMove, {200 + 100 * std::cos(angle), 200 + 100 * std::sin(angle)});
    }
    sendMouse(widget, QEvent::MouseButtonRelease, {300, 200});
    assert(drawn.size() >= 8 && drawn.size() <= 96 && drawnShape == MaskShapeType::Polygon);

    // Escape cancels drawing without creating a mask.
    drawn.clear();
    widget.beginMaskDrawing(MaskShapeType::Bezier);
    sendMouse(widget, QEvent::MouseButtonPress, {50, 50});
    sendMouse(widget, QEvent::MouseButtonRelease, {50, 50});
    assert(sendKey(widget, Qt::Key_Escape));
    assert(drawn.empty() && !widget.isDrawingMask());

    // The edit copy is owned by the widget: destroying the source mask is safe.
    {
        auto temporary = std::make_unique<ClipMask>(mask);
        widget.setActiveEditMask(temporary.get());
    }
    widget.renderFrameNow();
    widget.setActiveEditMask(nullptr);
    std::cout << "[PASS] Preview mask editing\n";
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir pluginDir;
    assert(pluginDir.isValid());
    {
        QFile frag(pluginDir.filePath("test_invert.frag"));
        assert(frag.open(QIODevice::WriteOnly));
        frag.write("#version 330 core\n// @name Test Invert\nin vec2 TexCoord;\nout vec4 FragColor;\n"
                   "uniform sampler2D videoTexture;\n"
                   "void main() { vec4 c = texture(videoTexture, TexCoord); FragColor = vec4(1.0 - c.rgb, c.a); }\n");
    }
    {
        QFile frag(pluginDir.filePath("test_blue.frag"));
        assert(frag.open(QIODevice::WriteOnly));
        frag.write("#version 330 core\n// @name Test Blue\nin vec2 TexCoord;\nout vec4 FragColor;\n"
                   "uniform sampler2D videoTexture;\n"
                   "void main() { vec4 c = texture(videoTexture, TexCoord); FragColor = vec4(c.rg, 1.0, c.a); }\n");
    }
    PluginManager::instance().scanPluginsDir(pluginDir.path().toStdString());
    assert(PluginManager::instance().findPlugin("test_invert"));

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

    // 1. Effect-limited mask: rotated, expanded rectangle on one effect.
    AppliedEffect invert;
    invert.instanceId = "fx-invert";
    invert.pluginId = "test_invert";
    widget.setActiveEffects({invert});
    ClipMask rect = MaskGenerator::createRectangleMask("rect");
    rect.feather = 0.0;
    rect.rotation = 30.0;
    rect.expansion = 40.0;
    rect.targetEffectIds = {"fx-invert"};
    widget.setClipMasks({rect}, 0.0);

    widget.updateFrame(greyFrame());
    const auto small = sampleGrid(render(widget, 320, 180), 320, 180, inverted);
    widget.updateFrame(greyFrame());
    const auto large = sampleGrid(render(widget, 1280, 720), 1280, 720, inverted);
    widget.updateFrame(greyFrame());
    const auto squareOut = sampleGrid(render(widget, 480, 480), 480, 480, inverted);
    std::printf("effect mask coverage %.3f / %.3f / %.3f, mismatch %.3f %.3f\n",
        fraction(small), fraction(large), fraction(squareOut), mismatch(small, large), mismatch(small, squareOut));
    assert(fraction(small) > 0.2 && fraction(small) < 0.6);
    assert(mismatch(small, large) < 0.02);      // export size does not change the mask
    assert(mismatch(small, squareOut) < 0.02);  // nor does a different output aspect

    // The preview (widget-sized, square) matches the export too.
    widget.updateFrame(greyFrame());
    widget.renderFrameNow();
    const QImage preview = widget.grabRenderedFrame().convertToFormat(QImage::Format_RGBA8888);
    assert(!preview.isNull());
    std::vector<uint8_t> previewPixels(preview.constBits(), preview.constBits() + preview.sizeInBytes());
    const auto previewGrid = sampleGrid(previewPixels, preview.width(), preview.height(), inverted);
    const auto previewGridFlipped = [&] {
        // grabRenderedFrame returns a top-down image; guard against either orientation.
        std::vector<uint8_t> flipped(previewGrid.size());
        for (int y = 0; y < 36; ++y) std::copy_n(&previewGrid[(35 - y) * 64], 64, &flipped[y * 64]);
        return flipped;
    }();
    const double previewMismatch = std::min(mismatch(small, previewGrid), mismatch(small, previewGridFlipped));
    std::printf("preview vs export mismatch %.3f\n", previewMismatch);
    assert(previewMismatch < 0.02);

    // 2. A mask on another effect leaves this effect unrestricted.
    rect.targetEffectIds = {"some-other-effect"};
    widget.setClipMasks({rect}, 0.0);
    widget.updateFrame(greyFrame());
    assert(fraction(sampleGrid(render(widget, 320, 180), 320, 180, inverted)) > 0.99);

    // 3. Clip cut-out: an ellipse limits the layer's alpha; opaque exports
    // are flattened onto black.
    widget.setActiveEffects({});
    ClipMask ellipse = MaskGenerator::createEllipseMask("cut");
    ellipse.feather = 0.0;
    ellipse.maskSourceClip = true;
    widget.setClipMasks({ellipse}, 0.0);
    widget.updateFrame(greyFrame());
    auto cut = render(widget, 640, 360);
    const double alphaCoverage = fraction(sampleGrid(cut, 640, 360, opaque));
    std::printf("clip cut-out alpha coverage %.3f (ellipse area %.3f)\n", alphaCoverage, 3.14159265 * 0.0625);
    assert(std::abs(alphaCoverage - 3.14159265 * 0.0625) < 0.03);
    flattenRgbaOntoBlack(cut.data(), cut.size() / 4);
    assert(cut[0] == 0 && cut[3] == 255);                              // corner: masked out -> black
    const size_t centre = (static_cast<size_t>(180) * 640 + 320) * 4;
    assert(cut[centre] == kGrey && cut[centre + 3] == 255);            // centre: untouched footage

    // 3b. Clip "remove inside" is the inverse: the ellipse becomes a hole.
    ellipse.excludeRegion = true;
    widget.setClipMasks({ellipse}, 0.0);
    widget.updateFrame(greyFrame());
    const double holeCoverage = fraction(sampleGrid(render(widget, 640, 360), 640, 360, opaque));
    std::printf("clip remove-inside alpha coverage %.3f\n", holeCoverage);
    assert(std::abs(holeCoverage - (1.0 - 3.14159265 * 0.0625)) < 0.03);
    ellipse.excludeRegion = false;

    // 3c. "Effects off" inside a mask: the effect runs everywhere else.
    widget.setActiveEffects({invert});
    ClipMask block = MaskGenerator::createEllipseMask("block");
    block.feather = 0.0;
    block.excludeRegion = true;
    widget.setClipMasks({block}, 0.0);
    widget.updateFrame(greyFrame());
    const double effectCoverage = fraction(sampleGrid(render(widget, 640, 360), 640, 360, inverted));
    std::printf("effects-off coverage %.3f\n", effectCoverage);
    assert(std::abs(effectCoverage - (1.0 - 3.14159265 * 0.0625)) < 0.03);
    widget.setActiveEffects({});

    // 3d. Layer (track) effects and masks. The clip effect (invert) is limited
    // by a clip ellipse; the layer effect (blue) by a layer rectangle on the
    // left. Clip masks must not limit layer effects and vice versa.
    {
        AppliedEffect blue;
        blue.instanceId = "layer-blue";
        blue.pluginId = "test_blue";
        widget.setActiveEffects({invert, blue}, 1);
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
        assert(std::abs(fraction(blueGrid) - 0.25) < 0.03);
        assert(std::abs(fraction(invertGrid) - 3.14159265 * 0.0625) < 0.03);
        // Left-centre is blue (layer mask), frame centre is inverted (clip mask).
        assert(blueGrid[18 * 64 + 16] == 1 && blueGrid[18 * 64 + 48] == 0);
        assert(invertGrid[18 * 64 + 32] == 1);

        // Layer masks follow the layer time: at 110 s the rectangle is on the right.
        widget.setLayerMasks({layerRect}, 110.0);
        widget.updateFrame(greyFrame());
        const auto blueLater = sampleGrid(render(widget, 640, 360), 640, 360, [](const uint8_t* px) { return px[2] == 255; });
        assert(blueLater[18 * 64 + 48] == 1 && blueLater[18 * 64 + 16] == 0);

        // Layer cut-out stacks on the clip cut-out: clip keeps the ellipse,
        // the layer removes a small rectangle from its centre.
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
        assert(std::abs(fraction(alphaGrid) - expected) < 0.03);
        assert(alphaGrid[18 * 64 + 32] == 0);   // centre removed by the layer
        assert(alphaGrid[18 * 64 + 24] == 1);   // rest of the clip ellipse kept
        widget.setLayerMasks({}, 0.0);
        widget.setClipMasks({}, 0.0);
    }

    // 4. Disabled masks do nothing.
    ellipse.enabled = false;
    widget.setClipMasks({ellipse}, 0.0);
    widget.updateFrame(greyFrame());
    assert(fraction(sampleGrid(render(widget, 320, 180), 320, 180, opaque)) > 0.99);

    // Optional visual check of the editing overlay (not asserted).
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
        // Select vertex 1 so its tangent handles show.
        const QPointF v1(widget.width() * 0.83, widget.height() * 0.5);
        Q_UNUSED(v1);
        widget.renderFrameNow();
        widget.grab().save(snapshotDir + "/mask_overlay.png");
        widget.setActiveEditMask(nullptr);
        widget.resize(400, 400);
        app.processEvents();
        widget.setActiveEffects({});
    }

    widget.setClipMasks({}, 0.0);
    testPreviewEditing(widget);
    std::cout << "[PASS] Render mask tests\n";
    return 0;
}
