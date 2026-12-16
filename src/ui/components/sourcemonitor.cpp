#include "ui/components/sourcemonitor.h"

#include "core/timecode.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

// ------------------------------------------------------------ picture

class SourceMonitor::FrameView : public QWidget {
public:
    explicit FrameView(QWidget* parent) : QWidget(parent) {
        setObjectName("sourceMonitorView");
        setMinimumSize(160, 90);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    void setImage(const QImage& picture, const QString& emptyText) {
        image = picture;
        placeholder = emptyText;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(10, 10, 12));
        if (image.isNull()) {
            painter.setPen(QColor(145, 139, 146));
            painter.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap, placeholder);
            return;
        }
        // Fitted, keeping the picture's aspect (letterboxed in black).
        const QSize fitted = image.size().scaled(size(), Qt::KeepAspectRatio);
        const QRect target(QPoint((width() - fitted.width()) / 2, (height() - fitted.height()) / 2), fitted);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, image);
    }

private:
    QImage image;
    QString placeholder;
};

// ------------------------------------------------------------ scrub bar

class SourceMonitor::ScrubBar : public QWidget {
public:
    explicit ScrubBar(SourceMonitor* owner) : QWidget(owner), monitor(owner) {
        setObjectName("sourceMonitorScrubBar");
        setFixedHeight(22);
        setMouseTracking(false);
        setCursor(Qt::PointingHandCursor);
    }
    double timeAt(int x) const {
        const double usable = std::max(1, width() - 2 * kMargin);
        return std::clamp((x - kMargin) / usable, 0.0, 1.0) * monitor->duration();
    }
    int xAt(double time) const {
        const double usable = std::max(1, width() - 2 * kMargin);
        return kMargin + static_cast<int>(std::lround(monitor->duration() > 0.0 ? time / monitor->duration() * usable : 0.0));
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRect track(kMargin, height() / 2 - 3, width() - 2 * kMargin, 6);
        painter.fillRect(track, QColor(40, 38, 46));
        if (monitor->duration() <= 0.0) return;
        // In to Out.
        if (monitor->markIn() >= 0.0 || monitor->markOut() >= 0.0) {
            const int x0 = xAt(monitor->rangeStart());
            const int x1 = xAt(monitor->rangeEnd());
            painter.fillRect(QRect(x0, track.top() - 2, std::max(1, x1 - x0), track.height() + 4), QColor(255, 79, 145, 110));
            painter.setPen(QPen(QColor("#FF4F91"), 2));
            if (monitor->markIn() >= 0.0) painter.drawLine(x0, 2, x0, height() - 3);
            if (monitor->markOut() >= 0.0) painter.drawLine(x1, 2, x1, height() - 3);
        }
        // Playhead.
        const int x = xAt(monitor->position());
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#4FB3FF"));
        const QPointF head[3] = {QPointF(x - 5, 1), QPointF(x + 5, 1), QPointF(x, 8)};
        painter.drawPolygon(head, 3);
        painter.fillRect(QRect(x, 6, 1, height() - 8), QColor("#4FB3FF"));
    }
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton) return;
        monitor->setPosition(timeAt(event->position().toPoint().x()));
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        if (!(event->buttons() & Qt::LeftButton)) return;
        monitor->setPosition(timeAt(event->position().toPoint().x()));
    }

private:
    static constexpr int kMargin = 8;
    SourceMonitor* monitor;
};

// ------------------------------------------------------------ monitor

namespace {

QToolButton* transportButton(QWidget* parent, const QString& name, const QString& text, const QString& tip) {
    auto* button = new QToolButton(parent);
    button->setObjectName(name);
    button->setText(text);
    button->setToolTip(tip);
    button->setAutoRaise(true);
    button->setMinimumSize(28, 24);
    button->setStyleSheet("QToolButton { padding: 0 4px; }");
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}

} // namespace

SourceMonitor::SourceMonitor(QWidget* parent) : QWidget(parent) {
    setObjectName("sourceMonitor");
    setFocusPolicy(Qt::StrongFocus);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    title = new QLabel(this);
    title->setObjectName("sourceMonitorTitle");
    title->setStyleSheet("color: #FFB8D2; font-weight: bold;");
    layout->addWidget(title);

    view = new FrameView(this);
    layout->addWidget(view, 1);

    bar = new ScrubBar(this);
    layout->addWidget(bar);

    auto* times = new QHBoxLayout();
    timecode = new QLabel(this);
    timecode->setObjectName("sourceMonitorTimecode");
    timecode->setStyleSheet("color: #4FB3FF; font-family: Consolas, monospace;");
    rangeLabel = new QLabel(this);
    rangeLabel->setObjectName("sourceMonitorRange");
    rangeLabel->setStyleSheet("color: #918B92; font-family: Consolas, monospace;");
    rangeLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    times->addWidget(timecode);
    times->addStretch();
    times->addWidget(rangeLabel);
    layout->addLayout(times);

    auto* transport = new QHBoxLayout();
    transport->setSpacing(2);
    auto* markInButton = transportButton(this, "sourceMarkIn", "{", "Mark In");
    auto* markOutButton = transportButton(this, "sourceMarkOut", "}", "Mark Out");
    auto* clearButton = transportButton(this, "sourceClearMarks", "Clear", "Clear In and Out");
    auto* backButton = transportButton(this, "sourceStepBack", "<|", "Step back one frame");
    playButton = transportButton(this, "sourcePlay", "Play", "Play / Pause the source");
    auto* forwardButton = transportButton(this, "sourceStepForward", "|>", "Step forward one frame");
    insertButton = transportButton(this, "sourceInsert", "Insert", "Insert In to Out at the timeline playhead (later clips move right)");
    overwriteButton = transportButton(this, "sourceOverwrite", "Overwrite", "Overwrite the timeline from the playhead with In to Out");
    connect(markInButton, &QToolButton::clicked, this, [this] { setMarkIn(playhead); });
    // Out includes the frame under the playhead (as in Premiere).
    connect(markOutButton, &QToolButton::clicked, this, [this] { setMarkOut(playhead + frameStep()); });
    connect(clearButton, &QToolButton::clicked, this, [this] { clearMarks(); });
    connect(backButton, &QToolButton::clicked, this, [this] { step(-1); });
    connect(playButton, &QToolButton::clicked, this, [this] { togglePlayback(); });
    connect(forwardButton, &QToolButton::clicked, this, [this] { step(1); });
    connect(insertButton, &QToolButton::clicked, this, [this] {
        if (hasMedia()) emit insertRequested();
    });
    connect(overwriteButton, &QToolButton::clicked, this, [this] {
        if (hasMedia()) emit overwriteRequested();
    });
    transport->addWidget(markInButton);
    transport->addWidget(markOutButton);
    transport->addWidget(clearButton);
    transport->addStretch();
    transport->addWidget(backButton);
    transport->addWidget(playButton);
    transport->addWidget(forwardButton);
    transport->addStretch();
    transport->addWidget(insertButton);
    transport->addWidget(overwriteButton);
    layout->addLayout(transport);

    playTimer.setTimerType(Qt::PreciseTimer);
    connect(&playTimer, &QTimer::timeout, this, &SourceMonitor::onPlayTick);
    setMedia(std::string(), QString(), 0.0, 30.0, -1.0, -1.0, false);
}

void SourceMonitor::setMedia(const std::string& id, const QString& mediaName, double mediaDuration, double mediaFps,
                             double markInTime, double markOutTime, bool hasAudio) {
    if (isPlaying()) togglePlayback();
    media = id;
    name = mediaName;
    length = std::isfinite(mediaDuration) ? std::max(0.0, mediaDuration) : 0.0;
    rate = mediaFps > 0.0 && std::isfinite(mediaFps) ? mediaFps : 30.0;
    audio = hasAudio;
    inPoint = markInTime >= 0.0 && markInTime <= length ? markInTime : -1.0;
    outPoint = markOutTime >= 0.0 && markOutTime <= length + 1e-9 && (inPoint < 0.0 || markOutTime > inPoint) ? markOutTime : -1.0;
    playhead = inPoint >= 0.0 ? inPoint : 0.0;
    insertButton->setEnabled(hasMedia());
    overwriteButton->setEnabled(hasMedia());
    playButton->setEnabled(hasMedia());
    title->setText(hasMedia() ? name : QString("Source: (no clip)"));
    refreshFrame();
    updateLabels();
}

double SourceMonitor::rangeStart() const {
    return inPoint >= 0.0 ? inPoint : 0.0;
}

double SourceMonitor::rangeEnd() const {
    return outPoint >= 0.0 ? outPoint : length;
}

void SourceMonitor::setPosition(double time) {
    if (!hasMedia()) return;
    // The last frame starts one frame before the end.
    const double last = std::max(0.0, length - frameStep());
    const double clamped = std::clamp(std::isfinite(time) ? time : 0.0, 0.0, last);
    if (std::abs(clamped - playhead) < 1e-9 && !image.isNull()) return;
    playhead = clamped;
    refreshFrame();
    updateLabels();
    emit positionChanged(playhead);
}

void SourceMonitor::setMarkIn(double time) {
    if (!hasMedia()) return;
    inPoint = std::clamp(time, 0.0, length);
    if (outPoint >= 0.0 && outPoint <= inPoint + 1e-9) outPoint = -1.0;
    updateLabels();
    emit marksChanged(inPoint, outPoint);
}

void SourceMonitor::setMarkOut(double time) {
    if (!hasMedia()) return;
    outPoint = std::clamp(time, 0.0, length);
    if (inPoint >= 0.0 && inPoint >= outPoint - 1e-9) inPoint = -1.0;
    updateLabels();
    emit marksChanged(inPoint, outPoint);
}

void SourceMonitor::clearMarks() {
    if (!hasMedia() || (inPoint < 0.0 && outPoint < 0.0)) return;
    inPoint = outPoint = -1.0;
    updateLabels();
    emit marksChanged(inPoint, outPoint);
}

void SourceMonitor::step(int frames) {
    if (isPlaying()) togglePlayback();
    setPosition(playhead + frames * frameStep());
}

void SourceMonitor::togglePlayback() {
    if (playTimer.isActive()) {
        playTimer.stop();
        if (audioActive && audioStop) audioStop();
        audioActive = false;
        playButton->setText("Play");
        return;
    }
    if (!hasMedia()) return;
    if (playhead >= length - frameStep() * 1.5) setPosition(rangeStart());
    playFrom = playhead;
    playClock.start();
    audioActive = audio && audioStart && audioStart(playhead);
    playTimer.start(static_cast<int>(std::max(4.0, 1000.0 / rate / 2.0)));
    playButton->setText("Pause");
}

void SourceMonitor::onPlayTick() {
    // The sound is the clock when there is any; the picture follows it.
    const double next = audioActive && audioClock ? audioClock() : playFrom + playClock.nsecsElapsed() / 1.0e9;
    if (next >= length - frameStep() * 0.5) {
        setPosition(length);
        togglePlayback();
        return;
    }
    // Whole frames only: a new picture when the frame changes.
    const double frame = std::floor(next * rate + 1e-6) / rate;
    if (std::abs(frame - playhead) > 1e-9) setPosition(frame);
}

void SourceMonitor::setTimecodeStyle(int style) {
    timecodeStyle = style;
    updateLabels();
}

void SourceMonitor::setKeys(const QKeySequence& play, const QKeySequence& markInKey, const QKeySequence& markOutKey,
                            const QKeySequence& stepBack, const QKeySequence& stepForward, const QKeySequence& insert,
                            const QKeySequence& overwrite) {
    playKey = play;
    inKey = markInKey;
    outKey = markOutKey;
    backKey = stepBack;
    forwardKey = stepForward;
    insertKey = insert;
    overwriteKey = overwrite;
    const auto withKey = [](const QString& text, const QKeySequence& key) {
        return key.isEmpty() ? text : QString("%1 (%2)").arg(text, key.toString(QKeySequence::NativeText));
    };
    if (auto* button = findChild<QToolButton*>("sourceMarkIn")) button->setToolTip(withKey("Mark In", inKey));
    if (auto* button = findChild<QToolButton*>("sourceMarkOut")) button->setToolTip(withKey("Mark Out", outKey));
    playButton->setToolTip(withKey("Play / Pause the source", playKey));
    insertButton->setToolTip(withKey("Insert In to Out at the timeline playhead (later clips move right)", insertKey));
    overwriteButton->setToolTip(withKey("Overwrite the timeline from the playhead with In to Out", overwriteKey));
}

int SourceMonitor::keyAction(const QKeyEvent* event) const {
    const QKeySequence pressed(event->keyCombination());
    const QKeySequence keys[] = {playKey, inKey, outKey, backKey, forwardKey, insertKey, overwriteKey};
    for (int i = 0; i < 7; ++i) {
        if (!keys[i].isEmpty() && keys[i].matches(pressed) == QKeySequence::ExactMatch) return i;
    }
    return -1;
}

bool SourceMonitor::event(QEvent* event) {
    // While the monitor has focus its keys beat the window's shortcuts
    // (I and O mark the source, Space plays it, "," inserts).
    if (event->type() == QEvent::ShortcutOverride && hasMedia()) {
        if (keyAction(static_cast<QKeyEvent*>(event)) >= 0) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

void SourceMonitor::keyPressEvent(QKeyEvent* event) {
    switch (hasMedia() ? keyAction(event) : -1) {
    case 0: togglePlayback(); break;
    case 1: setMarkIn(playhead); break;
    case 2: setMarkOut(playhead + frameStep()); break;
    case 3: step(-1); break;
    case 4: step(1); break;
    case 5: emit insertRequested(); break;
    case 6: emit overwriteRequested(); break;
    default: QWidget::keyPressEvent(event); return;
    }
    event->accept();
}

void SourceMonitor::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    // A larger monitor wants a sharper picture.
    if (hasMedia() && !image.isNull() && (view->width() > image.width() * 1.25 || view->height() > image.height() * 1.25)) {
        refreshFrame();
    }
}

void SourceMonitor::refreshFrame() {
    if (!hasMedia()) {
        image = QImage();
        view->setImage(image, "Double-click a clip in the Project panel to open it here.\n\nMark In (I) and Out (O), then "
                              "Insert (,) or Overwrite (.) it into the sequence at the playhead.");
        bar->update();
        return;
    }
    const QSize want = view->size().expandedTo(QSize(320, 180)) * devicePixelRatioF();
    QImage picture = frameProvider ? frameProvider(media, playhead, want) : QImage();
    if (!picture.isNull()) image = picture;
    view->setImage(image, "No picture at this time.");
    bar->update();
}

void SourceMonitor::updateLabels() {
    if (!hasMedia()) {
        timecode->clear();
        rangeLabel->clear();
        bar->update();
        return;
    }
    timecode->setText(QString("%1 / %2").arg(Timecode::format(playhead, rate, timecodeStyle),
                                             Timecode::format(length, rate, timecodeStyle)));
    const bool marked = inPoint >= 0.0 || outPoint >= 0.0;
    rangeLabel->setText(QString("%1%2%3").arg(marked ? "In-Out " : "Clip ",
                                              Timecode::format(rangeEnd() - rangeStart(), rate, timecodeStyle),
                                              audio ? "  A+V" : "  V"));
    bar->update();
}
