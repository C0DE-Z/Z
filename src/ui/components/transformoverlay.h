#ifndef TRANSFORMOVERLAY_H
#define TRANSFORMOVERLAY_H

#include <QPointF>
#include <QSizeF>
#include <QString>
#include <QWidget>

// Direct manipulation of a clip's Motion in the Program Monitor (Premiere's
// bounding box when Motion is selected in Effect Controls): drag inside to
// move, a corner or edge handle to scale (about the anchor point), the round
// handle above the box or just outside a corner to rotate (Shift: 15 degree
// steps), and the anchor point to move it without moving the picture.
//
// The overlay covers the preview (its parent), which shows exactly the
// sequence frame, and uses the compositor's geometry: the picture is fitted
// into the frame, scaled about its anchor, rotated clockwise and placed with
// the anchor at Position. Presses away from the box pass through to the
// preview (mask tools keep working).
class TransformOverlay : public QWidget {
    Q_OBJECT
public:
    struct State {
        double positionX = 0.5;   // frame fractions
        double positionY = 0.5;
        double scaleX = 1.0;      // factors of the fitted size
        double scaleY = 1.0;
        double rotation = 0.0;    // degrees, clockwise
        double anchorX = 0.5;     // picture fractions
        double anchorY = 0.5;
        double sourceAspect = 0.0; // picture width / height; 0 fills the frame
        bool uniformScale = true;
    };
    enum class Handle { None, Move, Scale, Rotate, Anchor };

    explicit TransformOverlay(QWidget* preview);

    void setState(const State& state);
    const State& state() const { return current; }
    // Shown (with the box) or hidden; hidden overlays never take input.
    void setActive(bool active);
    bool isActive() const { return active; }
    bool isDragging() const { return drag != Handle::None; }

    // Geometry in overlay pixels (tests and hit testing).
    QSizeF fittedSize() const;
    // A picture point (fractions, y down) on screen.
    QPointF pictureToScreen(double u, double v) const;
    QPointF anchorScreenPoint() const { return pictureToScreen(current.anchorX, current.anchorY); }
    QPointF rotationHandlePoint() const;

signals:
    // A drag began (`what` names the undo step), changed the values, ended.
    void editStarted(const QString& what);
    void edited(const TransformOverlay::State& state);
    void editFinished();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    State current;
    State pressed;
    bool active = false;
    Handle drag = Handle::None;
    QPointF handleUv;          // the dragged scale handle, picture fractions
    QPointF pressPoint;

    QPointF screenToPicture(const QPointF& point, const State& state) const;
    QPointF pictureToScreen(double u, double v, const State& state) const;
    QSizeF fittedSize(const State& state) const;
    Handle hitTest(const QPointF& point, QPointF* uv) const;
    void updateCursor(const QPointF& point);
};

#endif // TRANSFORMOVERLAY_H
