#include "spatial/mesh.h"
#include "spatial/particles.h"
#include "spatial/presets.h"
#include "spatial/renderer.h"
#include "spatial/subjects.h"
#include "test_checks.h"

#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>

using namespace Spatial;
using ZTest::check;

namespace {

std::shared_ptr<DecodedVideoFrame> gradient(int w, int h) {
    auto f = std::make_shared<DecodedVideoFrame>();
    f->width = w;
    f->height = h;
    f->rgbData.resize(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        uint8_t* p = &f->rgbData[(size_t(y) * w + x) * 3];
        p[0] = uint8_t(x * 255 / (w - 1));
        p[1] = uint8_t(y * 255 / (h - 1));
        p[2] = uint8_t((x * 7 + y * 13) & 255);
    }
    return f;
}

// near on the left half, far on the right
std::shared_ptr<DepthMap> halves() {
    auto d = std::make_shared<DepthMap>();
    d->width = 64;
    d->height = 36;
    d->values.assign(64 * 36, 0);
    for (int y = 0; y < 36; ++y) for (int x = 0; x < 32; ++x) d->values[size_t(y) * 64 + x] = 65535;
    return d;
}

Scene boxScene() {
    Scene s = Scene::starter();
    Object& box = s.add(ObjectType::Mesh, "cube", "Box");
    box.values[ScaleX] = 4;
    box.values[PositionY] = 1.2;
    return s;
}

RenderRequest ask(const Scene& s, QSize size = {640, 360}) {
    RenderRequest r;
    r.scene = &s;
    r.size = size;
    return r;
}

double light(QRgb p) { return (qRed(p) + qGreen(p) + qBlue(p)) / 3.0; }

QString shots;
void keep(const QImage& image, const char* name) {
    if (!shots.isEmpty()) image.save(QDir(shots).filePath(QString("%1.png").arg(name)));
}

void testBasics() {
    Scene s = boxScene();
    const QImage a = Renderer::render(ask(s));
    keep(a, "box");
    check(qAlpha(a.pixel(320, 180)) == 255 && qAlpha(a.pixel(10, 10)) == 0, "a box fills the middle and leaves the rest see-through");
    check(Renderer::render(ask(s)) == a, "the same frame renders the same twice");

    s.objects[2].hidden = true;
    check(qAlpha(Renderer::render(ask(s)).pixel(320, 180)) == 0, "a hidden object is gone");
    s.objects[2].hidden = false;
    s.objects[2].values[Opacity] = 0.5;
    const int half = qAlpha(Renderer::render(ask(s)).pixel(320, 180));
    check(half > 110 && half < 200, "half opacity is half see-through");
    s.objects[2].values[Opacity] = 1;

    s.objects[2].shading = Shading::Unlit;
    s.objects[2].values[Red] = 1.0;
    s.objects[2].values[Green] = 0.5;
    s.objects[2].values[Blue] = 0.0;
    const QRgb flat = Renderer::render(ask(s)).pixel(320, 180);
    check(std::abs(qRed(flat) - 255) <= 2 && std::abs(qGreen(flat) - 128) <= 3 && qBlue(flat) <= 2, "an unlit colour comes out as it was picked");
}

void testFootage() {
    const auto footage = gradient(640, 360);
    Scene s = Scene::starter();
    RenderRequest r = ask(s);
    r.footage = footage;
    r.showFootage = true;
    const auto out = Renderer::renderLayer(r, 1.5);
    int worst = 0;
    if (out) for (size_t i = 0; i < footage->rgbData.size(); ++i) worst = std::max(worst, std::abs(int(out->rgbData[i]) - int(footage->rgbData[i])));
    check(out && worst <= 1 && !out->hasAlpha && out->timestamp == 1.5, "footage passes through untouched and the right way up");
    r.showFootage = false;
    const auto empty = Renderer::renderLayer(r, 0);
    check(empty && empty->hasAlpha && *std::max_element(empty->alphaData.begin(), empty->alphaData.end()) == 0, "an empty scene is an empty layer");
}

void testOcclusion() {
    Scene s = boxScene();
    s.depth.nearest = 2;
    s.depth.farthest = 40;
    RenderRequest r = ask(s);
    r.depth = halves();
    QImage a = Renderer::render(r);
    keep(a, "occluded");
    check(qAlpha(a.pixel(250, 180)) == 0 && qAlpha(a.pixel(390, 180)) == 255, "near footage hides the box and far footage doesnt");
    s.objects[2].occluded = false;
    check(qAlpha(Renderer::render(r).pixel(250, 180)) == 255, "an object can ignore the footage");
    s.objects[2].occluded = true;
    s.objects[2].values[PositionZ] = 4.6;
    check(qAlpha(Renderer::render(r).pixel(250, 180)) == 255, "in front of the near thing it shows again");
    s.objects[2].values[PositionZ] = 0;
    s.depth.enabled = false;
    check(qAlpha(Renderer::render(r).pixel(250, 180)) == 255, "occlusion switches off");
}

// somebody the depth map puts half in front of the box and half behind it
void testSubjects() {
    Scene s = boxScene();
    s.depth.nearest = 2;
    s.depth.farthest = 40;
    s.depth.softness = 0.02;
    DepthMap map;
    map.width = 320;
    map.height = 180;
    map.values.assign(320 * 180, uint16_t(s.depth.valueAt(12) * 65535));
    for (int y = 40; y < 180; ++y) for (int x = 130; x < 190; ++x) map.values[size_t(y) * 320 + x] = uint16_t(s.depth.valueAt(y < 85 ? 4.0 : 7.5) * 65535);
    QPolygonF body;
    for (const QPointF& p : {QPointF(130, 40), QPointF(190, 40), QPointF(190, 180), QPointF(130, 180)}) body << QPointF(p.x() / 320, p.y() / 180);
    const auto cut = withSubjects(map, {Subject{body, {}, {}}});
    RenderRequest r = ask(s);
    r.depth = cut;
    const auto seen = [&](int x, int y) { return qAlpha(Renderer::render(r).pixel(x, y)); };
    check(seen(320, 150) < 20 && seen(320, 200) > 235, "with depth alone the box cuts somebody in half");
    for (const auto kind : {DepthSettings::Subjects::Whole, DepthSettings::Subjects::Only}) {
        s.depth.subjects = kind;
        const bool front = s.depth.distance(cut->subjects[(size_t(100) * 320 + 160) * 3 + 1]) < 6;
        check(front ? seen(320, 150) < 20 && seen(320, 200) < 20 : seen(320, 150) > 235 && seen(320, 200) > 235, "a cut out subject is all in front or all behind");
        check(seen(220, 180) > 235, "and only covers its own outline");
    }
    const auto gone = withSubjects(map, {Subject{{}, body, body}}), slip = withSubjects(map, {Subject{{}, body, {}}});
    check(gone->subjects[(size_t(100) * 320 + 160) * 3] > 0.95f && slip->subjects[(size_t(100) * 320 + 160) * 3] == 0.0f, "a frame the scan missed is filled in from both sides");
}

void testShadow() {
    Scene s = Scene::starter();
    Object& floor = s.add(ObjectType::Mesh, "plane", "Floor");
    floor.values[RotationX] = -90;
    floor.values[ScaleX] = floor.values[ScaleY] = 12;
    floor.shading = Shading::ShadowCatcher;
    Object& ball = s.add(ObjectType::Mesh, "sphere", "Ball");
    ball.values[PositionY] = 1.0;
    RenderRequest r = ask(s);
    const auto strongest = [&] {
        const QImage a = Renderer::render(r);
        int most = 0;
        for (int y = 230; y < 360; ++y) for (int x = 0; x < 640; ++x) if (light(a.pixel(x, y)) < 4) most = std::max(most, qAlpha(a.pixel(x, y)));
        return most;
    };
    check(strongest() > 100, "a shadow lands on the catcher");
    keep(Renderer::render(r), "shadow");

    // the ball stands about 6 away
    ball.occluded = false;
    r.depth = halves();
    s.depth.nearest = 5.3;
    s.depth.farthest = 5.4;
    check(strongest() > 100, "ground that was guessed a bit too near keeps its shadow");
    s.depth.nearest = 2.9;
    s.depth.farthest = 3.0;
    check(strongest() < 10, "a shadow doesnt fall on people in front of it");
    r.depth.reset();
    s.world.shadows = false;
    s.world.occlusion = false;
    check(strongest() < 10, "and only the shadow, the catcher itself is clear");
}

void testHoldout() {
    Scene s = boxScene();
    Object& card = s.add(ObjectType::Mesh, "plane", "Card");
    card.shading = Shading::Holdout;
    card.values[PositionY] = 1.2;
    card.values[PositionZ] = 2;
    card.values[PositionX] = -1;
    card.values[ScaleX] = 2;
    card.values[ScaleY] = 3;
    const QImage a = Renderer::render(ask(s));
    check(qAlpha(a.pixel(250, 180)) == 0 && qAlpha(a.pixel(390, 180)) == 255, "a holdout cuts what is behind it");
}

void testEffects() {
    Scene s = Scene::starter();
    s.world.sky = QColor("#C8D4E8");
    Object& text = s.add(ObjectType::Mesh, "text", "Title");
    text.text = "Spatial";
    text.values[RotationY] = -18;
    text.values[PositionY] = 1.6;
    text.values[PositionX] = 0;
    text.values[Metallic] = 1;
    text.values[Roughness] = 0.25;
    text.values[Red] = 1.0;
    text.values[Green] = 0.78;
    text.values[Blue] = 0.34;
    Object& holo = s.add(ObjectType::Mesh, "torus", "Hologram");
    holo.shading = Shading::Hologram;
    holo.values[PositionX] = -2.4;
    holo.values[PositionY] = 0.3;
    holo.glow = 0.8;
    holo.values[Red] = 0.2;
    holo.values[Green] = 0.8;
    Object& portal = s.add(ObjectType::Mesh, "plane", "Portal");
    portal.shading = Shading::Portal;
    portal.values[PositionX] = 2.4;
    portal.values[PositionY] = 0.4;
    portal.values[ScaleX] = portal.values[ScaleY] = 1.8;
    portal.glow = 0.7;
    portal.values[Red] = 0.95;
    portal.values[Green] = 0.5;
    portal.values[Blue] = 0.15;
    Object& wire = s.add(ObjectType::Mesh, "sphere", "Wire");
    wire.shading = Shading::Wireframe;
    wire.segments = 16;
    wire.values[PositionY] = 0.2;
    Object& sparks = s.add(ObjectType::Particles, {}, "Sparks");
    sparks.particles = "sparks";
    sparks.values[Red] = 1;
    sparks.values[Green] = 0.6;
    sparks.values[Blue] = 0.2;
    sparks.values[Emission] = 2;
    RenderRequest r = ask(s, {1280, 720});
    r.time = 1.3;
    r.backdrop = QColor("#15171B");
    const QImage a = Renderer::render(r);
    keep(a, "effects");
    r.time = 4.9;
    const QImage later = Renderer::render(r);
    r.time = 1.3;
    check(later != a && Renderer::render(r) == a, "effects move, and scrubbing back gives the same frame");

    r.backdrop = QColor();
    const QImage clear = Renderer::render(r);
    int lit = 0;
    for (int y = 0; y < 720; ++y) for (int x = 0; x < 1280; ++x) lit += qAlpha(clear.pixel(x, y)) > 0;
    std::printf("info: %d of %d pixels covered\n", lit, 1280 * 720);
    check(lit > 40000 && lit < 1280 * 720 / 2, "glow leaves the rest of the layer clear");
}

void testLighting() {
    Scene s = Scene::starter();
    s.world.ambient = 0.1;
    Object& ball = s.add(ObjectType::Mesh, "sphere", "Ball");
    ball.values[PositionY] = 1.2;
    ball.values[ScaleX] = ball.values[ScaleY] = ball.values[ScaleZ] = 2.5;
    const auto middle = [&](int x) { return light(Renderer::render(ask(s)).pixel(x, 180)); };
    Object* lamp = s.find(s.objects[1].id);
    lamp->values[Intensity] = 0;
    const double dark = middle(320);
    for (const LightKind kind : {LightKind::Sun, LightKind::Point, LightKind::Spot, LightKind::Area}) {
        lamp->light = kind;
        lamp->values[Intensity] = 2;
        lamp->values[RotationX] = lamp->values[RotationY] = 0;
        lamp->values[PositionX] = 0;
        lamp->values[PositionY] = 1.2;
        lamp->values[PositionZ] = 4;
        check(middle(320) > dark + 40, "a light of each kind lights the ball");
    }
}

void testViews() {
    Scene s = boxScene();
    RenderRequest r = ask(s);
    RenderRequest::View v;
    v.pose.translate(0, 1.2f, 6);
    v.projection.perspective(40, 640.0f / 360, 0.05f, 500);
    r.view = v;
    r.grid = true;
    r.backdrop = QColor("#202226");
    r.highlighted = {s.objects[2].id};
    for (const ViewMode mode : {ViewMode::Wire, ViewMode::Solid, ViewMode::Material, ViewMode::Rendered}) {
        r.mode = mode;
        const QImage a = Renderer::render(r);
        keep(a, qPrintable(QString("view%1").arg(int(mode))));
        bool outlined = false;
        for (int x = 0; x < 640; ++x) outlined = outlined || (qRed(a.pixel(x, 180)) > 230 && qBlue(a.pixel(x, 180)) < 110);
        check(outlined && qAlpha(a.pixel(1, 1)) == 255, "every view mode draws and marks the selection");
    }
}

void bench() {
    Scene s = Scene::starter();
    Object& floor = s.add(ObjectType::Mesh, "plane", "Floor");
    floor.values[RotationX] = -90;
    floor.values[ScaleX] = floor.values[ScaleY] = 12;
    for (int i = 0; i < 12; ++i) {
        Object& o = s.add(ObjectType::Mesh, i % 2 ? "torus" : "sphere", "x");
        o.values[PositionX] = i % 4 - 1.5;
        o.values[PositionZ] = -(i / 4);
        o.values[PositionY] = 0.6;
    }
    for (const bool draft : {true, false}) for (const QSize size : {QSize(1280, 720), QSize(1920, 1080), QSize(3840, 2160)}) {
        RenderRequest r = ask(s, size);
        r.footage = gradient(size.width(), size.height());
        r.depth = halves();
        r.showFootage = true;
        r.draft = draft;
        Renderer::render(r);
        std::vector<double> times;
        for (int i = 0; i < 12; ++i) {
            QElapsedTimer t;
            t.start();
            r.time = i / 30.0;
            Renderer::renderLayer(r, r.time);
            times.push_back(t.nsecsElapsed() / 1e6);
        }
        std::sort(times.begin(), times.end());
        const auto st = Renderer::stats();
        std::printf("bench: %dx%d %s %.1f ms a frame, %d triangles, %.0f MB of targets\n", size.width(), size.height(), draft ? "draft" : "final",
                    times[times.size() / 2], st.triangles, st.targetBytes / 1048576.0);
    }
}

void testPresets() {
    const auto footage = gradient(640, 360);
    for (const auto& p : Presets::all()) {
        const Scene s = Presets::build(p.id, 4.0);
        RenderRequest r = ask(s);
        r.time = 2.0;
        r.footage = footage;
        r.showFootage = true;
        r.depth = halves();
        const QImage a = Renderer::render(r);
        if (!p.wantsDepth) r.depth = nullptr;
        keep(Renderer::render(r), qPrintable(QString("preset-%1").arg(QString(p.id).section(':', 1))));
        r.depth = halves();
        RenderRequest plain = r;
        const Scene none = Scene::starter();
        plain.scene = &none;
        check(!a.isNull() && a != Renderer::render(plain), p.id);
    }
}

void testRelease() {
    Scene s = boxScene();
    const QImage a = Renderer::render(ask(s));
    Renderer::release();
    check(Renderer::render(ask(s)) == a, "comes back after everything was dropped");
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    shots = qEnvironmentVariable("Z_SPATIAL_SHOTS");
    if (!shots.isEmpty()) QDir().mkpath(shots);
    QString why;
    if (!Renderer::available(&why)) {
        std::printf("skip: %s\n", qPrintable(why));
        return 0;
    }
    std::printf("info: drawing on %s\n", qPrintable(Renderer::device()));
    testBasics();
    testFootage();
    testOcclusion();
    testSubjects();
    testShadow();
    testHoldout();
    testLighting();
    testEffects();
    testViews();
    testPresets();
    testRelease();
    bench();
    if (ZTest::failures) std::printf("%d FAILURE(S)\n", ZTest::failures);
    return ZTest::failures ? 1 : 0;
}
