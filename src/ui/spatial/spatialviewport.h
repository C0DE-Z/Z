#pragma once

#include "spatial/renderer.h"
#include "ui/spatial/spatialeditor.h"

#include <QWidget>

#include <optional>

// draws the scene and lets it be moved around. looks through the scene camera
// with the footage behind, or from anywhere else
class SpatialViewport : public QWidget {
    Q_OBJECT
public:
    enum class Tool { Select, Move, Rotate, Scale };
    enum class Look { Camera, Free, Top, Front, Right };

    explicit SpatialViewport(SpatialEditor* editor, QWidget* parent = nullptr);

    Tool tool() const { return currentTool; }
    Look look() const { return currentLook; }
    Spatial::ViewMode mode() const { return shading; }
    bool snapping() const { return snap; }
    bool worldAxes() const { return global; }
    void setTool(Tool tool);
    void setLook(Look look);
    void setMode(Spatial::ViewMode mode);
    void setSnapping(bool on) { snap = on; }
    void setWorldAxes(bool on);
    void setOrthographic(bool on);
    void setDepthShown(int kind); // 0 off, 1 grey, 2 colours
    bool orthographic() const { return ortho; }
    bool gridShown() const { return grid; }
    void setGridShown(bool on);
    void setPointsShown(bool on) { points = on, update(); } // of the solved camera
    void frameSelection();
    // the camera takes the place the free view looks from
    void cameraToView();

    // drag the corners of a surface over the footage
    void beginCorners(const std::array<QPointF, 4>& corners);
    void endCorners();
    bool placingCorners() const { return cornersOn; }
    const std::array<QPointF, 4>& cornerPoints() const { return corners; }

    // widget pixels
    std::optional<QPointF> toScreen(const QVector3D& world) const;
    QPointF footageToScreen(const QPointF& at) const;
    QString pick(const QPointF& at) const;
    // where a drag of the given gizmo axis starts, for the tests
    std::optional<QPointF> handle(int axis) const;
    bool settled() const { return !stale; }
    double lastRenderMs() const { return renderMs; }

    QSize sizeHint() const override { return {640, 400}; }
    QSize minimumSizeHint() const override { return {200, 140}; }

signals:
    void changed(); // tool, look or mode
    void menuRequested(const QPoint& global);
    void cornersMoved(bool finished);

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void leaveEvent(QEvent*) override;
    bool event(QEvent*) override;

private:
    struct Ray {
        QVector3D origin, direction;
    };
    enum class Drag { None, Orbit, Pan, Gizmo, Press, Corner, Slide };

    SpatialEditor* editor;
    Tool currentTool = Tool::Move;
    Look currentLook = Look::Camera;
    Spatial::ViewMode shading = Spatial::ViewMode::Rendered;
    bool snap = false, global = true, ortho = false, grid = true, points = true;
    int depthKind = 0;

    QVector3D target{0, 0.5f, 0};
    double yaw = 30.0, pitch = -20.0, distance = 9.0;
    double zoom = 1.0; // camera view only
    QPointF slide;

    QImage picture;
    bool stale = true;
    double renderMs = 0.0;
    QString trouble;
    QTimer* renderTimer;

    Drag drag = Drag::None;
    QPointF pressed, last;
    int axis = -1, hover = -1; // 0..2 axes, 3..5 planes, 6 all, 7 the view
    struct Start {
        QString id;
        QMatrix4x4 world, parent;
    };
    std::vector<Start> starts;
    QVector3D pivot;
    QMatrix4x4 basis;
    QVector3D grabbed;
    double grabbedAngle = 0.0;
    QString readout;
    bool cornersOn = false;
    std::array<QPointF, 4> corners{};
    int corner = -1;

    void refresh();
    void renderNow();
    QRectF stage() const; // where the canvas lands in the camera view
    QMatrix4x4 pose() const;
    QMatrix4x4 lens() const;
    Ray ray(const QPointF& at) const;
    double unit(const QVector3D& at) const; // world size of a pixel
    QMatrix4x4 gizmoBasis() const;
    std::optional<QVector3D> gizmoAt() const;
    int hitGizmo(const QPointF& at) const;
    std::optional<QVector3D> grab(const QPointF& at, int part) const;
    void beginGizmo(const QPointF& at);
    void moveGizmo(const QPointF& at, Qt::KeyboardModifiers modifiers);
    void leaveCamera();
    void paintGizmo(QPainter& painter);
    void paintHelpers(QPainter& painter);
};
