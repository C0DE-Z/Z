#ifndef MOTIONPANEL_H
#define MOTIONPANEL_H

#include <QPair>
#include <QSize>
#include <QVector>
#include <QWidget>

#include <array>
#include <set>
#include <utility>

#include "core/cliptransform.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QToolButton;
class MotionPanel;

// One property's keyframes in Effect Controls, along the clip's length
// (property -1: the time ruler above them). Click selects a keyframe (Ctrl
// toggles, Shift adds), dragging moves the selected keyframes (snapping to
// the playhead), right-click sets their temporal interpolation or deletes
// them, Delete removes them, double-click goes to one; empty space moves the
// playhead. Each half of a keyframe shows one side's interpolation: half
// diamond linear, half hourglass Bezier (eased), half circle Auto Bezier,
// half square hold.
class KeyframeLane : public QWidget {
public:
    KeyframeLane(MotionPanel* panel, int property);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    double timeAt(double x) const;
    double xAt(double time) const;

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    int hitKey(double x) const; // index into the property's keyframes, or -1
    MotionPanel* panel;
    int property;
    bool draggingKeys = false;
    bool scrubbing = false;
    double pressX = 0.0;
    double pressedTime = 0.0;
};

// Premiere's fixed video effects in Effect Controls: Motion (Position, Scale,
// Scale Width, Uniform Scale, Rotation, Anchor Point) and Opacity (with the
// blend mode), each value with a stopwatch, keyframe navigation, an
// add/remove keyframe button and its keyframes along the clip. Position is
// shown in sequence pixels and the anchor point in the clip's own pixels;
// the panel emits the stored units (fractions, percent, degrees).
class MotionPanel : public QWidget {
    Q_OBJECT
public:
    using KeyRefs = QVector<QPair<int, double>>; // (property, content time) of keyframes

    explicit MotionPanel(QWidget* parent = nullptr);

    // Shows `transform` at `contentTime` (no clip: disabled). contentSpan is
    // the clip's length in content seconds (the lanes' width), frameSize the
    // sequence frame, sourceSize the clip's own picture.
    void setClip(const ClipTransform* transform, double contentTime, double contentSpan, QSize frameSize,
                 QSize sourceSize, const QString& clipName);
    bool hasClip() const { return clipShown; }
    bool directManipulationOn() const;
    void setDirectManipulation(bool on);

    // Selected keyframes in all lanes.
    KeyRefs selectedKeys() const;
    void setSelectedKeys(const KeyRefs& keys);
    // What the lanes' context menu does with the selected keyframes.
    void applyToSelection(KeyframeInterpolation command);
    void deleteSelection();
    QWidget* laneWidget(int property) const;
    // Where a keyframe at `contentTime` sits in its lane (lane coordinates).
    QPoint lanePoint(int property, double contentTime) const;

signals:
    void propertyChanged(int property, double value);
    void animationToggled(int property, bool on);
    void keyframeToggled(int property);
    void keyframeNavigate(int property, int direction);
    void uniformScaleChanged(bool uniform);
    void blendModeChanged(int mode);
    void resetRequested(bool motion);
    void directManipulationToggled(bool on);
    void keyframesInterpolationRequested(const MotionPanel::KeyRefs& keys, int command);
    void keyframesMoveRequested(const MotionPanel::KeyRefs& keys, double delta);
    void keyframesDeleteRequested(const MotionPanel::KeyRefs& keys);
    void scrubRequested(double contentTime);

private:
    friend class KeyframeLane;
    struct Row {
        QLabel* label = nullptr;
        QToolButton* stopwatch = nullptr;
        QDoubleSpinBox* spin = nullptr;
        QToolButton* previous = nullptr;
        QToolButton* key = nullptr;
        QToolButton* next = nullptr;
        KeyframeLane* lane = nullptr;
    };
    std::array<Row, ClipTransform::PropertyCount> rows;
    QLabel* title = nullptr;
    QCheckBox* uniformScale = nullptr;
    QComboBox* blendMode = nullptr;
    QToolButton* resetMotion = nullptr;
    QToolButton* resetOpacity = nullptr;
    QToolButton* directManipulation = nullptr;
    KeyframeLane* ruler = nullptr;
    QSize frame{1920, 1080};
    QSize source{1920, 1080};
    bool updating = false;
    bool clipShown = false;

    // Lanes: copies of the keyframes shown, the clip's length, the playhead
    // (content seconds), the selection and a drag in progress.
    std::array<AnimationCurve, ClipTransform::PropertyCount> laneCurves;
    const ClipTransform* shownTransform = nullptr;
    double span = 0.0;
    double playhead = 0.0;
    std::set<std::pair<int, double>> selection;
    double dragDelta = 0.0;
    bool dragActive = false;

    double toDisplay(int property, double value) const;
    double fromDisplay(int property, double shown) const;
    bool isSelected(int property, double time) const;
    void select(int property, double time, bool add, bool toggle);
    void clearSelection();
    // Moves the drag preview so the pressed keyframe lands at pressedTime +
    // delta (snapped to the playhead, kept inside the clip).
    void dragTo(double delta, double pressedTime, double pixelsPerSecond);
    void finishDrag();
    void showKeyMenu(const QPoint& globalPos);
    void updateLanes();
};

#endif // MOTIONPANEL_H
