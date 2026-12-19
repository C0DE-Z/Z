#ifndef TIMELINE_H
#define TIMELINE_H

#include <QWidget>
#include <QPainter>
#include <QPixmap>
#include <QTimer>
#include <QMouseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <array>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "core/cliptime.h"
#include "core/clipenvelope.h"

struct ProjectClip;
struct TimelineTrack;
struct TimelineMarker;
class QLineEdit;

class Timeline : public QWidget {
    Q_OBJECT
    friend class EditorHarness; // tests/editor: geometry for synthetic input
public:
    // Layout. The track header column stays at the left edge of the visible
    // area while scrolling (it covers the start of the time axis there).
    static constexpr int kRulerHeight = 25;
    static constexpr int kHeaderWidth = 160;
    static constexpr int kVideoTrackHeight = 35;
    static constexpr int kAudioTrackHeight = 64;
    static constexpr int kMinTrackHeight = 28;
    static constexpr int kMaxTrackHeight = 260;
    // Volume line scale inside audio clips (linear in dB).
    static constexpr double kLineMinDb = -60.0;
    static constexpr double kLineMaxDb = 12.0;

    enum class Tool { Selection, Razor, Ripple, Rolling, Slip, Slide, RateStretch, TrackSelectForward, TrackSelectBackward,
                      Hand, Zoom };
    // What an edge or clip drag does (sent with trimStarted).
    enum TrimMode { TrimNormal = 0, TrimRipple, TrimRoll, TrimSlip, TrimSlide, TrimRateStretch };

    explicit Timeline(QWidget* parent = nullptr);
    double xToTime(int x) const;
    void setPlayhead(double time);
    void setDuration(double duration);
    void setSnapDistancePx(int pixels);
    void selectParameter(const QString& effectId, const QString& paramName, const QString& instanceId = {});
    double hoverTime() const;
    void zoomIn();
    void zoomOut();
    void zoomFit(int viewWidth, double span = 0.0);
    void fitSequence();
    bool fitSelection();
    void zoomPlayhead(bool frameLevel);
    void setSequenceRate(double fps);
    // Zooms by `factor` keeping the time under widget x `anchorX` in place.
    void zoomAt(double factor, int anchorX);
    double scale() const { return pixelsPerSecond; }
    // Show Duplicate Frame Markers: a coloured stripe under the
    // parts of video clips whose footage another clip also shows.
    void setShowDuplicateFrames(bool show) {
        showDuplicateFrames = show;
        update();
    }
    bool duplicateFramesShown() const { return showDuplicateFrames; }

    void setInOutPoints(double inPoint, double outPoint);
    void setStackPreviews(std::vector<std::pair<double, double>> ranges);
    void clearInOutPoints();

    void setTool(Tool tool);
    Tool tool() const { return currentTool; }
    void setSnappingEnabled(bool enabled);
    bool snappingEnabled() const { return snappingOn; }
    // Linked Selection: clicking one clip of a linked pair selects (and
    // moves and trims) both. Off: each clip on its own (as Alt-click).
    void setLinkedSelection(bool enabled);
    bool linkedSelection() const { return linkedSelectionOn; }
    // Video clip thumbnails.
    enum class Thumbnails { Off, Head, HeadAndTail, Continuous };
    void setThumbnailMode(Thumbnails mode);
    Thumbnails thumbnailMode() const { return thumbnails; }

    void clearSelection();
    bool selectGapAt(int row, double time);
    bool closeSelectedGap();

    // Clip selection (by clip id). Linked clips are selected together unless
    // Alt is held. The primary clip is the one shown in the inspector.
    const std::set<std::string>& selectedClips() const { return selectedIds; }
    std::string primaryClip() const { return primaryId; }
    bool clipDragActive() const { return draggingClip; }
    void setSelection(const std::set<std::string>& ids, const std::string& primary);
    // Forgets clips that no longer exist (after undo, delete, load).
    void pruneSelection();
    void setPasteAvailable(bool available) { pasteAvailable = available; }
    // Extra text shown on a transition's label (e.g. "rendering 40%"), by transition id.
    void setTransitionStatus(const std::map<std::string, QString>& status) { transitionStatus = status; update(); }
    // Track highlighted in the header column (the track the panels act on).
    void setSelectedTrack(int index);
    // Live levels from the audio engine (peak since the last call, linear):
    // per track index (before the master gain) and master L/R (after it).
    void setMeterLevels(const std::array<float, 32>& trackPeaks, float masterLeft, float masterRight, bool clipped);
    // Shows / hides the editable speed curve of a clip.
    void setSpeedCurveVisible(const std::string& clipId, bool visible);
    bool speedCurveVisible(const std::string& clipId) const { return speedCurveClips.count(clipId) > 0; }

    // Inline rename in the track header (double-click the header, or the
    // header menu's Rename Track): Enter applies, Esc cancels.
    void beginTrackRename(int trackIndex);
    bool renamingTrack() const { return renameTrackIndex >= 0; }
    // The marker selected on the ruler (Delete removes it); empty if none.
    std::string selectedMarker() const { return selectedMarkerId; }
    void setSelectedMarker(const std::string& markerId) {
        if (selectedMarkerId == markerId) return;
        selectedMarkerId = markerId;
        update();
    }

    int getSelectedTrackIndex() const;
    int getSelectedClipIndex() const;
    int getSelectedTransTrackIndex() const { return selectedTransTrackIndex; }
    int getSelectedTransIndex() const { return selectedTransIndex; }

    // Geometry (also used by the editor tests).
    void revealTrack(int index);
    int trackTop(int index) const;
    int trackHeight(int index) const;
    int trackAtY(int y) const;
    int headerLeft() const;
    QRect clipRect(int trackIndex, const ProjectClip& clip) const;
    QRect headerNameRect(int trackIndex) const;
    QRect markerRect(const TimelineMarker& marker) const;

signals:
    void scrubbed(double time);
    void keyframeAdded(double time, double value);
    void clipDragChanged(bool active);
    void selectionMoveRequested(double deltaTime, int trackSteps, bool copy);
    // Edge trimming and the trim tools: delta is relative to where the drag
    // began; `mode` is a TrimMode (normal, ripple, roll, slip, slide).
    void trimStarted(const QString& clipId, bool leftEdge, int mode);
    void trimRequested(double delta);
    void trimFinished();
    void clipSelected(int trackIndex, int clipIndex);
    void selectionChanged();
    void editCommandRequested(const QString& command);
    void renameClipRequested(int trackIndex, int clipIndex);
    void effectDropped(int trackIndex, double time, const QString& effectName);
    void filesDropped(int trackIndex, double time, const QStringList& paths);
    // A media item dragged from the Project panel (`insert` with Ctrl held).
    void mediaDropped(int trackIndex, double time, const QString& mediaId, bool insert);
    void transitionSelected(int trackIndex, int transIndex);
    void deleteTransitionRequested(int trackIndex, int transIndex);
    void transitionApplyRequested(int trackIndex, double cutTime, const QString& transitionId);
    void transitionEditRequested(int trackIndex, int transIndex);

    // Bracket each drag with one undo step, even when it updates playback repeatedly.
    void audioEditStarted(const QString& description);
    void audioEditChanged();
    void audioEditFinished();
    // Track header: "mute", "solo", "lock", "hide".
    void trackToggleRequested(int trackIndex, const QString& what);
    void trackHeaderClicked(int trackIndex);
    // Speed curve edits: the receiver applies `speed` to the clip (and its
    // linked partners) starting from the state when the gesture began.
    void speedEditStarted(const QString& clipId);
    void speedEditRequested(const QString& clipId, const ClipSpeed& speed);
    void speedEditFinished();
    // Marker drags share the audio edit undo boundary.
    void markerAddRequested(double time);
    void markerEditRequested(const QString& markerId);
    // Razor tool click on a clip: cut it (and its linked clips unless
    // `alone`) at `time`, or every unlocked track there with `allTracks`.
    void razorRequested(int trackIndex, double time, bool allTracks, bool alone);
    // Right-click on an empty stretch of a track: close it.
    void rippleDeleteGapRequested(int trackIndex, double gapStart, double gapEnd);
    void toolChanged();
    void snappingChanged(bool enabled);
    void linkedSelectionChanged(bool enabled);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void leaveEvent(QEvent* event) override;

    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    Tool currentTool = Tool::Selection;
    Thumbnails thumbnails = Thumbnails::Continuous;
    QRect clipRectAt(int top, int h, bool audio, const ProjectClip& clip) const;
    void paintContents(QPainter& painter, const QRect& exposed, const std::vector<int>& tops, int tracksBottom);
    void paintDragBackground(QPainter& painter, const QRect& exposed, const std::vector<int>& tops, int tracksBottom);
    void paintDropPreview(QPainter& painter, const QRect& exposed, const std::vector<int>& tops);
    void paintThumbnails(QPainter& painter, const ProjectClip& clip, const QRect& area, const QRect& exposed);
    void paintGeneratorPreview(QPainter& painter, const ProjectClip& clip, const QRect& area, const QRect& exposed);
    bool snappingOn = true;
    bool linkedSelectionOn = true;
    // Snap distance in pixels: 0 while snapping is off.
    int snapPx() const { return snappingOn ? snapDistancePx : 0; }
    // Razor hover: where a click would cut.
    int razorTrack = -1;
    double razorTime = 0.0;
    bool razorAllTracks = false;
    double razorTimeAt(const QPoint& pos, Qt::KeyboardModifiers modifiers) const;
    void updateRazorHover(const QPoint& pos, Qt::KeyboardModifiers modifiers);
    int selectedGapTrackId = -1;
    int gapHighlightTrack = -1;
    double gapHighlightStart = 0.0;
    double gapHighlightEnd = 0.0;

    double playheadTime = 0.0;
    double totalDuration = 30.0;
    double pixelsPerSecond = 20.0;
    double sequenceFps = 30.0;
    double scaleLimit() const;
    void centerTime(double time);
    int snapDistancePx = 15;
    std::vector<std::pair<double, double>> stackRanges;
    double inPoint = -1.0;
    double outPoint = -1.0;
    QString activeEffectId;
    QString activeEffectInstance;
    QString activeParamName;
    int selectedTrack = -1;

    std::set<std::string> selectedIds;
    std::string primaryId;
    std::string rangeAnchorId;
    bool pasteAvailable = false;
    std::map<std::string, QString> transitionStatus;

    // Group drag state (pending until the mouse moves a few pixels)
    bool dragPending = false;
    bool draggingClip = false;
    bool collapseOnRelease = false;   // plain click inside a multi-selection
    bool collapseAlone = false;       // ... with Alt: to the clicked clip alone
    QPoint dragPressPos;
    double dragPressTime = 0.0;
    int dragAnchorTrack = -1;
    std::string dragAnchorId;
    std::vector<std::pair<double, double>> dragSelectedSpans; // original [start, end]
    std::vector<double> dragSnapEdges;                         // other clips + playhead
    struct DragTarget { int row; bool audio; bool newTrack; };
    std::vector<DragTarget> dragTargets;
    using TimeIntervals = std::vector<std::pair<double, double>>;
    std::vector<TimeIntervals> stationarySpans, originalSpans;
    bool destinationOccupied() const;
    double anchorStart = 0.0;
    QString dragError;
    double dragDelta = 0.0;
    int dragSteps = 0;
    int dragVideos = 0;
    int dragRows = 0;
    double dragEarliest = 0.0;
    double dragSnapTime = -1.0;
    bool dragSolo = false;
    bool dragCopy = false;
    QString dragDestination;
    Qt::KeyboardModifiers dragModifiers;
    QTimer dragScroll;
    QPoint dragViewportPos;
    QPoint dragViewportStart;
    QPixmap dragBackground;
    QRect dragView;
    double dragScale = 0;
    int mediaDropRow = -1;
    int fileDropCount = 0;
    bool dropVideo = true;
    bool dropAudio = false;
    int mediaRowAt(const QPoint& pos) const;
    void updateMediaDrag(const QPoint& pos, Qt::KeyboardModifiers modifiers);
    void endMediaDrag();
    void trackDragPointer(const QPoint& pos, Qt::KeyboardModifiers modifiers);
    QPoint dragScrollStep() const;
    void scrollDuringDrag();
    void cancelClipDrag(bool publishSelection = true);

    // Edge trim drag (and slip/slide drags of a clip body)
    bool trimming = false;
    bool trimLeftEdge = false;
    int trimMode = TrimNormal;
    double trimEdgeTime = 0.0;
    double trimEdgeTime2 = 0.0; // slide: the clip's end
    std::vector<double> trimSnapEdges;
    bool hitTestClipEdge(const QPoint& pos, int& trackIndex, int& clipIndex, bool& leftEdge) const;

    // Marquee (rubber band) selection on empty track space
    bool marqueePending = false;
    bool marqueeActive = false;
    bool marqueeAdditive = false;
    QPoint marqueeOrigin;
    QPoint marqueeCurrent;
    std::set<std::string> marqueeBase;

    int selectedTransTrackIndex = -1;
    int selectedTransIndex = -1;

    bool draggingTransitionEdge = false;
    int dragTransTrackIndex = -1;
    int dragTransIndex = -1;
    bool dragTransLeftEdge = false;
    double dragTransOriginalDuration = 0.0;
    double dragTransOriginalCutTime = 0.0;
    double dragTransAnchorX = 0.0;

    // Clip audio automation and track header controls.
    enum class Part {
        None,
        FadeIn, FadeOut,       // fade handles (top corners of audio clips)
        GainKey, GainLine,     // volume keyframe / the volume line
        SpeedPoint, SpeedLine, // speed curve (when shown)
        HeaderResize, HeaderFader, HeaderButton, Header,
        MasterFader, MasterMeter
    };
    struct Hit {
        Part part = Part::None;
        int track = -1;
        int clip = -1;
        int index = -1;        // key / speed point index
        QString button;        // HeaderButton: "mute", "solo", "lock", "hide"
    };
    Hit hitTestControls(const QPoint& pos) const;
    // Selected automation element (keyboard nudges, Delete, highlight).
    Part selectedPart = Part::None;
    std::string selectedPartClip;
    int selectedPartIndex = -1;

    // Active gesture on a control.
    Part dragPart = Part::None;
    std::string dragClipId;
    int dragTrack = -1;
    int dragIndex = -1;
    bool dragChanged = false;
    QPoint dragOrigin;
    double dragStartValue = 0.0;            // dB, height, gain, fade length
    std::vector<GainKey> dragStartKeys;
    ClipSpeed dragStartSpeed;
    ClipTimeMap dragStartMap;
    double dragStartClipStart = 0.0;
    QString dragLabel;                      // value shown next to the cursor
    QPoint dragLabelPos;
    QPoint lastDragLabelPos;
    QString hoverLabel;
    QPoint hoverLabelPos;
    void beginAudioGesture(const QString& description);
    void changedAudio();
    void finishAudioGesture();

    // Meters (ballistics: instant attack, 20 dB/s release, 1.5 s peak hold).
    struct Meter {
        float level = 0.0f;   // displayed, linear
        float hold = 0.0f;
        qint64 holdUntil = 0;
        bool clip = false;
    };
    std::array<Meter, 32> trackMeters{};
    std::array<Meter, 2> masterMeters{};
    bool masterClipped = false;
    bool metersVisible = false;
    qint64 lastMeterMs = 0;

    std::set<std::string> speedCurveClips;

    bool showDuplicateFrames = false;
    // Hand tool drag: where it started and the scroll positions then.
    bool handDragging = false;
    QPoint handOrigin;
    int handStartX = 0;
    int handStartY = 0;
    class QScrollArea* scrollArea() const;
    // The nearest edit point, marker or In/Out within the snap distance.
    double snapPlayheadTime(double time) const;

    // Track rename editor (over the header name).
    QLineEdit* renameEditor = nullptr;
    int renameTrackIndex = -1;
    void commitTrackRename();
    void cancelTrackRename();

    // Markers on the ruler.
    std::string selectedMarkerId;
    bool markerPressed = false;
    bool markerDragging = false;
    std::string dragMarkerId;
    QPoint markerPressPos;
    int hitTestMarker(const QPoint& pos) const;
    void showMarkerMenu(const QPoint& globalPos, int markerIndex, double clickTime);
    void deleteMarker(std::string markerId);
    void paintMarkers(QPainter& painter, const QRect& exposed, int tracksBottom);

    // Clip labels (the selection) and "Select Label Group".
    void setSelectionLabel(const std::string& hex);
    void selectLabelGroup(int trackIndex, int clipIndex);
    // A one-step edit of project data from a menu (one undo step).
    void applyEdit(const QString& description, const std::function<void()>& change);

    int timeToX(double time) const;
    int contentWidth() const;
    bool audioControls(int trackIndex) const;
    bool legacyAudio() const;
    QRect headerRect(int trackIndex) const;
    QRect headerButtonRect(int trackIndex, int slot) const;
    QStringList headerButtons(int trackIndex) const;
    QRect headerFaderRect(int trackIndex) const;
    QRect masterFaderRect() const;
    QRect masterMeterRect() const;
    QRect volumeLane(const QRect& clip) const;
    double laneDbToY(const QRect& lane, double db) const;
    double laneYToDb(const QRect& lane, double y) const;
    double speedToY(const QRect& lane, double speed) const;
    double yToSpeed(const QRect& lane, double y) const;
    double snapTimelineTime(double time, const std::string& clipId, Qt::KeyboardModifiers modifiers) const;

    void paintHeaders(QPainter& painter, const QRect& exposed, const std::vector<int>& tops);
    void paintMasterStrip(QPainter& painter);
    void paintAudioClip(QPainter& painter, int trackIndex, const ProjectClip& clip, const QRect& rect, const QRect& exposed);
    void paintSpeedCurve(QPainter& painter, int trackIndex, const ProjectClip& clip, const QRect& rect, const QRect& exposed);
    void paintMeter(QPainter& painter, const QRect& rect, const Meter& meter, bool vertical) const;

    bool pressControl(QMouseEvent* event);
    void dragControl(QMouseEvent* event);
    void showControlMenu(const QPoint& globalPos, const Hit& hit);
    void addGainKeyAt(int trackIndex, int clipIndex, double timelineTime);
    void addSpeedPointAt(int trackIndex, int clipIndex, double timelineTime);
    void deleteSelectedPart();
    void nudgeSelectedPart(int key, Qt::KeyboardModifiers modifiers);

    void selectClipAt(int trackIndex, int clipIndex, Qt::KeyboardModifiers modifiers);
    void beginDrag(const QPoint& pos, int trackIndex, int clipIndex, Qt::KeyboardModifiers modifiers);
    void updateDrag(const QPoint& pos, Qt::KeyboardModifiers modifiers);
    void updateMarquee(const QPoint& pos);
    void emitSelection();
    void showClipContextMenu(const QPoint& globalPos, int trackIndex, int clipIndex, double clickTime);
    bool hitTestClip(const QPoint& pos, int& trackIndex, int& clipIndex, double& clipStart, double& clipDuration) const;
    bool hitTestTransition(const QPoint& pos, int& trackIndex, int& transIndex, bool& isLeftEdge) const;
    bool hitTestCutEdge(const QPoint& pos, int& trackIndex, double& cutTime) const;
    bool hitTestTransitionButton(const QPoint& pos, int& trackIndex, double& cutTime) const;
};

#endif
