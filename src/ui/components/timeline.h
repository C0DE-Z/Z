#ifndef TIMELINE_H
#define TIMELINE_H

#include <QWidget>
#include <QPainter>
#include <QMouseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>

class Timeline : public QWidget {
    Q_OBJECT
    friend class EditorHarness; // tests/editor: geometry for synthetic input
public:
    explicit Timeline(QWidget* parent = nullptr);
    double xToTime(int x) const;
    void setPlayhead(double time);
    void setDuration(double duration);
    void setSnapDistancePx(int pixels);
    void selectParameter(const QString& effectId, const QString& paramName);
    double hoverTime() const;
    void zoomIn();
    void zoomOut();
    void zoomFit(int viewWidth);

    void setInOutPoints(double inPoint, double outPoint);
    void clearInOutPoints();

    void updateDragIndices(int newTrack, int newClip);
    void clearSelection();

    int getSelectedTrackIndex() const { return selectedTrackIndex; }
    int getSelectedClipIndex() const { return selectedClipIndex; }
    int getSelectedTransTrackIndex() const { return selectedTransTrackIndex; }
    int getSelectedTransIndex() const { return selectedTransIndex; }

signals:
    void scrubbed(double time);
    void keyframeAdded(double time, double value);
    void clipMoveStarted();
    void clipMoveFinished();
    void clipMoveRequested(int trackIndex, int clipIndex, double newTimelineStart);
    void clipTrackChangeRequested(int fromTrack, int fromClip, int toTrack, double newTimelineStart);
    void clipSelected(int trackIndex, int clipIndex);
    void deleteClipRequested(int trackIndex, int clipIndex);
    void renameClipRequested(int trackIndex, int clipIndex);
    void effectDropped(int trackIndex, double time, const QString& effectName);
    void fileDropped(int trackIndex, double time, const QString& filePath);
    void transitionSelected(int trackIndex, int transIndex);
    void deleteTransitionRequested(int trackIndex, int transIndex);
    void transitionApplyRequested(int trackIndex, double cutTime, const QString& transitionId);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    double playheadTime = 0.0;
    double totalDuration = 30.0; 
    double pixelsPerSecond = 20.0; 
    int snapDistancePx = 15;
    double inPoint = -1.0;
    double outPoint = -1.0;
    QString activeEffectId;
    QString activeParamName;

    // Clip drag state
    bool draggingClip = false;
    int dragTrackIndex = -1;
    int dragClipIndex = -1;
    double dragClipOffsetTime = 0.0;

    // Selection state
    int selectedTrackIndex = -1;
    int selectedClipIndex = -1;
    int selectedTransTrackIndex = -1;
    int selectedTransIndex = -1;

    // Transition edge drag state
    bool draggingTransitionEdge = false;
    int dragTransTrackIndex = -1;
    int dragTransIndex = -1;
    bool dragTransLeftEdge = false;
    double dragTransOriginalDuration = 0.0;
    double dragTransOriginalCutTime = 0.0;
    double dragTransAnchorX = 0.0;

    int timeToX(double time) const;
    bool hitTestClip(const QPoint& pos, int& trackIndex, int& clipIndex, double& clipStart, double& clipDuration) const;
    bool hitTestTransition(const QPoint& pos, int& trackIndex, int& transIndex, bool& isLeftEdge) const;
    bool hitTestCutEdge(const QPoint& pos, int& trackIndex, double& cutTime) const;
    bool hitTestTransitionButton(const QPoint& pos, int& trackIndex, double& cutTime) const;
};

#endif 
