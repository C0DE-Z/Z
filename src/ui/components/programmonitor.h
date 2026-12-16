#ifndef PROGRAMMONITOR_H
#define PROGRAMMONITOR_H

#include <QList>
#include <QScrollArea>
#include <QSize>

class GLWidget;

// The Program monitor: shows the preview at the footage's own aspect ratio,
// letterboxed in the panel ("Fit") or at a fixed zoom of the source's own
// size, scrollable when it is larger than the panel. The preview widget is
// always exactly the picture, so everything drawn over it (masks, guides,
// detections) keeps mapping to the footage.
class ProgramMonitor : public QScrollArea {
    Q_OBJECT
public:
    static constexpr int kFit = 0;
    // Longest side of the zoomed preview, in logical pixels (bounds memory).
    static constexpr int kMaxSide = 8192;

    explicit ProgramMonitor(QWidget* parent = nullptr);

    GLWidget* view() const { return glView; }

    // kFit, or a percentage of the source's own size (one of zoomLevels()).
    void setZoom(int percent);
    int zoom() const { return zoomPercent; }
    // Picture size on screen / source size (what "Fit" currently amounts to;
    // below the chosen level when kMaxSide limits it).
    double effectiveZoom() const;
    // The shown footage's own size: sets the aspect ratio and what 100% is.
    void setSourceSize(int width, int height);
    QSize sourceSize() const { return source; }
    static const QList<int>& zoomLevels();
    static QString zoomLabel(int percent);

signals:
    void zoomChanged(int percent);
    // The picture's size on screen changed (zoom, panel size or footage).
    void displayChanged();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void relayout();
    GLWidget* glView = nullptr;
    int zoomPercent = kFit;
    QSize source{1920, 1080};
};

#endif // PROGRAMMONITOR_H
