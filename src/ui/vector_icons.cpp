#include "vector_icons.h"
#include "ui/thememanager.h"
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>

namespace VectorIcon {

static void chevron(QPainter& painter, qreal tip, qreal y, qreal reach) {
    painter.drawPolyline(QPolygonF{{tip - reach, y - reach}, {tip, y}, {tip - reach, y + reach}});
}

static const QPainterPath& bladeShape() {
    static const auto path = [] {
        QPainterPath blade;
        blade.addRoundedRect(QRectF(-10, -6, 20, 12), 1.4, 1.4);
        QPainterPath slot;
        slot.addRoundedRect(QRectF(-6, -1, 12, 2), 1, 1);
        QPainterPath hole;
        hole.addEllipse(QPointF(), 2.25, 2.25);
        blade.addPath(slot.united(hole));
        return QTransform().translate(12, 12).rotate(-40).map(blade);
    }();
    return path;
}

QCursor razorCursor(qreal scale) {
    static QCursor cached;
    static qreal renderedAt = 0;
    if (qFuzzyCompare(scale, renderedAt)) return cached;
    QPixmap pixels(QSize(28, 24) * scale);
    pixels.setDevicePixelRatio(scale);
    pixels.fill(Qt::transparent);
    QPainter p(&pixels);
    p.setRenderHint(QPainter::Antialiasing);
    // a two-tone hairline stays visible over both bright and dark footage
    p.setPen(QPen(Qt::black, 3, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(2, 2, 2, 22);
    p.setPen(QPen(Qt::white, 1));
    p.drawLine(2, 2, 2, 22);
    p.translate(5, 2);
    p.scale(0.83, 0.83);
    p.strokePath(bladeShape(), QPen(Qt::black, 3));
    p.fillPath(bladeShape(), Qt::white);
    p.end();
    cached = QCursor(pixels, 2, 12);
    renderedAt = scale;
    return cached;
}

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
    case Type::Stopwatch: {
        p.drawEllipse(QPointF(cx, cy + 1.5), 7, 7);
        p.drawLine(QPointF(cx, 3), QPointF(cx, 6));
        p.drawLine(QPointF(cx - 2, 3), QPointF(cx + 2, 3));
        p.drawLine(QPointF(cx + 5, 8.5), QPointF(cx + 7, 6.5));
        p.drawLine(QPointF(cx, cy + 1.5), QPointF(cx + 2, cy - 2.5));
        break;
    }
    case Type::Transform: {
        p.drawRect(QRectF(5, 5, 14, 14));
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        for (int x : {3, 17}) {
            for (int y : {3, 17}) p.drawRect(QRectF(x, y, 4, 4));
        }
        break;
    }
    case Type::Reset: {
        p.drawArc(QRectF(5, 5, 14, 14), 155 * 16, -295 * 16);
        p.drawLine(QPointF(5.5, 9), QPointF(5.5, 4));
        p.drawLine(QPointF(5.5, 9), QPointF(10.5, 9));
        break;
    }
    case Type::MoveUp:
    case Type::MoveDown: {
        const int direction = type == Type::MoveDown ? 1 : -1;
        p.drawLine(QPointF(cx - 6, cy - 3 * direction), QPointF(cx, cy + 3 * direction));
        p.drawLine(QPointF(cx, cy + 3 * direction), QPointF(cx + 6, cy - 3 * direction));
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
        p.drawEllipse(QPointF(6, 18), 3, 3);
        p.drawEllipse(QPointF(18, 18), 3, 3);
        p.drawLine(QPointF(8.2, 15.8), QPointF(20.5, 3));
        p.drawLine(QPointF(3.5, 3), QPointF(15.8, 15.8));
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
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawPolygon(QPolygonF{{4, 2}, {20.5, 13}, {13.75, 14}, {18, 20.5}, {14.5, 22.5},
                                {10.25, 15.5}, {5, 20.5}});
        break;
    }
    case Type::RazorTool:
        p.fillPath(bladeShape(), color);
        break;
    case Type::RippleTool: {
        p.drawPolyline(QPolygonF{{3, 4}, {8, 4}, {8, 20}, {3, 20}});
        p.drawLine(11, 12, 21, 12);
        chevron(p, 21, 12, 4);
        break;
    }
    case Type::RollingTool: {
        p.drawLine(12, 3, 12, 21);
        p.drawLine(9, 3, 15, 3);
        p.drawLine(9, 21, 15, 21);
        chevron(p, 2.5, 12, -4);
        chevron(p, 21.5, 12, 4);
        break;
    }
    case Type::SlipTool: {
        p.drawRoundedRect(QRectF(2, 5, 20, 14), 2, 2);
        p.drawLine(6, 12, 18, 12);
        chevron(p, 6, 12, -2.5);
        chevron(p, 18, 12, 2.5);
        break;
    }
    case Type::SlideTool: {
        p.fillRect(QRectF(8.25, 5, 7.5, 14), color);
        chevron(p, 2, 12, -3.25);
        chevron(p, 22, 12, 3.25);
        break;
    }
    case Type::RateStretchTool: {
        p.drawEllipse(QPointF(8.5, 12), 6.5, 6.5);
        p.drawPolyline(QPolygonF{{8.5, 8.5}, {8.5, 12}, {11, 13.5}});
        chevron(p, 22, 12, 4);
        break;
    }
    case Type::TrackSelectForwardTool:
    case Type::TrackSelectBackwardTool: {
        if (type == Type::TrackSelectBackwardTool) {
            p.translate(24, 0);
            p.scale(-1, 1);
        }
        p.drawLine(3, 3, 3, 21);
        for (int y : {7, 17}) {
            p.drawLine(7, y, 21, y);
            chevron(p, 21, y, 3);
        }
        break;
    }
    case Type::HandTool: {
        QPainterPath hand;
        hand.moveTo(7, 12);
        hand.lineTo(7, 5);
        hand.cubicTo(7, 2.7, 10.5, 2.7, 10.5, 5);
        hand.lineTo(10.5, 10);
        hand.lineTo(10.5, 3.5);
        hand.cubicTo(10.5, 1.2, 14, 1.2, 14, 3.5);
        hand.lineTo(14, 10);
        hand.lineTo(14, 5);
        hand.cubicTo(14, 2.7, 17.5, 2.7, 17.5, 5);
        hand.lineTo(17.5, 11);
        hand.lineTo(17.5, 8);
        hand.cubicTo(17.5, 5.8, 21, 5.8, 21, 8);
        hand.lineTo(21, 14);
        hand.cubicTo(21, 23, 11.5, 24.5, 7, 19);
        hand.lineTo(2.5, 13);
        hand.cubicTo(0.8, 10.8, 3.5, 9, 5, 10.5);
        hand.closeSubpath();
        p.drawPath(hand);
        break;
    }
    case Type::ZoomTool: {
        p.drawEllipse(QPointF(10, 10), 7, 7);
        p.drawLine(15, 15, 21, 21);
        p.drawLine(7, 10, 13, 10);
        p.drawLine(10, 7, 10, 13);
        break;
    }
    case Type::MoveTool: {
        p.drawLine(3, 12, 21, 12);
        p.drawLine(12, 3, 12, 21);
        for (int turn = 0; turn < 4; ++turn) {
            p.translate(12, 12);
            p.rotate(90);
            p.translate(-12, -12);
            chevron(p, 21, 12, 2.75);
        }
        break;
    }
    case Type::RotateTool: {
        p.drawArc(QRectF(4, 4, 16, 16), 60 * 16, 290 * 16);
        p.drawPolyline(QPolygonF{{20.5, 3.5}, {20, 9}, {14.5, 8.5}});
        break;
    }
    case Type::ScaleTool: {
        p.drawRect(QRectF(3, 13, 8, 8));
        p.drawLine(12, 12, 20, 4);
        p.drawPolyline(QPolygonF{{14, 3.5}, {20.5, 3.5}, {20.5, 10}});
        break;
    }
    case Type::World: {
        p.drawEllipse(QPointF(12, 12), 9, 9);
        p.drawEllipse(QPointF(12, 12), 4, 9);
        p.drawLine(3, 12, 21, 12);
        break;
    }
    case Type::Cube: {
        p.drawPolygon(QPolygonF{{12, 2.5}, {20.5, 7}, {20.5, 17}, {12, 21.5}, {3.5, 17}, {3.5, 7}});
        p.drawPolyline(QPolygonF{{3.5, 7}, {12, 11.5}, {20.5, 7}});
        p.drawLine(QPointF(12, 11.5), QPointF(12, 21.5));
        break;
    }
    case Type::Light: {
        p.drawEllipse(QPointF(12, 12), 4, 4);
        p.translate(12, 12);
        for (int ray = 0; ray < 8; ++ray) {
            p.drawLine(QPointF(7.5, 0), QPointF(10, 0));
            p.rotate(45);
        }
        break;
    }
    case Type::Axes: {
        p.drawLine(QPointF(9, 15), QPointF(9, 3));
        p.drawLine(QPointF(9, 15), QPointF(21, 15));
        p.drawLine(QPointF(9, 15), QPointF(3, 21));
        break;
    }
    case Type::Sparkles: {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        for (const auto& [at, size] : {std::pair{QPointF(7, 7), 2.6}, {QPointF(17, 5), 1.6}, {QPointF(15, 13), 3.0}, {QPointF(6, 17), 2.0}, {QPointF(19, 20), 1.6}}) {
            p.drawEllipse(at, size, size);
        }
        break;
    }
    case Type::Points: {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        for (int row = 0; row < 4; ++row) for (int column = 0; column < 4; ++column) p.drawEllipse(QPointF(4.5 + column * 5, 4.5 + row * 5), 1.4, 1.4);
        break;
    }
    case Type::Folder: {
        p.drawPolygon(QPolygonF{{3, 5}, {9, 5}, {11, 8}, {21, 8}, {21, 19}, {3, 19}});
        break;
    }
    case Type::Eye:
    case Type::EyeOff: {
        QPainterPath eye;
        eye.moveTo(2, 12);
        eye.cubicTo(6, 4.5, 18, 4.5, 22, 12);
        eye.cubicTo(18, 19.5, 6, 19.5, 2, 12);
        p.drawPath(eye);
        p.drawEllipse(QPointF(12, 12), 3, 3);
        if (type == Type::EyeOff) p.drawLine(4, 21, 20, 3);
        break;
    }
    case Type::Lock:
    case Type::Unlock: {
        p.drawRoundedRect(QRectF(5, 11, 14, 10), 2, 2);
        QPainterPath shackle;
        shackle.moveTo(8, 11);
        shackle.lineTo(8, 7.5);
        shackle.cubicTo(8, 2, 16, 2, 16, 7.5);
        if (type == Type::Lock) shackle.lineTo(16, 11);
        p.drawPath(shackle);
        break;
    }
    case Type::Snap: {
        p.setPen(QPen(color, 3.5, Qt::SolidLine, Qt::FlatCap));
        QPainterPath magnet;
        magnet.moveTo(5, 9);
        magnet.lineTo(5, 13);
        magnet.cubicTo(5, 22.5, 19, 22.5, 19, 13);
        magnet.lineTo(19, 9);
        p.drawPath(magnet);
        p.drawLine(5, 3, 5, 7);
        p.drawLine(19, 3, 19, 7);
        break;
    }
    case Type::LinkedSelection: {
        p.translate(12, 12);
        p.rotate(-38);
        p.setPen(QPen(color, 2.2, Qt::SolidLine, Qt::RoundCap));
        for (int side : {-1, 1}) {
            QPainterPath link;
            link.moveTo(side * 1.5, -4.5);
            link.lineTo(side * 6, -4.5);
            link.cubicTo(side * 12, -4.5, side * 12, 4.5, side * 6, 4.5);
            link.lineTo(side * 1.5, 4.5);
            p.drawPath(link);
        }
        p.drawLine(-5, 0, 5, 0);
        break;
    }
    case Type::Camera: {
        QPainterPath camera;
        camera.moveTo(4, 7);
        camera.lineTo(7, 7);
        camera.lineTo(9, 4);
        camera.lineTo(15, 4);
        camera.lineTo(17, 7);
        camera.lineTo(20, 7);
        camera.quadTo(22, 7, 22, 9);
        camera.lineTo(22, 18);
        camera.quadTo(22, 20, 20, 20);
        camera.lineTo(4, 20);
        camera.quadTo(2, 20, 2, 18);
        camera.lineTo(2, 9);
        camera.quadTo(2, 7, 4, 7);
        p.drawPath(camera);
        p.drawEllipse(QPointF(12, 13), 3.5, 3.5);
        break;
    }
    }
}

// resolve colour on paint, not construction: theme previews and changes
// must also update icons that are already attached to actions
class IconEngine final : public QIconEngine {
public:
    IconEngine(Type shape, Tone tone) : shape(shape), tone(tone) {}
    QIconEngine* clone() const override { return new IconEngine(shape, tone); }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override {
        const auto& colors = ThemeManager::instance().palette();
        QColor ink = colors.ink;
        if (mode == QIcon::Disabled) ink = colors.inkDisabled;
        else if (tone == Tone::Faint) ink = colors.inkDisabled;
        else if (tone == Tone::OnAccent || (mode == QIcon::Selected && tone != Tone::Row)) ink = colors.accentInk;
        else if (state == QIcon::On || mode == QIcon::Active) ink = colors.accentLight;
        const qreal scale = qMin(rect.width(), rect.height()) / 24.0;
        painter->save();
        painter->translate(QRectF(rect).center());
        painter->scale(scale, scale);
        painter->translate(-12.0, -12.0);
        renderVectorShape(*painter, shape, QRectF(0, 0, 24, 24), ink);
        painter->restore();
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        QPixmap result(size);
        if (result.isNull()) return result;
        result.fill(Qt::transparent);
        QPainter painter(&result);
        paint(&painter, result.rect(), mode, state);
        return result;
    }

    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        const QSize physicalSize = size * scale;
#else
        const QSize physicalSize = size;
#endif
        auto result = pixmap(physicalSize, mode, state);
        result.setDevicePixelRatio(scale);
        return result;
    }

private:
    Type shape;
    Tone tone;
};

QIcon create(Type type, Tone tone) {
    return QIcon(new IconEngine(type, tone));
}

} // namespace VectorIcon
