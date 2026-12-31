#include "editor_harness.h"

#include "core/project.h"
#include "engine/generators.h"
#include "engine/videodecoder.h"
#include "spatial/depthstore.h"
#include "spatial/mesh.h"
#include "spatial/renderer.h"
#include "spatial/scene.h"
#include "ui/spatial/footagepage.h"
#include "ui/spatial/spatialpanel.h"
#include "ui/spatial/spatialview.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QTreeWidget>
#include <QDoubleSpinBox>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QTabWidget>
#include <QTransform>

#include <cmath>
#include <cstdio>

using namespace Spatial;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::printf("[FAIL] Spatial FX: %s\n", what);
    std::fflush(stdout);
}

ProjectClip* sceneClip() {
    for (auto& track : Project::instance().getTracks()) {
        for (auto& clip : track.clips) if (clip.generator == Generators::kSpatial) return &clip;
    }
    return nullptr;
}

void exportTo(EditorHarness& h, const QString& path) {
    h.setDialogHandler([path](QWidget* modal) {
        if (auto* files = qobject_cast<QFileDialog*>(modal)) {
            files->setDirectory(QFileInfo(path).absolutePath());
            if (auto* name = files->findChild<QLineEdit*>("fileNameEdit")) name->setText(QFileInfo(path).fileName());
            QMetaObject::invokeMethod(files, "accept", Qt::QueuedConnection);
            return true;
        }
        auto* dialog = qobject_cast<QDialog*>(modal);
        auto* choose = dialog ? dialog->findChild<QPushButton*>("chooseExportDestination") : nullptr;
        if (!choose) return false;
        if (auto* encoder = dialog->findChild<QComboBox*>("exportEncoder")) encoder->setCurrentIndex(encoder->findText("x264", Qt::MatchContains));
        choose->click();
        return true;
    });
    h.setDialogPolicy(EditorHarness::DialogPolicy::Accept);
    h.exportVideo();
    h.setDialogHandler({});
    h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
}

// middle of the colour the test paints its object with, 0..1 from the left.
// one the test pattern doesnt have
double pink(const uint8_t* rgb, int width, int height) {
    double sum = 0;
    int count = 0;
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const uint8_t* p = rgb + (size_t(y) * width + x) * 3;
        if (std::abs(p[0] - 200) > 14 || std::abs(p[1] - 90) > 14 || std::abs(p[2] - 160) > 14) continue;
        sum += x + 0.5;
        ++count;
    }
    return count > 60 ? sum / count / width : -1;
}

double pink(const QImage& image) {
    const QImage rgb = image.convertToFormat(QImage::Format_RGB888);
    std::vector<uint8_t> packed(size_t(rgb.width()) * rgb.height() * 3);
    for (int y = 0; y < rgb.height(); ++y) std::copy_n(rgb.constScanLine(y), rgb.width() * 3, packed.data() + size_t(y) * rgb.width() * 3);
    return packed.empty() ? -1 : pink(packed.data(), rgb.width(), rgb.height());
}

void testLayer(EditorHarness& h, const QString& dir) {
    auto* add = h.window().findChild<QAction*>("newSpatialAction");
    check(add != nullptr, "file > new has a 3d scene");
    if (!add) return;
    h.scrub(1.0);
    add->trigger();
    ProjectClip* clip = sceneClip();
    check(clip && std::abs(clip->timelineStart) < 1e-6 && std::abs(clip->sourceDuration - 3.0) < 1e-6, "the scene covers the shot under the playhead");
    if (!clip) return;

    Scene scene = Scene::starter();
    Object& card = scene.add(ObjectType::Mesh, "plane", "Card");
    const QString id = card.id;
    card.shading = Shading::Unlit;
    card.values[Red] = 200 / 255.0;
    card.values[Green] = 90 / 255.0;
    card.values[Blue] = 160 / 255.0;
    card.values[PositionY] = 1.2;
    card.setAnimated(PositionX, true, 0);
    card.set(PositionX, -2.0, 0.0);
    card.set(PositionX, 2.0, 3.0);
    clip->generatorSettings = scene.toJson();
    const auto expected = [&](double time) {
        const double aspect = 640.0 / 360;
        const QMatrix4x4 all = projection(scene.fov(time), aspect, QRectF(0, 0, 1, 1)) * scene.cameraPose(time, time).inverted();
        return all.map(scene.find(id)->position(time)).x() / 2.0 + 0.5;
    };
    for (const double t : {0.5, 2.0, 1.0}) {
        QString error;
        const QString path = dir + "/spatial-frame.png";
        h.scrub(t);
        check(h.exportFrameTo(path, &error), "export a still with a 3d scene");
        const QImage picture(path);
        check(std::abs(pink(picture) - expected(t)) < 0.01, "the object is where the scene puts it");
        const int corner = qGreen(picture.pixel(320, 20)) + qRed(picture.pixel(320, 20)) + qBlue(picture.pixel(320, 20));
        check(corner > 30, "the footage shows around it");
    }

    const QString path = dir + "/spatial.json";
    const QJsonObject before = Project::instance().toJson();
    check(h.saveProjectTo(path) && h.openProject(path) && Project::instance().toJson() == before, "a scene survives saving and reopening");

    const QString movie = dir + "/spatial.mp4";
    exportTo(h, movie);
    VideoDecoder decoder;
    check(decoder.openFile(movie.toStdString(), false, false), "the export opens");
    int wrong = 0, seen = 0;
    for (int i = 0; i < 90; i += 7) {
        DecodedVideoFrame frame;
        if (!decoder.decodeFrameAt((i + 0.25) / 30.0, frame) || frame.rgbData.empty()) {
            ++wrong;
            continue;
        }
        const double at = pink(frame.rgbData.data(), frame.width, frame.height);
        if (std::abs(at - expected(i / 30.0)) > 0.0035) std::printf("info: frame %d at %.4f, wanted %.4f\n", i, at, expected(i / 30.0));
        // one frame of travel is about 0.005
        if (std::abs(at - expected(i / 30.0)) > 0.0035) ++wrong;
        ++seen;
    }
    if (wrong) std::printf("info: %d of %d exported frames are off\n", wrong, seen);
    check(wrong == 0 && seen == 13, "every exported frame has the object of its own time");
}

// what the window looks like, for a person to check
void shoot(EditorHarness& h, const char* name) {
    const QString folder = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (folder.isEmpty()) return;
    h.pump(150);
    QDir().mkpath(folder);
    h.window().grab().save(QDir(folder).filePath(QString("spatial-%1.png").arg(name)));
}

void testWorkspace(EditorHarness& h) {
    h.workspace("Spatial FX");
    h.pump(200);
    SpatialEditor* editor = h.spatialEditor();
    SpatialViewport* view = h.spatialView()->viewport();
    check(view->isVisible() && h.spatialPanel()->isVisible(), "the workspace shows the viewport and the scene");
    auto* tree = h.spatialPanel()->findChild<QTreeWidget*>("spatialTree");
    check(editor->open() && tree && tree->topLevelItemCount() == int(editor->scene().objects.size()), "the scene at the playhead opens by itself");
    if (!editor->open()) return;
    h.scrub(1.5);
    h.pump(80);

    const QString cube = editor->add(ObjectType::Mesh, "cube", "Box", [](Object& o) { o.values[PositionY] = 0.5; });
    h.waitUntil([&] { return view->settled(); }, 2000);
    const auto place = [&](const QString& id) { return editor->scene().placement(*editor->scene().find(id), editor->time(), editor->shot().time).column(3).toVector3D(); };
    const auto on = [&](const QString& id) { return view->toScreen(place(id)).value_or(QPointF(-1, -1)).toPoint(); };
    check(sceneClip()->generatorSettings == editor->scene().toJson(), "edits land in the clip");
    editor->select({});
    h.click(view, on(cube));
    check(editor->selection() == QStringList{cube}, "clicking an object selects it");
    h.click(view, QPoint(view->width() - 30, 40));
    check(editor->selection().isEmpty(), "clicking nothing clears the selection");

    const double before = place(cube).x();
    editor->select({cube});
    view->setTool(SpatialViewport::Tool::Move);
    if (const auto arrow = view->handle(0)) {
        const QPoint from = arrow->toPoint();
        h.drag(view, from, from + QPoint(60, 0));
        const QVector3D now = place(cube);
        check(now.x() > before + 0.2 && std::abs(now.y() - 0.5) < 1e-4 && std::abs(now.z()) < 1e-4, "dragging the red arrow moves along x only");
        h.undo()->trigger();
        h.pump(60);
        check(std::abs(place(cube).x() - before) < 1e-5, "one undo takes the whole drag back");
        view->setSnapping(true);
        h.drag(view, from, from + QPoint(60, 0));
        const double x = place(cube).x() * 4;
        check(std::abs(x - std::round(x)) < 1e-3, "snapping lands on quarters");
        view->setSnapping(false);
    } else {
        check(false, "the move gizmo is there");
    }
    view->setTool(SpatialViewport::Tool::Rotate);
    if (const auto ring = view->handle(2)) {
        h.drag(view, ring->toPoint(), ring->toPoint() + QPoint(-40, 0));
        const Object* o = editor->scene().find(cube);
        check(std::abs(o->values[RotationZ]) > 3 && std::abs(o->values[RotationX]) < 0.01, "dragging the blue ring turns around z");
    }
    view->setTool(SpatialViewport::Tool::Scale);
    if (const auto arm = view->handle(1)) {
        h.drag(view, arm->toPoint(), arm->toPoint() - QPoint(0, 40));
        const Object* o = editor->scene().find(cube);
        check(o->values[ScaleY] > 1.1 && std::abs(o->values[ScaleX] - 1) < 1e-4, "dragging the green arm stretches y");
    }

    // keyframes from the panel and the viewport share one curve
    editor->editSelected("Reset", [](Object& o) { for (int k : {ScaleX, ScaleY, ScaleZ}) o.values[size_t(k)] = 1; });
    auto* key = h.spatialPanel()->findChild<QToolButton*>("key_px");
    check(key != nullptr, "position has a keyframe button");
    if (key) {
        h.scrub(0.5);
        key->click();
        h.scrub(2.5);
        h.pump(60);
        view->setTool(SpatialViewport::Tool::Move);
        if (const auto arrow = view->handle(0)) h.drag(view, arrow->toPoint(), arrow->toPoint() + QPoint(70, 0));
        const Object* o = editor->scene().find(cube);
        check(o->curves[PositionX].getKeyframes().size() == 2 && o->at(PositionX, 2.5) > o->at(PositionX, 0.5) + 0.2, "moving an animated object leaves a keyframe");
        const double middle = o->at(PositionX, 1.5);
        check(middle > o->at(PositionX, 0.5) && middle < o->at(PositionX, 2.5), "and it travels in between");
    }

    // the scene list
    const QString ball = editor->add(ObjectType::Mesh, "sphere", "Ball", [](Object& o) { o.values[PositionX] = -1.5; o.values[PositionY] = 1; });
    const QVector3D where = place(ball);
    editor->edit("Parent", [&](Scene& s) { s.setParent(ball, cube, editor->time(), editor->shot().time); });
    check((place(ball) - where).length() < 1e-4, "parenting leaves things where they are");
    editor->select({ball});
    auto* spin = h.spatialPanel()->findChild<QDoubleSpinBox*>("sy");
    check(spin != nullptr, "scale is in the panel");
    if (spin) {
        spin->setValue(1.5);
        check(std::abs(editor->scene().find(ball)->values[ScaleY] - 1.5) < 1e-9, "typing a value changes the object");
    }
    editor->duplicateSelected();
    const size_t count = editor->scene().objects.size();
    editor->removeSelected();
    check(editor->scene().objects.size() == count - 1, "delete removes the copy");

    editor->select({cube});
    editor->add(ObjectType::Mesh, "plane", "Ground", [](Object& o) {
        o.shading = Shading::ShadowCatcher;
        o.values[RotationX] = -90;
        o.values[ScaleX] = o.values[ScaleY] = 12;
    });
    editor->select({cube});
    shoot(h, "camera");
    h.keyPress(view, Qt::Key_F);
    check(view->look() == SpatialViewport::Look::Free, "f frames the selection");
    shoot(h, "free");
    view->setLook(SpatialViewport::Look::Top);
    shoot(h, "top");
    view->setLook(SpatialViewport::Look::Camera);
    editor->select({});
    h.spatialPanel()->pages()->setCurrentIndex(1);
    shoot(h, "world");
    h.workspace("Editing");
    check(!h.spatialView()->isVisible(), "the editing workspace puts the 3d panels away");
}

QImage still(EditorHarness& h, const QString& dir, QString* error = nullptr) {
    const QString path = dir + "/spatial-still.png";
    QFile::remove(path);
    h.exportFrameTo(path, error);
    return QImage(path).convertToFormat(QImage::Format_RGB32);
}

// models load in the background for the preview. a still has to wait for them
void testStillWaits(EditorHarness& h, const QString& dir) {
    ProjectClip* clip = sceneClip();
    if (!clip) return;
    const QJsonObject before = clip->generatorSettings;
    QFile model(dir + "/late.obj");
    check(model.open(QIODevice::WriteOnly) && model.write("v -1 -1 0\nv 1 -1 0\nv 1 1 0\nv -1 1 0\nf 1 2 3 4\n") > 0, "write a model");
    model.close();
    Scene scene = Scene::starter();
    Object& card = scene.add(ObjectType::Mesh, "asset", "Late");
    card.asset = model.fileName();
    card.shading = Shading::Unlit;
    card.values[Red] = 200 / 255.0;
    card.values[Green] = 90 / 255.0;
    card.values[Blue] = 160 / 255.0;
    card.values[PositionY] = 1.2;
    clearMeshCache();
    clip->generatorSettings = scene.toJson();
    h.scrub(1.2);
    check(pink(still(h, dir)) > 0, "a still waits for models that arent loaded yet");
    const QSize whole = still(h, dir).size();
    h.window().resize(h.window().size() * 0.7);
    h.pump(200);
    h.scrub(1.3);
    check(still(h, dir).size() == whole && whole.width() >= 640, "a still is as large as the project, whatever the preview is");
    h.window().resize(h.window().size() / 0.7);
    if ((clip = sceneClip())) clip->generatorSettings = before;
    h.scrub(1.0);
    h.pump(60);
}

void testPresets(EditorHarness& h) {
    h.workspace("Editing");
    auto* browser = h.window().findChild<QTreeWidget*>("effectsTree");
    h.scrub(1.0);
    const size_t before = Project::instance().getTracks().size();
    h.applyEffect("spatial:portal");
    const ProjectClip* made = nullptr;
    for (const auto& track : Project::instance().getTracks()) for (const auto& c : track.clips) if (c.name == "Portal") made = &c;
    check(made && made->generator == Generators::kSpatial && std::abs(made->sourceDuration - 3.0) < 1e-6 && Project::instance().getTracks().size() > before,
          "a 3d preset from the effect library goes over the shot on a track of its own");
    (void)browser;
    h.undo()->trigger();
    h.pump(60);
    check(Project::instance().getTracks().size() == before, "and one undo takes it away");
}

// the inside of four corners, straightened out
std::vector<double> cutOut(const DecodedVideoFrame& frame, std::array<QPointF, 4> corners, const QPointF& shift = {}) {
    for (QPointF& c : corners) c += shift;
    QTransform t;
    const QPolygonF square{QPointF(0, 0), QPointF(1, 0), QPointF(1, 1), QPointF(0, 1)};
    const QPolygonF quad{corners[0], corners[1], corners[2], corners[3]};
    std::vector<double> out;
    if (!QTransform::quadToQuad(square, quad, t)) return out;
    for (int y = 0; y < 24; ++y) for (int x = 0; x < 24; ++x) {
        const QPointF at = t.map(QPointF((x + 0.5) / 24, (y + 0.5) / 24));
        const int px = std::clamp(int(at.x() * frame.width), 0, frame.width - 1), py = std::clamp(int((1 - at.y()) * frame.height), 0, frame.height - 1); // stored bottom up
        out.push_back(frame.rgbData[(size_t(py) * frame.width + px) * 3 + 1]);
    }
    return out;
}

double likeness(const std::vector<double>& a, const std::vector<double>& b) {
    if (a.empty() || a.size() != b.size()) return 0;
    double ma = 0, mb = 0, ab = 0, aa = 0, bb = 0;
    for (size_t i = 0; i < a.size(); ++i) ma += a[i] / a.size(), mb += b[i] / b.size();
    for (size_t i = 0; i < a.size(); ++i) {
        ab += (a[i] - ma) * (b[i] - mb);
        aa += (a[i] - ma) * (a[i] - ma);
        bb += (b[i] - mb) * (b[i] - mb);
    }
    return aa > 0 && bb > 0 ? ab / std::sqrt(aa * bb) : 0;
}

// drags the four corners over the footage like a person would
void placeCorners(EditorHarness& h, const std::array<QPointF, 4>& to) {
    SpatialViewport* view = h.spatialView()->viewport();
    for (size_t i = 0; i < 4; ++i) {
        h.drag(view, view->footageToScreen(view->cornerPoints()[i]).toPoint(), view->footageToScreen(to[i]).toPoint());
    }
}

void testSurfaces(EditorHarness& h) {
    h.workspace("Spatial FX");
    h.scrub(1.0);
    h.pump(150);
    SpatialEditor* editor = h.spatialEditor();
    SpatialViewport* view = h.spatialView()->viewport();
    FootagePage* page = h.spatialPanel()->footage();
    h.spatialPanel()->pages()->setCurrentIndex(2);
    const size_t before = editor->scene().objects.size();
    const auto press = [&](const char* name) { if (auto* b = page->findChild<QPushButton*>(name)) b->click(); };
    press("surfaceMark");
    check(view->placingCorners(), "marking puts corners on the footage");
    const std::array<QPointF, 4> wanted{QPointF(0.2, 0.05), QPointF(0.6, 0.05), QPointF(0.6, 0.4), QPointF(0.2, 0.4)};
    placeCorners(h, wanted);
    double off = 0;
    for (size_t i = 0; i < 4; ++i) off = std::max(off, std::hypot(view->cornerPoints()[i].x() - wanted[i].x(), view->cornerPoints()[i].y() - wanted[i].y()));
    check(off < 0.01, "the corners go where they are dragged");
    press("surfaceKeep");
    check(h.waitUntil([&] { return !page->task()->running(); }, 30000), "tracking ends");
    check(editor->scene().tracks.size() == 1 && editor->scene().objects.size() == before + 1, "a tracked surface comes with a plane on it");
    if (editor->scene().tracks.empty()) return;
    const auto track = [&]() -> const SurfaceTrack& { return editor->scene().tracks.front(); };
    if (track().frames.size() < 85) std::printf("info: %zu frames, %s\n", track().frames.size(), qPrintable(page->findChild<QLabel*>("spatialStatus")->text()));
    check(track().frames.size() >= 85, "it is followed through the whole shot");
    shoot(h, "pattern");
    // the plane lands on the corners it was made from
    const Object plane = *editor->active();
    const QMatrix4x4 world = editor->scene().placement(plane, editor->time(), editor->shot().time);
    double worst = 0;
    const auto now = track().cornersAt(editor->shot().time);
    for (int i = 0; i < 4; ++i) {
        const QVector3D corner((i == 1 || i == 2) ? 0.5f : -0.5f, i < 2 ? 0.5f : -0.5f, 0);
        const auto at = view->toScreen(world.map(corner));
        const QPointF d = at.value_or(QPointF(1e6, 0)) - view->footageToScreen(now[size_t(i)]);
        worst = std::max(worst, std::hypot(d.x(), d.y()));
    }
    std::printf("info: the plane's corners are %.2f pixels from the footage's\n", worst);
    check(worst < view->width() * 0.01, "the plane covers the surface it stands for");

    h.scrub(2.0);
    h.pump(80);
    press("surfaceFix");
    check(view->placingCorners(), "a drifting surface can be fixed");
    const QPointF from = view->cornerPoints()[0];
    h.drag(view, view->footageToScreen(from).toPoint(), view->footageToScreen(from + QPointF(0.05, 0)).toPoint());
    press("surfaceKeep");
    check(!view->placingCorners() && std::abs(track().cornersAt(2.0)[0].x() - from.x() - 0.05) < 0.006 && track().frames.size() >= 85, "the fix holds on that frame");
    h.undo()->trigger();
    h.pump(50);
    check(std::abs(track().cornersAt(2.0)[0].x() - from.x()) < 1e-6, "and undo takes it back");
    editor->select({plane.id});
    const QVector3D stood = editor->scene().placement(plane, editor->time(), editor->shot().time).column(3).toVector3D();
    press("surfaceDelete");
    const Object* left = editor->scene().find(plane.id);
    check(editor->scene().tracks.empty() && left && (editor->scene().placement(*left, editor->time(), editor->shot().time).column(3).toVector3D() - stood).length() < 0.01,
          "what was attached stays where it is when the surface goes");
    if (left) editor->removeSelected();
}

// the whole job on real footage, from an empty project to the finished movie
void testWorkflow(EditorHarness& h, const QString& dir, const QString& video) {
    QElapsedTimer total;
    total.start();
    h.workspace("Editing");
    h.markSaved();
    if (auto* fresh = h.action("&New Project")) fresh->trigger();
    h.pump(100);
    h.importMedia(video);
    check(h.waitUntil([&] { return !h.importBusy(); }, 20000), "footage imports");
    h.pump(150);
    const ProjectClip* shot = nullptr;
    for (const auto& t : Project::instance().getTracks()) for (const auto& c : t.clips) if (t.type == TimelineTrackType::Video) shot = &c;
    check(shot && shot->generator.empty(), "and lands on the timeline");
    if (!shot) return;
    h.scrub(1.0);
    h.window().findChild<QAction*>("newSpatialAction")->trigger();
    h.workspace("Spatial FX");
    h.pump(200);
    SpatialEditor* editor = h.spatialEditor();
    SpatialViewport* view = h.spatialView()->viewport();
    FootagePage* page = h.spatialPanel()->footage();
    check(editor->open() && editor->shot().media.endsWith(QFileInfo(video).fileName()), "a scene opens over it");
    if (!editor->open()) return;
    const auto done = [&](int ms = 120000) { return h.waitUntil([&] { return !page->task()->running(); }, ms); };
    const auto say = [&](const char* step) { std::printf("[AI] %-9s %s\n", step, qPrintable(page->findChild<QLabel*>("spatialStatus")->text())); };
    const auto press = [&](const char* name) {
        auto* b = page->findChild<QPushButton*>(name);
        check(b && b->isEnabled(), name);
        if (b) b->click();
    };
    h.spatialPanel()->pages()->setCurrentIndex(2);
    editor->edit("Depth", [](Scene& s) { s.depth.detail = 294; });

    page->makeDepth(false);
    check(done() && !editor->scene().depth.maps.isEmpty(), "depth maps are made");
    say("depth");
    view->setDepthShown(2);
    shoot(h, "job-1-depth");
    view->setDepthShown(0);

    page->solveCamera();
    check(done() && !editor->scene().solve.empty(), "the camera is solved");
    say("camera");
    page->matchLight();
    say("light");

    editor->edit("Whole", [](Scene& s) { s.scan.whole = true; });
    page->reconstruct(false);
    check(done() && editor->active() && editor->active()->geometry == "scan", "a surface is rebuilt");
    say("geometry");
    const QString scan = editor->active() ? editor->active()->id : QString();
    shoot(h, "job-2-scan");
    const QString model = dir + "/workflow-scan.obj";
    h.setDialogHandler([model](QWidget* modal) {
        auto* files = qobject_cast<QFileDialog*>(modal);
        if (!files) return false;
        if (auto* name = files->findChild<QLineEdit*>("fileNameEdit")) name->setText(model);
        QMetaObject::invokeMethod(files, "accept", Qt::QueuedConnection);
        return true;
    });
    page->exportGeometry();
    h.setDialogHandler({});
    check(QFileInfo(model).size() > 10000, "and it can be exported");
    editor->editSelected("Occluder", [](Object& o) { o.shading = Shading::Holdout; o.hidden = true; });

    h.scrub(1.0);
    h.pump(100);
    press("surfaceMark");
    placeCorners(h, {QPointF(0.757, 0.26), QPointF(0.853, 0.288), QPointF(0.812, 0.375), QPointF(0.765, 0.375)});
    shoot(h, "job-3-corners");
    press("surfaceKeep");
    check(done() && editor->scene().tracks.size() == 1, "a roof is tracked");
    say("surface");
    if (editor->scene().tracks.empty()) return;
    const SurfaceTrack track = editor->scene().tracks.front();
    const QString plane = editor->active() ? editor->active()->id : QString();
    {
        VideoDecoder decoder;
        DecodedVideoFrame frame;
        decoder.openFile(video.toStdString(), false, false);
        // the top of the roof against the sky is easy to find again without any tracker
        const auto peak = [&](const QPointF& shift) { return cutOut(frame, {QPointF(0.71, 0.2), QPointF(0.78, 0.2), QPointF(0.78, 0.29), QPointF(0.71, 0.29)}, shift); };
        decoder.decodeFrameAt(1.0, frame);
        const auto first = peak({});
        QPointF lastOff;
        const auto measure = [&] {
            const SurfaceTrack& now = *editor->scene().track(track.id);
            double worst = 0;
            for (double t : {0.2, 0.6, 1.5, 2.2, 3.0, 3.4}) {
                if (!decoder.decodeFrameAt(t, frame)) continue;
                const QPointF went = now.cornersAt(t)[0] - now.cornersAt(1.0)[0];
                double best = -1;
                for (int y = -10; y <= 10; ++y) for (int x = -10; x <= 10; ++x) {
                    const QPointF d(x * 0.003, y * 0.003);
                    const double same = likeness(first, peak(went + d));
                    if (same > best) best = same, lastOff = d;
                }
                worst = std::max(worst, std::hypot(lastOff.x(), lastOff.y()));
            }
            return worst;
        };
        const double alone = measure();
        check(track.frames.size() >= 113 && alone < 0.016, "the tracked corners stay on the same piece of roof");
        // then a person puts it right near the end
        h.scrub(3.4);
        h.pump(60);
        page->fixSurface();
        auto right = view->cornerPoints();
        for (QPointF& c : right) c += lastOff;
        placeCorners(h, right);
        press("surfaceKeep");
        h.scrub(1.0);
        h.pump(60);
        press("surfaceTrack");
        check(done(), "tracking again ends");
        const double fixed = measure();
        std::printf("info: the surface is at most %.1f%% of the picture off its roof, %.1f%% after one fix by hand\n", alone * 100, fixed * 100);
        check(fixed < 0.01, "one fix by hand puts the rest right");
    }
    h.scrub(1.0);
    h.pump(60);
    {
        const Object* cover = editor->scene().find(plane);
        const auto now = editor->scene().track(track.id)->cornersAt(editor->shot().time);
        const auto edge = view->toScreen(editor->scene().placement(*cover, editor->time(), editor->shot().time).map(QVector3D(-0.5f, 0.5f, 0)));
        const QPointF d = edge.value_or(QPointF(1e6, 0)) - view->footageToScreen(now[0]);
        check(std::hypot(d.x(), d.y()) < view->width() * 0.02, "and its plane still covers it");
    }
    editor->editSelected("Color", [](Object& o) { o.values[Opacity] = 0.6; });

    h.spatialPanel()->pages()->setCurrentIndex(0);
    const QString box = editor->add(ObjectType::Mesh, "torus", "Ring", [&](Object& o) {
        o.values[PositionX] = -0.3;
        o.values[PositionY] = 1.0;
        o.values[PositionZ] = -1;
        o.values[Red] = 1;
        o.values[Green] = 0.55;
        o.values[Blue] = 0.1;
        o.values[Metallic] = 0.7;
        o.values[Roughness] = 0.3;
    });
    view->setTool(SpatialViewport::Tool::Move);
    h.waitUntil([&] { return view->settled(); }, 3000);
    const double was = editor->scene().find(box)->values[PositionY];
    if (const auto arrow = view->handle(1)) h.drag(view, arrow->toPoint(), arrow->toPoint() - QPoint(0, 12));
    check(editor->scene().find(box)->values[PositionY] > was + 0.01, "the object is moved in the viewport");
    editor->add(ObjectType::Light, {}, "Lamp", [](Object& o) {
        o.light = LightKind::Point;
        o.values[PositionX] = 1;
        o.values[PositionY] = 2.5;
        o.values[Intensity] = 4;
    });
    editor->select({box});
    editor->editSelected("Turn", [&](Object& o) {
        o.setAnimated(RotationY, true, 0);
        o.set(RotationY, 0, 0);
        o.set(RotationY, 270, 2.5);
    });
    for (const double t : {0.2, 1.0, 1.8, 3.4}) {
        h.scrub(t);
        shoot(h, qPrintable(QString("job-4-%1").arg(int(t * 10))));
    }

    h.scrub(1.8);
    const QImage before = still(h, dir);
    const QString path = dir + "/workflow.json";
    const QJsonObject kept = Project::instance().toJson();
    check(h.saveProjectTo(path) && h.openProject(path) && Project::instance().toJson() == kept, "the project comes back as it was saved");
    std::printf("[AI] project file %lld KB\n", static_cast<long long>(QFileInfo(path).size() / 1024));
    h.pump(150);
    h.scrub(1.8);
    const QImage after = still(h, dir);
    check(!before.isNull() && before == after, "and draws the same picture");
    check(!scan.isEmpty() && !plane.isEmpty(), "every step left its object");

    const QString movie = dir + "/workflow.mp4";
    QElapsedTimer clock;
    clock.start();
    exportTo(h, movie);
    std::printf("[AI] export took %.1f s, the whole job %.1f s\n", clock.elapsed() / 1000.0, total.elapsed() / 1000.0);
    VideoDecoder decoder;
    check(decoder.openFile(movie.toStdString(), false, false), "the finished movie opens");
    DecodedVideoFrame last;
    check(decoder.decodeFrameAt(3.5, last) && !last.rgbData.empty(), "and runs to its end");
    const QString keep = qEnvironmentVariable("Z_EDITOR_SCREENSHOTS");
    if (!keep.isEmpty()) {
        QFile::remove(keep + "/workflow.mp4");
        QFile::copy(movie, keep + "/workflow.mp4");
        QFile::remove(keep + "/workflow.json");
        QFile::copy(path, keep + "/workflow.json");
    }
}

void testDepth(EditorHarness& h, const QString& dir, const QString& footage) {
    DepthStore::setRoot(dir + "/depth-cache");
    h.workspace("Spatial FX");
    h.scrub(1.0);
    h.pump(100);
    SpatialEditor* editor = h.spatialEditor();
    editor->edit("Start over", [](Scene& s) {
        s = Scene::starter();
        Object& card = s.add(ObjectType::Mesh, "plane", "Card");
        card.shading = Shading::Unlit;
        card.values[Red] = 200 / 255.0;
        card.values[Green] = 90 / 255.0;
        card.values[Blue] = 160 / 255.0;
        card.values[PositionY] = 1.2;
        card.values[ScaleX] = 6;
        s.depth.nearest = 2;
        s.depth.farthest = 30;
        s.depth.maps = "made by hand";
    });
    const double fps = 30;
    {
        // the left half of the shot is close
        const auto store = DepthStore::open(footage, "made by hand");
        for (int i = 0; i < 90; ++i) {
            DepthMap map;
            map.width = 64;
            map.height = 36;
            map.time = i / fps;
            map.values.assign(64 * 36, 0);
            for (int y = 0; y < 36; ++y) for (int x = 0; x < 32; ++x) map.values[size_t(y) * 64 + x] = 65535;
            check(i % 30 || store->put(map), "store a depth map");
            if (i % 30) store->put(map);
        }
    }
    emit editor->depthChanged();
    const auto pinkAt = [](const QImage& image, int x) {
        if (image.isNull()) return false;
        const QRgb p = image.pixel(x * image.width() / 640, image.height() / 2);
        return std::abs(qRed(p) - 200) < 14 && std::abs(qGreen(p) - 90) < 14 && std::abs(qBlue(p) - 160) < 14;
    };
    QImage picture = still(h, dir);
    check(!picture.isNull() && !pinkAt(picture, 200) && pinkAt(picture, 440), "near footage covers the object in the export");
    editor->edit("Off", [](Scene& s) { s.depth.enabled = false; });
    picture = still(h, dir);
    check(pinkAt(picture, 200) && pinkAt(picture, 440), "until it is switched off");
    editor->edit("On", [](Scene& s) { s.depth.enabled = true; });

    const QString path = dir + "/spatial-depth.json";
    check(h.saveProjectTo(path) && QFileInfo(path).size() < 200 * 1024, "maps stay out of the project file");
    DepthStore::open(footage, "made by hand")->erase(0, 10);
    const QString error = h.prepareExport(1.0);
    check(error.contains("depth map"), "an export without its maps stops instead of coming out wrong");
    editor->edit("Clear", [](Scene& s) { s.depth.maps.clear(); });

    // models: checked before they are used, whatever the source
    FootagePage* page = h.spatialPanel()->footage();
    DepthModels* models = page->models();
    DepthModels::setFolder(dir + "/depth-models");
    check(models->installed().isEmpty(), "no models to start with");
    QFile fake(dir + "/fake.onnx");
    check(fake.open(QIODevice::WriteOnly) && fake.write(QByteArray(5000, 'x')) == 5000, "write a fake model");
    fake.close();
    QString got, why;
    bool finished = false;
    const auto link = QObject::connect(models, &DepthModels::finished, [&](const QString& file, const QString& problem) {
        got = file;
        why = problem;
        finished = true;
    });
    models->download(0, QUrl::fromLocalFile(fake.fileName()));
    h.waitUntil([&] { return finished; }, 5000);
    check(finished && got.isEmpty() && why.contains("damaged") && models->installed().isEmpty(), "a model with the wrong contents is not installed");

    const QString real = qEnvironmentVariable("Z_TEST_DEPTH_MODEL"), video = qEnvironmentVariable("Z_TEST_DEPTH_VIDEO");
    if (!real.isEmpty() && !video.isEmpty()) {
        finished = false;
        int which = 0;
        while (which + 1 < int(DepthModels::known().size()) && DepthModels::known()[size_t(which)].bytes != QFileInfo(real).size()) ++which;
        models->download(which, QUrl::fromLocalFile(real));
        h.waitUntil([&] { return finished; }, 20000);
        check(!got.isEmpty() && models->installed() == QStringList{got}, "the right model installs");
        for (auto& track : Project::instance().getTracks()) for (auto& c : track.clips) if (c.generator.empty()) {
            c.filePath = video.toStdString();
        }
        const QString other = dir + "/spatial-real.json";
        check(h.saveProjectTo(other) && h.openProject(other), "put real footage under the scene");
        h.pump(200);
        h.scrub(1.0);
        h.pump(100);
        editor->edit("Text", [](Scene& s) {
            s.remove(s.objects.back().id);
            Object& text = s.add(ObjectType::Mesh, "text", "Title");
            text.text = "BEHIND";
            text.values[PositionY] = 1.3;
            text.values[PositionX] = -0.4;
            text.values[ScaleX] = text.values[ScaleY] = text.values[ScaleZ] = 1.6;
            text.values[Red] = 1;
            text.values[Green] = 0.85;
            text.values[Blue] = 0.3;
            text.values[Metallic] = 0.6;
            s.depth.nearest = 3;
            s.depth.farthest = 40;
            s.depth.detail = 294;
        });
        h.spatialPanel()->pages()->setCurrentIndex(2);
        QPointer<QObject> guard(page);
        page->makeDepth(false);
        check(page->task()->running(), "depth runs in the background");
        double worst = 0;
        QElapsedTimer since;
        QTimer beat;
        since.start();
        QObject::connect(&beat, &QTimer::timeout, [&] { worst = std::max(worst, since.nsecsElapsed() / 1e6); since.restart(); });
        beat.start(10);
        QElapsedTimer clock;
        clock.start();
        while (page->task()->running() && clock.elapsed() < 120000) {
            h.pump(5);
        }
        beat.stop();
        std::printf("[AI] depth for 3 s took %.1f s, the window never waited longer than %.0f ms: %s\n", clock.elapsed() / 1000.0, worst,
                    qPrintable(page->findChild<QLabel*>("spatialStatus")->text()));
        check(DepthStore::open(video, editor->scene().depth.maps)->times().size() >= 88, "every frame has a map");
        shoot(h, "depth");
        h.spatialView()->viewport()->setDepthShown(2);
        shoot(h, "depth-colors");
        h.spatialView()->viewport()->setDepthShown(0);
        page->makeDepth(false);
        h.pump(400);
        page->task()->cancel();
        check(h.waitUntil([&] { return !page->task()->running(); }, 8000), "a running job stops when told");
    }
    if (!real.isEmpty() && !video.isEmpty()) {
        const auto wait = [&](int ms) { return h.waitUntil([&] { return !page->task()->running(); }, ms); };
        const auto status = [&] { return page->findChild<QLabel*>("spatialStatus")->text(); };
        page->makeDepth(false);
        wait(60000);
        QElapsedTimer clock;
        clock.start();
        page->solveCamera();
        check(wait(120000) && !editor->scene().solve.empty(), "the camera of real footage is solved");
        std::printf("[AI] camera in %.1f s: %s\n", clock.elapsed() / 1000.0, qPrintable(status()));
        editor->edit("Things", [](Scene& s) {
            s.remove(s.objects.back().id);
            for (int i = 0; i < 3; ++i) {
                Object& o = s.add(ObjectType::Mesh, i == 1 ? "sphere" : "cube", "Box");
                o.values[PositionX] = -1.4 + 1.5 * i;
                o.values[PositionY] = 0.35;
                o.values[PositionZ] = 1.5 - i;
                o.values[ScaleX] = o.values[ScaleY] = o.values[ScaleZ] = 0.7;
                o.values[i == 0 ? Red : i == 1 ? Green : Blue] = 0.15;
            }
            Object& ground = s.add(ObjectType::Mesh, "plane", "Ground");
            ground.shading = Shading::ShadowCatcher;
            ground.values[RotationX] = -90;
            ground.values[ScaleX] = ground.values[ScaleY] = 20;
        });
        for (const double at : {0.1, 1.5, 2.9}) {
            h.scrub(at);
            shoot(h, qPrintable(QString("solve-%1").arg(int(at * 10))));
        }
        clock.restart();
        page->reconstruct(true);
        check(wait(120000) && editor->active() && editor->active()->type == ObjectType::Cloud, "points come out of real footage");
        std::printf("[AI] points in %.1f s: %s\n", clock.elapsed() / 1000.0, qPrintable(status()));
        h.spatialView()->viewport()->setLook(SpatialViewport::Look::Free);
        h.spatialView()->viewport()->frameSelection();
        shoot(h, "points");
        h.spatialView()->viewport()->setLook(SpatialViewport::Look::Camera);
        editor->removeSelected();
        page->findSurfaces();
        std::printf("[AI] %s\n", qPrintable(status()));
        shoot(h, "surfaces");
    }
    const QString sound = qEnvironmentVariable("Z_TEST_WORKFLOW_VIDEO");
    if (!real.isEmpty() && !sound.isEmpty()) testWorkflow(h, dir, sound);
    QObject::disconnect(link);
    DepthModels::setFolder({});
    DepthStore::setRoot({});
    h.workspace("Editing");
}

} // namespace

int testSpatialFx(EditorHarness& h, const QString& dir, const QString& footage) {
    failures = 0;
    QString why;
    if (!Renderer::available(&why)) {
        std::printf("[SKIP] Spatial FX: %s\n", qPrintable(why));
        return 0;
    }
    testLayer(h, dir);
    testStillWaits(h, dir);
    testWorkspace(h);
    testPresets(h);
    testSurfaces(h);
    testDepth(h, dir, footage);
    return failures;
}

// playback and dragging with small and with huge scenes. `wide` is a 1080p shot of 7 s
void benchSpatialFx(EditorHarness& h, const QString& dir, const QString& wide, const std::function<qint64()>& memory) {
    DepthStore::setRoot(dir + "/bench-cache");
    const auto play = [&](const char* name) {
        h.scrub(0.0);
        h.pump(300);
        h.clearPaints();
        h.startHeartbeat();
        QElapsedTimer timer;
        timer.start();
        h.togglePlayback();
        h.pump(4000);
        h.togglePlayback();
        const double seconds = timer.elapsed() / 1000.0;
        h.stopHeartbeat();
        auto gaps = h.heartbeatGapsMs();
        std::sort(gaps.begin(), gaps.end());
        std::printf("[SPATIAL-BENCH] %-34s %.1f paints/s, ui stalls p95 %.1f ms, worst %.1f ms, %.0f MB of textures and targets\n", name, h.paints().size() / seconds,
                    gaps.empty() ? 0.0 : gaps[size_t((gaps.size() - 1) * 0.95)], gaps.empty() ? 0.0 : gaps.back(), (Renderer::stats().textureBytes + Renderer::stats().targetBytes) / 1e6);
        std::fflush(stdout);
    };
    h.workspace("Editing");
    play("footage only");
    std::printf("[SPATIAL-BENCH] %lld MB before the first scene\n", static_cast<long long>(memory() / 1048576));
    h.scrub(0.5);
    h.applyEffect("spatial:metal-title");
    play("metal title");
    h.undo()->trigger();
    h.applyEffect("spatial:snow");
    play("snow, 1400 flakes");
    h.undo()->trigger();
    h.applyEffect("spatial:metal-title");
    h.workspace("Spatial FX");
    h.scrub(0.5);
    h.pump(200);
    SpatialEditor* editor = h.spatialEditor();
    // what a long solved shot with maps and tracked surfaces brings along
    {
        const auto store = DepthStore::open(wide, "bench");
        for (int i = 0; i < 210; ++i) {
            DepthMap map;
            map.width = 518;
            map.height = 294;
            map.time = i / 30.0;
            map.values.resize(518 * 294);
            for (size_t k = 0; k < map.values.size(); ++k) map.values[k] = uint16_t((k * 37 + size_t(i) * 101) & 0x7fff);
            store->put(map);
        }
    }
    editor->edit("Big", [&](Scene& s) {
        s.depth.maps = "bench";
        for (int i = 0; i < 1800; ++i) {
            Pose p;
            p.time = i / 30.0;
            p.position = {float(i) * 0.001f, 0, 0};
            s.solve.poses.push_back(p);
        }
        for (int i = 0; i < 3000; ++i) s.solve.points.push_back({QVector3D(float(i % 60) - 30, float(i / 60) * 0.1f, -10), 0xff808080});
        for (int n = 0; n < 3; ++n) {
            SurfaceTrack t;
            t.id = QString("t%1").arg(n);
            t.name = t.id;
            for (int i = 0; i < 1800; ++i) {
                SurfaceFrame f;
                f.time = i / 30.0;
                f.corners = {QPointF(0.1, 0.1), QPointF(0.3, 0.1), QPointF(0.3, 0.3), QPointF(0.1, 0.3)};
                t.frames.push_back(f);
            }
            s.tracks.push_back(t);
        }
    });
    h.pump(300);
    play("a minute solved, maps, 3 surfaces");
    h.workspace("Editing");
    h.pump(200);
    play("the same with the workspace closed");
    h.workspace("Spatial FX");
    h.scrub(0.5);
    h.pump(200);
    const QString id = editor->add(ObjectType::Mesh, "cube", "Dragged");
    h.pump(200);
    std::vector<double> took;
    for (int i = 0; i < 40; ++i) {
        QElapsedTimer one;
        one.start();
        editor->select({id});
        editor->set(PositionX, i * 0.01);
        const double set = one.nsecsElapsed() / 1e6;
        QApplication::processEvents();
        h.waitUntil([&] { return h.spatialView()->viewport()->settled(); }, 500);
        took.push_back(one.nsecsElapsed() / 1e6);
        if (i == 20) std::printf("[SPATIAL-BENCH] one step of a drag: %.1f ms to take the edit, %.1f ms until it is drawn\n", set, took.back());
    }
    std::sort(took.begin(), took.end());
    std::printf("[SPATIAL-BENCH] dragging in that scene: median %.1f ms a step, worst %.1f ms\n", took[20], took.back());
    // a long session in small: scrubbing, edits, undo, switching workspaces
    qint64 first = 0;
    for (int round = 0; round < 8; ++round) {
        for (int i = 0; i < 100; ++i) {
            h.scrub(0.05 + (i * 37 % 100) * 0.065);
            if (i % 5 == 0) editor->set(PositionY, i * 0.01);
            if (i % 25 == 24) h.undo()->trigger();
            h.pump(1);
            h.waitUntil([&] { return h.spatialView()->viewport()->settled(); }, 500);
        }
        h.workspace("Editing");
        h.pump(100);
        h.workspace("Spatial FX");
        h.pump(100);
        const qint64 now = memory();
        if (round == 1) first = now;
        std::printf("[SPATIAL-BENCH] after %d scrubs: %lld MB, %.0f MB on the card\n", (round + 1) * 100, static_cast<long long>(now / 1048576),
                    (Renderer::stats().meshBytes + Renderer::stats().textureBytes + Renderer::stats().targetBytes) / 1e6);
        if (round == 7) std::printf("[SPATIAL-BENCH] grew by %lld MB over the last 600\n", static_cast<long long>((now - first) / 1048576));
    }
    h.workspace("Editing");
    DepthStore::setRoot({});
    h.markSaved();
}
