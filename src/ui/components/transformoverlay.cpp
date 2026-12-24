#include "ui/components/transformoverlay.h"

#include <QEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHandleRadius = 7.0;
constexpr double kRotateReach = 22.0;   // outside a corner: rotate
constexpr double kRotateHandleGap = 26.0;

// the eight scale handles (corners first), picture fractions
const std::array<QPointF, 8> kHandles = {QPointF(0, 0), QPointF(1, 0), QPointF(1, 1), QPointF(0, 1),
                                        QPointF(0.5, 0), QPointF(1, 0.5), QPointF(0.5, 1), QPointF(0, 0.5)};

double distance(const QPointF& a, const QPointF& b) {
    return std::hypot(a.x() - b.x(), a.y() - b.y());
}

QSizeF fitted(const TransformOverlay::State& state, const QSizeF& view) {
    const double w = std::max(1.0, view.width());
    const double h = std::max(1.0, view.height());
    double fitW = w;
    double fitH = h;
    // as the compositor: fitted keeping the picture's aspect, unless it is
    // within 1% of the frame's
    if (state.sourceAspect > 0.0) {
        const double canvasAspect = w / h;
        if (std::abs(state.sourceAspect - canvasAspect) > 0.01 * canvasAspect) {
            if (state.sourceAspect > canvasAspect) {
                fitH = w / state.sourceAspect;
            } else {
                fitW = h * state.sourceAspect;
            }
        }
    }
    return {fitW, fitH};
}

const char* dragName(TransformOverlay::Handle handle) {
    switch (handle) {
    case TransformOverlay::Handle::Move: return "Move clip";
    case TransformOverlay::Handle::Scale: return "Scale clip";
    case TransformOverlay::Handle::Rotate: return "Rotate clip";
    case TransformOverlay::Handle::Anchor: return "Move anchor point";
    case TransformOverlay::Handle::None: break;
    }
    return "";
}

} // namespace

TransformOverlay::TransformOverlay(QWidget* preview) : QWidget(preview) {
    setObjectName("transformOverlay");
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_TranslucentBackground);
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    if (preview) {
        preview->installEventFilter(this);
        setGeometry(preview->rect());
    }
    hide();
}

bool TransformOverlay::eventFilter(QObject* watched, QEvent* event) {
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
        setGeometry(parentWidget()->rect());
        update();
    }
    return QWidget::eventFilter(watched, event);
}

void TransformOverlay::setState(const State& state) {
    if (drag != Handle::None) return; // the drag owns the box until it ends
    current = state;
    update();
}

void TransformOverlay::setActive(bool on) {
    if (on == active) return;
    active = on;
    if (!active) {
        if (drag != Handle::None) {
            drag = Handle::None;
            if (editing) emit editFinished();
            editing = false;
        }
        unsetCursor();
    }
    setVisible(active);
    if (active) raise();
}

QSizeF TransformOverlay::fittedSize(const State& state) const {
    return fitted(state, QSizeF(width(), height()));
}

QSizeF TransformOverlay::fittedSize() const {
    return fittedSize(current);
}

QPointF TransformOverlay::pictureToScreen(double u, double v, const State& state) const {
    const QSizeF fit = fittedSize(state);
    const double dx = (u - state.anchorX) * fit.width() * state.scaleX;
    const double dy = (v - state.anchorY) * fit.height() * state.scaleY;
    const double angle = state.rotation * kPi / 180.0;
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    return {state.positionX * width() + c * dx - s * dy, state.positionY * height() + s * dx + c * dy};
}

QPointF TransformOverlay::pictureToScreen(double u, double v) const {
    return pictureToScreen(u, v, current);
}

QPointF TransformOverlay::screenToPicture(const QPointF& point, const State& state) const {
    return pictureAt(state, QSizeF(width(), height()), point);
}

QPointF TransformOverlay::pictureAt(const State& state, const QSizeF& view, const QPointF& point) {
    const QSizeF fit = fitted(state, view);
    const double dx = point.x() - state.positionX * view.width();
    const double dy = point.y() - state.positionY * view.height();
    const double angle = state.rotation * kPi / 180.0;
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const double qx = c * dx + s * dy;
    const double qy = -s * dx + c * dy;
    const double sizeX = fit.width() * state.scaleX;
    const double sizeY = fit.height() * state.scaleY;
    return {state.anchorX + (std::abs(sizeX) > 1e-9 ? qx / sizeX : 0.0), state.anchorY + (std::abs(sizeY) > 1e-9 ? qy / sizeY : 0.0)};
}

QPointF TransformOverlay::rotationHandlePoint() const {
    const QPointF top = pictureToScreen(0.5, 0.0);
    const double angle = current.rotation * kPi / 180.0;
    // "Up" of the picture on screen
    return top + QPointF(std::sin(angle), -std::cos(angle)) * kRotateHandleGap;
}

TransformOverlay::Handle TransformOverlay::hitTest(const QPointF& point, QPointF* uv) const {
    if (!active) return Handle::None;
    if (distance(point, anchorScreenPoint()) <= kHandleRadius) return Handle::Anchor;
    for (const QPointF& handle : kHandles) {
        if (distance(point, pictureToScreen(handle.x(), handle.y())) <= kHandleRadius) {
            if (uv) *uv = handle;
            return Handle::Scale;
        }
    }
    if (distance(point, rotationHandlePoint()) <= kHandleRadius + 1.0) return Handle::Rotate;
    const QPointF inside = screenToPicture(point, current);
    if (inside.x() >= 0.0 && inside.x() <= 1.0 && inside.y() >= 0.0 && inside.y() <= 1.0) return Handle::Move;
    for (int i = 0; i < 4; ++i) {
        if (distance(point, pictureToScreen(kHandles[i].x(), kHandles[i].y())) <= kRotateReach) return Handle::Rotate;
    }
    return Handle::None;
}

void TransformOverlay::updateCursor(const QPointF& point) {
    QPointF uv;
    switch (hitTest(point, &uv)) {
    case Handle::Move:
        setCursor(Qt::SizeAllCursor);
        break;
    case Handle::Anchor:
        setCursor(Qt::PointingHandCursor);
        break;
    case Handle::Rotate:
        setCursor(Qt::CrossCursor);
        break;
    case Handle::Scale: {
        // the resize cursor nearest the handle's direction on screen
        const QPointF from = pictureToScreen(0.5, 0.5);
        const QPointF to = pictureToScreen(uv.x(), uv.y());
        double degrees = std::atan2(to.y() - from.y(), to.x() - from.x()) * 180.0 / kPi;
        degrees = std::fmod(degrees + 360.0, 180.0);
        if (degrees < 22.5 || degrees >= 157.5) setCursor(Qt::SizeHorCursor);
        else if (degrees < 67.5) setCursor(Qt::SizeFDiagCursor);
        else if (degrees < 112.5) setCursor(Qt::SizeVerCursor);
        else setCursor(Qt::SizeBDiagCursor);
        break;
    }
    case Handle::None:
        unsetCursor();
        break;
    }
}

void TransformOverlay::paintEvent(QPaintEvent*) {
    if (!active) return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath box;
    box.moveTo(pictureToScreen(0, 0));
    box.lineTo(pictureToScreen(1, 0));
    box.lineTo(pictureToScreen(1, 1));
    box.lineTo(pictureToScreen(0, 1));
    box.closeSubpath();
    // a dark line under a light one reads on any footage
    painter.setPen(QPen(QColor(0, 0, 0, 150), 3.0));
    painter.drawPath(box);
    painter.setPen(QPen(QColor(255, 255, 255, 235), 1.2));
    painter.drawPath(box);
    // rotation handle on a stalk above the top edge
    const QPointF top = pictureToScreen(0.5, 0.0);
    const QPointF rotate = rotationHandlePoint();
    painter.setPen(QPen(QColor(255, 255, 255, 200), 1.0));
    painter.drawLine(top, rotate);
    painter.setPen(QPen(QColor(0, 0, 0, 170), 1.0));
    painter.setBrush(QColor("#FFB8D2"));
    painter.drawEllipse(rotate, 4.5, 4.5);
    // scale handles
    painter.setBrush(QColor(255, 255, 255));
    for (const QPointF& handle : kHandles) {
        const QPointF at = pictureToScreen(handle.x(), handle.y());
        painter.drawRect(QRectF(at.x() - 3.5, at.y() - 3.5, 7.0, 7.0));
    }
    // anchor point
    const QPointF anchor = anchorScreenPoint();
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
    painter.drawEllipse(anchor, 5.0, 5.0);
    painter.setPen(QPen(QColor("#4FB3FF"), 1.5));
    painter.drawEllipse(anchor, 5.0, 5.0);
    painter.drawLine(anchor - QPointF(9, 0), anchor + QPointF(9, 0));
    painter.drawLine(anchor - QPointF(0, 9), anchor + QPointF(0, 9));
}

void TransformOverlay::mousePressEvent(QMouseEvent* event) {
    QPointF uv;
    const Handle hit = event->button() == Qt::LeftButton ? hitTest(event->position(), &uv) : Handle::None;
    if (hit == Handle::None) {
        event->ignore(); // to the preview underneath
        return;
    }
    drag = hit;
    editing = false;
    handleUv = uv;
    pressPoint = event->position();
    pressed = current;
    event->accept();
}

void TransformOverlay::mouseMoveEvent(QMouseEvent* event) {
    if (drag == Handle::None) {
        updateCursor(event->position());
        event->ignore();
        return;
    }
    const QPointF m = event->position();
    if (!editing) {
        if (m == pressPoint) {
            event->accept();
            return;
        }
        editing = true;
        emit editStarted(QString::fromLatin1(dragName(drag)));
    }
    State next = pressed;
    const double w = std::max(1, width());
    const double h = std::max(1, height());
    const QPointF origin(pressed.positionX * w, pressed.positionY * h);
    const double angle = pressed.rotation * kPi / 180.0;
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const QSizeF fit = fittedSize(pressed);
    switch (drag) {
    case Handle::Move:
        next.positionX = pressed.positionX + (m.x() - pressPoint.x()) / w;
        next.positionY = pressed.positionY + (m.y() - pressPoint.y()) / h;
        break;
    case Handle::Scale: {
        // the handle follows the mouse: its offset from the anchor at scale
        // 1 is (ex, ey); the mouse's, in the picture's axes, is (qx, qy)
        const double dx = m.x() - origin.x();
        const double dy = m.y() - origin.y();
        const double qx = c * dx + s * dy;
        const double qy = -s * dx + c * dy;
        const double ex = (handleUv.x() - pressed.anchorX) * fit.width();
        const double ey = (handleUv.y() - pressed.anchorY) * fit.height();
        const bool useX = std::abs(ex) > 1e-6;
        const bool useY = std::abs(ey) > 1e-6;
        const auto clampScale = [](double value) { return std::clamp(value, 0.001, 10.0); };
        if (pressed.uniformScale) {
            double factor = pressed.scaleY;
            if (useX && useY) factor = (qx * ex + qy * ey) / (ex * ex + ey * ey);
            else if (useX) factor = qx / ex;
            else if (useY) factor = qy / ey;
            next.scaleX = next.scaleY = clampScale(factor);
        } else {
            if (useX) next.scaleX = clampScale(qx / ex);
            if (useY) next.scaleY = clampScale(qy / ey);
        }
        break;
    }
    case Handle::Rotate: {
        const double a0 = std::atan2(pressPoint.y() - origin.y(), pressPoint.x() - origin.x());
        const double a1 = std::atan2(m.y() - origin.y(), m.x() - origin.x());
        double delta = (a1 - a0) * 180.0 / kPi;
        // the shortest turn from where the drag began; whole turns come from
        // the rotation value in effect controls
        delta = std::remainder(delta, 360.0);
        double rotation = pressed.rotation + delta;
        if (event->modifiers().testFlag(Qt::ShiftModifier)) rotation = std::round(rotation / 15.0) * 15.0;
        next.rotation = rotation;
        break;
    }
    case Handle::Anchor: {
        // the anchor moves on the picture; position follows so the picture
        // stays where it is
        const QPointF uv = screenToPicture(m, pressed);
        next.anchorX = uv.x();
        next.anchorY = uv.y();
        const double ddx = (next.anchorX - pressed.anchorX) * fit.width() * pressed.scaleX;
        const double ddy = (next.anchorY - pressed.anchorY) * fit.height() * pressed.scaleY;
        next.positionX = (origin.x() + c * ddx - s * ddy) / w;
        next.positionY = (origin.y() + s * ddx + c * ddy) / h;
        break;
    }
    case Handle::None:
        break;
    }
    current = next;
    update();
    emit edited(current);
    event->accept();
}

void TransformOverlay::mouseReleaseEvent(QMouseEvent* event) {
    if (drag == Handle::None) {
        event->ignore();
        return;
    }
    drag = Handle::None;
    updateCursor(event->position());
    if (editing) emit editFinished();
    editing = false;
    event->accept();
}

void TransformOverlay::mouseDoubleClickEvent(QMouseEvent* event) {
    // inside the box the preview underneath picks the clip, which may be a smaller one on top of this one
    QPointF uv;
    const Handle hit = event->button() == Qt::LeftButton ? hitTest(event->position(), &uv) : Handle::None;
    if (hit == Handle::None || hit == Handle::Move) {
        drag = Handle::None;
        editing = false;
        event->ignore();
        return;
    }
    event->accept();
}
