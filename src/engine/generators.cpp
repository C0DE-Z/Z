#include "engine/generators.h"

#include <QColor>
#include <QFont>
#include <QFontMetricsF>
#include <QJsonDocument>
#include <QPainter>
#include <QPainterPath>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <list>
#include <mutex>
#include <utility>

namespace Generators {

namespace {

QColor colorSetting(const QJsonObject& settings, const char* key, const QColor& fallback) {
    const QColor color(settings.value(key).toString());
    return color.isValid() ? color : fallback;
}

double numberSetting(const QJsonObject& settings, const char* key, double fallback, double low, double high) {
    const double value = settings.value(key).toDouble(fallback);
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

void drawBars(QPainter& painter, QSize size) {
    // SMPTE-style 75% bars: seven bars, a reversed strip, then the
    // -I / white / +Q / black / pluge row
    const int w = size.width();
    const int h = size.height();
    const QColor top[7] = {QColor(191, 191, 191), QColor(191, 191, 0), QColor(0, 191, 191), QColor(0, 191, 0),
                           QColor(191, 0, 191), QColor(191, 0, 0), QColor(0, 0, 191)};
    const QColor middle[7] = {QColor(0, 0, 191), QColor(19, 19, 19), QColor(191, 0, 191), QColor(19, 19, 19),
                              QColor(0, 191, 191), QColor(19, 19, 19), QColor(191, 191, 191)};
    const int topH = h * 2 / 3;
    const int midH = h / 12;
    for (int i = 0; i < 7; ++i) {
        const int x0 = w * i / 7;
        const int x1 = w * (i + 1) / 7;
        painter.fillRect(QRect(x0, 0, x1 - x0, topH), top[i]);
        painter.fillRect(QRect(x0, topH, x1 - x0, midH), middle[i]);
    }
    const int y = topH + midH;
    const int bottomH = h - y;
    const QColor bottom[] = {QColor(0, 33, 76), QColor(255, 255, 255), QColor(50, 0, 106), QColor(19, 19, 19),
                             QColor(9, 9, 9), QColor(19, 19, 19), QColor(29, 29, 29), QColor(19, 19, 19)};
    const double edges[] = {0.0, 5.0 / 28.0, 10.0 / 28.0, 15.0 / 28.0, 20.0 / 28.0, 64.0 / 84.0, 68.0 / 84.0, 72.0 / 84.0, 1.0};
    for (int i = 0; i < 8; ++i) {
        const int x0 = static_cast<int>(w * edges[i]);
        const int x1 = static_cast<int>(w * edges[i + 1]);
        painter.fillRect(QRect(x0, y, x1 - x0, bottomH), bottom[i]);
    }
}

void drawShape(QPainter& painter, QSize size, const QJsonObject& settings) {
    // sizes are fractions of the frame; pixel values (radius, stroke) are at
    // 1080 lines and scale with the sequence height
    const double scale = size.height() / 1080.0;
    const double w = numberSetting(settings, "width", 0.4, 0.0, 4.0) * size.width();
    const double h = numberSetting(settings, "height", 0.2, 0.0, 4.0) * size.height();
    const double cx = numberSetting(settings, "x", 0.5, -2.0, 3.0) * size.width();
    const double cy = numberSetting(settings, "y", 0.5, -2.0, 3.0) * size.height();
    if (w <= 0.0 || h <= 0.0) return;
    const QRectF rect(cx - w / 2.0, cy - h / 2.0, w, h);
    const QString kind = settings.value("shape").toString("rectangle");
    QPainterPath path;
    if (kind == "ellipse") {
        path.addEllipse(rect);
    } else if (kind == "rounded") {
        const double radius = std::min(numberSetting(settings, "radius", 40.0, 0.0, 2000.0) * scale, std::min(w, h) / 2.0);
        path.addRoundedRect(rect, radius, radius);
    } else {
        path.addRect(rect);
    }
    if (settings.value("fill").toBool(true)) {
        QColor fill = colorSetting(settings, "fillColor", QColor("#E04A8A"));
        fill.setAlphaF(numberSetting(settings, "fillOpacity", 1.0, 0.0, 1.0));
        painter.fillPath(path, fill);
    }
    const double strokeWidth = numberSetting(settings, "strokeWidth", 0.0, 0.0, 400.0) * scale;
    if (settings.value("stroke").toBool(false) && strokeWidth > 0.0) {
        // centred on the outline
        QPen pen(colorSetting(settings, "strokeColor", Qt::white), strokeWidth);
        pen.setJoinStyle(Qt::MiterJoin);
        painter.strokePath(path, pen);
    }
}

void drawCountdown(QPainter& painter, QSize size, double t, const QJsonObject& settings) {
    const int w = size.width();
    const int h = size.height();
    const QColor wipe = colorSetting(settings, "wipeColor", QColor(110, 110, 110));
    const QColor background = colorSetting(settings, "backgroundColor", QColor(60, 60, 60));
    const QColor lines = colorSetting(settings, "lineColor", QColor(20, 20, 20));
    const QColor digits = colorSetting(settings, "digitColor", QColor(235, 235, 235));
    const int start = static_cast<int>(numberSetting(settings, "start", 8, 2, 30));
    const int number = start - static_cast<int>(std::floor(std::max(0.0, t)));
    if (number < 2) {
        painter.fillRect(QRect(0, 0, w, h), Qt::black);
        return;
    }
    painter.fillRect(QRect(0, 0, w, h), background);
    const QPointF center(w / 2.0, h / 2.0);
    const double radius = std::hypot(w, h);
    const double sweep = (t - std::floor(t)) * 360.0;
    QPainterPath wedge;
    wedge.moveTo(center);
    wedge.arcTo(QRectF(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0), 90.0, -sweep);
    wedge.closeSubpath();
    painter.fillPath(wedge, wipe);
    painter.setPen(QPen(lines, std::max(1.0, h / 270.0)));
    painter.drawLine(QPointF(0, center.y()), QPointF(w, center.y()));
    painter.drawLine(QPointF(center.x(), 0), QPointF(center.x(), h));
    for (double r : {0.33, 0.42}) painter.drawEllipse(center, h * r, h * r);
    QFont font("Arial");
    font.setBold(true);
    font.setPixelSize(std::max(8, static_cast<int>(h * 0.5)));
    painter.setFont(font);
    painter.setPen(digits);
    painter.drawText(QRectF(0, 0, w, h), Qt::AlignCenter, QString::number(number));
}

void drawText(QPainter& painter, QSize size, double t, double duration, const QJsonObject& settings) {
    const double scale = size.height() / 1080.0;
    const QString text = settings.value("text").toString("Title");
    QFont font(settings.value("font").toString("Arial"));
    font.setPixelSize(std::max(1, static_cast<int>(std::lround(numberSetting(settings, "size", 96, 4, 1000) * scale))));
    font.setBold(settings.value("bold").toBool(true));
    font.setItalic(settings.value("italic").toBool(false));
    font.setUnderline(settings.value("underline").toBool(false));
    const double tracking = numberSetting(settings, "tracking", 0.0, -50.0, 200.0);
    if (std::abs(tracking) > 1e-6) font.setLetterSpacing(QFont::AbsoluteSpacing, tracking * scale);
    const QFontMetricsF metrics(font);
    const QStringList lines = text.split('\n');
    const double lineHeight = metrics.height() * numberSetting(settings, "lineSpacing", 1.0, 0.5, 4.0);
    double blockWidth = 1.0;
    for (const QString& line : lines) blockWidth = std::max(blockWidth, metrics.horizontalAdvance(line));
    const double blockHeight = lineHeight * lines.size();
    const QString align = settings.value("align").toString("center");

    // the text block's anchor: its center at (x, y) of the frame, or moving
    // for rolls (bottom to top) and crawls (right to left)
    double cx = numberSetting(settings, "x", 0.5, -1.0, 2.0) * size.width();
    double cy = numberSetting(settings, "y", 0.5, -1.0, 2.0) * size.height();
    const QString animation = settings.value("animation").toString("none");
    const double progress = duration > 1e-6 ? std::clamp(t / duration, 0.0, 1.0) : 0.0;
    if (animation == "roll") {
        cy = (size.height() + blockHeight / 2.0) - progress * (size.height() + blockHeight);
    } else if (animation == "crawl") {
        cx = (size.width() + blockWidth / 2.0) - progress * (size.width() + blockWidth);
    }
    const QRectF block(cx - blockWidth / 2.0, cy - blockHeight / 2.0, blockWidth, blockHeight);

    if (settings.value("background").toBool(false)) {
        const double padding = numberSetting(settings, "padding", 24, 0, 400) * scale;
        QColor fill = colorSetting(settings, "backgroundColor", Qt::black);
        fill.setAlphaF(numberSetting(settings, "backgroundOpacity", 0.6, 0.0, 1.0));
        const double radius = numberSetting(settings, "cornerRadius", 8, 0, 200) * scale;
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        painter.drawRoundedRect(block.adjusted(-padding, -padding, padding, padding), radius, radius);
    }

    QPainterPath path;
    for (int i = 0; i < lines.size(); ++i) {
        const double lineWidth = metrics.horizontalAdvance(lines[i]);
        double x = block.left();
        if (align == "center") x = block.left() + (blockWidth - lineWidth) / 2.0;
        else if (align == "right") x = block.right() - lineWidth;
        path.addText(QPointF(x, block.top() + lineHeight * i + metrics.ascent() + (lineHeight - metrics.height()) / 2.0), font, lines[i]);
    }
    if (settings.value("shadow").toBool(false)) {
        QColor shadow = colorSetting(settings, "shadowColor", Qt::black);
        shadow.setAlphaF(numberSetting(settings, "shadowOpacity", 0.75, 0.0, 1.0));
        const double distance = numberSetting(settings, "shadowDistance", 6, 0, 200) * scale;
        const double softness = numberSetting(settings, "shadowSoftness", 6, 0, 100) * scale;
        // a soft shadow: the text drawn small, then scaled back up smoothly
        const double factor = std::clamp(1.0 / std::max(1.0, softness / 2.0), 0.1, 1.0);
        QImage small((size * factor).expandedTo(QSize(1, 1)), QImage::Format_RGBA8888_Premultiplied);
        small.fill(Qt::transparent);
        {
            QPainter shadowPainter(&small);
            shadowPainter.setRenderHint(QPainter::Antialiasing);
            shadowPainter.scale(factor, factor);
            shadowPainter.translate(distance * 0.7071, distance * 0.7071);
            shadowPainter.fillPath(path, shadow);
        }
        painter.drawImage(QRectF(QPointF(0, 0), QSizeF(size)), small.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    }
    const double strokeWidth = numberSetting(settings, "strokeWidth", 0, 0, 100) * scale;
    if (strokeWidth > 0.0) {
        QPen stroke(colorSetting(settings, "strokeColor", Qt::black), strokeWidth * 2.0);
        stroke.setJoinStyle(Qt::RoundJoin);
        painter.strokePath(path, stroke);
    }
    painter.fillPath(path, colorSetting(settings, "color", Qt::white));
}

struct CacheEntry {
    QString key;
    std::shared_ptr<const DecodedVideoFrame> frame;
};
std::mutex cacheMutex;
std::list<CacheEntry> cache; // most recent first
constexpr size_t kCacheSize = 12;

} // namespace

bool isGenerator(const std::string& id) {
    return id == kText || id == kColor || id == kBars || id == kCountdown || id == kAdjustment || id == kShape || id == kSpatial;
}

QString displayName(const std::string& id) {
    if (id == kText) return "Text";
    if (id == kColor) return "Color Matte";
    if (id == kBars) return "Bars";
    if (id == kCountdown) return "Counting Leader";
    if (id == kAdjustment) return "Adjustment Layer";
    if (id == kShape) return "Shape";
    if (id == kSpatial) return "3D Scene";
    return "Generator";
}

QString clipName(const std::string& id, const QJsonObject& settings) {
    if (id == kText) {
        const QString first = settings.value("text").toString().section('\n', 0, 0).trimmed();
        return first.isEmpty() ? QString("Text") : QString("Text: %1").arg(first.left(40));
    }
    if (id == kColor && settings.value("color").toString().compare("#000000", Qt::CaseInsensitive) == 0) return "Black Video";
    if (id == kShape) {
        const QString kind = settings.value("shape").toString("rectangle");
        return kind == "ellipse" ? QString("Ellipse") : kind == "rounded" ? QString("Rounded Rectangle") : QString("Rectangle");
    }
    return displayName(id);
}

QJsonObject defaultSettings(const std::string& id) {
    QJsonObject settings;
    if (id == kText) {
        settings["text"] = "Title";
        settings["font"] = "Arial";
        settings["size"] = 96;
        settings["bold"] = true;
        settings["color"] = "#FFFFFF";
        settings["align"] = "center";
        settings["x"] = 0.5;
        settings["y"] = 0.5;
        settings["shadow"] = true;
    } else if (id == kColor) {
        settings["color"] = "#E04A8A";
    } else if (id == kCountdown) {
        settings["start"] = 8;
    } else if (id == kShape) {
        settings["shape"] = "rectangle";
        settings["width"] = 0.4;
        settings["height"] = 0.2;
        settings["x"] = 0.5;
        settings["y"] = 0.5;
        settings["radius"] = 40;
        settings["fill"] = true;
        settings["fillColor"] = "#E04A8A";
        settings["fillOpacity"] = 1.0;
        settings["stroke"] = false;
        settings["strokeColor"] = "#FFFFFF";
        settings["strokeWidth"] = 8;
    }
    return settings;
}

bool isAnimated(const std::string& id, const QJsonObject& settings) {
    if (id == kCountdown) return true;
    if (id == kText) {
        const QString animation = settings.value("animation").toString("none");
        return animation == "roll" || animation == "crawl";
    }
    return false;
}

QImage renderImage(const std::string& id, const QJsonObject& settings, double contentTime, double clipDuration, QSize size) {
    size = size.expandedTo(QSize(2, 2));
    QImage image(size, QImage::Format_RGBA8888);
    image.fill(Qt::transparent);
    if (id == kAdjustment || id == kSpatial) return image;
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    if (id == kColor) {
        painter.fillRect(QRect(QPoint(0, 0), size), colorSetting(settings, "color", Qt::black));
    } else if (id == kBars) {
        drawBars(painter, size);
    } else if (id == kCountdown) {
        drawCountdown(painter, size, contentTime, settings);
    } else if (id == kText) {
        drawText(painter, size, contentTime, clipDuration, settings);
    } else if (id == kShape) {
        drawShape(painter, size, settings);
    }
    painter.end();
    return image;
}

DecodedVideoFrame toFrame(const QImage& source, double timestamp) {
    const QImage image = source.convertToFormat(QImage::Format_RGBA8888);
    DecodedVideoFrame frame;
    frame.timestamp = timestamp;
    frame.width = image.width();
    frame.height = image.height();
    const size_t pixels = static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height);
    frame.rgbData.resize(pixels * 3);
    frame.alphaData.resize(pixels);
    bool anyTransparent = false;
    // decoded frames are stored bottom row first
    for (int y = 0; y < frame.height; ++y) {
        const uchar* row = image.constScanLine(frame.height - 1 - y);
        uint8_t* rgb = frame.rgbData.data() + static_cast<size_t>(y) * frame.width * 3;
        uint8_t* alpha = frame.alphaData.data() + static_cast<size_t>(y) * frame.width;
        for (int x = 0; x < frame.width; ++x) {
            rgb[x * 3 + 0] = row[x * 4 + 0];
            rgb[x * 3 + 1] = row[x * 4 + 1];
            rgb[x * 3 + 2] = row[x * 4 + 2];
            alpha[x] = row[x * 4 + 3];
            anyTransparent = anyTransparent || row[x * 4 + 3] != 255;
        }
    }
    frame.hasAlpha = anyTransparent;
    if (!anyTransparent) frame.alphaData.clear();
    return frame;
}

std::shared_ptr<const DecodedVideoFrame> renderFrame(const std::string& id, const QJsonObject& settings,
                                                     double contentTime, double clipDuration, QSize size) {
    // static pictures are cached once; animated ones per 1/60 s
    const bool animated = isAnimated(id, settings);
    const double bucket = animated ? std::floor(contentTime * 60.0) / 60.0 : 0.0;
    const QString key = QString("%1|%2|%3x%4|%5|%6")
                            .arg(QString::fromStdString(id), QString::fromUtf8(QJsonDocument(settings).toJson(QJsonDocument::Compact)))
                            .arg(size.width()).arg(size.height()).arg(bucket, 0, 'f', 4).arg(animated ? clipDuration : 0.0, 0, 'f', 4);
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        for (auto it = cache.begin(); it != cache.end(); ++it) {
            if (it->key == key) {
                cache.splice(cache.begin(), cache, it);
                return it->frame;
            }
        }
    }
    auto frame = std::make_shared<const DecodedVideoFrame>(toFrame(renderImage(id, settings, bucket, clipDuration, size), contentTime));
    std::lock_guard<std::mutex> lock(cacheMutex);
    cache.push_front({key, frame});
    while (cache.size() > kCacheSize) cache.pop_back();
    return frame;
}

} // namespace Generators
