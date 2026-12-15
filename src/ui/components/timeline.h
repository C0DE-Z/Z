#ifndef TIMELINE_H
#define TIMELINE_H

#include <QWidget>
#include <QPainter>
#include <QMouseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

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

    void clearSelection();

    // Clip selection (by clip id). Linked clips are selected together unless
    // Alt is held. The primary clip is the one shown in the inspector.
    const std::set<std::string>& selectedClips() const { return selectedIds; }
    std::string primaryClip() const { return primaryId; }
    void setSelection(const std::set<std::string>& ids, const std::string& primary);
    // Forgets clips that no longer exist (after undo, delete, load).
    void pruneSelection();
    void setPasteAvailable(bool available) { pasteAvailable = available; }
    // Extra text shown on a transition's label (e.g. "rendering 40%"), by transition id.
    void setTransitionStatus(const std::map<std::string, QString>& status) { transitionStatus = status; update(); }

    int getSelectedTrackIndex() const;
    int getSelectedClipIndex() const;
    int getSelectedTransTrackIndex() const { return selectedTransTrackIndex; }
    int getSelectedTransIndex() const { return selectedTransIndex; }

signals:
    void scrubbed(double time);
    void keyframeAdded(double time, double value);
    // Group drag of the selection: offsets are relative to where the drag
    // started (the receiver applies them to the pre-drag state, so clips
    // never drift apart). trackSteps counts tracks of the clip's own type.
    void selectionMoveStarted();
    void selectionMoveRequested(double deltaTime, int trackSteps);
    void selectionMoveFinished();
    // Edge trimming: delta is relative to the edge position when the drag began.
    void trimStarted(const QString& clipId, bool leftEdge);
    void trimRequested(double delta);
    void trimFinished();
    void clipSelected(int trackIndex, int clipIndex);
    void selectionChanged();
    // Context menu commands acting on the selection: "cut", "copy", "paste",
    // "duplicate", "delete", "link", "unlink", "volume", "select_all".
    void editCommandRequested(const QString& command);
    void renameClipRequested(int trackIndex, int clipIndex);
    void effectDropped(int trackIndex, double time, const QString& effectName);
    void fileDropped(int trackIndex, double time, const QString& filePath);
    void transitionSelected(int trackIndex, int transIndex);
    void deleteTransitionRequested(int trackIndex, int transIndex);
    void transitionApplyRequested(int trackIndex, double cutTime, const QString& transitionId);
    void transitionEditRequested(int trackIndex, int transIndex);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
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

    // Clip selection
    std::set<std::string> selectedIds;
    std::string primaryId;
    std::string rangeAnchorId;
    bool pasteAvailable = false;
    std::map<std::string, QString> transitionStatus;

    // Group drag state (pending until the mouse moves a few pixels)
    bool dragPending = false;
    bool draggingClip = false;
    bool collapseOnRelease = false;   // plain click inside a multi-selection
    QPoint dragPressPos;
    double dragPressTime = 0.0;
    int dragAnchorTrack = -1;
    std::string dragAnchorId;
    std::vector<std::pair<double, double>> dragSelectedSpans; // original [start, end]
    std::vector<double> dragSnapEdges;                         // other clips + playhead
    double lastEmittedDelta = 0.0;
    int lastEmittedSteps = 0;

    // Edge trim drag
    bool trimming = false;
    bool trimLeftEdge = false;
    double trimEdgeTime = 0.0;
    std::vector<double> trimSnapEdges;
    bool hitTestClipEdge(const QPoint& pos, int& trackIndex, int& clipIndex, bool& leftEdge) const;

    // Marquee (rubber band) selection on empty track space
    bool marqueePending = false;
    bool marqueeActive = false;
    bool marqueeAdditive = false;
    QPoint marqueeOrigin;
    QPoint marqueeCurrent;
    std::set<std::string> marqueeBase;

    // Transition selection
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
    int trackAtY(int y) const;
    void selectClipAt(int trackIndex, int clipIndex, Qt::KeyboardModifiers modifiers);
    void beginDrag(const QPoint& pos, int trackIndex, int clipIndex);
    void updateDrag(QMouseEvent* event);
    void updateMarquee(const QPoint& pos);
    void emitSelection();
    void showClipContextMenu(const QPoint& globalPos, int trackIndex, int clipIndex, double clickTime);
    bool hitTestClip(const QPoint& pos, int& trackIndex, int& clipIndex, double& clipStart, double& clipDuration) const;
    bool hitTestTransition(const QPoint& pos, int& trackIndex, int& transIndex, bool& isLeftEdge) const;
    bool hitTestCutEdge(const QPoint& pos, int& trackIndex, double& cutTime) const;
    bool hitTestTransitionButton(const QPoint& pos, int& trackIndex, double& cutTime) const;
};

#endif 
