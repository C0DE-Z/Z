#include "ui/components/programmonitor.h"

#include <QResizeEvent>
#include <QScrollBar>
#include <algorithm>
#include <cmath>

#include "engine/glwidget.h"

ProgramMonitor::ProgramMonitor(QWidget* parent) : QScrollArea(parent) {
    setObjectName("programMonitor");
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(false);
    setAlignment(Qt::AlignCenter);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // The letterbox around the picture.
    viewport()->setObjectName("programMonitorViewport");
    viewport()->setAutoFillBackground(true);
    QPalette palette = viewport()->palette();
    palette.setColor(QPalette::Window, QColor(7, 7, 10));
    viewport()->setPalette(palette);
    setStyleSheet("QScrollArea#programMonitor { background: #07070a; border: none; }"
                  "QWidget#programMonitorViewport { background: #07070a; }");
    glView = new GLWidget();
    setWidget(glView);
    relayout();
}

const QList<int>& ProgramMonitor::zoomLevels() {
    static const QList<int> levels{kFit, 10, 25, 50, 75, 100, 150, 200, 400};
    return levels;
}

QString ProgramMonitor::zoomLabel(int percent) {
    return percent == kFit ? QStringLiteral("Fit") : QStringLiteral("%1%").arg(percent);
}

void ProgramMonitor::setZoom(int percent) {
    if (percent != kFit && !zoomLevels().contains(percent)) {
        // Nearest supported level.
        int best = 100;
        for (int level : zoomLevels()) {
            if (level != kFit && std::abs(level - percent) < std::abs(best - percent)) best = level;
        }
        percent = best;
    }
    if (percent == zoomPercent) return;
    zoomPercent = percent;
    relayout();
    // Zooming in starts at the middle of the picture.
    if (zoomPercent != kFit) {
        horizontalScrollBar()->setValue((horizontalScrollBar()->minimum() + horizontalScrollBar()->maximum()) / 2);
        verticalScrollBar()->setValue((verticalScrollBar()->minimum() + verticalScrollBar()->maximum()) / 2);
    }
    emit zoomChanged(zoomPercent);
}

double ProgramMonitor::effectiveZoom() const {
    if (source.width() <= 0 || !glView) return 1.0;
    return glView->width() * devicePixelRatioF() / source.width();
}

void ProgramMonitor::setSourceSize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    const QSize size(width, height);
    if (size == source) return;
    source = size;
    relayout();
}

void ProgramMonitor::resizeEvent(QResizeEvent* event) {
    QScrollArea::resizeEvent(event);
    relayout();
}

void ProgramMonitor::relayout() {
    if (!glView) return;
    const double aspect = static_cast<double>(source.width()) / std::max(1, source.height());
    QSize target;
    if (zoomPercent == kFit) {
        // The largest picture of the footage's aspect inside the panel.
        const QSize area = maximumViewportSize();
        // Rounded to the nearest pixel (closest to the true aspect), never
        // larger than the panel.
        int width = std::max(1, area.width());
        int height = static_cast<int>(std::lround(width / aspect));
        if (height > area.height()) {
            height = std::max(1, area.height());
            width = std::min(std::max(1, area.width()), static_cast<int>(std::lround(height * aspect)));
        }
        target = QSize(std::max(1, width), std::max(1, height));
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        glView->setPreviewRenderLimit(QSize());
    } else {
        // 100% = one source pixel per screen pixel.
        const double scale = zoomPercent / 100.0 / std::max(0.5, devicePixelRatioF());
        double width = source.width() * scale;
        double height = source.height() * scale;
        const double longest = std::max(width, height);
        if (longest > kMaxSide) {
            width *= kMaxSide / longest;
            height *= kMaxSide / longest;
        }
        target = QSize(std::max(1, static_cast<int>(std::lround(width))), std::max(1, static_cast<int>(std::lround(height))));
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        // Above 100% the effects still run at the source's size; the picture
        // is only scaled up for display (as in the export, never sharper).
        glView->setPreviewRenderLimit(source);
    }
    if (glView->size() != target) {
        glView->resize(target);
        emit displayChanged();
    }
}
