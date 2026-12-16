#include "ui/components/audiomixerpanel.h"

#include "core/labels.h"
#include "core/project.h"
#include "ui/labelui.h"

#include <QDateTime>
#include <QDial>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

// A vertical peak meter of one or two channels, with the timeline's
// ballistics: instant attack, 20 dB/s release, a 1.5 s peak hold and a clip
// indicator that stays lit until clicked.
class MixerMeter : public QWidget {
public:
    MixerMeter(int channels, QWidget* parent) : QWidget(parent), channels(static_cast<size_t>(std::max(1, channels))) {
        setObjectName("mixerMeter");
        setFixedWidth(channels == 1 ? 8 : 15);
        setMinimumHeight(60);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        setToolTip("Peak level, \xE2\x88\x92" "60 to 0 dBFS. Click to reset the clip indicator.");
    }

    // Peaks since the previous call (linear), one per channel.
    void push(const float* peaks, qint64 nowMs, bool clipped = false) {
        const double dt = lastMs > 0 ? std::clamp((nowMs - lastMs) / 1000.0, 0.0, 0.5) : 0.033;
        lastMs = nowMs;
        const float release = static_cast<float>(std::pow(10.0, -dt)); // 20 dB per second
        bool active = false;
        for (size_t c = 0; c < channels.size(); ++c) {
            Channel& meter = channels[c];
            const float peak = std::max(0.0f, peaks[c]);
            meter.level = std::max(peak, meter.level * release);
            if (peak >= meter.hold) {
                meter.hold = peak;
                meter.holdUntil = nowMs + 1500;
            } else if (nowMs > meter.holdUntil) {
                meter.hold = std::max(meter.level, meter.hold * release);
            }
            // `clipped` (a master sample hit full scale) lights both master channels.
            if (peak >= 1.0f || (clipped && channels.size() > 1)) meter.clip = true;
            if (meter.level < 1e-5f) meter.level = 0.0f;
            if (meter.hold < 1e-5f) meter.hold = 0.0f;
            active = active || meter.level > 0.0f || meter.hold > 0.0f;
        }
        if (active || wasActive) update();
        wasActive = active;
    }

    float level(int channel) const {
        return channel >= 0 && channel < static_cast<int>(channels.size()) ? channels[static_cast<size_t>(channel)].level : 0.0f;
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        const auto fraction = [](float level) {
            if (level <= 0.0f) return 0.0;
            return std::clamp((20.0 * std::log10(level) + 60.0) / 60.0, 0.0, 1.0);
        };
        const int count = static_cast<int>(channels.size());
        const int gap = 1;
        const int columnWidth = std::max(2, (width() - gap * (count - 1)) / count);
        const QColor green(80, 200, 120);
        const QColor amber(232, 180, 60);
        const QColor red(235, 70, 70);
        for (int c = 0; c < count; ++c) {
            const Channel& meter = channels[static_cast<size_t>(c)];
            const QRect rect(c * (columnWidth + gap), 0, columnWidth, height());
            painter.fillRect(rect, QColor(8, 8, 10));
            const QRect bars = rect.adjusted(0, 4, 0, 0);
            // Scale marks every 6 dB (0 dB at the top).
            for (int db = -6; db > -60; db -= 6) {
                const int y = bars.bottom() - static_cast<int>(std::round((db + 60.0) / 60.0 * (bars.height() - 1)));
                painter.fillRect(QRect(bars.left(), y, bars.width(), 1), QColor(36, 36, 42));
            }
            const double f = fraction(meter.level);
            const double dbLevel = meter.level > 0.0f ? 20.0 * std::log10(meter.level) : -100.0;
            const QColor bar = dbLevel > -3.0 ? red : (dbLevel > -12.0 ? amber : green);
            const int h = static_cast<int>(std::round(f * bars.height()));
            if (h > 0) painter.fillRect(QRect(bars.left(), bars.bottom() - h + 1, bars.width(), h), bar);
            const double hold = fraction(meter.hold);
            if (hold > 0.0) {
                const int y = bars.bottom() - static_cast<int>(std::round(hold * (bars.height() - 1)));
                painter.fillRect(QRect(bars.left(), y, bars.width(), 1), QColor(235, 235, 240, 220));
            }
            painter.fillRect(QRect(rect.left(), rect.top(), rect.width(), 3), meter.clip ? red : QColor(40, 20, 22));
        }
    }

    void mousePressEvent(QMouseEvent* event) override {
        for (Channel& meter : channels) meter.clip = false;
        update();
        event->accept();
    }

private:
    struct Channel {
        float level = 0.0f;
        float hold = 0.0f;
        qint64 holdUntil = 0;
        bool clip = false;
    };
    std::vector<Channel> channels;
    qint64 lastMs = 0;
    bool wasActive = true;
};

namespace {

// Pan as Premiere shows it: L100 … C … R100 (also accepts -100 … 100).
class PanSpinBox : public QSpinBox {
public:
    using QSpinBox::QSpinBox;

protected:
    QString textFromValue(int value) const override {
        if (value == 0) return QStringLiteral("C");
        return QString("%1%2").arg(value < 0 ? "L" : "R").arg(std::abs(value));
    }

    int valueFromText(const QString& text) const override {
        const QString t = text.trimmed().toUpper();
        if (t.isEmpty() || t == "C") return 0;
        bool ok = false;
        if (t.startsWith('L') || t.startsWith('R')) {
            const int amount = t.mid(1).toInt(&ok);
            return ok ? (t.startsWith('L') ? -amount : amount) : 0;
        }
        const int value = t.toInt(&ok);
        return ok ? value : 0;
    }

    QValidator::State validate(QString& text, int&) const override {
        static const QRegularExpression pattern(QStringLiteral("^\\s*([LlRr]\\d{0,3}|[Cc]|-?\\d{0,3})\\s*$"));
        if (!pattern.match(text).hasMatch()) return QValidator::Invalid;
        const QString t = text.trimmed();
        if (t.isEmpty() || t == "-" || t.compare("L", Qt::CaseInsensitive) == 0 || t.compare("R", Qt::CaseInsensitive) == 0) {
            return QValidator::Intermediate;
        }
        const int value = valueFromText(t);
        return value >= minimum() && value <= maximum() ? QValidator::Acceptable : QValidator::Intermediate;
    }
};

const QString kMinusInfinity = QString::fromUtf8("\xE2\x88\x92\xE2\x88\x9E"); // −∞

QDoubleSpinBox* makeDbBox(QWidget* parent, const QString& name) {
    auto* box = new QDoubleSpinBox(parent);
    box->setObjectName(name);
    box->setRange(AudioMixerPanel::kMinDbTenths / 10.0, AudioMixerPanel::kMaxDbTenths / 10.0);
    box->setDecimals(1);
    box->setSingleStep(0.5);
    box->setSpecialValueText(kMinusInfinity);
    box->setButtonSymbols(QAbstractSpinBox::NoButtons);
    box->setAlignment(Qt::AlignCenter);
    box->setKeyboardTracking(false);
    box->setToolTip("Volume in dB. Type a value, or use the wheel / arrow keys.");
    box->setFixedWidth(54);
    return box;
}

QSlider* makeFader(QWidget* parent, const QString& name) {
    auto* fader = new QSlider(Qt::Vertical, parent);
    fader->setObjectName(name);
    fader->setRange(AudioMixerPanel::kMinDbTenths, AudioMixerPanel::kMaxDbTenths);
    fader->setSingleStep(5);  // 0.5 dB
    fader->setPageStep(30);   // 3 dB
    fader->setTickPosition(QSlider::TicksLeft);
    fader->setTickInterval(60); // every 6 dB
    fader->setMinimumHeight(60);
    fader->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    fader->setToolTip("Volume, \xE2\x88\x92\xE2\x88\x9E to +12 dB. Double-click for 0 dB. One undo step per drag.");
    return fader;
}

} // namespace

double AudioMixerPanel::gainFromTenths(int tenths) {
    if (tenths <= kMinDbTenths) return 0.0;
    return std::pow(10.0, std::min(tenths, kMaxDbTenths) / 200.0);
}

int AudioMixerPanel::tenthsFromGain(double gain) {
    if (!(gain > 0.0)) return kMinDbTenths;
    const long tenths = std::lround(200.0 * std::log10(gain));
    return static_cast<int>(std::clamp<long>(tenths, kMinDbTenths, kMaxDbTenths));
}

AudioMixerPanel::AudioMixerPanel(QWidget* parent) : QWidget(parent) {
    setObjectName("audioMixerPanel");
    setStyleSheet(
        "QFrame#mixerStrip, QFrame#mixerMasterStrip { background: #1A1A1F; border: 1px solid #26262C; border-radius: 4px; }"
        "QToolButton#mixerMute, QToolButton#mixerSolo { min-width: 22px; max-width: 22px; min-height: 18px; padding: 0;"
        " border: 1px solid #3A3A42; border-radius: 3px; background: #24242A; color: #C8C8D0; font-weight: bold; }"
        "QToolButton#mixerMute:checked { background: #E8B43C; color: #141414; border-color: #E8B43C; }"
        "QToolButton#mixerSolo:checked { background: #51B858; color: #141414; border-color: #51B858; }"
        "QToolButton#mixerEffects { border: 1px solid #3A3A42; border-radius: 3px; background: #24242A; color: #C8C8D0; padding: 0 4px; }"
        "QToolButton#mixerEffects[active=\"true\"] { background: #3B2440; color: #FFB8D2; border-color: #FF4F91; }"
        "QToolButton#mixerTrackName { border: none; color: #E6E6EC; padding: 0 2px; }"
        "QToolButton#mixerTrackName:hover { color: #FFB8D2; }");

    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(4);

    scroll = new QScrollArea(this);
    scroll->setObjectName("mixerScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    stripHost = new QWidget(scroll);
    stripLayout = new QHBoxLayout(stripHost);
    stripLayout->setContentsMargins(0, 0, 0, 0);
    stripLayout->setSpacing(3);
    emptyNote = new QLabel("No audio tracks.\nAdd an audio track to mix it here.", stripHost);
    emptyNote->setAlignment(Qt::AlignCenter);
    emptyNote->setStyleSheet("color: #8A8A94;");
    emptyNote->setWordWrap(true);
    stripLayout->addWidget(emptyNote, 1);
    scroll->setWidget(stripHost);
    root->addWidget(scroll, 1);
    root->addWidget(makeMasterStrip());

    gestureTimer = new QTimer(this);
    gestureTimer->setSingleShot(true);
    gestureTimer->setInterval(600);
    connect(gestureTimer, &QTimer::timeout, this, &AudioMixerPanel::finishGestureWhenIdle);

    refresh();
}

QWidget* AudioMixerPanel::makeMasterStrip() {
    auto* strip = new QFrame(this);
    strip->setObjectName("mixerMasterStrip");
    strip->setFixedWidth(86);
    auto* layout = new QVBoxLayout(strip);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);
    auto* bar = new QLabel(strip);
    bar->setFixedHeight(4);
    bar->setStyleSheet("background: #FF4F91; border-radius: 2px;");
    layout->addWidget(bar);
    auto* title = new QLabel("Master", strip);
    title->setAlignment(Qt::AlignCenter);
    title->setStyleSheet("color: #FFB8D2; font-weight: bold;");
    title->setToolTip("The mix of all tracks, after the master volume (what playback and export output).");
    layout->addWidget(title);
    auto* stereo = new QLabel("Stereo", strip);
    stereo->setAlignment(Qt::AlignCenter);
    stereo->setStyleSheet("color: #8A8A94;");
    layout->addWidget(stereo);

    auto* faderRow = new QHBoxLayout();
    faderRow->setSpacing(3);
    masterFaderSlider = makeFader(strip, "mixerMasterVolume");
    masterFaderSlider->installEventFilter(this);
    masterMeter = new MixerMeter(2, strip);
    faderRow->addStretch();
    faderRow->addWidget(masterFaderSlider);
    faderRow->addWidget(masterMeter);
    faderRow->addStretch();
    layout->addLayout(faderRow, 1);

    masterDbValue = makeDbBox(strip, "mixerMasterDb");
    layout->addWidget(masterDbValue, 0, Qt::AlignHCenter);

    masterEffects = new QToolButton(strip);
    masterEffects->setObjectName("mixerEffects");
    masterEffects->setText("FX");
    masterEffects->setToolTip("Audio effects on the master (before the master fader): e.g. a Hard Limiter.");
    layout->addWidget(masterEffects, 0, Qt::AlignHCenter);
    connect(masterEffects, &QToolButton::clicked, this, [this]() { emit effectsRequested(-1); });

    auto* measure = new QToolButton(strip);
    measure->setObjectName("mixerMeasureLoudness");
    measure->setText("LUFS");
    measure->setToolTip("Measure the loudness of the sequence (In to Out when marked): integrated loudness, "
                        "loudness range, maximum short-term and sample peak (ITU-R BS.1770 / EBU R128).");
    layout->addWidget(measure, 0, Qt::AlignHCenter);
    connect(measure, &QToolButton::clicked, this, &AudioMixerPanel::loudnessRequested);
    loudnessLabel = new QLabel(strip);
    loudnessLabel->setObjectName("mixerLoudness");
    loudnessLabel->setAlignment(Qt::AlignCenter);
    loudnessLabel->setWordWrap(true);
    loudnessLabel->setStyleSheet("color: #C8C8D0; font-size: 10px;");
    loudnessLabel->setText(QString::fromUtf8("â")); // —
    layout->addWidget(loudnessLabel);

    connect(masterFaderSlider, &QSlider::valueChanged, this, [this](int tenths) { applyMasterVolume(tenths); });
    connect(masterFaderSlider, &QSlider::sliderReleased, this, &AudioMixerPanel::finishGesture);
    connect(masterDbValue, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double db) {
        applyMasterVolume(static_cast<int>(std::lround(db * 10.0)));
    });
    return strip;
}

AudioMixerPanel::Strip AudioMixerPanel::makeStrip(int trackIndex) {
    Strip strip;
    strip.trackIndex = trackIndex;
    auto* widget = new QFrame(stripHost);
    widget->setObjectName("mixerStrip");
    widget->setFixedWidth(78);
    strip.widget = widget;
    auto* layout = new QVBoxLayout(widget);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    strip.colorBar = new QLabel(widget);
    strip.colorBar->setFixedHeight(4);
    layout->addWidget(strip.colorBar);
    strip.name = new QToolButton(widget);
    strip.name->setObjectName("mixerTrackName");
    strip.name->setAutoRaise(true);
    strip.name->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    layout->addWidget(strip.name);

    strip.pan = new QDial(widget);
    strip.pan->setObjectName("mixerPan");
    strip.pan->setRange(-100, 100);
    strip.pan->setNotchesVisible(true);
    strip.pan->setNotchTarget(10.0);
    strip.pan->setWrapping(false);
    strip.pan->setSingleStep(1);
    strip.pan->setPageStep(10);
    strip.pan->setFixedSize(38, 38);
    strip.pan->setToolTip("Pan (balance): L100 to R100. Drag up or right to turn right (Shift: fine), "
                          "use the wheel, or double-click to centre.");
    strip.pan->installEventFilter(this);
    layout->addWidget(strip.pan, 0, Qt::AlignHCenter);
    strip.panValue = new PanSpinBox(widget);
    strip.panValue->setObjectName("mixerPanValue");
    strip.panValue->setRange(-100, 100);
    strip.panValue->setButtonSymbols(QAbstractSpinBox::NoButtons);
    strip.panValue->setAlignment(Qt::AlignCenter);
    strip.panValue->setKeyboardTracking(false);
    strip.panValue->setFixedWidth(46);
    strip.panValue->setToolTip("Pan: type L50, C or R50 (or -50 … 50).");
    layout->addWidget(strip.panValue, 0, Qt::AlignHCenter);

    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(4);
    strip.mute = new QToolButton(widget);
    strip.mute->setObjectName("mixerMute");
    strip.mute->setText("M");
    strip.mute->setCheckable(true);
    strip.mute->setToolTip("Mute this track (playback and export).");
    strip.solo = new QToolButton(widget);
    strip.solo->setObjectName("mixerSolo");
    strip.solo->setText("S");
    strip.solo->setCheckable(true);
    strip.solo->setToolTip("Solo: while any track is soloed, only soloed tracks are heard.");
    buttons->addStretch();
    buttons->addWidget(strip.mute);
    buttons->addWidget(strip.solo);
    buttons->addStretch();
    layout->addLayout(buttons);
    strip.effects = new QToolButton(widget);
    strip.effects->setObjectName("mixerEffects");
    strip.effects->setText("FX");
    strip.effects->setToolTip("Audio effects on this track (EQ, filters, compressor, limiter, delay).");
    layout->addWidget(strip.effects, 0, Qt::AlignHCenter);

    auto* faderRow = new QHBoxLayout();
    faderRow->setSpacing(3);
    strip.fader = makeFader(widget, "mixerVolume");
    strip.fader->installEventFilter(this);
    strip.meter = new MixerMeter(1, widget);
    faderRow->addStretch();
    faderRow->addWidget(strip.fader);
    faderRow->addWidget(strip.meter);
    faderRow->addStretch();
    layout->addLayout(faderRow, 1);

    strip.dbValue = makeDbBox(widget, "mixerDb");
    layout->addWidget(strip.dbValue, 0, Qt::AlignHCenter);

    // Track indices can shift without a rebuild (a video track added above):
    // the strip's current track is looked up when a control is used.
    const auto trackOf = [this, widget]() {
        for (const Strip& s : strips) {
            if (s.widget == widget) return s.trackIndex;
        }
        return -1;
    };
    connect(strip.name, &QToolButton::clicked, this, [this, trackOf]() {
        const int index = trackOf();
        if (index >= 0) emit trackSelected(index);
    });
    connect(strip.mute, &QToolButton::clicked, this, [this, trackOf]() {
        const int index = trackOf();
        if (index >= 0) emit trackToggleRequested(index, "mute");
    });
    connect(strip.solo, &QToolButton::clicked, this, [this, trackOf]() {
        const int index = trackOf();
        if (index >= 0) emit trackToggleRequested(index, "solo");
    });
    connect(strip.effects, &QToolButton::clicked, this, [this, trackOf]() {
        const int index = trackOf();
        if (index >= 0) emit effectsRequested(index);
    });
    connect(strip.pan, &QDial::valueChanged, this, [this, trackOf](int value) { applyTrackPan(trackOf(), value); });
    connect(strip.pan, &QDial::sliderReleased, this, &AudioMixerPanel::finishGesture);
    connect(strip.panValue, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, trackOf](int value) {
        applyTrackPan(trackOf(), value);
    });
    connect(strip.fader, &QSlider::valueChanged, this, [this, trackOf](int tenths) { applyTrackVolume(trackOf(), tenths); });
    connect(strip.fader, &QSlider::sliderReleased, this, &AudioMixerPanel::finishGesture);
    connect(strip.dbValue, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, trackOf](double db) {
        applyTrackVolume(trackOf(), static_cast<int>(std::lround(db * 10.0)));
    });
    return strip;
}

void AudioMixerPanel::rebuild(const std::vector<int>& trackIndices) {
    dialDragging = nullptr;
    for (Strip& strip : strips) {
        stripLayout->removeWidget(strip.widget);
        strip.widget->hide();
        strip.widget->deleteLater();
    }
    strips.clear();
    // The trailing stretch (if any) goes too; the note stays first.
    for (int i = stripLayout->count() - 1; i >= 0; --i) {
        QLayoutItem* item = stripLayout->itemAt(i);
        if (item && item->spacerItem()) delete stripLayout->takeAt(i);
    }
    for (int index : trackIndices) {
        strips.push_back(makeStrip(index));
        stripLayout->addWidget(strips.back().widget);
    }
    stripLayout->addStretch();
    emptyNote->setVisible(strips.empty());
    for (Strip& strip : strips) updateStrip(strip);
}

void AudioMixerPanel::updateStrip(Strip& strip) {
    const auto& tracks = Project::instance().getTracks();
    if (strip.trackIndex < 0 || strip.trackIndex >= static_cast<int>(tracks.size())) return;
    const TimelineTrack& track = tracks[static_cast<size_t>(strip.trackIndex)];
    const QColor color = LabelUi::color(track.color, track.type == TimelineTrackType::Audio ? Labels::kDefaultAudio
                                                                                           : Labels::kDefaultVideo);
    strip.colorBar->setStyleSheet(QString("background: %1; border-radius: 2px;").arg(color.name()));
    const QString name = QString::fromStdString(track.name);
    strip.name->setText(strip.name->fontMetrics().elidedText(name, Qt::ElideRight, 64));
    strip.name->setToolTip(QString("%1\nClick to select the track.").arg(name));

    const int pan = static_cast<int>(std::lround(std::clamp(track.pan, -1.0, 1.0) * 100.0));
    if (!strip.pan->isSliderDown()) {
        const QSignalBlocker blocker(strip.pan);
        strip.pan->setValue(pan);
    }
    if (!strip.panValue->hasFocus()) {
        const QSignalBlocker blocker(strip.panValue);
        strip.panValue->setValue(pan);
    }
    {
        const QSignalBlocker muteBlocker(strip.mute);
        const QSignalBlocker soloBlocker(strip.solo);
        strip.mute->setChecked(track.muted);
        strip.solo->setChecked(track.solo);
    }
    const int tenths = tenthsFromGain(track.volume);
    if (!strip.fader->isSliderDown()) {
        const QSignalBlocker blocker(strip.fader);
        strip.fader->setValue(tenths);
    }
    if (!strip.dbValue->hasFocus()) {
        const QSignalBlocker blocker(strip.dbValue);
        strip.dbValue->setValue(tenths / 10.0);
    }
    strip.widget->setToolTip(track.muted ? QString("%1 is muted.").arg(name) : QString());
    const auto enabledCount = std::count_if(track.audioEffects.begin(), track.audioEffects.end(),
                                            [](const AudioEffect& effect) { return effect.enabled; });
    strip.effects->setText(track.audioEffects.empty() ? QString("FX") : QString("FX %1").arg(track.audioEffects.size()));
    strip.effects->setProperty("active", enabledCount > 0);
    strip.effects->style()->unpolish(strip.effects);
    strip.effects->style()->polish(strip.effects);
}

void AudioMixerPanel::refresh() {
    const auto& tracks = Project::instance().getTracks();
    // The tracks that carry sound (AudioTimeline::build): audio tracks, or
    // the video tracks of an older project that has none.
    const bool dedicatedAudio = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& track) {
        return track.type == TimelineTrackType::Audio;
    });
    std::vector<int> indices;
    std::vector<int> ids;
    for (size_t i = 0; i < tracks.size(); ++i) {
        const bool carries = dedicatedAudio ? tracks[i].type == TimelineTrackType::Audio
                                            : tracks[i].type == TimelineTrackType::Video;
        if (!carries) continue;
        indices.push_back(static_cast<int>(i));
        ids.push_back(tracks[i].id);
    }
    if (ids != shownTrackIds || indices.size() != strips.size()) {
        finishGesture();
        shownTrackIds = ids;
        rebuild(indices);
    } else {
        for (size_t k = 0; k < strips.size(); ++k) {
            strips[k].trackIndex = indices[k];
            updateStrip(strips[k]);
        }
    }
    const auto& masterFx = Project::instance().masterAudioEffects();
    masterEffects->setText(masterFx.empty() ? QString("FX") : QString("FX %1").arg(masterFx.size()));
    masterEffects->setProperty("active", std::any_of(masterFx.begin(), masterFx.end(), [](const AudioEffect& e) { return e.enabled; }));
    masterEffects->style()->unpolish(masterEffects);
    masterEffects->style()->polish(masterEffects);
    const int master = tenthsFromGain(Project::instance().getMasterVolume());
    if (!masterFaderSlider->isSliderDown()) {
        const QSignalBlocker blocker(masterFaderSlider);
        masterFaderSlider->setValue(master);
    }
    if (!masterDbValue->hasFocus()) {
        const QSignalBlocker blocker(masterDbValue);
        masterDbValue->setValue(master / 10.0);
    }
}

const AudioMixerPanel::Strip* AudioMixerPanel::stripFor(int trackIndex) const {
    for (const Strip& strip : strips) {
        if (strip.trackIndex == trackIndex) return &strip;
    }
    return nullptr;
}

QSlider* AudioMixerPanel::volumeFader(int trackIndex) const {
    const Strip* strip = stripFor(trackIndex);
    return strip ? strip->fader : nullptr;
}

QDial* AudioMixerPanel::panKnob(int trackIndex) const {
    const Strip* strip = stripFor(trackIndex);
    return strip ? strip->pan : nullptr;
}

QToolButton* AudioMixerPanel::muteButton(int trackIndex) const {
    const Strip* strip = stripFor(trackIndex);
    return strip ? strip->mute : nullptr;
}

QToolButton* AudioMixerPanel::soloButton(int trackIndex) const {
    const Strip* strip = stripFor(trackIndex);
    return strip ? strip->solo : nullptr;
}

QToolButton* AudioMixerPanel::effectsButton(int trackIndex) const {
    if (trackIndex < 0) return masterEffects;
    const Strip* strip = stripFor(trackIndex);
    return strip ? strip->effects : nullptr;
}

void AudioMixerPanel::setMeterLevels(const std::array<float, 32>& trackPeaks, float masterLeft, float masterRight,
                                     bool clipped) {
    if (!isVisible()) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (Strip& strip : strips) {
        const float peak = strip.trackIndex >= 0 && strip.trackIndex < static_cast<int>(trackPeaks.size())
            ? trackPeaks[static_cast<size_t>(strip.trackIndex)] : 0.0f;
        strip.meter->push(&peak, now);
    }
    const float master[2] = {masterLeft, masterRight};
    masterMeter->push(master, now, clipped);
}

void AudioMixerPanel::setLoudnessReadout(const QString& text, const QString& details) {
    loudnessLabel->setText(text);
    loudnessLabel->setToolTip(details);
}

QString AudioMixerPanel::loudnessReadout() const {
    return loudnessLabel->text();
}

void AudioMixerPanel::beginGesture(const QObject* control, const QString& description) {
    if (gestureActive && gestureControl != control) finishGesture();
    if (!gestureActive) {
        gestureActive = true;
        gestureControl = control;
        emit editStarted(description);
    }
    gestureTimer->start();
}

void AudioMixerPanel::finishGestureWhenIdle() {
    bool dragging = masterFaderSlider->isSliderDown();
    for (const Strip& strip : strips) dragging = dragging || strip.fader->isSliderDown() || strip.pan->isSliderDown();
    if (dragging) {
        gestureTimer->start();
        return;
    }
    finishGesture();
}

void AudioMixerPanel::finishGesture() {
    gestureTimer->stop();
    if (!gestureActive) return;
    gestureActive = false;
    gestureControl = nullptr;
    emit editFinished();
}

void AudioMixerPanel::applyTrackVolume(int trackIndex, int tenths) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return;
    const Strip* strip = stripFor(trackIndex);
    tenths = std::clamp(tenths, kMinDbTenths, kMaxDbTenths);
    const double gain = gainFromTenths(tenths);
    if (strip) {
        const QSignalBlocker faderBlocker(strip->fader);
        const QSignalBlocker boxBlocker(strip->dbValue);
        if (strip->fader->value() != tenths) strip->fader->setValue(tenths);
        if (std::lround(strip->dbValue->value() * 10.0) != tenths) strip->dbValue->setValue(tenths / 10.0);
    }
    if (std::abs(tracks[static_cast<size_t>(trackIndex)].volume - gain) <= 1e-12) return;
    beginGesture(strip ? static_cast<const QObject*>(strip->fader) : this, "Track volume");
    tracks[static_cast<size_t>(trackIndex)].volume = gain;
    emit editChanged();
}

void AudioMixerPanel::applyTrackPan(int trackIndex, int value) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return;
    const Strip* strip = stripFor(trackIndex);
    value = std::clamp(value, -100, 100);
    if (strip) {
        const QSignalBlocker dialBlocker(strip->pan);
        const QSignalBlocker boxBlocker(strip->panValue);
        if (strip->pan->value() != value) strip->pan->setValue(value);
        if (strip->panValue->value() != value) strip->panValue->setValue(value);
    }
    const double pan = value / 100.0;
    if (std::abs(tracks[static_cast<size_t>(trackIndex)].pan - pan) <= 1e-12) return;
    beginGesture(strip ? static_cast<const QObject*>(strip->pan) : this, "Track pan");
    tracks[static_cast<size_t>(trackIndex)].pan = pan;
    emit editChanged();
}

void AudioMixerPanel::applyMasterVolume(int tenths) {
    tenths = std::clamp(tenths, kMinDbTenths, kMaxDbTenths);
    {
        const QSignalBlocker faderBlocker(masterFaderSlider);
        const QSignalBlocker boxBlocker(masterDbValue);
        if (masterFaderSlider->value() != tenths) masterFaderSlider->setValue(tenths);
        if (std::lround(masterDbValue->value() * 10.0) != tenths) masterDbValue->setValue(tenths / 10.0);
    }
    const double gain = gainFromTenths(tenths);
    if (std::abs(Project::instance().getMasterVolume() - gain) <= 1e-12) return;
    beginGesture(masterFaderSlider, "Master volume");
    Project::instance().setMasterVolume(gain);
    emit editChanged();
}

bool AudioMixerPanel::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::MouseButtonDblClick) {
        // Double-click: back to 0 dB / centre, as its own undo step.
        if (watched == masterFaderSlider) {
            applyMasterVolume(0);
            finishGesture();
            return true;
        }
        for (const Strip& strip : strips) {
            if (watched == strip.fader) {
                applyTrackVolume(strip.trackIndex, 0);
                finishGesture();
                return true;
            }
            if (watched == strip.pan) {
                applyTrackPan(strip.trackIndex, 0);
                finishGesture();
                return true;
            }
        }
    }
    if (auto* dial = qobject_cast<QDial*>(watched)) {
        switch (event->type()) {
        case QEvent::MouseButtonPress: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() != Qt::LeftButton) return true;
            dialDragging = dial;
            dialDragOrigin = mouse->position().toPoint();
            dialDragStartValue = dial->value();
            dial->setSliderDown(true);
            return true;
        }
        case QEvent::MouseMove: {
            if (dialDragging != dial) return true;
            auto* mouse = static_cast<QMouseEvent*>(event);
            const QPoint delta = mouse->position().toPoint() - dialDragOrigin;
            const double perPixel = (mouse->modifiers() & Qt::ShiftModifier) ? 0.25 : 1.0;
            const int change = static_cast<int>(std::lround((delta.x() - delta.y()) * perPixel));
            dial->setValue(std::clamp(dialDragStartValue + change, dial->minimum(), dial->maximum()));
            return true;
        }
        case QEvent::MouseButtonRelease:
            if (dialDragging == dial) {
                dialDragging = nullptr;
                dial->setSliderDown(false); // sliderReleased ends the gesture
            }
            return true;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}
