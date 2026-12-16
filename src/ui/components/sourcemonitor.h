#ifndef SOURCEMONITOR_H
#define SOURCEMONITOR_H

#include <QElapsedTimer>
#include <QImage>
#include <QKeySequence>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <functional>
#include <string>

class QLabel;
class QToolButton;

// Premiere's Source Monitor: a media item from the Project panel, with its
// own playhead, In and Out points and Insert / Overwrite into the sequence.
// The picture comes from a frame provider (the shared decoders); the
// monitor itself never touches the project: it reports marks and edits.
class SourceMonitor : public QWidget {
    Q_OBJECT
public:
    // Returns the picture at `time` (media seconds), at most `maxSize`.
    using FrameProvider = std::function<QImage(const std::string& mediaId, double time, QSize maxSize)>;

    explicit SourceMonitor(QWidget* parent = nullptr);

    void setFrameProvider(FrameProvider provider) { frameProvider = std::move(provider); }
    // Sound while playing: `start` begins the media's audio at a media time
    // (false: no sound, the monitor keeps time itself), `stop` ends it, and
    // `clock` is the audible media time, which the picture then follows.
    void setAudioHooks(std::function<bool(double)> start, std::function<void()> stop, std::function<double()> clock) {
        audioStart = std::move(start);
        audioStop = std::move(stop);
        audioClock = std::move(clock);
    }
    bool playingWithSound() const { return audioActive; }
    // Shows a media item; an empty id clears the monitor.
    void setMedia(const std::string& id, const QString& name, double duration, double fps, double markIn, double markOut,
                  bool hasAudio);
    const std::string& mediaId() const { return media; }
    QString mediaName() const { return name; }
    bool hasMedia() const { return !media.empty(); }
    double duration() const { return length; }
    double fps() const { return rate; }
    double position() const { return playhead; }
    double markIn() const { return inPoint; }
    double markOut() const { return outPoint; }
    // The range Insert / Overwrite use: In to Out, the start or the end of
    // the media standing in for a missing mark.
    double rangeStart() const;
    double rangeEnd() const;

    void setPosition(double time);
    // Marks at media times; Out is exclusive (the Out button and key mark
    // the end of the frame under the playhead).
    void setMarkIn(double time);
    void setMarkOut(double time);
    void clearMarks();
    void step(int frames);
    void togglePlayback();
    bool isPlaying() const { return playTimer.isActive(); }
    void setTimecodeStyle(int style);
    // Keys the monitor answers while it has focus (from the shortcut set).
    void setKeys(const QKeySequence& play, const QKeySequence& markIn, const QKeySequence& markOut,
                 const QKeySequence& stepBack, const QKeySequence& stepForward, const QKeySequence& insert,
                 const QKeySequence& overwrite);
    QImage currentImage() const { return image; }

signals:
    void marksChanged(double markIn, double markOut);
    void positionChanged(double time);
    void insertRequested();
    void overwriteRequested();

protected:
    bool event(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    class FrameView;
    class ScrubBar;

    FrameProvider frameProvider;
    std::string media;
    QString name;
    double length = 0.0;
    double rate = 30.0;
    double playhead = 0.0;
    double inPoint = -1.0;
    double outPoint = -1.0;
    bool audio = false;
    int timecodeStyle = 0;
    QImage image;

    QTimer playTimer;
    QElapsedTimer playClock;
    double playFrom = 0.0;
    std::function<bool(double)> audioStart;
    std::function<void()> audioStop;
    std::function<double()> audioClock;
    bool audioActive = false;

    FrameView* view = nullptr;
    ScrubBar* bar = nullptr;
    QLabel* title = nullptr;
    QLabel* timecode = nullptr;
    QLabel* rangeLabel = nullptr;
    QToolButton* playButton = nullptr;
    QToolButton* insertButton = nullptr;
    QToolButton* overwriteButton = nullptr;

    QKeySequence playKey{Qt::Key_Space};
    QKeySequence inKey{Qt::Key_I};
    QKeySequence outKey{Qt::Key_O};
    QKeySequence backKey{Qt::Key_Left};
    QKeySequence forwardKey{Qt::Key_Right};
    QKeySequence insertKey{Qt::Key_Comma};
    QKeySequence overwriteKey{Qt::Key_Period};

    void refreshFrame();
    void updateLabels();
    void onPlayTick();
    double frameStep() const { return 1.0 / std::max(1.0, rate); }
    // The key matches one of the monitor's keys: which one (or -1).
    int keyAction(const QKeyEvent* event) const;
};

#endif // SOURCEMONITOR_H
