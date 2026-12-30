#include "ui/spatial/spatialview.h"

#include "spatial/mesh.h"
#include "ui/editorcontrols.h"
#include "ui/thememanager.h"
#include "ui/vector_icons.h"

#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QSettings>
#include <QSignalBlocker>
#include <QThreadPool>
#include <QMouseEvent>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using namespace Spatial;

SpatialKeyStrip::SpatialKeyStrip(SpatialEditor* e, QWidget* parent) : QWidget(parent), editor(e) {
    setObjectName("spatialKeys");
    setAccessibleName("Keyframes of the selected objects");
    setToolTip("Keyframes of the selected objects. Drag one to move it, right-click for easing, click elsewhere to move the playhead.");
    for (auto signal : {&SpatialEditor::sceneChanged, &SpatialEditor::selectionChanged, &SpatialEditor::momentChanged}) {
        connect(editor, signal, this, qOverload<>(&QWidget::update));
    }
}

std::vector<double> SpatialKeyStrip::times() const {
    std::vector<double> out;
    for (const QString& id : editor->selection()) {
        const Object* o = editor->scene().find(id);
        if (!o) continue;
        for (const auto& curve : o->curves) for (const Keyframe& key : curve.getKeyframes()) out.push_back(key.time);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end(), [](double a, double b) { return b - a < 0.002; }), out.end());
    return out;
}

double SpatialKeyStrip::xAt(double time) const { return 8 + time / std::max(1e-6, editor->length()) * (width() - 16); }
double SpatialKeyStrip::timeAt(double x) const { return std::clamp((x - 8) / std::max(1, width() - 16), 0.0, 1.0) * editor->length(); }

double SpatialKeyStrip::keyAt(double x) const {
    double best = -1, nearest = 7;
    for (double t : times()) {
        const double d = std::abs(xAt(t) - x);
        if (d < nearest) nearest = d, best = t;
    }
    return best;
}

void SpatialKeyStrip::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    const auto& colors = ThemeManager::instance().palette();
    painter.fillRect(rect(), colors.raised);
    if (!editor->open() || editor->length() <= 0) return;
    painter.setRenderHint(QPainter::Antialiasing);
    const double y = height() / 2.0;
    painter.setPen(colors.line);
    painter.drawLine(QPointF(xAt(0), y), QPointF(xAt(editor->length()), y));
    painter.setPen(QPen(colors.accent, 1));
    painter.drawLine(QPointF(xAt(editor->time()), 0), QPointF(xAt(editor->time()), height()));
    for (double t : times()) {
        const bool here = held >= 0 && std::abs(t - held) < 0.002;
        const QPointF c(xAt(here ? moved : t), y);
        painter.setPen(QPen(colors.canvas, 1));
        painter.setBrush(here || std::abs(t - editor->time()) < 0.01 ? colors.accent : colors.inkMuted);
        painter.drawPolygon(QPolygonF{c + QPointF(0, -5), c + QPointF(5, 0), c + QPointF(0, 5), c + QPointF(-5, 0)});
    }
}

void SpatialKeyStrip::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !editor->open()) return;
    held = moved = keyAt(e->position().x());
    if (held < 0) {
        scrubbing = true;
        emit editor->seekRequested(timeAt(e->position().x()));
    }
    update();
}

void SpatialKeyStrip::mouseMoveEvent(QMouseEvent* e) {
    if (scrubbing) emit editor->seekRequested(timeAt(e->position().x()));
    if (held < 0) return;
    moved = timeAt(e->position().x());
    // sticks to frames, and to the playhead when close
    const double fps = std::max(1.0, editor->shot().fps);
    moved = std::round(moved * fps) / fps;
    if (std::abs(xAt(editor->time()) - e->position().x()) < 5) moved = editor->time();
    update();
}

void SpatialKeyStrip::mouseReleaseEvent(QMouseEvent*) {
    scrubbing = false;
    if (held < 0) return;
    const double from = std::exchange(held, -1.0);
    if (std::abs(moved - from) < 0.002) {
        emit editor->seekRequested(from);
    } else {
        editor->finishGesture();
        editor->editSelected("Move keyframes", [&](Object& o) {
            for (auto& curve : o.curves) curve.moveKeyframe(from, moved, 0.002);
        });
    }
    update();
}

void SpatialKeyStrip::contextMenuEvent(QContextMenuEvent* e) {
    const double at = keyAt(e->pos().x());
    if (at < 0) return;
    QMenu menu(this);
    for (const auto& [name, how] : {std::pair{"Linear", KeyframeInterpolation::Linear}, {"Ease In and Out", KeyframeInterpolation::Bezier},
                                    {"Ease In", KeyframeInterpolation::EaseIn}, {"Ease Out", KeyframeInterpolation::EaseOut},
                                    {"Auto Smooth", KeyframeInterpolation::AutoBezier}, {"Hold", KeyframeInterpolation::Hold}}) {
        menu.addAction(name, this, [this, at, how = how] {
            editor->finishGesture();
            editor->editSelected("Change easing", [&](Object& o) {
                for (auto& curve : o.curves) curve.applyInterpolationAt(at, how, 0.002);
            });
        });
    }
    menu.addSeparator();
    menu.addAction("Delete Keyframes", this, [this, at] {
        editor->finishGesture();
        editor->editSelected("Delete keyframes", [&](Object& o) {
            for (int p = 0; p < PropertyCount; ++p) {
                auto& curve = o.curves[size_t(p)];
                const double last = curve.evaluate(at);
                curve.removeKeyframeAt(at, 0.002);
                if (curve.getKeyframes().empty() && o.values[size_t(p)] != last) o.values[size_t(p)] = last;
            }
        });
    });
    menu.exec(e->globalPos());
}

void SpatialView::fillAddMenu(QMenu* menu, SpatialEditor* editor, QWidget* parent) {
    // new things show up in the middle of the shot
    const auto place = [editor](Object& o, float lift = 0.5f) {
        const Scene& scene = editor->scene();
        QVector3D at(0, lift, 0);
        if (scene.solve.enabled && !scene.solve.empty()) at = scene.cameraPose(editor->time(), editor->shot().time).map(QVector3D(0, 0, -5));
        for (int k = 0; k < 3; ++k) o.values[size_t(PositionX + k)] = at[k];
    };
    const auto shape = [=](QMenu* to, const QString& label, const char* geometry, const std::function<void(Object&)>& setup = {}) {
        to->addAction(label, parent, [=] {
            editor->add(ObjectType::Mesh, geometry, label, [&](Object& o) {
                place(o);
                if (setup) setup(o);
            });
        });
    };
    const auto color = [](Object& o, double r, double g, double b) {
        o.values[Red] = r;
        o.values[Green] = g;
        o.values[Blue] = b;
    };
    shape(menu, "Cube", "cube");
    shape(menu, "Sphere", "sphere");
    shape(menu, "Cylinder", "cylinder");
    shape(menu, "Cone", "cone");
    shape(menu, "Torus", "torus");
    shape(menu, "Plane", "plane");
    QMenu* flat = menu->addMenu("Extruded Shape");
    for (const char* name : {"star", "arrow", "heart"}) {
        QString label = QString::fromLatin1(name);
        label[0] = label[0].toUpper();
        shape(flat, label, "outline", [name](Object& o) { o.outline = Geometry::preset(name); });
    }
    menu->addSeparator();
    QMenu* text = menu->addMenu("3D Text");
    shape(text, "Text", "text");
    shape(text, "Metal Text", "text", [color](Object& o) {
        o.text = "METAL";
        color(o, 1.0, 0.8, 0.42);
        o.values[Metallic] = 1;
        o.values[Roughness] = 0.25;
        o.depth = 0.3;
    });
    shape(text, "Neon Text", "text", [color](Object& o) {
        o.text = "NEON";
        color(o, 1.0, 0.18, 0.55);
        o.shading = Shading::Unlit;
        o.values[Emission] = 0.8;
        o.glow = 1.2;
        o.depth = 0.06;
        o.castShadow = false;
    });
    menu->addAction("Model…", parent, [=] {
        QSettings settings;
        const QString path = QFileDialog::getOpenFileName(parent, "Import 3D Model", settings.value("Spatial/ModelFolder").toString(),
                                                          "3D models (*.glb *.gltf *.obj *.ply *.fbx)");
        if (path.isEmpty()) return;
        settings.setValue("Spatial/ModelFolder", QFileInfo(path).absolutePath());
        emit editor->message(QString("Loading %1…").arg(QFileInfo(path).fileName()));
        const QPointer<SpatialEditor> alive(editor);
        const QString clip = editor->clipId();
        QThreadPool::globalInstance()->start([alive, path, clip, place] {
            Object probe;
            probe.geometry = "asset";
            probe.asset = path;
            QString error;
            // stays in the cache, so adding it costs nothing
            const auto mesh = meshFor(probe, &error);
            QMetaObject::invokeMethod(qApp, [=] {
                if (!alive || alive->clipId() != clip) return;
                if (!mesh) {
                    emit alive->message(error);
                    return;
                }
                alive->add(ObjectType::Mesh, "asset", QFileInfo(path).completeBaseName(), [&](Object& o) {
                    place(o, 0);
                    o.asset = path;
                });
                emit alive->message(mesh->notes.isEmpty() ? QString("%L1 triangles loaded.").arg(mesh->indices.size() / 3) : mesh->notes.join(' '));
            });
        });
    });
    menu->addAction("Picture…", parent, [=] {
        const QString path = QFileDialog::getOpenFileName(parent, "Picture on a Plane", {}, "Pictures (*.png *.jpg *.jpeg *.webp *.bmp)");
        if (path.isEmpty()) return;
        const QSize size = QImageReader(path).size();
        editor->add(ObjectType::Mesh, "plane", QFileInfo(path).completeBaseName(), [&](Object& o) {
            place(o, 1);
            o.texture = path;
            o.shading = Shading::Unlit;
            for (int p : {Red, Green, Blue}) o.values[size_t(p)] = 1;
            o.values[ScaleY] = 2;
            o.values[ScaleX] = size.isValid() ? 2.0 * size.width() / size.height() : 2.0;
        });
    });
    menu->addSeparator();
    QMenu* lights = menu->addMenu("Light");
    for (const auto& [label, kind] : {std::pair{"Sun", LightKind::Sun}, {"Point Light", LightKind::Point}, {"Spotlight", LightKind::Spot}, {"Area Light", LightKind::Area}}) {
        lights->addAction(label, parent, [=, label = QString(label), kind = kind] {
            editor->add(ObjectType::Light, {}, label, [&](Object& o) {
                place(o, 3);
                o.light = kind;
                o.values[RotationX] = kind == LightKind::Sun ? -50 : -90;
                color(o, 1, 1, 1);
                if (kind != LightKind::Sun) o.values[Intensity] = 3;
            });
        });
    }
    QMenu* particles = menu->addMenu("Particles");
    for (const auto& [label, kind] : {std::pair{"Dust", "dust"}, {"Snow", "snow"}, {"Rain", "rain"}, {"Sparks", "sparks"}}) {
        particles->addAction(label, parent, [=, label = QString(label), kind = QString(kind)] {
            editor->add(ObjectType::Particles, {}, label, [&](Object& o) {
                o.particles = kind;
                const bool weather = kind == "snow" || kind == "rain";
                place(o, weather ? 3 : 1);
                color(o, 1, kind == "sparks" ? 0.62 : 1, kind == "sparks" ? 0.22 : 1);
                o.count = kind == "rain" ? 1500 : kind == "snow" ? 900 : 300;
                o.size = kind == "rain" ? 0.008 : kind == "sparks" ? 0.02 : 0.03;
                if (!(kind == "sparks")) o.values[ScaleX] = o.values[ScaleY] = o.values[ScaleZ] = weather ? 6 : 4;
                if (kind == "sparks") {
                    o.values[Emission] = 2;
                    o.glow = 0.6;
                }
            });
        });
    }
    QMenu* effects = menu->addMenu("Effect");
    shape(effects, "Portal", "plane", [color](Object& o) {
        o.shading = Shading::Portal;
        o.glow = 0.7;
        o.castShadow = false;
        color(o, 0.95, 0.5, 0.15);
        o.values[ScaleX] = o.values[ScaleY] = 2.4;
        o.values[PositionY] = 1.3;
    });
    shape(effects, "Hologram", "sphere", [color](Object& o) {
        o.shading = Shading::Hologram;
        o.glow = 0.6;
        o.castShadow = false;
        color(o, 0.2, 0.8, 1.0);
    });
    shape(effects, "Wireframe", "sphere", [](Object& o) {
        o.shading = Shading::Wireframe;
        o.segments = 20;
        o.castShadow = false;
    });
    effects->addSeparator();
    shape(effects, "Shadow Catcher", "plane", [](Object& o) {
        o.shading = Shading::ShadowCatcher;
        o.castShadow = false;
        o.occluded = false;
        o.values[RotationX] = -90;
        o.values[PositionY] = 0;
        o.values[ScaleX] = o.values[ScaleY] = 12;
    });
    shape(effects, "Occluder", "cube", [](Object& o) {
        o.shading = Shading::Holdout;
        o.castShadow = false;
    });
    menu->addSeparator();
    menu->addAction("Camera", parent, [=] {
        editor->add(ObjectType::Camera, {}, "Camera", [](Object& o) {
            o.values[PositionY] = 1.2;
            o.values[PositionZ] = 6;
        });
    });
    menu->addAction("Empty", parent, [=] { editor->add(ObjectType::Empty, {}, "Empty", [&](Object& o) { place(o); }); });
    for (QAction* action : menu->actions()) {
        if (action->text() == "Extruded Shape") action->setToolTip("A flat outline with thickness");
    }
}

SpatialView::SpatialView(SpatialEditor* e, QWidget* parent) : QWidget(parent), editor(e) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* row = new QHBoxLayout;
    row->setContentsMargins(UiMetrics::tight, 2, UiMetrics::tight, 2);
    row->setSpacing(2);
    view = new SpatialViewport(editor, this);

    add = new QToolButton(this);
    add->setObjectName("spatialAdd");
    add->setText("Add");
    add->setIcon(VectorIcon::create(VectorIcon::Type::Plus));
    add->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    add->setPopupMode(QToolButton::InstantPopup);
    add->setToolTip("Add a shape, text, model, light or effect");
    auto* menu = new QMenu(add);
    fillAddMenu(menu, editor, this);
    add->setMenu(menu);
    row->addWidget(add);
    row->addSpacing(UiMetrics::tight);
    const auto button = [&](VectorIcon::Type icon, const QString& tip, const char* name) {
        auto* b = new QToolButton(this);
        b->setObjectName(name);
        b->setIcon(VectorIcon::create(icon));
        b->setIconSize({UiMetrics::toolIcon, UiMetrics::toolIcon});
        b->setFixedSize(UiMetrics::smallButton + UiMetrics::tight, UiMetrics::control);
        b->setAutoRaise(true);
        b->setCheckable(true);
        b->setToolTip(tip);
        b->setAccessibleName(tip);
        row->addWidget(b);
        return b;
    };
    tools = {button(VectorIcon::Type::SelectTool, "Select (Q)", "spatialSelect"), button(VectorIcon::Type::MoveTool, "Move (W)", "spatialMove"),
             button(VectorIcon::Type::RotateTool, "Rotate (E)", "spatialRotate"), button(VectorIcon::Type::ScaleTool, "Scale (R)", "spatialScale")};
    for (size_t i = 0; i < tools.size(); ++i) connect(tools[i], &QToolButton::clicked, view, [this, i] { view->setTool(static_cast<SpatialViewport::Tool>(i)); });
    row->addSpacing(UiMetrics::tight);
    axes = button(VectorIcon::Type::World, "World axes, off for the object's own (G)", "spatialAxes");
    connect(axes, &QToolButton::clicked, view, &SpatialViewport::setWorldAxes);
    snap = button(VectorIcon::Type::Snap, "Snap to quarter units, 15 degrees and tenths. Hold Ctrl for the opposite", "spatialSnap");
    connect(snap, &QToolButton::clicked, view, &SpatialViewport::setSnapping);
    row->addStretch();
    look = new FocusWheel<QComboBox>(this);
    look->setObjectName("spatialLook");
    look->setToolTip("Where to look from. Camera (0), Front (1), Right (3), Top (7), orthographic (5)");
    look->addItems({"Camera", "Free", "Top", "Front", "Right"});
    connect(look, &QComboBox::activated, view, [this](int i) { view->setLook(static_cast<SpatialViewport::Look>(i)); });
    row->addWidget(look);
    mode = new FocusWheel<QComboBox>(this);
    mode->setObjectName("spatialMode");
    mode->setToolTip("How to draw it. Only Rendered shows the lights and effects");
    mode->addItems({"Wire", "Solid", "Material", "Rendered"});
    connect(mode, &QComboBox::activated, view, [this](int i) { view->setMode(static_cast<ViewMode>(i)); });
    row->addWidget(mode);
    layout->addLayout(row);
    layout->addWidget(view, 1);
    strip = new SpatialKeyStrip(editor, this);
    layout->addWidget(strip);
    connect(view, &SpatialViewport::changed, this, &SpatialView::sync);
    connect(view, &SpatialViewport::menuRequested, this, &SpatialView::showMenu);
    connect(editor, &SpatialEditor::sceneChanged, this, &SpatialView::sync);
    sync();
}

void SpatialView::sync() {
    for (size_t i = 0; i < tools.size(); ++i) tools[i]->setChecked(int(i) == int(view->tool()));
    axes->setChecked(view->worldAxes());
    snap->setChecked(view->snapping());
    look->setCurrentIndex(int(view->look()));
    mode->setCurrentIndex(int(view->mode()));
    add->setEnabled(editor->open());
}

void SpatialView::showMenu(const QPoint& global) {
    QMenu menu(this);
    fillAddMenu(menu.addMenu("Add"), editor, this);
    if (editor->active()) {
        menu.addSeparator();
        menu.addAction("Focus\tF", view, &SpatialViewport::frameSelection);
        menu.addAction("Duplicate\tCtrl+D", editor, &SpatialEditor::duplicateSelected);
        menu.addAction("Group", editor, &SpatialEditor::groupSelected);
        menu.addAction("Hide\tH", editor, [this] { editor->editSelected("Hide", [](Object& o) { o.hidden = true; }); });
        menu.addAction("Delete\tDel", editor, &SpatialEditor::removeSelected);
    }
    menu.addSeparator();
    if (view->look() != SpatialViewport::Look::Camera) menu.addAction("Move Camera to This View", view, &SpatialViewport::cameraToView);
    const auto toggle = [&](const QString& label, bool on, void (SpatialViewport::*set)(bool)) {
        QAction* action = menu.addAction(label);
        action->setCheckable(true);
        action->setChecked(on);
        connect(action, &QAction::triggered, view, set);
    };
    toggle("Show Grid", view->gridShown(), &SpatialViewport::setGridShown);
    if (view->look() != SpatialViewport::Look::Camera) toggle("Orthographic\t5", view->orthographic(), &SpatialViewport::setOrthographic);
    menu.addAction("Look Through Camera\t0", view, [this] { view->setLook(SpatialViewport::Look::Camera); });
    menu.exec(global);
}
