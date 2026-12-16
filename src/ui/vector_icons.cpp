#include "vector_icons.h"
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>

namespace VectorIcon {

static void renderVectorShape(QPainter& p, Type type, const QRectF& r, const QColor& color) {
    p.setRenderHint(QPainter::Antialiasing, true);
    
    QPen pen(color, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    const double cx = r.center().x();
    const double cy = r.center().y();
    const double w = r.width();
    const double h = r.height();

    switch (type) {
    case Type::Play: {
        QPainterPath path;
        path.moveTo(cx - w * 0.22, cy - h * 0.32);
        path.lineTo(cx + w * 0.30, cy);
        path.lineTo(cx - w * 0.22, cy + h * 0.32);
        path.closeSubpath();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPath(path);
        break;
    }
    case Type::Pause: {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        double barW = w * 0.16;
        double barH = h * 0.60;
        double spacing = w * 0.12;
        p.drawRoundedRect(QRectF(cx - spacing - barW, cy - barH * 0.5, barW, barH), 1.5, 1.5);
        p.drawRoundedRect(QRectF(cx + spacing, cy - barH * 0.5, barW, barH), 1.5, 1.5);
        break;
    }
    case Type::StepForward: {
        QPainterPath path;
        path.moveTo(cx - w * 0.18, cy - h * 0.28);
        path.lineTo(cx + w * 0.18, cy);
        path.lineTo(cx - w * 0.18, cy + h * 0.28);
        path.closeSubpath();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPath(path);
        break;
    }
    case Type::StepBackward: {
        QPainterPath path;
        path.moveTo(cx + w * 0.18, cy - h * 0.28);
        path.lineTo(cx - w * 0.18, cy);
        path.lineTo(cx + w * 0.18, cy + h * 0.28);
        path.closeSubpath();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPath(path);
        break;
    }
    case Type::JumpStart: {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawRoundedRect(QRectF(cx - w * 0.32, cy - h * 0.30, w * 0.12, h * 0.60), 1.0, 1.0);
        QPainterPath path;
        path.moveTo(cx + w * 0.30, cy - h * 0.28);
        path.lineTo(cx - w * 0.10, cy);
        path.lineTo(cx + w * 0.30, cy + h * 0.28);
        path.closeSubpath();
        p.drawPath(path);
        break;
    }
    case Type::JumpEnd: {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawRoundedRect(QRectF(cx + w * 0.20, cy - h * 0.30, w * 0.12, h * 0.60), 1.0, 1.0);
        QPainterPath path;
        path.moveTo(cx - w * 0.30, cy - h * 0.28);
        path.lineTo(cx + w * 0.10, cy);
        path.lineTo(cx - w * 0.30, cy + h * 0.28);
        path.closeSubpath();
        p.drawPath(path);
        break;
    }
    case Type::Loop: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        p.drawArc(QRectF(cx - w * 0.32, cy - h * 0.28, w * 0.64, h * 0.56), 30 * 16, 220 * 16);
        QPainterPath arrow;
        arrow.moveTo(cx + w * 0.18, cy - h * 0.38);
        arrow.lineTo(cx + w * 0.36, cy - h * 0.20);
        arrow.lineTo(cx + w * 0.18, cy - h * 0.08);
        p.drawPath(arrow);
        break;
    }
    case Type::MarkIn: {
        pen.setWidthF(2.0);
        p.setPen(pen);
        p.drawLine(QPointF(cx + w * 0.10, cy - h * 0.32), QPointF(cx - w * 0.18, cy - h * 0.32));
        p.drawLine(QPointF(cx - w * 0.18, cy - h * 0.32), QPointF(cx - w * 0.18, cy + h * 0.32));
        p.drawLine(QPointF(cx - w * 0.18, cy + h * 0.32), QPointF(cx + w * 0.10, cy + h * 0.32));
        break;
    }
    case Type::MarkOut: {
        pen.setWidthF(2.0);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.10, cy - h * 0.32), QPointF(cx + w * 0.18, cy - h * 0.32));
        p.drawLine(QPointF(cx + w * 0.18, cy - h * 0.32), QPointF(cx + w * 0.18, cy + h * 0.32));
        p.drawLine(QPointF(cx + w * 0.18, cy + h * 0.32), QPointF(cx - w * 0.10, cy + h * 0.32));
        break;
    }
    case Type::Clear: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        double sz = w * 0.24;
        p.drawLine(QPointF(cx - sz, cy - sz), QPointF(cx + sz, cy + sz));
        p.drawLine(QPointF(cx + sz, cy - sz), QPointF(cx - sz, cy + sz));
        break;
    }
    case Type::ZoomIn: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        double rad = w * 0.22;
        p.drawEllipse(QPointF(cx - w * 0.06, cy - h * 0.06), rad, rad);
        p.drawLine(QPointF(cx + w * 0.10, cy + h * 0.10), QPointF(cx + w * 0.34, cy + h * 0.34));
        p.drawLine(QPointF(cx - w * 0.16, cy - h * 0.06), QPointF(cx + w * 0.04, cy - h * 0.06));
        p.drawLine(QPointF(cx - w * 0.06, cy - h * 0.16), QPointF(cx - w * 0.06, cy + h * 0.04));
        break;
    }
    case Type::ZoomOut: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        double rad = w * 0.22;
        p.drawEllipse(QPointF(cx - w * 0.06, cy - h * 0.06), rad, rad);
        p.drawLine(QPointF(cx + w * 0.10, cy + h * 0.10), QPointF(cx + w * 0.34, cy + h * 0.34));
        p.drawLine(QPointF(cx - w * 0.16, cy - h * 0.06), QPointF(cx + w * 0.04, cy - h * 0.06));
        break;
    }
    case Type::ZoomFit: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.30, cy), QPointF(cx + w * 0.30, cy));
        p.drawLine(QPointF(cx - w * 0.30, cy - h * 0.22), QPointF(cx - w * 0.30, cy + h * 0.22));
        p.drawLine(QPointF(cx + w * 0.30, cy - h * 0.22), QPointF(cx + w * 0.30, cy + h * 0.22));
        p.drawLine(QPointF(cx - w * 0.22, cy - h * 0.12), QPointF(cx - w * 0.30, cy));
        p.drawLine(QPointF(cx - w * 0.22, cy + h * 0.12), QPointF(cx - w * 0.30, cy));
        p.drawLine(QPointF(cx + w * 0.22, cy - h * 0.12), QPointF(cx + w * 0.30, cy));
        p.drawLine(QPointF(cx + w * 0.22, cy + h * 0.12), QPointF(cx + w * 0.30, cy));
        break;
    }
    case Type::Keyframe: {
        QPainterPath path;
        path.moveTo(cx, cy - h * 0.34);
        path.lineTo(cx + w * 0.30, cy);
        path.lineTo(cx, cy + h * 0.34);
        path.lineTo(cx - w * 0.30, cy);
        path.closeSubpath();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPath(path);
        break;
    }
    case Type::KeyframePrev: {
        pen.setWidthF(2.0);
        p.setPen(pen);
        p.drawLine(QPointF(cx + w * 0.14, cy - h * 0.26), QPointF(cx - w * 0.14, cy));
        p.drawLine(QPointF(cx - w * 0.14, cy), QPointF(cx + w * 0.14, cy + h * 0.26));
        break;
    }
    case Type::KeyframeNext: {
        pen.setWidthF(2.0);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.14, cy - h * 0.26), QPointF(cx + w * 0.14, cy));
        p.drawLine(QPointF(cx + w * 0.14, cy), QPointF(cx - w * 0.14, cy + h * 0.26));
        break;
    }
    case Type::Settings: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        p.drawEllipse(QPointF(cx, cy), w * 0.18, h * 0.18);
        for (int i = 0; i < 6; ++i) {
            double angle = i * (3.1415926535 / 3.0);
            double x1 = cx + std::cos(angle) * (w * 0.24);
            double y1 = cy + std::sin(angle) * (h * 0.24);
            double x2 = cx + std::cos(angle) * (w * 0.36);
            double y2 = cy + std::sin(angle) * (h * 0.36);
            p.drawLine(QPointF(x1, y1), QPointF(x2, y2));
        }
        break;
    }
    case Type::Plus:
    case Type::Import: {
        pen.setWidthF(2.0);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.28, cy), QPointF(cx + w * 0.28, cy));
        p.drawLine(QPointF(cx, cy - h * 0.28), QPointF(cx, cy + h * 0.28));
        break;
    }
    case Type::Minus: {
        pen.setWidthF(2.0);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.28, cy), QPointF(cx + w * 0.28, cy));
        break;
    }
    case Type::Cut: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.24, cy - h * 0.24), QPointF(cx + w * 0.24, cy + h * 0.24));
        p.drawLine(QPointF(cx + w * 0.24, cy - h * 0.24), QPointF(cx - w * 0.24, cy + h * 0.24));
        p.drawEllipse(QPointF(cx - w * 0.24, cy + h * 0.24), w * 0.08, h * 0.08);
        p.drawEllipse(QPointF(cx + w * 0.24, cy + h * 0.24), w * 0.08, h * 0.08);
        break;
    }
    case Type::Trash: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.28, cy - h * 0.24), QPointF(cx + w * 0.28, cy - h * 0.24));
        p.drawLine(QPointF(cx - w * 0.12, cy - h * 0.32), QPointF(cx + w * 0.12, cy - h * 0.32));
        QPainterPath body;
        body.moveTo(cx - w * 0.22, cy - h * 0.20);
        body.lineTo(cx - w * 0.18, cy + h * 0.32);
        body.lineTo(cx + w * 0.18, cy + h * 0.32);
        body.lineTo(cx + w * 0.22, cy - h * 0.20);
        p.drawPath(body);
        break;
    }
    case Type::SelectTool: {
        // Arrow pointer.
        QPainterPath arrow;
        arrow.moveTo(cx - w * 0.20, cy - h * 0.34);
        arrow.lineTo(cx + w * 0.22, cy + h * 0.06);
        arrow.lineTo(cx + w * 0.02, cy + h * 0.08);
        arrow.lineTo(cx + w * 0.14, cy + h * 0.32);
        arrow.lineTo(cx + w * 0.04, cy + h * 0.36);
        arrow.lineTo(cx - w * 0.07, cy + h * 0.13);
        arrow.lineTo(cx - w * 0.20, cy + h * 0.24);
        arrow.closeSubpath();
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPath(arrow);
        break;
    }
    case Type::RazorTool: {
        // Blade with its edge on the cut line.
        QPainterPath blade;
        blade.moveTo(cx, cy - h * 0.38);
        blade.lineTo(cx + w * 0.16, cy - h * 0.10);
        blade.lineTo(cx + w * 0.16, cy + h * 0.08);
        blade.lineTo(cx - w * 0.16, cy + h * 0.08);
        blade.lineTo(cx - w * 0.16, cy - h * 0.10);
        blade.closeSubpath();
        p.drawPath(blade);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawRoundedRect(QRectF(cx - w * 0.10, cy + h * 0.10, w * 0.20, h * 0.28), 1.5, 1.5);
        break;
    }
    case Type::Snap: {
        // Horseshoe magnet.
        pen.setWidthF(2.2);
        p.setPen(pen);
        p.drawArc(QRectF(cx - w * 0.26, cy - h * 0.06, w * 0.52, h * 0.46), 180 * 16, 180 * 16);
        p.drawLine(QPointF(cx - w * 0.26, cy + h * 0.17), QPointF(cx - w * 0.26, cy - h * 0.30));
        p.drawLine(QPointF(cx + w * 0.26, cy + h * 0.17), QPointF(cx + w * 0.26, cy - h * 0.30));
        pen.setWidthF(1.0);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.34, cy - h * 0.18), QPointF(cx - w * 0.18, cy - h * 0.18));
        p.drawLine(QPointF(cx + w * 0.18, cy - h * 0.18), QPointF(cx + w * 0.34, cy - h * 0.18));
        break;
    }
    case Type::LinkedSelection: {
        // Two chain links.
        pen.setWidthF(1.8);
        p.setPen(pen);
        p.drawRoundedRect(QRectF(cx - w * 0.36, cy - h * 0.12, w * 0.40, h * 0.24), h * 0.12, h * 0.12);
        p.drawRoundedRect(QRectF(cx - w * 0.04, cy - h * 0.12, w * 0.40, h * 0.24), h * 0.12, h * 0.12);
        break;
    }
    case Type::RippleTool: {
        // "]" edit point with an arrow: the edge moves and the rest follows.
        pen.setWidthF(1.8);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.10, cy - h * 0.30), QPointF(cx - w * 0.10, cy + h * 0.30));
        p.drawLine(QPointF(cx - w * 0.26, cy - h * 0.30), QPointF(cx - w * 0.10, cy - h * 0.30));
        p.drawLine(QPointF(cx - w * 0.26, cy + h * 0.30), QPointF(cx - w * 0.10, cy + h * 0.30));
        p.drawLine(QPointF(cx - w * 0.02, cy), QPointF(cx + w * 0.34, cy));
        p.drawLine(QPointF(cx + w * 0.22, cy - h * 0.12), QPointF(cx + w * 0.34, cy));
        p.drawLine(QPointF(cx + w * 0.22, cy + h * 0.12), QPointF(cx + w * 0.34, cy));
        break;
    }
    case Type::RollingTool: {
        // "][" an edit point between two clips, moving either way.
        pen.setWidthF(1.8);
        p.setPen(pen);
        p.drawLine(QPointF(cx - w * 0.05, cy - h * 0.30), QPointF(cx - w * 0.05, cy + h * 0.30));
        p.drawLine(QPointF(cx + w * 0.05, cy - h * 0.30), QPointF(cx + w * 0.05, cy + h * 0.30));
        p.drawLine(QPointF(cx - w * 0.18, cy - h * 0.30), QPointF(cx - w * 0.05, cy - h * 0.30));
        p.drawLine(QPointF(cx + w * 0.05, cy + h * 0.30), QPointF(cx + w * 0.18, cy + h * 0.30));
        p.drawLine(QPointF(cx - w * 0.38, cy), QPointF(cx - w * 0.16, cy));
        p.drawLine(QPointF(cx - w * 0.38, cy), QPointF(cx - w * 0.29, cy - h * 0.09));
        p.drawLine(QPointF(cx - w * 0.38, cy), QPointF(cx - w * 0.29, cy + h * 0.09));
        p.drawLine(QPointF(cx + w * 0.16, cy), QPointF(cx + w * 0.38, cy));
        p.drawLine(QPointF(cx + w * 0.38, cy), QPointF(cx + w * 0.29, cy - h * 0.09));
        p.drawLine(QPointF(cx + w * 0.38, cy), QPointF(cx + w * 0.29, cy + h * 0.09));
        break;
    }
    case Type::SlipTool: {
        // A clip with the footage moving inside it.
        pen.setWidthF(1.6);
        p.setPen(pen);
        p.drawRect(QRectF(cx - w * 0.36, cy - h * 0.24, w * 0.72, h * 0.48));
        p.drawLine(QPointF(cx - w * 0.22, cy), QPointF(cx + w * 0.22, cy));
        p.drawLine(QPointF(cx - w * 0.22, cy), QPointF(cx - w * 0.12, cy - h * 0.09));
        p.drawLine(QPointF(cx - w * 0.22, cy), QPointF(cx - w * 0.12, cy + h * 0.09));
        p.drawLine(QPointF(cx + w * 0.22, cy), QPointF(cx + w * 0.12, cy - h * 0.09));
        p.drawLine(QPointF(cx + w * 0.22, cy), QPointF(cx + w * 0.12, cy + h * 0.09));
        break;
    }
    case Type::SlideTool: {
        // A clip moving between its neighbours.
        pen.setWidthF(1.6);
        p.setPen(pen);
        p.setBrush(color);
        p.drawRect(QRectF(cx - w * 0.12, cy - h * 0.22, w * 0.24, h * 0.44));
        p.setBrush(Qt::NoBrush);
        p.drawLine(QPointF(cx - w * 0.40, cy), QPointF(cx - w * 0.18, cy));
        p.drawLine(QPointF(cx - w * 0.40, cy), QPointF(cx - w * 0.31, cy - h * 0.09));
        p.drawLine(QPointF(cx - w * 0.40, cy), QPointF(cx - w * 0.31, cy + h * 0.09));
        p.drawLine(QPointF(cx + w * 0.18, cy), QPointF(cx + w * 0.40, cy));
        p.drawLine(QPointF(cx + w * 0.40, cy), QPointF(cx + w * 0.31, cy - h * 0.09));
        p.drawLine(QPointF(cx + w * 0.40, cy), QPointF(cx + w * 0.31, cy + h * 0.09));
        break;
    }
    case Type::RateStretchTool: {
        // A clip edge pulled out, with a clock-like speed mark.
        pen.setWidthF(1.6);
        p.setPen(pen);
        p.drawRect(QRectF(cx - w * 0.38, cy - h * 0.22, w * 0.42, h * 0.44));
        p.drawLine(QPointF(cx - w * 0.17, cy), QPointF(cx - w * 0.17, cy - h * 0.12));
        p.drawLine(QPointF(cx - w * 0.17, cy), QPointF(cx - w * 0.07, cy + h * 0.06));
        p.drawLine(QPointF(cx + w * 0.10, cy), QPointF(cx + w * 0.40, cy));
        p.drawLine(QPointF(cx + w * 0.40, cy), QPointF(cx + w * 0.31, cy - h * 0.09));
        p.drawLine(QPointF(cx + w * 0.40, cy), QPointF(cx + w * 0.31, cy + h * 0.09));
        break;
    }
    case Type::TrackSelectForwardTool:
    case Type::TrackSelectBackwardTool: {
        // Two stacked clips and an arrow pointing the way the selection goes.
        const double direction = type == Type::TrackSelectForwardTool ? 1.0 : -1.0;
        pen.setWidthF(1.6);
        p.setPen(pen);
        p.drawRect(QRectF(cx - w * 0.06 * direction - (direction > 0 ? 0.0 : w * 0.30), cy - h * 0.30, w * 0.30, h * 0.20));
        p.drawRect(QRectF(cx - w * 0.06 * direction - (direction > 0 ? 0.0 : w * 0.30), cy + h * 0.10, w * 0.30, h * 0.20));
        const double tip = cx - w * 0.14 * direction;
        const double tail = cx - w * 0.40 * direction;
        p.drawLine(QPointF(tail, cy), QPointF(tip, cy));
        p.drawLine(QPointF(tip, cy), QPointF(tip - w * 0.09 * direction, cy - h * 0.09));
        p.drawLine(QPointF(tip, cy), QPointF(tip - w * 0.09 * direction, cy + h * 0.09));
        break;
    }
    case Type::HandTool: {
        // An open hand: four fingers and a thumb over a palm.
        pen.setWidthF(1.6);
        pen.setCapStyle(Qt::RoundCap);
        p.setPen(pen);
        for (int finger = 0; finger < 4; ++finger) {
            const double x = cx - w * 0.15 + finger * w * 0.10;
            const double top = cy - h * (finger == 1 || finger == 2 ? 0.34 : 0.28);
            p.drawLine(QPointF(x, top), QPointF(x, cy + h * 0.02));
        }
        p.drawLine(QPointF(cx - w * 0.15, cy - h * 0.02), QPointF(cx - w * 0.28, cy - h * 0.12));
        p.drawRoundedRect(QRectF(cx - w * 0.19, cy - h * 0.02, w * 0.42, h * 0.30), w * 0.10, w * 0.10);
        break;
    }
    case Type::ZoomTool: {
        // A magnifier with a plus.
        pen.setWidthF(1.7);
        pen.setCapStyle(Qt::RoundCap);
        p.setPen(pen);
        p.drawEllipse(QPointF(cx - w * 0.06, cy - h * 0.06), w * 0.22, h * 0.22);
        p.drawLine(QPointF(cx + w * 0.10, cy + h * 0.10), QPointF(cx + w * 0.30, cy + h * 0.30));
        p.drawLine(QPointF(cx - w * 0.15, cy - h * 0.06), QPointF(cx + w * 0.03, cy - h * 0.06));
        p.drawLine(QPointF(cx - w * 0.06, cy - h * 0.15), QPointF(cx - w * 0.06, cy + h * 0.03));
        break;
    }
    case Type::Camera: {
        pen.setWidthF(1.75);
        p.setPen(pen);
        p.drawRoundedRect(QRectF(cx - w * 0.34, cy - h * 0.20, w * 0.68, h * 0.46), 2.0, 2.0);
        p.drawLine(QPointF(cx - w * 0.12, cy - h * 0.20), QPointF(cx - w * 0.06, cy - h * 0.30));
        p.drawLine(QPointF(cx - w * 0.06, cy - h * 0.30), QPointF(cx + w * 0.10, cy - h * 0.30));
        p.drawLine(QPointF(cx + w * 0.10, cy - h * 0.30), QPointF(cx + w * 0.16, cy - h * 0.20));
        p.drawEllipse(QPointF(cx, cy + h * 0.03), w * 0.12, h * 0.12);
        break;
    }
    }
}

QIcon create(Type type, const QColor& color, const QSize& size) {
    QIcon icon;
    
    // Normal State Pixmap (HiDPI 2x supersampled)
    QPixmap normalPix(size * 2);
    normalPix.fill(Qt::transparent);
    {
        QPainter p(&normalPix);
        renderVectorShape(p, type, QRectF(0, 0, size.width() * 2, size.height() * 2), color);
    }
    normalPix.setDevicePixelRatio(2.0);
    icon.addPixmap(normalPix, QIcon::Normal, QIcon::Off);

    // Active / Hover State Pixmap
    QPixmap activePix(size * 2);
    activePix.fill(Qt::transparent);
    {
        QPainter p(&activePix);
        QColor hoverColor = (color == QColor(220, 220, 235)) ? QColor(245, 158, 248) : color.lighter(130);
        renderVectorShape(p, type, QRectF(0, 0, size.width() * 2, size.height() * 2), hoverColor);
    }
    activePix.setDevicePixelRatio(2.0);
    icon.addPixmap(activePix, QIcon::Active, QIcon::Off);

    // Disabled State Pixmap
    QPixmap disabledPix(size * 2);
    disabledPix.fill(Qt::transparent);
    {
        QPainter p(&disabledPix);
        renderVectorShape(p, type, QRectF(0, 0, size.width() * 2, size.height() * 2), QColor(80, 80, 95));
    }
    disabledPix.setDevicePixelRatio(2.0);
    icon.addPixmap(disabledPix, QIcon::Disabled, QIcon::Off);

    return icon;
}

} // namespace VectorIcon
