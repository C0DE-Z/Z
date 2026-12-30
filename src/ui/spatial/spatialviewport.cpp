#include "ui/spatial/spatialviewport.h"

#include "spatial/mesh.h"
#include "ui/thememanager.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>

#include <algorithm>
#include <cmath>

using namespace Spatial;

namespace {

constexpr double kDegrees = 57.29577951308232;
constexpr double kReach = 84.0; // length of a gizmo arm in pixels
const QColor kAxis[3] = {QColor("#F2545B"), QColor("#7BC950"), QColor("#4C8DF6")};

bool isHandled(const QKeyEvent* key) {
    switch (key->key()) {
    case Qt::Key_Q: case Qt::Key_W: case Qt::Key_E: case Qt::Key_R: case Qt::Key_F: case Qt::Key_H: case Qt::Key_G:
    case Qt::Key_0: case Qt::Key_1: case Qt::Key_3: case Qt::Key_5: case Qt::Key_7:
        return key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::KeypadModifier;
    case Qt::Key_Delete: case Qt::Key_Backspace: return key->modifiers() == Qt::NoModifier;
    case Qt::Key_D: return key->modifiers() == Qt::ControlModifier;
    default: return false;
    }
}

double segment(const QPointF& p, const QPointF& a, const QPointF& b) {
    const QPointF ab = b - a;
    const double t = std::clamp(QPointF::dotProduct(p - a, ab) / std::max(1e-9, QPointF::dotProduct(ab, ab)), 0.0, 1.0);
    return QLineF(p, a + ab * t).length();
}

// distance along the ray, or below zero
double hitTriangle(const QVector3D& o, const QVector3D& d, const QVector3D& a, const QVector3D& b, const QVector3D& c) {
    const QVector3D e1 = b - a, e2 = c - a, p = QVector3D::crossProduct(d, e2);
    const float det = QVector3D::dotProduct(e1, p);
    if (std::abs(det) < 1e-12f) return -1;
    const QVector3D s = o - a;
    const float u = QVector3D::dotProduct(s, p) / det;
    if (u < 0 || u > 1) return -1;
    const QVector3D q = QVector3D::crossProduct(s, e1);
    const float v = QVector3D::dotProduct(d, q) / det;
    return v < 0 || u + v > 1 ? -1 : QVector3D::dotProduct(e2, q) / det;
}

bool hitBox(const QVector3D& o, const QVector3D& d, const QVector3D& low, const QVector3D& high) {
    double near = 0, far = 1e30;
    for (int k = 0; k < 3; ++k) {
        if (std::abs(d[k]) < 1e-12f) {
            if (o[k] < low[k] - 1e-4f || o[k] > high[k] + 1e-4f) return false;
            continue;
        }
        double a = (low[k] - 1e-4 - o[k]) / d[k], b = (high[k] + 1e-4 - o[k]) / d[k];
        if (a > b) std::swap(a, b);
        near = std::max(near, a);
        far = std::min(far, b);
    }
    return near <= far;
}

} // namespace

SpatialViewport::SpatialViewport(SpatialEditor* e, QWidget* parent) : QWidget(parent), editor(e), renderTimer(new QTimer(this)) {
    setObjectName("spatialViewport");
    setAccessibleName("3D viewport");
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    renderTimer->setSingleShot(true);
    connect(renderTimer, &QTimer::timeout, this, &SpatialViewport::renderNow);
    for (auto signal : {&SpatialEditor::sceneChanged, &SpatialEditor::selectionChanged, &SpatialEditor::momentChanged, &SpatialEditor::depthChanged}) {
        connect(editor, signal, this, &SpatialViewport::refresh);
    }
}

void SpatialViewport::refresh() {
    stale = true;
    if (isVisible() && !renderTimer->isActive()) renderTimer->start(0);
}

void SpatialViewport::setTool(Tool tool) {
    currentTool = tool;
    hover = -1;
    update();
    emit changed();
}

void SpatialViewport::setLook(Look look) {
    if (look == Look::Free) {
        if (currentLook == Look::Camera) leaveCamera();
        // straight down or from the side is no view to start turning from
        else if (currentLook != Look::Free) yaw = 30, pitch = -20;
    }
    currentLook = look;
    zoom = 1.0;
    slide = {};
    if (look == Look::Top) yaw = 0, pitch = -90;
    if (look == Look::Front) yaw = 0, pitch = 0;
    if (look == Look::Right) yaw = 90, pitch = 0;
    if (look != Look::Camera && look != Look::Free) ortho = true;
    if (look == Look::Free) ortho = false;
    refresh();
    emit changed();
}

void SpatialViewport::setMode(ViewMode mode) {
    shading = mode;
    refresh();
    emit changed();
}

void SpatialViewport::setWorldAxes(bool on) {
    global = on;
    update();
    emit changed();
}

void SpatialViewport::setOrthographic(bool on) {
    if (currentLook == Look::Camera) leaveCamera();
    ortho = on;
    refresh();
    emit changed();
}

void SpatialViewport::setDepthShown(int kind) {
    depthKind = kind;
    refresh();
}

void SpatialViewport::setGridShown(bool on) {
    grid = on;
    refresh();
}

QRectF SpatialViewport::stage() const {
    const QSizeF canvas = editor->canvas();
    QSizeF fit = canvas.scaled(QSizeF(size()) - QSizeF(16, 16), Qt::KeepAspectRatio);
    fit *= zoom;
    return {QPointF(width() - fit.width(), height() - fit.height()) / 2 + slide, fit};
}

QMatrix4x4 SpatialViewport::pose() const {
    if (currentLook == Look::Camera) return editor->scene().cameraPose(editor->time(), editor->shot().time);
    QMatrix4x4 m;
    m.translate(target);
    m.rotate(float(yaw), 0, 1, 0);
    m.rotate(float(pitch), 1, 0, 0);
    // far enough back that nothing gets cut when there is no perspective
    m.translate(0, 0, float(ortho ? 200.0 : distance));
    return m;
}

QMatrix4x4 SpatialViewport::lens() const {
    if (currentLook == Look::Camera) {
        const QSizeF canvas = editor->canvas();
        const QRectF rect = editor->shot().rect;
        return projection(editor->scene().fov(editor->time()), rect.width() * canvas.width() / std::max(1.0, rect.height() * canvas.height()), rect);
    }
    QMatrix4x4 m;
    const float aspect = float(width()) / std::max(1, height());
    if (ortho) {
        const float half = float(distance * std::tan(20.0 / kDegrees));
        m.ortho(-half * aspect, half * aspect, -half, half, 0.1f, 600.0f);
    } else {
        m.perspective(40.0f, aspect, float(std::max(0.01, distance * 0.005)), float(std::max(500.0, distance * 20)));
    }
    return m;
}

std::optional<QPointF> SpatialViewport::toScreen(const QVector3D& world) const {
    const QVector4D p = lens() * pose().inverted() * QVector4D(world, 1);
    if (p.w() <= 1e-4f) return {};
    const QRectF area = currentLook == Look::Camera ? stage() : QRectF(rect());
    return QPointF(area.x() + (p.x() / p.w() + 1) / 2 * area.width(), area.y() + (1 - p.y() / p.w()) / 2 * area.height());
}

QPointF SpatialViewport::footageToScreen(const QPointF& at) const {
    const QRectF area = stage(), r = editor->shot().rect;
    return {area.x() + (r.x() + at.x() * r.width()) * area.width(), area.y() + (r.y() + at.y() * r.height()) * area.height()};
}

SpatialViewport::Ray SpatialViewport::ray(const QPointF& at) const {
    const QRectF area = currentLook == Look::Camera ? stage() : QRectF(rect());
    const float x = float((at.x() - area.x()) / area.width() * 2 - 1), y = float(1 - (at.y() - area.y()) / area.height() * 2);
    const QMatrix4x4 back = pose() * lens().inverted();
    const QVector3D a = back.map(QVector3D(x, y, -1)), b = back.map(QVector3D(x, y, 1));
    return {a, (b - a).normalized()};
}

double SpatialViewport::unit(const QVector3D& at) const {
    const double high = currentLook == Look::Camera ? stage().height() : height();
    const double scale = lens()(1, 1) * high / 2;
    if (currentLook != Look::Camera && ortho) return 1.0 / scale;
    return std::max(1e-6, double(-pose().inverted().map(at).z())) / scale;
}

void SpatialViewport::renderNow() {
    if (!editor->open()) {
        picture = {};
        trouble.clear();
        stale = false;
        update();
        return;
    }
    if (width() < 8 || height() < 8) return;
    QString why;
    if (!Renderer::available(&why)) {
        trouble = why;
        picture = {};
        stale = false;
        update();
        return;
    }
    const qreal ratio = devicePixelRatioF();
    const bool camera = currentLook == Look::Camera;
    RenderRequest r;
    r.scene = &editor->scene();
    r.time = editor->time();
    r.footageTime = editor->shot().time;
    r.mode = shading;
    r.draft = drag != Drag::None || editor->shot().playing;
    r.patient = false;
    r.highlighted = editor->selection();
    r.highlight = ThemeManager::instance().palette().accentHover;
    if (camera) {
        r.size = (stage().size() * ratio).toSize().boundedTo(editor->canvas()).expandedTo(QSize(16, 16));
        r.footageRect = editor->shot().rect;
        r.footage = editor->footageFrame ? editor->footageFrame() : nullptr;
        r.depth = editor->depthMap ? editor->depthMap() : nullptr;
        r.showFootage = true;
        r.backdrop = QColor(0, 0, 0);
        r.grid = grid && !r.footage;
    } else {
        r.size = (QSizeF(size()) * ratio).toSize();
        r.view = RenderRequest::View{pose(), lens()};
        r.grid = grid;
        r.backdrop = ThemeManager::instance().palette().canvas;
    }
    Scene shown;
    if (camera && depthKind && r.depth) {
        shown = editor->scene();
        shown.footage = depthKind == 1 ? FootageEffect::DepthGrey : FootageEffect::DepthColor;
        shown.world.fog = false;
        r.scene = &shown;
        r.mode = ViewMode::Rendered;
    }
    picture = Renderer::render(r);
    renderMs = Renderer::stats().lastMs;
    trouble = picture.isNull() ? "The graphics card ran out of room for this view." : QString();
    if (trouble.isEmpty()) {
        for (const Object& o : editor->scene().objects) {
            if (o.fromFile() && !meshNow(o, &why) && !why.isEmpty()) trouble = QString("%1: %2").arg(o.name, why);
        }
    }
    stale = false;
    update();
}

void SpatialViewport::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    const auto& colors = ThemeManager::instance().palette();
    painter.fillRect(rect(), colors.canvas);
    if (!editor->open()) {
        painter.setPen(colors.inkMuted);
        painter.drawText(rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap,
                         "Put a 3D Scene over your footage with File > New > 3D Scene, or select one on the timeline.");
        return;
    }
    if (stale && !renderTimer->isActive()) renderTimer->start(0);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QRectF area = currentLook == Look::Camera ? stage() : QRectF(rect());
    if (!picture.isNull()) painter.drawImage(area, picture);
    painter.setRenderHint(QPainter::Antialiasing);
    if (currentLook == Look::Camera) {
        painter.setPen(QPen(colors.lineStrong, 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(area.adjusted(-0.5, -0.5, 0.5, 0.5));
    }
    paintHelpers(painter);
    if (!cornersOn) paintGizmo(painter);

    painter.setFont(font());
    const auto note = [&](const QString& text, const QColor& color, Qt::Alignment side) {
        const QRect box = painter.boundingRect(rect().adjusted(8, 6, -8, -6), int(side) | Qt::TextWordWrap, text);
        painter.fillRect(box.adjusted(-4, -2, 4, 2), QColor(0, 0, 0, 130));
        painter.setPen(color);
        painter.drawText(box, int(side) | Qt::TextWordWrap, text);
    };
    if (!trouble.isEmpty()) note(trouble, QColor("#FFB4A8"), Qt::AlignLeft | Qt::AlignBottom);
    if (!readout.isEmpty()) note(readout, Qt::white, Qt::AlignHCenter | Qt::AlignBottom);
    else if (cornersOn) note("Drag the corners onto the surface. Track when they sit right.", Qt::white, Qt::AlignHCenter | Qt::AlignBottom);
    if (hasFocus()) {
        painter.setPen(QPen(colors.accent, 1));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5));
    }
}

void SpatialViewport::paintHelpers(QPainter& painter) {
    const Scene& scene = editor->scene();
    const double now = editor->time(), then = editor->shot().time;
    const auto line = [&](const QVector3D& a, const QVector3D& b) {
        const auto p = toScreen(a), q = toScreen(b);
        if (p && q) painter.drawLine(*p, *q);
    };
    const bool camera = currentLook == Look::Camera;
    if (camera && scene.solve.enabled && !scene.solve.empty() && !scene.solve.points.empty() && drag == Drag::None && points && !editor->shot().playing && editor->selection().isEmpty()) {
        const QMatrix4x4 place = scene.solve.alignment();
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(255, 255, 255, 150));
        const size_t step = std::max<size_t>(1, scene.solve.points.size() / 400);
        for (size_t i = 0; i < scene.solve.points.size(); i += step) {
            if (const auto p = toScreen(place.map(scene.solve.points[i].position))) painter.drawEllipse(*p, 1.6, 1.6);
        }
    }
    if (camera && !cornersOn) {
        for (const SurfaceTrack& t : scene.tracks) {
            if (t.frames.empty()) continue;
            const auto at = t.cornersAt(then);
            QPolygonF outline;
            for (const QPointF& p : at) outline << footageToScreen(p);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor(255, 255, 255, 170), 1, Qt::DashLine));
            painter.drawPolygon(outline);
        }
    }
    for (const Object& o : scene.objects) {
        if (o.type == ObjectType::Mesh || o.type == ObjectType::Cloud || !scene.visible(o, now)) continue;
        const bool active = editor->selection().contains(o.id);
        const QMatrix4x4 world = o.type == ObjectType::Camera && o.id == scene.activeCamera ? scene.cameraPose(now, then) : scene.placement(o, now, then);
        const QVector3D at = world.column(3).toVector3D();
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(active ? ThemeManager::instance().palette().accentHover : QColor(220, 222, 228, 190), active ? 1.6 : 1.1));
        if (o.type == ObjectType::Camera) {
            if (camera && o.id == scene.activeCamera) continue;
            const double high = std::tan(scene.fov(now) / 2 / kDegrees), wide = high * editor->canvas().width() / std::max(1, editor->canvas().height());
            QVector3D far[4];
            for (int k = 0; k < 4; ++k) far[k] = world.map(QVector3D(float(k == 0 || k == 3 ? -wide : wide), float(k < 2 ? high : -high), -1.0f));
            for (int k = 0; k < 4; ++k) {
                line(at, far[k]);
                line(far[k], far[(k + 1) % 4]);
            }
            line(far[0], world.map(QVector3D(0, float(high * 1.5), -1)));
            line(world.map(QVector3D(0, float(high * 1.5), -1)), far[1]);
            continue;
        }
        const auto p = toScreen(at);
        if (!p) continue;
        if (o.type == ObjectType::Light) {
            painter.drawEllipse(*p, 5, 5);
            for (int k = 0; k < 8; ++k) {
                const QPointF d(std::cos(k * 0.785398), std::sin(k * 0.785398));
                painter.drawLine(*p + d * 7.5, *p + d * 10.5);
            }
            if (o.light != LightKind::Point) line(at, at - world.column(2).toVector3D().normalized() * float(unit(at) * 46));
        } else if (o.type == ObjectType::Empty) {
            for (int k = 0; k < 3; ++k) line(at - world.column(k).toVector3D() * 0.3f, at + world.column(k).toVector3D() * 0.3f);
        } else {
            for (const QPointF& d : {QPointF(-5, 3), QPointF(4, -4), QPointF(5, 5), QPointF(-2, -5), QPointF(0, 1)}) painter.drawEllipse(*p + d, 1.4, 1.4);
        }
    }
    if (cornersOn && camera) {
        QPolygonF outline;
        for (const QPointF& p : corners) outline << footageToScreen(p);
        painter.setPen(QPen(ThemeManager::instance().palette().accentHover, 1.6));
        painter.setBrush(QColor(255, 255, 255, 26));
        painter.drawPolygon(outline);
        // a grid inside shows the perspective
        if (const auto h = std::optional(corners)) {
            painter.setPen(QPen(QColor(255, 255, 255, 80), 1));
            for (int k = 1; k < 4; ++k) {
                const auto side = [&](int a, int b, double t) { return footageToScreen(corners[size_t(a)] * (1 - t) + corners[size_t(b)] * t); };
                painter.drawLine(side(0, 1, k / 4.0), side(3, 2, k / 4.0));
                painter.drawLine(side(0, 3, k / 4.0), side(1, 2, k / 4.0));
            }
        }
        for (int k = 0; k < 4; ++k) {
            painter.setPen(QPen(Qt::white, 1.4));
            painter.setBrush(k == corner ? ThemeManager::instance().palette().accent : QColor(0, 0, 0, 120));
            painter.drawEllipse(outline[k], 6, 6);
            painter.drawPoint(outline[k]);
        }
    }
}

QMatrix4x4 SpatialViewport::gizmoBasis() const {
    QMatrix4x4 out;
    const Object* o = editor->active();
    if (!o || (global && currentTool != Tool::Scale)) return out;
    const QMatrix4x4 world = editor->scene().placement(*o, editor->time(), editor->shot().time);
    for (int k = 0; k < 3; ++k) out.setColumn(k, QVector4D(world.column(k).toVector3D().normalized(), 0));
    return out;
}

std::optional<QVector3D> SpatialViewport::gizmoAt() const {
    const Object* o = editor->active();
    if (!o || o->locked || currentTool == Tool::Select) return {};
    if (currentLook == Look::Camera && o->id == editor->scene().activeCamera) return {};
    return editor->scene().placement(*o, editor->time(), editor->shot().time).column(3).toVector3D();
}

std::optional<QPointF> SpatialViewport::handle(int part) const {
    const auto at = gizmoAt();
    if (!at || part < 0 || part > 2) return {};
    const QMatrix4x4 axes = gizmoBasis();
    const float size = float(unit(*at) * kReach);
    if (currentTool == Tool::Rotate) {
        // on the ring, half way between its two axes
        return toScreen(*at + (axes.column((part + 1) % 3).toVector3D() + axes.column((part + 2) % 3).toVector3D()).normalized() * size);
    }
    return toScreen(*at + axes.column(part).toVector3D() * size);
}

void SpatialViewport::paintGizmo(QPainter& painter) {
    const auto at = gizmoAt();
    if (!at) return;
    const auto middle = toScreen(*at);
    if (!middle) return;
    const QMatrix4x4 axes = drag == Drag::Gizmo ? basis : gizmoBasis();
    const float size = float(unit(*at) * kReach);
    const auto tone = [&](int part, QColor c) {
        const int hot = drag == Drag::Gizmo ? axis : hover;
        if (part == hot) c = c.lighter(150);
        c.setAlpha(drag == Drag::Gizmo && part != axis ? 70 : 235);
        return c;
    };
    if (currentTool == Tool::Rotate) {
        const QVector3D eye = pose().column(currentLook != Look::Camera && ortho ? 2 : 3).toVector3D();
        for (int k = 0; k < 3; ++k) {
            const QVector3D u = axes.column((k + 1) % 3).toVector3D(), v = axes.column((k + 2) % 3).toVector3D();
            QPainterPath front, back;
            bool wasFront = false, pen = false;
            for (int s = 0; s <= 72; ++s) {
                const double a = s / 72.0 * 6.283185307;
                const QVector3D spoke = (u * float(std::cos(a)) + v * float(std::sin(a)));
                const auto p = toScreen(*at + spoke * size);
                if (!p) {
                    pen = false;
                    continue;
                }
                const bool facing = QVector3D::dotProduct(spoke, currentLook != Look::Camera && ortho ? eye : eye - *at) >= 0;
                QPainterPath& path = facing ? front : back;
                if (!pen || facing != wasFront) path.moveTo(*p);
                else path.lineTo(*p);
                pen = true;
                wasFront = facing;
            }
            QColor c = tone(k, kAxis[k]);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(c, k == hover ? 3 : 2.2));
            painter.drawPath(front);
            c.setAlpha(c.alpha() / 4);
            painter.setPen(QPen(c, 1.4));
            painter.drawPath(back);
        }
        return;
    }
    for (int k = 0; k < 3; ++k) {
        const auto tip = toScreen(*at + axes.column(k).toVector3D() * size);
        if (!tip || QLineF(*middle, *tip).length() < 6) continue;
        const QColor c = tone(k, kAxis[k]);
        painter.setPen(QPen(c, k == hover ? 3 : 2.2, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(*middle, *tip);
        painter.setPen(Qt::NoPen);
        painter.setBrush(c);
        if (currentTool == Tool::Scale) {
            painter.drawRect(QRectF(*tip - QPointF(4, 4), QSizeF(8, 8)));
        } else {
            const QLineF arm(*middle, *tip);
            painter.save();
            painter.translate(*tip);
            painter.rotate(-arm.angle());
            painter.drawPolygon(QPolygonF({{9, 0}, {-3, -5}, {-3, 5}}));
            painter.restore();
        }
    }
    if (currentTool == Tool::Move) {
        for (int k = 0; k < 3; ++k) {
            const QVector3D u = axes.column((k + 1) % 3).toVector3D() * size, v = axes.column((k + 2) % 3).toVector3D() * size;
            QPolygonF square;
            for (const auto& [a, b] : {std::pair{0.22f, 0.22f}, {0.42f, 0.22f}, {0.42f, 0.42f}, {0.22f, 0.42f}}) {
                if (const auto p = toScreen(*at + u * a + v * b)) square << *p;
            }
            if (square.size() < 4) continue;
            QColor c = tone(3 + k, kAxis[k]);
            painter.setPen(QPen(c, 1));
            c.setAlpha(c.alpha() / 3);
            painter.setBrush(c);
            painter.drawPolygon(square);
        }
    }
    painter.setPen(QPen(tone(6, Qt::white), 1.4));
    painter.setBrush(QColor(255, 255, 255, 40));
    if (currentTool == Tool::Scale) painter.drawRect(QRectF(*middle - QPointF(6, 6), QSizeF(12, 12)));
    else painter.drawEllipse(*middle, 6.5, 6.5);
}

int SpatialViewport::hitGizmo(const QPointF& p) const {
    const auto at = gizmoAt();
    if (!at) return -1;
    const auto middle = toScreen(*at);
    if (!middle) return -1;
    const QMatrix4x4 axes = gizmoBasis();
    const float size = float(unit(*at) * kReach);
    int best = -1;
    double nearest = 7.0;
    if (currentTool == Tool::Rotate) {
        for (int k = 0; k < 3; ++k) {
            const QVector3D u = axes.column((k + 1) % 3).toVector3D(), v = axes.column((k + 2) % 3).toVector3D();
            std::optional<QPointF> before;
            for (int s = 0; s <= 72; ++s) {
                const double a = s / 72.0 * 6.283185307;
                const auto q = toScreen(*at + (u * float(std::cos(a)) + v * float(std::sin(a))) * size);
                if (q && before) {
                    const double d = segment(p, *before, *q);
                    if (d < nearest) nearest = d, best = k;
                }
                before = q;
            }
        }
        return best;
    }
    if (QLineF(p, *middle).length() < 8) return 6;
    for (int k = 0; k < 3; ++k) {
        const auto tip = toScreen(*at + axes.column(k).toVector3D() * size * 1.08f);
        if (!tip || QLineF(*middle, *tip).length() < 8) continue;
        const double d = segment(p, *middle, *tip);
        if (d < nearest) nearest = d, best = k;
    }
    if (best >= 0 || currentTool != Tool::Move) return best;
    for (int k = 0; k < 3; ++k) {
        const QVector3D u = axes.column((k + 1) % 3).toVector3D() * size, v = axes.column((k + 2) % 3).toVector3D() * size;
        QPolygonF square;
        for (const auto& [a, b] : {std::pair{0.22f, 0.22f}, {0.42f, 0.22f}, {0.42f, 0.42f}, {0.22f, 0.42f}}) {
            if (const auto q = toScreen(*at + u * a + v * b)) square << *q;
        }
        if (square.size() == 4 && square.containsPoint(p, Qt::OddEvenFill)) return 3 + k;
    }
    return -1;
}

// the point under the pointer on whatever the part slides along
std::optional<QVector3D> SpatialViewport::grab(const QPointF& p, int part) const {
    const Ray r = ray(p);
    const auto onPlane = [&](const QVector3D& normal) -> std::optional<QVector3D> {
        const float facing = QVector3D::dotProduct(r.direction, normal);
        if (std::abs(facing) < 1e-4f) return {};
        const float t = QVector3D::dotProduct(pivot - r.origin, normal) / facing;
        if (t < 0) return {};
        return r.origin + r.direction * t;
    };
    if (part >= 6) return onPlane(pose().column(2).toVector3D().normalized());
    if (part >= 3) return onPlane(basis.column(part - 3).toVector3D());
    if (currentTool == Tool::Rotate) return onPlane(basis.column(part).toVector3D());
    // closest point of the axis to the ray
    const QVector3D d = basis.column(part).toVector3D(), w = pivot - r.origin;
    const float b = QVector3D::dotProduct(d, r.direction), e = QVector3D::dotProduct(r.direction, w), c = QVector3D::dotProduct(d, w), k = 1 - b * b;
    if (k < 1e-5f) return {};
    return pivot + d * ((b * e - c) / k);
}

void SpatialViewport::beginGizmo(const QPointF& p) {
    const Scene& scene = editor->scene();
    const double now = editor->time(), then = editor->shot().time;
    pivot = *gizmoAt();
    basis = gizmoBasis();
    starts.clear();
    for (const QString& id : editor->selection()) {
        const Object* o = scene.find(id);
        if (!o || o->locked) continue;
        // a child of something that moves anyway would move twice
        bool carried = false;
        for (QString up = o->parent; !up.isEmpty() && !carried;) {
            carried = editor->selection().contains(up);
            const Object* above = scene.find(up);
            up = above ? above->parent : QString();
        }
        if (!carried) starts.push_back({id, scene.placement(*o, now, then), scene.parentWorld(*o, now, then)});
    }
    const auto from = grab(p, axis);
    grabbed = from.value_or(pivot);
    if (currentTool == Tool::Rotate) {
        const QVector3D u = basis.column((axis + 1) % 3).toVector3D(), v = basis.column((axis + 2) % 3).toVector3D(), spoke = grabbed - pivot;
        grabbedAngle = std::atan2(QVector3D::dotProduct(spoke, v), QVector3D::dotProduct(spoke, u));
    }
    editor->finishGesture();
}

void SpatialViewport::moveGizmo(const QPointF& p, Qt::KeyboardModifiers modifiers) {
    const auto to = grab(p, axis);
    if (!to) return;
    const bool snapped = snap != bool(modifiers & Qt::ControlModifier);
    const double fine = modifiers & Qt::ShiftModifier ? 0.1 : 1.0;
    QMatrix4x4 change;
    QString what;
    if (currentTool == Tool::Move) {
        QVector3D by = (*to - grabbed) * float(fine);
        if (snapped) {
            QVector3D local(QVector3D::dotProduct(by, basis.column(0).toVector3D()), QVector3D::dotProduct(by, basis.column(1).toVector3D()),
                            QVector3D::dotProduct(by, basis.column(2).toVector3D()));
            for (int k = 0; k < 3; ++k) local[k] = std::round(local[k] * 4) / 4;
            by = basis.column(0).toVector3D() * local.x() + basis.column(1).toVector3D() * local.y() + basis.column(2).toVector3D() * local.z();
        }
        change.translate(by);
        readout = QString("x %1   y %2   z %3").arg(by.x(), 0, 'f', 2).arg(by.y(), 0, 'f', 2).arg(by.z(), 0, 'f', 2);
        what = "Move";
    } else if (currentTool == Tool::Rotate) {
        const QVector3D u = basis.column((axis + 1) % 3).toVector3D(), v = basis.column((axis + 2) % 3).toVector3D(), spoke = *to - pivot;
        double turn = (std::atan2(QVector3D::dotProduct(spoke, v), QVector3D::dotProduct(spoke, u)) - grabbedAngle) * kDegrees;
        turn = std::remainder(turn, 360.0) * fine;
        if (snapped) turn = std::round(turn / 15) * 15;
        change.translate(pivot);
        change.rotate(float(turn), basis.column(axis).toVector3D());
        change.translate(-pivot);
        readout = QString("%1°").arg(turn, 0, 'f', 1);
        what = "Rotate";
    } else {
        double by = 1.0;
        if (axis >= 6) {
            by = 1.0 + ((p.x() - pressed.x()) - (p.y() - pressed.y())) / 150.0 * fine;
        } else {
            const QVector3D d = basis.column(axis).toVector3D();
            const double from = QVector3D::dotProduct(grabbed - pivot, d);
            by = std::abs(from) < 1e-6 ? 1.0 : 1.0 + (QVector3D::dotProduct(*to - pivot, d) / from - 1.0) * fine;
        }
        if (snapped) by = std::round(by * 10) / 10;
        by = std::max(0.01, by);
        QMatrix4x4 grow;
        if (axis >= 6) grow.scale(float(by));
        else grow.scale(axis == 0 ? float(by) : 1, axis == 1 ? float(by) : 1, axis == 2 ? float(by) : 1);
        QMatrix4x4 frame = basis;
        frame.setColumn(3, QVector4D(pivot, 1));
        change = frame * grow * frame.inverted();
        readout = QString("%1×").arg(by, 0, 'f', 2);
        what = "Scale";
    }
    editor->edit(what, [&](Scene& scene) {
        for (const Start& start : starts) {
            Object* o = scene.find(start.id);
            if (!o) continue;
            const Object before = *o;
            applyMatrix(*o, start.parent.inverted() * change * start.world, editor->time());
            if (currentTool == Tool::Rotate) continue;
            // moving and scaling leave the angles alone, no stray keyframes or flips
            for (int k = RotationX; k <= RotationZ; ++k) {
                o->values[size_t(k)] = before.values[size_t(k)];
                o->curves[size_t(k)] = before.curves[size_t(k)];
            }
            if (currentTool == Tool::Move) {
                for (int k = ScaleX; k <= ScaleZ; ++k) {
                    o->values[size_t(k)] = before.values[size_t(k)];
                    o->curves[size_t(k)] = before.curves[size_t(k)];
                }
            }
        }
    });
}

QString SpatialViewport::pick(const QPointF& p) const {
    const Scene& scene = editor->scene();
    const double now = editor->time(), then = editor->shot().time;
    QString found;
    double nearest = 14.0;
    for (const Object& o : scene.objects) {
        if (o.type == ObjectType::Mesh || o.type == ObjectType::Cloud || o.locked || !scene.visible(o, now)) continue;
        if (currentLook == Look::Camera && o.id == scene.activeCamera) continue;
        const auto at = toScreen(scene.placement(o, now, then).column(3).toVector3D());
        const double d = at ? QLineF(p, *at).length() : 1e9;
        if (d < nearest) nearest = d, found = o.id;
    }
    if (!found.isEmpty()) return found;
    const Ray r = ray(p);
    double front = 1e30;
    for (const Object& o : scene.objects) {
        if (o.type != ObjectType::Mesh || o.locked || !scene.visible(o, now)) continue;
        const auto mesh = meshNow(o);
        if (!mesh) continue;
        QMatrix4x4 world = scene.placement(o, now, then);
        if (o.billboard) {
            const QVector3D at = world.column(3).toVector3D();
            const float x = world.column(0).toVector3D().length(), y = world.column(1).toVector3D().length(), z = world.column(2).toVector3D().length();
            world = pose();
            world.setColumn(3, QVector4D(at, 1));
            world.scale(x, y, z);
        }
        bool ok = false;
        const QMatrix4x4 back = world.inverted(&ok);
        if (!ok) continue;
        // not normalised, so distances compare between objects
        const QVector3D from = back.map(r.origin), along = back.mapVector(r.direction);
        if (!hitBox(from, along, mesh->low, mesh->high)) continue;
        for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
            const double t = hitTriangle(from, along, mesh->vertices[mesh->indices[i]].position, mesh->vertices[mesh->indices[i + 1]].position,
                                         mesh->vertices[mesh->indices[i + 2]].position);
            if (t > 0 && t < front) front = t, found = o.id;
        }
    }
    return found;
}

void SpatialViewport::leaveCamera() {
    if (currentLook != Look::Camera) {
        if (currentLook != Look::Free) {
            currentLook = Look::Free;
            ortho = false;
            emit changed();
        }
        return;
    }
    // carry on from where the camera stands
    const QMatrix4x4 from = pose();
    const QVector3D angles = eulerOf(QQuaternion::fromRotationMatrix(from.normalMatrix())), eye = from.column(3).toVector3D();
    const QVector3D ahead = -from.column(2).toVector3D().normalized();
    const Object* o = editor->active();
    const QVector3D aim = o && o->id != editor->scene().activeCamera ? editor->scene().placement(*o, editor->time(), editor->shot().time).column(3).toVector3D() : QVector3D(0, 0.5f, 0);
    distance = std::clamp(double(QVector3D::dotProduct(aim - eye, ahead)), 1.0, 60.0);
    target = eye + ahead * float(distance);
    pitch = std::clamp(std::asin(std::clamp(double(ahead.y()), -1.0, 1.0)) * kDegrees, -89.9, 89.9);
    yaw = std::abs(ahead.y()) > 0.999f ? angles.y() : std::atan2(-ahead.x(), -ahead.z()) * kDegrees;
    ortho = false;
    currentLook = Look::Free;
    zoom = 1.0;
    slide = {};
    emit changed();
}

void SpatialViewport::cameraToView() {
    if (currentLook == Look::Camera) return;
    const QMatrix4x4 to = pose();
    editor->finishGesture();
    editor->edit("Move camera to view", [&](Scene& scene) {
        Object* eye = scene.find(scene.activeCamera);
        if (!eye || eye->locked) return;
        const QVector3D size = eye->scale(editor->time());
        applyMatrix(*eye, scene.parentWorld(*eye, editor->time(), editor->shot().time).inverted() * to, editor->time());
        for (int k = 0; k < 3; ++k) eye->values[size_t(ScaleX + k)] = size[k];
    });
    setLook(Look::Camera);
}

void SpatialViewport::frameSelection() {
    const Scene& scene = editor->scene();
    QVector3D low(1e9f, 1e9f, 1e9f), high = -low;
    for (const Object& o : scene.objects) {
        const bool wanted = editor->selection().isEmpty() ? o.type == ObjectType::Mesh || o.type == ObjectType::Cloud : editor->selection().contains(o.id);
        if (!wanted) continue;
        const QMatrix4x4 world = scene.placement(o, editor->time(), editor->shot().time);
        const auto mesh = o.type == ObjectType::Mesh || o.type == ObjectType::Cloud ? meshNow(o) : nullptr;
        for (int c = 0; c < 8; ++c) {
            const QVector3D from = mesh ? mesh->low : QVector3D(-0.5f, -0.5f, -0.5f), to = mesh ? mesh->high : QVector3D(0.5f, 0.5f, 0.5f);
            const QVector3D p = world.map(QVector3D(c & 1 ? to.x() : from.x(), c & 2 ? to.y() : from.y(), c & 4 ? to.z() : from.z()));
            for (int k = 0; k < 3; ++k) low[k] = std::min(low[k], p[k]), high[k] = std::max(high[k], p[k]);
        }
    }
    if (low.x() > high.x()) return;
    if (currentLook == Look::Camera) leaveCamera();
    target = (low + high) / 2;
    distance = std::clamp(double((high - low).length()) * 1.6, 0.4, 400.0);
    refresh();
}

void SpatialViewport::beginCorners(const std::array<QPointF, 4>& from) {
    if (currentLook != Look::Camera) setLook(Look::Camera);
    corners = from;
    cornersOn = true;
    corner = -1;
    update();
    emit changed();
}

void SpatialViewport::endCorners() {
    cornersOn = false;
    corner = -1;
    update();
    emit changed();
}

void SpatialViewport::resizeEvent(QResizeEvent*) { refresh(); }

void SpatialViewport::leaveEvent(QEvent*) {
    if (hover < 0) return;
    hover = -1;
    update();
}

bool SpatialViewport::event(QEvent* e) {
    if (e->type() == QEvent::Show && stale) renderTimer->start(0);
    if (e->type() == QEvent::ShortcutOverride && editor->open() && isHandled(static_cast<QKeyEvent*>(e))) {
        e->accept();
        return true;
    }
    return QWidget::event(e);
}

void SpatialViewport::mousePressEvent(QMouseEvent* e) {
    setFocus(Qt::MouseFocusReason);
    if (!editor->open()) return;
    pressed = last = e->position();
    drag = Drag::None;
    const bool alt = e->modifiers() & Qt::AltModifier, shift = e->modifiers() & Qt::ShiftModifier;
    if (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && alt) || e->button() == Qt::RightButton) {
        drag = shift ? Drag::Pan : Drag::Orbit;
        // the shot stays put when it is only zoomed in on
        if (currentLook == Look::Camera && (shift || zoom > 1.0)) drag = Drag::Slide;
        return;
    }
    if (e->button() != Qt::LeftButton) return;
    if (cornersOn) {
        corner = -1;
        double nearest = 16;
        for (int k = 0; k < 4; ++k) {
            const double d = QLineF(e->position(), footageToScreen(corners[size_t(k)])).length();
            if (d < nearest) nearest = d, corner = k;
        }
        drag = Drag::Corner;
        update();
        return;
    }
    axis = hitGizmo(e->position());
    if (axis >= 0) {
        drag = Drag::Gizmo;
        beginGizmo(e->position());
        return;
    }
    drag = Drag::Press;
}

void SpatialViewport::mouseMoveEvent(QMouseEvent* e) {
    const QPointF by = e->position() - last;
    switch (drag) {
    case Drag::None: {
        const int now = cornersOn ? -1 : hitGizmo(e->position());
        if (now != hover) {
            hover = now;
            setCursor(hover >= 0 ? Qt::SizeAllCursor : Qt::ArrowCursor);
            update();
        }
        return;
    }
    case Drag::Press: return;
    case Drag::Gizmo: moveGizmo(e->position(), e->modifiers()); break;
    case Drag::Slide:
        slide += by;
        update();
        break;
    case Drag::Orbit:
        if (QLineF(pressed, e->position()).length() < 4 && last == pressed) return;
        leaveCamera();
        yaw = std::remainder(yaw - by.x() * 0.4, 360.0);
        pitch = std::clamp(pitch - by.y() * 0.4, -90.0, 90.0);
        refresh();
        break;
    case Drag::Pan: {
        if (currentLook == Look::Camera) leaveCamera();
        const QMatrix4x4 at = pose();
        const float size = float(unit(target));
        target += at.column(0).toVector3D() * float(-by.x()) * size + at.column(1).toVector3D() * float(by.y()) * size;
        refresh();
        break;
    }
    case Drag::Corner:
        if (corner < 0) return;
        {
            const QRectF area = stage(), r = editor->shot().rect;
            const double fine = e->modifiers() & Qt::ShiftModifier ? 0.2 : 1.0;
            corners[size_t(corner)] += QPointF(by.x() * fine / (area.width() * r.width()), by.y() * fine / (area.height() * r.height()));
            emit cornersMoved(false);
            update();
        }
        break;
    }
    last = e->position();
}

void SpatialViewport::mouseReleaseEvent(QMouseEvent* e) {
    const Drag was = drag;
    drag = Drag::None;
    readout.clear();
    if (was == Drag::Gizmo) {
        editor->finishGesture();
        axis = -1;
        refresh();
    } else if (was == Drag::Corner) {
        if (corner >= 0) emit cornersMoved(true);
        corner = -1;
    } else if (was == Drag::Press) {
        const QString hit = pick(e->position());
        QStringList next = editor->selection();
        if (e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) {
            if (next.contains(hit)) next.removeAll(hit);
            else if (!hit.isEmpty()) next << hit;
        } else {
            next = hit.isEmpty() ? QStringList() : QStringList{hit};
        }
        editor->select(next);
    } else if (e->button() == Qt::RightButton && QLineF(pressed, e->position()).length() < 4) {
        const QString hit = pick(e->position());
        if (!hit.isEmpty() && !editor->selection().contains(hit)) editor->select({hit});
        emit menuRequested(e->globalPosition().toPoint());
    } else if (was != Drag::None) {
        refresh();
    }
    update();
}

void SpatialViewport::wheelEvent(QWheelEvent* e) {
    if (!editor->open()) return;
    const double steps = e->angleDelta().y() / 120.0;
    if (currentLook == Look::Camera) {
        // towards the pointer
        const QRectF area = stage();
        const QPointF at((e->position().x() - area.x()) / area.width(), (e->position().y() - area.y()) / area.height());
        zoom = std::clamp(zoom * std::pow(1.2, steps), 0.25, 16.0);
        const QRectF next = stage();
        slide += e->position() - QPointF(next.x() + at.x() * next.width(), next.y() + at.y() * next.height());
        if (std::abs(zoom - 1.0) < 0.05) zoom = 1.0, slide = {};
    } else {
        distance = std::clamp(distance * std::pow(0.88, steps), 0.05, 400.0);
    }
    refresh();
    e->accept();
}

void SpatialViewport::keyPressEvent(QKeyEvent* e) {
    if (!editor->open() || !isHandled(e)) {
        QWidget::keyPressEvent(e);
        return;
    }
    switch (e->key()) {
    case Qt::Key_Q: setTool(Tool::Select); break;
    case Qt::Key_W: setTool(Tool::Move); break;
    case Qt::Key_E: setTool(Tool::Rotate); break;
    case Qt::Key_R: setTool(Tool::Scale); break;
    case Qt::Key_F: frameSelection(); break;
    case Qt::Key_G: setWorldAxes(!global); break;
    case Qt::Key_H: editor->editSelected("Hide", [](Object& o) { o.hidden = !o.hidden; }); break;
    case Qt::Key_0: setLook(Look::Camera); break;
    case Qt::Key_1: setLook(Look::Front); break;
    case Qt::Key_3: setLook(Look::Right); break;
    case Qt::Key_7: setLook(Look::Top); break;
    case Qt::Key_5: setOrthographic(!ortho); break;
    case Qt::Key_D: editor->duplicateSelected(); break;
    default: editor->removeSelected(); break;
    }
}
