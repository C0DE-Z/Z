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

class QBoxLayout;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QToolButton;
class MotionPanel;

// Property -1 denotes the time ruler.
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

// Display positions in pixels but emit normalized coordinates.
class MotionPanel : public QWidget {
    Q_OBJECT
public:
    using KeyRefs = QVector<QPair<int, double>>; // (property, content time) of keyframes

    explicit MotionPanel(QWidget* parent = nullptr);

    // Use content seconds for the playhead and lane width.
    void setClip(const ClipTransform* transform, double contentTime, double contentSpan, QSize frameSize,
                 QSize sourceSize, const QString& clipName, bool reversed = false);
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

protected:
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void arrangeRows();
    enum class RowLayout { Unset, Inline, Wrapped, Stacked };
    RowLayout rowLayout = RowLayout::Unset;
    QBoxLayout* blendRow = nullptr;
    friend class KeyframeLane;
    struct Row {
        int line = 0;
        QWidget* caption = nullptr;
        QWidget* navigation = nullptr;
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
    QWidget* controls = nullptr;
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
    bool reversePlayback = false;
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
