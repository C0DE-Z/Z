#include "ui/components/sourcemonitor.h"
#include "ui/thememanager.h"

#include "core/timecode.h"
#include "ui/vector_icons.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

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
        setAccessibleDescription(image.isNull() ? placeholder : QString());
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
        const auto& colors = ThemeManager::instance().palette();
        painter.fillRect(track, colors.lineStrong);
        if (monitor->duration() <= 0.0) return;
        // In to Out.
        if (monitor->markIn() >= 0.0 || monitor->markOut() >= 0.0) {
            const int x0 = xAt(monitor->rangeStart());
            const int x1 = xAt(monitor->rangeEnd());
            auto fill = colors.accent;
            fill.setAlpha(110);
            painter.fillRect(QRect(x0, track.top() - 2, std::max(1, x1 - x0), track.height() + 4), fill);
            painter.setPen(QPen(colors.accent, 2));
            if (monitor->markIn() >= 0.0) painter.drawLine(x0, 2, x0, height() - 3);
            if (monitor->markOut() >= 0.0) painter.drawLine(x1, 2, x1, height() - 3);
        }
        // Playhead.
        const int x = xAt(monitor->position());
        painter.setPen(Qt::NoPen);
        painter.setBrush(colors.ink);
        const QPointF head[3] = {QPointF(x - 5, 1), QPointF(x + 5, 1), QPointF(x, 8)};
        painter.drawPolygon(head, 3);
        painter.fillRect(QRect(x, 6, 1, height() - 8), colors.ink);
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

namespace {

QToolButton* transportButton(QWidget* parent, const QString& name, const QString& text, const QString& tip) {
    auto* button = new QToolButton(parent);
    button->setObjectName(name);
    button->setText(text);
    button->setToolTip(tip);
    button->setAutoRaise(true);
    button->setMinimumSize(28, 24);
    button->setProperty("zRole", "icon");
    button->setFocusPolicy(Qt::StrongFocus);
    button->setAccessibleName(tip);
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
    title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    title->setTextFormat(Qt::PlainText);
    title->setObjectName("sourceMonitorTitle");
    title->setProperty("zRole", "heading");
    layout->addWidget(title);

    view = new FrameView(this);
    layout->addWidget(view, 1);

    bar = new ScrubBar(this);
    layout->addWidget(bar);

    auto* times = new QVBoxLayout();
    times->setSpacing(1);
    timecode = new QLabel(this);
    timecode->setObjectName("sourceMonitorTimecode");
    timecode->setProperty("zRole", "value");
    rangeLabel = new QLabel(this);
    rangeLabel->setObjectName("sourceMonitorRange");
    rangeLabel->setProperty("zRole", "meta");
    timecode->setAlignment(Qt::AlignCenter);
    rangeLabel->setAlignment(Qt::AlignCenter);
    times->addWidget(timecode);
    times->addWidget(rangeLabel);
    layout->addLayout(times);

    auto* transport = new QHBoxLayout();
    transport->setSpacing(2);
    auto iconButton = [this](const QString& name, VectorIcon::Type icon, const QString& tip) {
        auto* button = transportButton(this, name, {}, tip);
        button->setIconSize(QSize(UiMetrics::icon, UiMetrics::icon));
        button->setIcon(VectorIcon::create(icon));
        return button;
    };
    using VectorIcon::Type;
    auto* markInButton = iconButton("sourceMarkIn", Type::MarkIn, "Mark In");
    auto* markOutButton = iconButton("sourceMarkOut", Type::MarkOut, "Mark Out");
    auto* clearButton = iconButton("sourceClearMarks", Type::Clear, "Clear In and Out");
    auto* backButton = iconButton("sourceStepBack", Type::StepBackward, "Step back one frame");
    playButton = iconButton("sourcePlay", Type::Play, "Play or pause the source");
    auto* forwardButton = iconButton("sourceStepForward", Type::StepForward, "Step forward one frame");
    insertButton = transportButton(this, "sourceInsert", "Insert", "Insert In to Out at the timeline playhead (later clips move right)");
    overwriteButton = transportButton(this, "sourceOverwrite", "Overwrite", "Overwrite the timeline from the playhead with In to Out");
    connect(markInButton, &QToolButton::clicked, this, [this] { setMarkIn(playhead); });
    // Out includes the frame under the playhead.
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
    layout->addLayout(transport);
    auto* edits = new QHBoxLayout();
    for (auto* edit : {insertButton, overwriteButton}) {
        edit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        edits->addWidget(edit);
    }
    layout->addLayout(edits);

    reader.setMaxThreadCount(1);
    playTimer.setTimerType(Qt::PreciseTimer);
    connect(&playTimer, &QTimer::timeout, this, &SourceMonitor::onPlayTick);
    setMedia(std::string(), QString(), 0.0, 30.0, -1.0, -1.0, false);
}

SourceMonitor::~SourceMonitor() {
    ++generation;
    reader.clear();
    reader.waitForDone();
}

void SourceMonitor::setMedia(const std::string& id, const QString& mediaName, double mediaDuration, double mediaFps,
                             double markInTime, double markOutTime, bool hasAudio, FrameProvider provider) {
    if (isPlaying()) togglePlayback();
    frameProvider = std::move(provider);
    image = {};
    view->setImage(image, "Loading source…");
    media = id;
    name = mediaName;
    length = std::isfinite(mediaDuration) ? std::max(0.0, mediaDuration) : 0.0;
    rate = mediaFps > 0.0 && std::isfinite(mediaFps) ? mediaFps : 30.0;
    audio = hasAudio;
    inPoint = markInTime >= 0.0 && markInTime <= length ? markInTime : -1.0;
    outPoint = markOutTime >= 0.0 && markOutTime <= length + 1e-9 && (inPoint < 0.0 || markOutTime > inPoint) ? markOutTime : -1.0;
    playhead = inPoint >= 0.0 ? inPoint : 0.0;
    for (auto* button : findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly)) {
        button->setEnabled(hasMedia());
    }
    bar->setEnabled(hasMedia());
    title->setToolTip(name);
    title->setAccessibleName(hasMedia() ? name : "No source selected");
    updateTitle();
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
    seek(time, false);
}

void SourceMonitor::seek(double time, bool clockTick) {
    if (!hasMedia()) return;
    // The last frame starts one frame before the end.
    const double last = std::max(0.0, length - frameStep());
    const double clamped = std::clamp(std::isfinite(time) ? time : 0.0, 0.0, last);
    if (std::abs(clamped - playhead) < 1e-9 && !image.isNull()) return;
    playhead = clamped;
    // Clock ticks coalesce behind a slow decode. Explicit seeks supersede it.
    if (!clockTick || !frameBusy) refreshFrame();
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
        playButton->setIcon(VectorIcon::create(VectorIcon::Type::Play));
        playButton->setAccessibleName("Play source");
        return;
    }
    if (!hasMedia()) return;
    if (playhead >= length - frameStep() * 1.5) setPosition(rangeStart());
    playFrom = playhead;
    playClock.start();
    audioActive = audio && audioStart && audioStart(playhead);
    playTimer.start(static_cast<int>(std::max(4.0, 1000.0 / rate / 2.0)));
    playButton->setIcon(VectorIcon::create(VectorIcon::Type::Pause));
    playButton->setAccessibleName("Pause source");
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
    if (std::abs(frame - playhead) > 1e-9) seek(frame, true);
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
    // Source shortcuts override window actions while the monitor has focus.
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
    updateTitle();
    // A larger monitor wants a sharper picture.
    if (hasMedia() && !image.isNull() && (view->width() > image.width() * 1.25 || view->height() > image.height() * 1.25)) {
        refreshFrame();
    }
}

void SourceMonitor::refreshFrame() {
    const quint64 ticket = ++generation;
    reader.clear();
    frameBusy = false;
    if (!hasMedia()) {
        image = QImage();
        view->setImage(image, "Open a clip from Project, then mark In and Out to insert a range.");
        bar->update();
        return;
    }
    const QSize want = view->size().expandedTo(QSize(320, 180)) * devicePixelRatioF();
    frameBusy = true;
    reader.start([this, ticket, want, time = playhead, provider = frameProvider] {
        const auto cancelled = [this, ticket] { return generation.load() != ticket; };
        if (cancelled()) return;
        const QImage result = provider ? provider(time, want, cancelled) : QImage();
        if (cancelled()) return;
        QMetaObject::invokeMethod(this, [this, ticket, time, result] {
            if (generation.load() != ticket) return;
            frameBusy = false;
            const bool advanced = std::abs(playhead - time) > 1e-9;
            if (!advanced || isPlaying()) {
                image = result;
                view->setImage(image, "No picture at this time. Try another frame or check the source file.");
            }
            if (advanced) refreshFrame();
        }, Qt::QueuedConnection);
    });
    bar->update();
}

void SourceMonitor::updateTitle() {
    const auto fullTitle = hasMedia() ? name : QString("No source selected");
    title->setText(title->fontMetrics().elidedText(fullTitle, Qt::ElideMiddle, qMax(0, width() - 14)));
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
