#include "ui/components/scopespanel.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

// BT.709 luma and colour difference (full range, 0..1 in, Cb/Cr -0.5..0.5).
struct Yuv {
    double y;
    double cb;
    double cr;
};
Yuv toYuv(double r, double g, double b) {
    const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    return {y, (b - y) / 1.8556, (r - y) / 1.5748};
}

// The frame's pixels over black, as 0..1 RGB.
template <typename Visit>
void forEachPixel(const QImage& image, Visit visit) {
    const QImage rgba = image.format() == QImage::Format_RGBA8888 ? image : image.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < rgba.height(); ++y) {
        const uchar* row = rgba.constScanLine(y);
        for (int x = 0; x < rgba.width(); ++x) {
            const double a = row[x * 4 + 3] / 255.0;
            visit(x, row[x * 4 + 0] / 255.0 * a, row[x * 4 + 1] / 255.0 * a, row[x * 4 + 2] / 255.0 * a);
        }
    }
}

QColor traceColor(double intensity, const QColor& tint) {
    intensity = std::clamp(intensity, 0.0, 1.0);
    return QColor(static_cast<int>(tint.red() * intensity), static_cast<int>(tint.green() * intensity),
                  static_cast<int>(tint.blue() * intensity));
}

// A waveform trace: columns of the frame across, levels up (0 at the bottom).
QImage waveformTrace(const QImage& frame, int channel, const QColor& tint, int levels = 256) {
    const int columns = std::max(1, frame.width());
    std::vector<int> counts(static_cast<size_t>(columns) * levels, 0);
    forEachPixel(frame, [&](int x, double r, double g, double b) {
        double v = channel == 0 ? r : channel == 1 ? g : channel == 2 ? b : toYuv(r, g, b).y;
        const int level = std::clamp(static_cast<int>(std::lround(v * (levels - 1))), 0, levels - 1);
        ++counts[static_cast<size_t>(level) * columns + x];
    });
    QImage trace(columns, levels, QImage::Format_RGB32);
    trace.fill(Qt::black);
    // A bin holding a quarter of a column's samples is at full brightness.
    const double scale = 4.0 / std::max(1, frame.height());
    for (int level = 0; level < levels; ++level) {
        QRgb* row = reinterpret_cast<QRgb*>(trace.scanLine(levels - 1 - level));
        for (int x = 0; x < columns; ++x) {
            const int count = counts[static_cast<size_t>(level) * columns + x];
            if (count > 0) row[x] = traceColor(0.18 + std::sqrt(count * scale), tint).rgb();
        }
    }
    return trace;
}

void drawLevelGraticule(QPainter& painter, const QRectF& area) {
    painter.setFont(QFont("Arial", 7));
    for (int ire = 0; ire <= 100; ire += 25) {
        const double y = area.bottom() - area.height() * ire / 100.0;
        painter.setPen(QPen(QColor(90, 86, 96, 170), 1.0, ire == 0 || ire == 100 ? Qt::SolidLine : Qt::DotLine));
        painter.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        painter.setPen(QColor(150, 144, 156));
        painter.drawText(QRectF(area.left() - 26, y - 6, 22, 12), Qt::AlignRight | Qt::AlignVCenter, QString::number(ire));
    }
}

} // namespace

// ------------------------------------------------------------ view

class ScopesPanel::View : public QWidget {
public:
    explicit View(ScopesPanel* owner) : QWidget(owner), panel(owner) {
        setObjectName("scopesView");
        setMinimumSize(220, 160);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.drawImage(0, 0, panel->render(size()));
    }

private:
    ScopesPanel* panel;
};

// ------------------------------------------------------------ panel

ScopesPanel::ScopesPanel(QWidget* parent) : QWidget(parent) {
    setObjectName("scopesPanel");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);
    auto* top = new QHBoxLayout();
    modeBox = new QComboBox(this);
    modeBox->setObjectName("scopesMode");
    modeBox->addItem("Waveform (Luma)");
    modeBox->addItem("RGB Parade");
    modeBox->addItem("Vectorscope YUV");
    modeBox->addItem("Histogram");
    connect(modeBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        setMode(static_cast<Mode>(index));
    });
    top->addWidget(modeBox);
    top->addStretch();
    readout = new QLabel(this);
    readout->setObjectName("scopesReadout");
    readout->setStyleSheet("color: #918B92; font-family: Consolas, monospace;");
    top->addWidget(readout);
    layout->addLayout(top);
    view = new View(this);
    layout->addWidget(view, 1);
    updateReadout();
}

void ScopesPanel::setMode(Mode mode) {
    if (mode < 0 || mode >= ModeCount) return;
    if (modeBox->currentIndex() != mode) {
        modeBox->setCurrentIndex(mode); // comes back here
        return;
    }
    if (current == mode) return;
    current = mode;
    view->update();
    emit modeChanged(mode);
}

void ScopesPanel::setFrame(const QImage& image) {
    frame = image;
    measured = analyze(frame);
    updateReadout();
    view->update();
}

QPointF ScopesPanel::chromaOf(double r, double g, double b) {
    const Yuv c = toYuv(r, g, b);
    return {c.cb, c.cr};
}

ScopesPanel::Stats ScopesPanel::analyze(const QImage& image) {
    Stats stats;
    if (image.isNull()) return stats;
    double lumaSum = 0.0;
    double cbSum = 0.0;
    double crSum = 0.0;
    double chromaSum = 0.0;
    forEachPixel(image, [&](int, double r, double g, double b) {
        const Yuv c = toYuv(r, g, b);
        ++stats.pixels;
        lumaSum += c.y;
        cbSum += c.cb;
        crSum += c.cr;
        chromaSum += std::hypot(c.cb, c.cr);
        stats.lumaMin = std::min(stats.lumaMin, c.y);
        stats.lumaMax = std::max(stats.lumaMax, c.y);
        const auto bin = [](double v) { return std::clamp(static_cast<int>(std::lround(v * 255.0)), 0, 255); };
        ++stats.luma[static_cast<size_t>(bin(c.y))];
        ++stats.red[static_cast<size_t>(bin(r))];
        ++stats.green[static_cast<size_t>(bin(g))];
        ++stats.blue[static_cast<size_t>(bin(b))];
    });
    if (stats.pixels > 0) {
        stats.lumaMean = lumaSum / stats.pixels;
        stats.chromaMean = chromaSum / stats.pixels;
        double hue = std::atan2(crSum, cbSum) * 180.0 / kPi;
        if (hue < 0.0) hue += 360.0;
        stats.hueDegrees = hue;
    } else {
        stats.lumaMin = stats.lumaMax = 0.0;
    }
    return stats;
}

void ScopesPanel::updateReadout() {
    if (measured.pixels == 0) {
        readout->setText("No picture");
        return;
    }
    readout->setText(QString("Y min %1  avg %2  max %3")
                         .arg(measured.lumaMin * 100.0, 0, 'f', 0)
                         .arg(measured.lumaMean * 100.0, 0, 'f', 0)
                         .arg(measured.lumaMax * 100.0, 0, 'f', 0));
}

QImage ScopesPanel::render(QSize size) const {
    size = size.expandedTo(QSize(64, 48));
    QImage out(size, QImage::Format_RGB32);
    out.fill(QColor(11, 11, 14));
    QPainter painter(&out);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QRectF area(32, 8, size.width() - 40, size.height() - 18);
    if (current == Waveform || current == Parade) {
        if (!frame.isNull()) {
            if (current == Waveform) {
                painter.drawImage(area, waveformTrace(frame, 3, QColor(120, 255, 150)));
            } else {
                const QColor tints[3] = {QColor(255, 90, 90), QColor(90, 255, 120), QColor(110, 150, 255)};
                const double third = area.width() / 3.0;
                for (int c = 0; c < 3; ++c) {
                    painter.drawImage(QRectF(area.left() + c * third + 2, area.top(), third - 4, area.height()),
                                      waveformTrace(frame, c, tints[c]));
                }
            }
        }
        drawLevelGraticule(painter, area);
    } else if (current == Vectorscope) {
        const double radius = std::min(area.width(), area.height()) / 2.0 - 4.0;
        const QPointF center = area.center();
        // ±0.5 Cb/Cr at the edge; +Cb to the right, +Cr up.
        const auto toScreen = [&](double cb, double cr) { return center + QPointF(cb, -cr) * (radius / 0.5); };
        painter.setPen(QPen(QColor(90, 86, 96, 200), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(center, radius, radius);
        painter.drawLine(center - QPointF(radius, 0), center + QPointF(radius, 0));
        painter.drawLine(center - QPointF(0, radius), center + QPointF(0, radius));
        // Skin-tone line (about 123 degrees).
        painter.setPen(QPen(QColor(230, 170, 120, 150), 1.0, Qt::DashLine));
        const double skin = 123.0 * kPi / 180.0;
        painter.drawLine(center, center + QPointF(std::cos(skin), -std::sin(skin)) * radius);
        // 75% colour targets.
        struct Target {
            const char* name;
            double r, g, b;
        };
        const Target targets[] = {{"R", 0.75, 0, 0}, {"Mg", 0.75, 0, 0.75}, {"B", 0, 0, 0.75},
                                  {"Cy", 0, 0.75, 0.75}, {"G", 0, 0.75, 0}, {"Yl", 0.75, 0.75, 0}};
        painter.setFont(QFont("Arial", 7));
        for (const Target& t : targets) {
            const QPointF chroma = chromaOf(t.r, t.g, t.b);
            const QPointF at = toScreen(chroma.x(), chroma.y());
            painter.setPen(QPen(QColor(200, 190, 205), 1.0));
            painter.drawRect(QRectF(at.x() - 4, at.y() - 4, 8, 8));
            painter.drawText(at + QPointF(6, -5), t.name);
        }
        // The trace over the graticule.
        if (!frame.isNull()) {
            // At screen resolution, each sample spread over 3x3 bins so a
            // flat colour (one point) still reads.
            const int bins = std::max(64, static_cast<int>(radius * 2.0));
            std::vector<int> counts(static_cast<size_t>(bins) * bins, 0);
            forEachPixel(frame, [&](int, double r, double g, double b) {
                const Yuv c = toYuv(r, g, b);
                const int u = std::clamp(static_cast<int>((c.cb + 0.5) * (bins - 1)), 1, bins - 2);
                const int v = std::clamp(static_cast<int>((0.5 - c.cr) * (bins - 1)), 1, bins - 2);
                for (int dv = -1; dv <= 1; ++dv) {
                    for (int du = -1; du <= 1; ++du) ++counts[static_cast<size_t>(v + dv) * bins + (u + du)];
                }
            });
            const int maxCount = std::max(1, *std::max_element(counts.begin(), counts.end()));
            QImage trace(bins, bins, QImage::Format_ARGB32_Premultiplied);
            trace.fill(Qt::transparent);
            const double logMax = std::log1p(static_cast<double>(maxCount));
            for (int v = 0; v < bins; ++v) {
                QRgb* row = reinterpret_cast<QRgb*>(trace.scanLine(v));
                for (int u = 0; u < bins; ++u) {
                    const int count = counts[static_cast<size_t>(v) * bins + u];
                    if (count == 0) continue;
                    const double i = 0.45 + 0.55 * std::log1p(static_cast<double>(count)) / logMax;
                    row[u] = qPremultiply(qRgba(static_cast<int>(150 * i), static_cast<int>(255 * i), static_cast<int>(170 * i), 255));
                }
            }
            painter.drawImage(QRectF(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0), trace);
        }
    } else {
        // Histogram: R, G, B (and luma) counts across, normalised to the
        // tallest bin away from the extremes.
        int maxCount = 1;
        for (int i = 1; i < 255; ++i) {
            maxCount = std::max({maxCount, measured.red[static_cast<size_t>(i)], measured.green[static_cast<size_t>(i)],
                                 measured.blue[static_cast<size_t>(i)]});
        }
        const auto curve = [&](const std::array<int, 256>& bins, const QColor& color) {
            QPainterPath path(QPointF(area.left(), area.bottom()));
            for (int i = 0; i < 256; ++i) {
                const double x = area.left() + area.width() * i / 255.0;
                const double y = area.bottom() - area.height() * std::min(1.0, bins[static_cast<size_t>(i)] / static_cast<double>(maxCount));
                path.lineTo(x, y);
            }
            path.lineTo(area.right(), area.bottom());
            path.closeSubpath();
            QColor fill = color;
            fill.setAlpha(70);
            painter.fillPath(path, fill);
            painter.setPen(QPen(color, 1.0));
            painter.drawPath(path);
        };
        painter.setCompositionMode(QPainter::CompositionMode_Plus);
        curve(measured.red, QColor(255, 80, 80));
        curve(measured.green, QColor(80, 255, 110));
        curve(measured.blue, QColor(100, 140, 255));
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setPen(QPen(QColor(90, 86, 96, 170), 1.0, Qt::DotLine));
        for (int q = 0; q <= 4; ++q) {
            const double x = area.left() + area.width() * q / 4.0;
            painter.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
        }
    }
    painter.end();
    return out;
}
