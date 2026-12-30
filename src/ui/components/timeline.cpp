#include "timeline.h"
#include "ui/vector_icons.h"
#include "mediapool.h"
#include "media/mediatypes.h"
#include "core/project.h"
#include "core/appstate.h"
#include "core/audiotransitions.h"
#include "core/timelineedit.h"
#include "core/shortcutmanager.h"
#include "core/timecode.h"
#include "engine/waveformcache.h"
#include "engine/thumbnailcache.h"
#include "engine/videoengine.h"
#include "engine/generators.h"
#include <algorithm>
#include <QCache>
#include <QJsonDocument>
#include <limits>
#include <cmath>
#include <QTime>
#include <QDebug>
#include <QMenu>
#include <QAction>
#include <QDateTime>
#include <QFontMetrics>
#include <QInputDialog>
#include <QMap>
#include <QFileInfo>
#include <QToolTip>
#include <QUrl>
#include <QKeyEvent>
#include <QLineEdit>
#include <QGuiApplication>
#include <QPainterPath>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QPixmap>
#include "core/labels.h"
#include "ui/labelui.h"
#include "ui/thememanager.h"

namespace {
QColor translucent(QColor color, int alpha) {
    color.setAlpha(alpha);
    return color;
}

QFont timelineFont(int pixels, QFont::Weight weight = QFont::Normal) {
    QFont font("Consolas");
    font.setStyleHint(QFont::Monospace);
    font.setPixelSize(pixels);
    font.setWeight(weight);
    return font;
}

// allow subpixel scales so long sequences can fit the viewport
constexpr double kMinScale = 1.0 / 60.0;
} // namespace

namespace {
std::vector<std::pair<QString, QString>> getTransitionChoices() {
    std::vector<std::pair<QString, QString>> choices;
    const auto& plugins = PluginManager::instance().getPlugins();
    for (const auto& p : plugins) {
        const QString category = QString::fromStdString(p.category);
        if (category.startsWith("Transitions", Qt::CaseInsensitive)) {
            choices.emplace_back(QString::fromStdString(p.name), QString::fromStdString(p.id));
        }
    }

    const auto categoryOf = [](const QString& id) {
        const ShaderPlugin* plugin = PluginManager::instance().findPlugin(id.toStdString());
        const QString category = plugin ? QString::fromStdString(plugin->category) : QString();
        // basic transitions first, then the others alphabetically
        return category.endsWith("/Basic") ? QString(" ") : category.toLower();
    };
    std::sort(choices.begin(), choices.end(), [&](const auto& a, const auto& b) {
        const QString ca = categoryOf(a.second);
        const QString cb = categoryOf(b.second);
        if (ca != cb) return ca < cb;
        return a.first.toLower() < b.first.toLower();
    });


    return choices;
}

QMap<QAction*, QString> addAudioTransitionActions(QMenu* menu) {
    QMap<QAction*, QString> actionToId;
    menu->setToolTipsVisible(true);
    for (const auto& info : AudioTransitions::all()) {
        QAction* action = menu->addAction(QString::fromUtf8(info.name));
        action->setToolTip(QString::fromUtf8(info.description));
        actionToId.insert(action, QString::fromUtf8(info.id));
    }
    return actionToId;
}

QMap<QAction*, QString> addTransitionActions(QMenu* menu) {
    // grouped by category: "Transitions/Glitch" goes in a "Glitch" submenu
    QMap<QAction*, QString> actionToId;
    QMap<QString, QMenu*> submenus;
    menu->setToolTipsVisible(true);
    for (const auto& [label, id] : getTransitionChoices()) {
        QString group;
        QString tip;
        if (const ShaderPlugin* plugin = PluginManager::instance().findPlugin(id.toStdString())) {
            group = QString::fromStdString(plugin->category).section('/', 1);
            tip = QString::fromStdString(plugin->description);
        }
        QMenu* target = menu;
        if (!group.isEmpty()) {
            if (!submenus.contains(group)) {
                QMenu* submenu = menu->addMenu(group);
                submenu->setToolTipsVisible(true);
                submenus.insert(group, submenu);
            }
            target = submenus.value(group);
        }
        QAction* action = target->addAction(label);
        action->setToolTip(tip);
        actionToId.insert(action, id);
    }
    return actionToId;
}
}


namespace {
constexpr int kFadeBand = 9;     // top band of an audio clip: fade handles
constexpr int kNameBand = 14;    // top band of a video clip over thumbnails: name, label colour
constexpr int kHandle = 7;       // fade handle size (and grab distance)
constexpr int kButtonW = 16;     // track header buttons
constexpr int kButtonH = 14;
constexpr double kSpeedLaneMin = 0.1; // speed curve scale (log), 1x in the middle
constexpr double kSpeedLaneMax = 10.0;

bool trackLocked(int trackIndex) {
    const auto& tracks = Project::instance().getTracks();
    return trackIndex >= 0 && trackIndex < static_cast<int>(tracks.size()) && tracks[trackIndex].locked;
}

// all keyframe times of a mask, in content time (footage seconds)
std::vector<double> maskKeyTimes(const ClipMask& mask) {
    std::vector<double> times;
    for (const AnimationCurve* curve : { &mask.posXCurve, &mask.posYCurve, &mask.scaleXCurve, &mask.scaleYCurve,
             &mask.rotationCurve, &mask.featherCurve, &mask.opacityCurve, &mask.expansionCurve }) {
        for (const auto& key : curve->getKeyframes()) times.push_back(key.time);
    }
    for (const auto& key : mask.pathKeyframes) times.push_back(key.time);
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end(), [](double a, double b) { return std::abs(a - b) < 1e-3; }), times.end());
    return times;
}

QString dbText(double db) {
    if (db <= kSilenceDb + 1e-9) return QString::fromUtf8("\xE2\x88\x92\xE2\x88\x9E dB"); // -inf
    const QString sign = db > 0.05 ? "+" : (db < -0.05 ? QString::fromUtf8("\xE2\x88\x92") : QString());
    return QString("%1%2 dB").arg(sign).arg(std::abs(db), 0, 'f', 1);
}

QString speedText(double speed) {
    QString text = QString::number(speed, 'f', speed < 1.0 ? 2 : 2);
    while (text.contains('.') && (text.endsWith('0') || text.endsWith('.'))) text.chop(1);
    return text + QString::fromUtf8("\xC3\x97"); // x
}

QString timeText(double seconds) {
    const int total = static_cast<int>(std::floor(std::max(0.0, seconds) * 100.0 + 0.5));
    return QString("%1:%2.%3").arg(total / 6000, 2, 10, QChar('0')).arg((total / 100) % 60, 2, 10, QChar('0'))
        .arg(total % 100, 2, 10, QChar('0'));
}

double linearToFaderDb(double gain) {
    return gain <= 0.0 ? Timeline::kLineMinDb : std::clamp(20.0 * std::log10(gain), Timeline::kLineMinDb, Timeline::kLineMaxDb);
}

double faderDbToLinear(double db) {
    return db <= Timeline::kLineMinDb + 1e-9 ? 0.0 : std::pow(10.0, db / 20.0);
}

double faderFraction(double db) {
    return std::clamp((db - Timeline::kLineMinDb) / (Timeline::kLineMaxDb - Timeline::kLineMinDb), 0.0, 1.0);
}

// visible part of a fade (its length minus the part beyond the clip edge)
double visibleFade(const ClipFade& fade) {
    return std::max(0.0, fade.length - fade.outside);
}

bool anyAudioTrack() {
    const auto& tracks = Project::instance().getTracks();
    return std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& t) { return t.type == TimelineTrackType::Audio; });
}

const char* defaultTrackHex(const TimelineTrack& track) {
    return track.type == TimelineTrackType::Audio ? Labels::kDefaultAudio : Labels::kDefaultVideo;
}

// a track's colour: its header strip and the colour of unlabelled clips
QColor trackColorOf(const TimelineTrack& track) {
    return LabelUi::color(track.color, defaultTrackHex(track));
}

// the colour a clip shows: its label, else its track's colour
std::string effectiveLabel(const TimelineTrack& track, const ProjectClip& clip) {
    if (!clip.label.empty()) return clip.label;
    if (!track.color.empty()) return track.color;
    return defaultTrackHex(track);
}

QColor markerColorOf(const TimelineMarker& marker) {
    return LabelUi::color(marker.color, Labels::kDefaultMarker);
}

QColor maskColorOf(const ClipMask& mask) {
    return LabelUi::color(mask.color, Labels::kDefaultMask);
}
} // namespace

Timeline::Timeline(QWidget* parent) : QWidget(parent) {
    setMinimumHeight(120);
    setMouseTracking(true); // cursors over edges, handles and keyframes
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName("Timeline");
    setAccessibleDescription("Use Go to Next Edit Point and Select Clip at Playhead to navigate clips.");
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAcceptDrops(true);
    dragScroll.setTimerType(Qt::PreciseTimer);
    dragScroll.setInterval(16);
    connect(&dragScroll, &QTimer::timeout, this, &Timeline::scrollDuringDrag);
    connect(&AppState::instance(), &AppState::stateChanged, this, [this] {
        if (draggingClip || dragPending) cancelClipDrag(false);
    });
    // waveforms arrive in the background; repaint as they grow
    connect(&WaveformCache::instance(), &WaveformCache::updated, this, [this](const QString&) { update(); });
    connect(&ThumbnailCache::instance(), &ThumbnailCache::updated, this, [this](const QString&) { update(); });
}

void Timeline::revealTrack(int index) {
    const auto& tracks = Project::instance().getTracks();
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    setMinimumHeight(trackTop(static_cast<int>(tracks.size())) + (activeEffectId.isEmpty() ? 25 : 100));
    QTimer::singleShot(0, this, [this, id = tracks[index].id] {
        QScrollArea* area = scrollArea();
        const int row = TrackLayout::indexOf(Project::instance().getTracks(), id);
        if (!area || row < 0 || draggingClip || dragPending) return;
        auto* bar = area->verticalScrollBar();
        const int top = trackTop(row);
        const int bottom = top + trackHeight(row);
        if (top < bar->value()) bar->setValue(top - 4);
        else if (bottom > bar->value() + area->viewport()->height()) {
            bar->setValue(std::min(top, bottom + 4 - area->viewport()->height()));
        }
    });
}

int Timeline::trackHeight(int index) const {
    const auto& tracks = Project::instance().getTracks();
    if (index < 0 || index >= static_cast<int>(tracks.size())) return kVideoTrackHeight;
    const TimelineTrack& track = tracks[index];
    if (track.collapsed) return kMinTrackHeight;
    if (track.height > 0) return std::clamp(track.height, kMinTrackHeight, kMaxTrackHeight);
    return track.type == TimelineTrackType::Audio ? kAudioTrackHeight : kVideoTrackHeight;
}

int Timeline::trackTop(int index) const {
    const int videos = TrackLayout::videoCount(Project::instance().getTracks());
    const int row = TrackLayout::flipVideoBand(index, videos);
    int y = kRulerHeight;
    for (int i = 0; i < row; ++i) y += trackHeight(TrackLayout::flipVideoBand(i, videos));
    return y;
}

int Timeline::trackAtY(int y) const {
    if (y < kRulerHeight) return -1;
    const auto& tracks = Project::instance().getTracks();
    const int count = static_cast<int>(tracks.size());
    const int videos = TrackLayout::videoCount(tracks);
    int top = kRulerHeight;
    for (int row = 0; row < count; ++row) {
        const int i = TrackLayout::flipVideoBand(row, videos);
        const int h = trackHeight(i);
        if (y < top + h) return i;
        top += h;
    }
    // below the last track: rows of default height (drop / move targets)
    return count + (y - top) / kVideoTrackHeight;
}

int Timeline::headerLeft() const {
    const QRect visible = visibleRegion().boundingRect();
    return visible.isEmpty() ? 0 : std::max(0, visible.left());
}

QRect Timeline::clipRect(int trackIndex, const ProjectClip& clip) const {
    return clipRectAt(trackTop(trackIndex), trackHeight(trackIndex), audioControls(trackIndex), clip);
}

QRect Timeline::clipRectAt(int top, int h, bool audio, const ProjectClip& clip) const {
    const int x0 = timeToX(clip.timelineStart);
    const int x1 = timeToX(clip.timelineStart + clip.sourceDuration);
    const int w = std::max(1, x1 - x0);
    // video rows keep a lane under the clips for transitions
    return audio ? QRect(x0, top + 2, w, h - 4) : QRect(x0, top + 3, w, h - 14);
}

int Timeline::timeToX(double time) const {
    return kHeaderWidth + static_cast<int>(time * pixelsPerSecond);
}

double Timeline::xToTime(int x) const {
    if (x < kHeaderWidth) return 0.0;
    return std::clamp(static_cast<double>(x - kHeaderWidth) / pixelsPerSecond, 0.0, totalDuration);
}

int Timeline::contentWidth() const {
    if (Project::instance().getTracks().empty()) return kHeaderWidth;
    return kHeaderWidth + static_cast<int>(totalDuration * pixelsPerSecond) + 50;
}

bool Timeline::audioControls(int trackIndex) const {
    const auto& tracks = Project::instance().getTracks();
    return trackIndex >= 0 && trackIndex < static_cast<int>(tracks.size()) && tracks[trackIndex].type == TimelineTrackType::Audio;
}

bool Timeline::legacyAudio() const {
    return !anyAudioTrack();
}

QRect Timeline::headerRect(int trackIndex) const {
    return QRect(headerLeft(), trackTop(trackIndex), kHeaderWidth, trackHeight(trackIndex));
}

QRect Timeline::headerNameRect(int trackIndex) const {
    const QRect header = headerRect(trackIndex);
    const QStringList buttons = headerButtons(trackIndex);
    const int right = buttons.isEmpty() ? header.right() - 6 : headerButtonRect(trackIndex, 0).left() - 3;
    return QRect(header.left() + 36, header.top() + 2, std::max(24, right - (header.left() + 36)), 18);
}

QRect Timeline::markerRect(const TimelineMarker& marker) const {
    const int x = timeToX(marker.time);
    return QRect(x - 6, 0, 13, 14);
}

QStringList Timeline::headerButtons(int trackIndex) const {
    const auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return {};
    if (tracks[trackIndex].type == TimelineTrackType::Audio) return {"mute", "solo", "lock", "sync"};
    // projects without audio tracks hear their video tracks (sync lock stays
    // in the header menu there: the header has no room for a fifth button)
    if (legacyAudio()) return {"mute", "solo", "hide", "lock"};
    return {"hide", "lock", "sync"};
}

QRect Timeline::headerButtonRect(int trackIndex, int slot) const {
    const QRect header = headerRect(trackIndex);
    const int count = headerButtons(trackIndex).size();
    const int right = header.right() - 9; // the meter sits at the right edge
    const int x = right - (count - slot) * (kButtonW + 2) + 2;
    return QRect(x, header.top() + 4, kButtonW, kButtonH);
}

QRect Timeline::headerFaderRect(int trackIndex) const {
    const auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return {};
    const bool audible = tracks[trackIndex].type == TimelineTrackType::Audio || legacyAudio();
    const QRect header = headerRect(trackIndex);
    if (!audible || header.height() < 44) return {};
    return QRect(header.left() + 8, header.bottom() - 13, kHeaderWidth - 50, 8);
}

QRect Timeline::masterFaderRect() const {
    return QRect(headerLeft() + 52, 9, 44, 8);
}

QRect Timeline::masterMeterRect() const {
    return QRect(headerLeft() + 104, 3, 18, kRulerHeight - 6);
}

QRect Timeline::volumeLane(const QRect& clip) const {
    return clip.adjusted(0, kFadeBand, 0, -3);
}

double Timeline::laneDbToY(const QRect& lane, double db) const {
    return lane.bottom() - faderFraction(db) * lane.height();
}

double Timeline::laneYToDb(const QRect& lane, double y) const {
    const double fraction = (lane.bottom() - y) / std::max(1, lane.height());
    if (fraction <= 0.002) return kSilenceDb; // the bottom of the clip is silence
    return std::clamp(kLineMinDb + fraction * (kLineMaxDb - kLineMinDb), kLineMinDb, kMaxGainDb);
}

double Timeline::speedToY(const QRect& lane, double speed) const {
    const double lo = std::log2(kSpeedLaneMin);
    const double hi = std::log2(kSpeedLaneMax);
    const double f = std::clamp((std::log2(std::max(1e-6, speed)) - lo) / (hi - lo), 0.0, 1.0);
    return lane.bottom() - f * lane.height();
}

double Timeline::yToSpeed(const QRect& lane, double y) const {
    const double lo = std::log2(kSpeedLaneMin);
    const double hi = std::log2(kSpeedLaneMax);
    const double f = std::clamp((lane.bottom() - y) / std::max(1, lane.height()), 0.0, 1.0);
    return ClipTime::clampSpeed(std::exp2(lo + f * (hi - lo)));
}

// snaps a timeline time to the playhead, clip edges and the clip's own keys
// (ctrl disables snapping, as for clip drags)
double Timeline::snapTimelineTime(double time, const std::string& clipId, Qt::KeyboardModifiers modifiers) const {
    if (modifiers & Qt::ControlModifier) return time;
    const double threshold = static_cast<double>(snapPx()) / pixelsPerSecond;
    double best = threshold;
    double snapped = time;
    const auto consider = [&](double candidate) {
        const double diff = std::abs(candidate - time);
        if (diff < best) {
            best = diff;
            snapped = candidate;
        }
    };
    consider(playheadTime);
    for (const auto& marker : Project::instance().getMarkers()) {
        consider(marker.time);
        if (marker.duration > 0.0) consider(marker.time + marker.duration);
    }
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& c : track.clips) {
            consider(c.timelineStart);
            consider(c.timelineStart + c.sourceDuration);
            if (c.id != clipId) continue;
            const ClipTimeMap map = c.timeMap();
            for (const GainKey& key : c.gainKeys) consider(c.timelineStart + map.localAt(key.sourceTime));
        }
    }
    return snapped;
}

double Timeline::snapPlayheadTime(double time) const {
    const double threshold = static_cast<double>(snapPx()) / pixelsPerSecond;
    double best = threshold;
    double snapped = time;
    const auto consider = [&](double candidate) {
        if (candidate < 0.0) return;
        const double diff = std::abs(candidate - time);
        if (diff < best) {
            best = diff;
            snapped = candidate;
        }
    };
    for (const auto& marker : Project::instance().getMarkers()) {
        consider(marker.time);
        if (marker.duration > 0.0) consider(marker.time + marker.duration);
    }
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& c : track.clips) {
            consider(c.timelineStart);
            consider(c.timelineStart + c.sourceDuration);
        }
    }
    consider(inPoint);
    consider(outPoint);
    return snapped;
}

void Timeline::clearSelection() {
    gapHighlightTrack = -1;
    selectedIds.clear();
    primaryId.clear();
    selectedTransTrackIndex = -1;
    selectedTransIndex = -1;
    selectedPart = Part::None;
    update();
}

void Timeline::setSelection(const std::set<std::string>& ids, const std::string& primary) {
    gapHighlightTrack = -1;
    selectedIds = TimelineEdit::existingOnly(Project::instance().getTracks(), ids);
    primaryId = selectedIds.count(primary) ? primary : (selectedIds.empty() ? std::string() : *selectedIds.begin());
    if (!primaryId.empty()) rangeAnchorId = primaryId;
    selectedTransTrackIndex = -1;
    selectedTransIndex = -1;
    update();
}

bool Timeline::selectGapAt(int row, double time) {
    const auto& tracks = Project::instance().getTracks();
    double start, end;
    if (!TimelineEdit::gapAt(tracks, row, time, start, end)) return false;
    clearSelection();
    selectedMarkerId.clear();
    selectedGapTrackId = tracks[row].id;
    gapHighlightTrack = row;
    gapHighlightStart = start;
    gapHighlightEnd = end;
    emit selectionChanged();
    emit trackHeaderClicked(row);
    revealTrack(row);
    if (auto* area = scrollArea()) {
        auto* bar = area->horizontalScrollBar();
        const int x = timeToX(time);
        if (x < bar->value() + kHeaderWidth || x > bar->value() + area->viewport()->width() - 4) {
            bar->setValue(x - kHeaderWidth - 20);
        }
    }
    update();
    return true;
}

bool Timeline::closeSelectedGap() {
    if (gapHighlightTrack < 0) return false;
    const auto& tracks = Project::instance().getTracks();
    const int row = TrackLayout::indexOf(tracks, selectedGapTrackId);
    double start, end;
    if (row == gapHighlightTrack && TimelineEdit::gapAt(tracks, row, gapHighlightStart, start, end) &&
        start == gapHighlightStart && end == gapHighlightEnd) {
        emit rippleDeleteGapRequested(row, start, end);
    } else {
        gapHighlightTrack = -1;
        update();
    }
    return true;
}

void Timeline::pruneSelection() {
    gapHighlightTrack = -1;
    const auto& tracks = Project::instance().getTracks();
    selectedIds = TimelineEdit::existingOnly(tracks, selectedIds);
    if (!selectedIds.count(primaryId)) primaryId = selectedIds.empty() ? std::string() : *selectedIds.begin();
    if (selectedTransTrackIndex >= static_cast<int>(tracks.size()) ||
        (selectedTransTrackIndex >= 0 && selectedTransIndex >= static_cast<int>(tracks[selectedTransTrackIndex].transitions.size()))) {
        selectedTransTrackIndex = -1;
        selectedTransIndex = -1;
    }
    // automation selection: drop it when its clip or element is gone
    if (selectedPart != Part::None) {
        const ProjectClip* clip = TimelineEdit::clipById(tracks, selectedPartClip);
        const bool valid = clip && ((selectedPart == Part::GainKey && selectedPartIndex < static_cast<int>(clip->gainKeys.size())) ||
                                    (selectedPart == Part::SpeedPoint && selectedPartIndex < static_cast<int>(clip->speed.points.size())) ||
                                    selectedPart == Part::FadeIn || selectedPart == Part::FadeOut);
        if (!valid) selectedPart = Part::None;
    }
    for (auto it = speedCurveClips.begin(); it != speedCurveClips.end();) {
        if (!TimelineEdit::clipById(tracks, *it)) it = speedCurveClips.erase(it);
        else ++it;
    }
    update();
}

int Timeline::getSelectedTrackIndex() const {
    return primaryId.empty() ? -1 : TimelineEdit::findClip(Project::instance().getTracks(), primaryId).track;
}

int Timeline::getSelectedClipIndex() const {
    return primaryId.empty() ? -1 : TimelineEdit::findClip(Project::instance().getTracks(), primaryId).clip;
}

void Timeline::setSelectedTrack(int index) {
    if (gapHighlightTrack != index) gapHighlightTrack = -1;
    if (selectedTrack == index) return;
    selectedTrack = index;
    update();
}

void Timeline::setSpeedCurveVisible(const std::string& clipId, bool visible) {
    if (visible) {
        speedCurveClips.insert(clipId);
        // a speed curve needs room: grow a short track (one undo step)
        auto& tracks = Project::instance().getTracks();
        const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, clipId);
        constexpr int kSpeedCurveHeight = 96;
        if (at && trackHeight(at.track) < kSpeedCurveHeight) {
            dragChanged = false;
            beginAudioGesture("Track height (speed curve)");
            tracks[at.track].collapsed = false;
            tracks[at.track].height = kSpeedCurveHeight;
            changedAudio();
            finishAudioGesture();
        }
    } else {
        speedCurveClips.erase(clipId);
    }
    update();
}

void Timeline::setMeterLevels(const std::array<float, 32>& trackPeaks, float masterLeft, float masterRight, bool clipped) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const double dt = lastMeterMs > 0 ? std::clamp((now - lastMeterMs) / 1000.0, 0.0, 0.5) : 0.033;
    lastMeterMs = now;
    const float release = static_cast<float>(std::pow(10.0, -dt)); // 20 dB per second
    bool visible = false;
    const auto step = [&](Meter& meter, float peak) {
        meter.level = std::max(peak, meter.level * release);
        if (peak >= meter.hold) {
            meter.hold = peak;
            meter.holdUntil = now + 1500;
        } else if (now > meter.holdUntil) {
            meter.hold = std::max(meter.level, meter.hold * release);
        }
        if (peak >= 1.0f) meter.clip = true;
        if (meter.level < 1e-5f) meter.level = 0.0f;
        if (meter.hold < 1e-5f) meter.hold = 0.0f;
        visible = visible || meter.level > 0.0f || meter.hold > 0.0f;
    };
    for (size_t i = 0; i < trackMeters.size(); ++i) step(trackMeters[i], trackPeaks[i]);
    step(masterMeters[0], masterLeft);
    step(masterMeters[1], masterRight);
    masterClipped = masterClipped || clipped;
    if (visible || metersVisible) update(QRect(headerLeft(), 0, kHeaderWidth, height()));
    metersVisible = visible;
}

bool Timeline::hitTestClipEdge(const QPoint& pos, int& trackIndex, int& clipIndex, bool& leftEdge) const {
    const auto& tracks = Project::instance().getTracks();
    const int row = trackAtY(pos.y());
    if (row < 0 || row >= static_cast<int>(tracks.size()) || pos.x() < headerLeft() + kHeaderWidth) return false;
    constexpr int kGrab = 5;
    for (int c = 0; c < static_cast<int>(tracks[row].clips.size()); ++c) {
        const auto& clip = tracks[row].clips[c];
        const QRect rect = clipRect(row, clip);
        // audio clips keep their top band for the fade handles
        const int top = audioControls(row) ? rect.top() + kFadeBand + 1 : rect.top();
        if (pos.y() < top || pos.y() > rect.bottom()) continue;
        const int x0 = rect.left();
        const int x1 = rect.left() + rect.width();
        if (x1 - x0 < 3 * kGrab) continue; // too narrow: drag moves instead
        if (std::abs(pos.x() - x0) <= kGrab || std::abs(pos.x() - x1) <= kGrab) {
            trackIndex = row;
            clipIndex = c;
            leftEdge = std::abs(pos.x() - x0) <= kGrab;
            return true;
        }
    }
    return false;
}

void Timeline::emitSelection() {
    const TimelineEdit::ClipLocation at = primaryId.empty()
        ? TimelineEdit::ClipLocation{} : TimelineEdit::findClip(Project::instance().getTracks(), primaryId);
    if (at) emit clipSelected(at.track, at.clip);
    emit selectionChanged();
    update();
}

void Timeline::selectClipAt(int trackIndex, int clipIndex, Qt::KeyboardModifiers modifiers) {
    const auto& tracks = Project::instance().getTracks();
    const ProjectClip& clip = tracks[trackIndex].clips[clipIndex];
    // alt (or linked selection off) selects one clip of a linked pair on its
    // own; alt also selects one clip of a group
    const bool ignoreLinks = (modifiers & Qt::AltModifier) || !linkedSelectionOn;
    std::set<std::string> group{clip.id};
    if (!(modifiers & Qt::AltModifier)) group = TimelineEdit::expandGroups(tracks, group);
    if (!ignoreLinks) group = TimelineEdit::expandLinked(tracks, group);
    selectedTransTrackIndex = -1;
    selectedTransIndex = -1;
    if (modifiers & Qt::ControlModifier) {
        // toggle the clip (and its link group) in or out of the selection
        if (selectedIds.count(clip.id)) {
            for (const auto& id : group) selectedIds.erase(id);
            if (!selectedIds.count(primaryId)) primaryId = selectedIds.empty() ? std::string() : *selectedIds.begin();
        } else {
            selectedIds.insert(group.begin(), group.end());
            primaryId = clip.id;
        }
        rangeAnchorId = clip.id;
        return;
    }
    if (modifiers & Qt::ShiftModifier) {
        // range: every clip between the anchor and this clip, across the tracks in between
        const TimelineEdit::ClipLocation anchor = rangeAnchorId.empty()
            ? TimelineEdit::ClipLocation{} : TimelineEdit::findClip(tracks, rangeAnchorId);
        if (anchor) {
            const ProjectClip& a = tracks[anchor.track].clips[anchor.clip];
            const double t0 = std::min(a.timelineStart, clip.timelineStart);
            const double t1 = std::max(a.timelineStart + a.sourceDuration, clip.timelineStart + clip.sourceDuration);
            auto range = TimelineEdit::clipsInRange(tracks, anchor.track, trackIndex, t0 + 1e-6, t1 - 1e-6);
            if (!ignoreLinks) range = TimelineEdit::expandLinked(tracks, range);
            selectedIds.insert(range.begin(), range.end());
        } else {
            selectedIds.insert(group.begin(), group.end());
            rangeAnchorId = clip.id;
        }
        primaryId = clip.id;
        return;
    }
    if (!modifiers.testFlag(Qt::AltModifier) && selectedIds.count(clip.id) && selectedIds.size() > group.size()) {
        // defer collapsing a selection until release so a drag moves the entire group
        collapseOnRelease = true;
        collapseAlone = modifiers & Qt::AltModifier;
    } else {
        selectedIds = group;
    }
    primaryId = clip.id;
    rangeAnchorId = clip.id;
}

void Timeline::beginDrag(const QPoint& pos, int trackIndex, int clipIndex, Qt::KeyboardModifiers modifiers) {
    const auto& tracks = Project::instance().getTracks();
    dragPending = !selectedIds.empty();
    draggingClip = false;
    dragPressPos = pos;
    if (auto* area = scrollArea()) dragViewportStart = mapTo(area->viewport(), pos);
    dragAnchorTrack = trackIndex;
    dragAnchorId = tracks[trackIndex].clips[clipIndex].id;
    anchorStart = tracks[trackIndex].clips[clipIndex].timelineStart;
    dragVideos = TrackLayout::videoCount(tracks);
    dragRows = static_cast<int>(tracks.size());
    dragEarliest = std::numeric_limits<double>::max();
    dragSolo = modifiers.testFlag(Qt::AltModifier);
    dragCopy = false;
    dragDestination.clear();
    dragSelectedSpans.clear();
    dragSnapEdges.clear();
    dragSnapEdges.push_back(0.0);
    if (inPoint >= 0.0) dragSnapEdges.push_back(inPoint);
    if (outPoint >= 0.0) dragSnapEdges.push_back(outPoint);
    for (const auto& marker : Project::instance().getMarkers()) {
        dragSnapEdges.push_back(marker.time);
        if (marker.duration > 0.0) dragSnapEdges.push_back(marker.time + marker.duration);
    }
    stationarySpans.assign(tracks.size(), {});
    originalSpans.assign(tracks.size(), {});
    auto indexSpans = [](TimeIntervals& spans) {
        std::sort(spans.begin(), spans.end());
        double latest = 0.0;
        for (auto& range : spans) {
            latest = std::max(latest, range.second);
            range.second = latest;
        }
    };
    const auto addEffectKeys = [&](const auto& effects) {
        for (const auto& effect : effects) {
            for (const auto& parameter : effect.parameters) {
                for (const auto& key : parameter.curve.getKeyframes()) dragSnapEdges.push_back(key.time);
            }
        }
    };
    for (size_t row = 0; row < tracks.size(); ++row) {
        const auto& track = tracks[row];
        for (const auto& transition : track.transitions) {
            if (selectedIds.count(transition.leftClipId) || selectedIds.count(transition.rightClipId)) continue;
            dragSnapEdges.push_back(transition.cutTime - transition.duration * 0.5);
            dragSnapEdges.push_back(transition.cutTime);
            dragSnapEdges.push_back(transition.cutTime + transition.duration * 0.5);
        }
        addEffectKeys(track.layerEffects);
        for (const auto& mask : track.layerMasks) {
            for (double time : maskKeyTimes(mask)) dragSnapEdges.push_back(time);
        }
        for (const auto& c : track.clips) {
            const double end = c.timelineStart + c.sourceDuration;
            originalSpans[row].emplace_back(c.timelineStart, end);
            if (selectedIds.count(c.id)) {
                dragSelectedSpans.emplace_back(c.timelineStart, end);
                dragEarliest = std::min(dragEarliest, c.timelineStart);
                continue;
            }
            stationarySpans[row].emplace_back(c.timelineStart, end);
            dragSnapEdges.push_back(c.timelineStart);
            dragSnapEdges.push_back(end);
            addEffectKeys(c.effects);
            const auto map = c.timeMap();
            const auto addSourceKey = [&](double sourceTime) {
                const double time = c.timelineStart + map.localAt(sourceTime);
                if (time > c.timelineStart && time < end) dragSnapEdges.push_back(time);
            };
            for (const auto& curve : c.transform.curves) {
                for (const auto& key : curve.getKeyframes()) addSourceKey(c.sourceStart + key.time);
            }
            for (const auto& mask : c.masks) {
                for (double time : maskKeyTimes(mask)) addSourceKey(c.sourceStart + time);
            }
            for (const auto& point : c.speed.points) addSourceKey(point.sourceTime);
            for (const auto& key : c.gainKeys) addSourceKey(key.sourceTime);
        }
        indexSpans(stationarySpans[row]);
        indexSpans(originalSpans[row]);
    }
    std::sort(dragSnapEdges.begin(), dragSnapEdges.end());
    dragSnapEdges.erase(std::unique(dragSnapEdges.begin(), dragSnapEdges.end()), dragSnapEdges.end());
    dragTargets.clear();
    dragError.clear();
    dragDelta = 0.0;
    dragSteps = std::numeric_limits<int>::min();
}

void Timeline::updateDrag(const QPoint& pos, Qt::KeyboardModifiers modifiers) {
    const auto& tracks = Project::instance().getTracks();
    if (dragAnchorTrack < 0 || static_cast<int>(tracks.size()) != dragRows || !selectedIds.count(dragAnchorId)) {
        cancelClipDrag();
        return;
    }
    if (!draggingClip) {
        if ((pos - dragPressPos).manhattanLength() < 4) return;
        draggingClip = true;
        emit clipDragChanged(true);
        collapseOnRelease = false;
        hoverLabel.clear();
    }
    trackDragPointer(pos, modifiers);
    const bool audio = dragAnchorTrack >= dragVideos;
    const int first = audio ? dragVideos : 0;
    const int boundary = audio ? dragRows : dragVideos;
    const int hit = trackAtY(pos.y());
    const int destination = !audio && hit < 0 ? boundary : std::clamp(hit, first, boundary);
    const int steps = destination - dragAnchorTrack;
    const bool vertical = steps != 0 && std::abs(pos.x() - dragPressPos.x()) < 5;
    double delta = vertical ? 0.0 : (pos.x() - dragPressPos.x()) / pixelsPerSecond;
    dragSnapTime = -1.0;
    if (!vertical && snappingOn && !(modifiers & (Qt::ControlModifier | Qt::ShiftModifier))) {
        double best = snapPx() / pixelsPerSecond;
        double snapped = delta;
        for (const auto& [start, end] : dragSelectedSpans) {
            for (double own : {start, end}) {
                const auto consider = [&](double edge) {
                    const double diff = std::abs(own + delta - edge);
                    if (diff < best && edge - own >= -dragEarliest) {
                        best = diff;
                        snapped = edge - own;
                        dragSnapTime = edge;
                    }
                };
                consider(playheadTime);
                const auto it = std::lower_bound(dragSnapEdges.begin(), dragSnapEdges.end(), own + delta);
                if (it != dragSnapEdges.end()) consider(*it);
                if (it != dragSnapEdges.begin()) consider(*std::prev(it));
            }
        }
        delta = snapped;
    }
    dragDelta = std::max(delta, -dragEarliest);
    if (dragSteps != steps) {
        dragSteps = steps;
        std::vector<TimelineEdit::MoveTarget> targets;
        const auto plan = TimelineEdit::planMove(tracks, selectedIds, dragDelta, steps, targets);
        dragError = QString::fromStdString(plan.error);
        dragTargets.clear();
        dragDestination.clear();
        if (plan.ok) {
            const int finalVideos = dragVideos + plan.newVideoTracks;
            QStringList lanes;
            for (const auto& target : targets) {
                const bool sound = target.type == TimelineTrackType::Audio;
                const int row = sound ? target.toTrack - plan.newVideoTracks : target.toTrack;
                const bool added = row >= (sound ? dragRows : dragVideos);
                dragTargets.push_back({row, sound, added});
                if (target.id == dragAnchorId || added || targets.size() == 2) {
                    const int number = target.toTrack - (sound ? finalVideos : 0) + 1;
                    const auto tag = QString("%1%2%3").arg(added ? "New " : "", sound ? "A" : "V").arg(number);
                    if (lanes.size() < 4 && !lanes.contains(tag)) lanes << tag;
                }
            }
            dragDestination = lanes.join(" + ");
            if (lanes.size() > 3) dragDestination = QString("%1 clips · %2 new tracks").arg(targets.size()).arg(plan.newVideoTracks + plan.newAudioTracks);
        }
    }
    dragLabelPos = pos;
    dragCopy = !dragSolo && modifiers.testFlag(Qt::AltModifier);
    const auto shape = !dragError.isEmpty() ? Qt::ForbiddenCursor : (dragCopy ? Qt::DragCopyCursor : Qt::ClosedHandCursor);
    if (cursor().shape() != shape) setCursor(shape);
    const auto timing = std::abs(dragDelta) < 1e-9 ? QString("Same time") :
        QString("%1%2 s").arg(dragDelta > 0.0 ? "+" : "").arg(dragDelta, 0, 'f', 3);
    dragLabel = dragError.isEmpty() ? QString("%1 → %2   ·   %3   ·   %4").arg(dragCopy ? "Copy" : "Move", dragDestination,
        Timecode::format(anchorStart + dragDelta, sequenceFps), timing) : dragError;
    if (dragError.isEmpty() && destinationOccupied()) dragLabel += "   ·   Overlap (no ripple)";
}

bool Timeline::destinationOccupied() const {
    const auto& rows = dragCopy ? originalSpans : stationarySpans;
    for (size_t i = 0; i < dragTargets.size() && i < dragSelectedSpans.size(); ++i) {
        const auto& target = dragTargets[i];
        if (target.newTrack || target.row < 0 || target.row >= int(rows.size())) continue;
        const auto& spans = rows[target.row];
        const auto [start, end] = dragSelectedSpans[i];
        const auto after = std::lower_bound(spans.begin(), spans.end(), end + dragDelta - 1e-8,
            [](const auto& span, double limit) { return span.first < limit; });
        if (after != spans.begin() && std::prev(after)->second > start + dragDelta + 1e-8) return true;
    }
    return false;
}

void Timeline::trackDragPointer(const QPoint& pos, Qt::KeyboardModifiers modifiers) {
    auto* area = scrollArea();
    if (!area) return;
    dragViewportPos = mapTo(area->viewport(), pos);
    dragModifiers = modifiers;
    if (dragScrollStep().isNull()) dragScroll.stop();
    else if (!dragScroll.isActive()) dragScroll.start();
}

QPoint Timeline::dragScrollStep() const {
    auto* area = scrollArea();
    if (!area) return {};
    const auto step = [](int cursor, int low, int high, QScrollBar* bar) {
        constexpr int margin = 28;
        const int distance = cursor < low + margin ? cursor - (low + margin) : std::max(0, cursor - (high - margin));
        const int speed = std::clamp(distance, -44, 44);
        const int delta = speed == 0 ? 0 : (speed > 0 ? 1 : -1) + speed * std::abs(speed) / 60;
        return std::clamp(bar->value() + delta, bar->minimum(), bar->maximum()) - bar->value();
    };
    const auto size = area->viewport()->size();
    const auto travel = dragViewportPos - dragViewportStart;
    const int dx = draggingClip && std::abs(travel.x()) < 5 ? 0 :
        step(dragViewportPos.x(), kHeaderWidth, size.width(), area->horizontalScrollBar());
    int dy = draggingClip && std::abs(travel.y()) < 5 ? 0 : step(dragViewportPos.y(), 0, size.height(), area->verticalScrollBar());
    if (dy > 0 && draggingClip && dragAnchorTrack < dragVideos &&
        trackTop(dragVideos) <= area->verticalScrollBar()->value() + size.height() - 12) dy = 0;
    return {dx, dy};
}

void Timeline::scrollDuringDrag() {
    auto* area = scrollArea();
    const QPoint step = dragScrollStep();
    if (!area || step.isNull() || (!draggingClip && mediaDropRow < 0)) {
        dragScroll.stop();
        return;
    }
    auto* h = area->horizontalScrollBar();
    auto* v = area->verticalScrollBar();
    h->setValue(h->value() + step.x());
    v->setValue(v->value() + step.y());
    const QPoint pos = mapFrom(area->viewport(), dragViewportPos);
    if (draggingClip) updateDrag(pos, dragModifiers);
    else updateMediaDrag(pos, dragModifiers);
    update();
}

void Timeline::cancelClipDrag(bool publishSelection) {
    const bool moving = draggingClip;
    dragScroll.stop();
    dragBackground = {};
    dragView = {};
    dragPending = draggingClip = collapseOnRelease = false;
    dragTargets.clear();
    dragLabel.clear();
    dragError.clear();
    dragAnchorTrack = -1;
    dragAnchorId.clear();
    unsetCursor();
    if (moving) emit clipDragChanged(false);
    if (publishSelection) emitSelection();
    else update();
}

void Timeline::updateMarquee(const QPoint& pos) {
    marqueeCurrent = pos;
    const QRect band = QRect(marqueeOrigin, marqueeCurrent).normalized();
    const auto& tracks = Project::instance().getTracks();
    std::set<std::string> hits;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        for (const auto& clip : tracks[t].clips) {
            if (band.intersects(clipRect(t, clip))) hits.insert(clip.id);
        }
    }
    hits = TimelineEdit::expandGroups(tracks, hits);
    if (linkedSelectionOn) hits = TimelineEdit::expandLinked(tracks, hits);
    selectedIds = marqueeAdditive ? marqueeBase : std::set<std::string>{};
    selectedIds.insert(hits.begin(), hits.end());
    if (!selectedIds.count(primaryId)) primaryId = selectedIds.empty() ? std::string() : *selectedIds.begin();
    update();
}

void Timeline::setStackPreviews(std::vector<std::pair<double, double>> ranges) {
    stackRanges = std::move(ranges);
    update(QRect(0, 0, width(), kRulerHeight));
}

void Timeline::setInOutPoints(double inPt, double outPt) {
    inPoint = inPt;
    outPoint = outPt;
    update();
}

void Timeline::clearInOutPoints() {
    inPoint = -1.0;
    outPoint = -1.0;
    update();
}

void Timeline::setPlayhead(double time) {
    if (playheadTime == time) return;
    // repaint only the old and new playhead strips
    const int oldX = timeToX(playheadTime);
    playheadTime = time;
    const int newX = timeToX(playheadTime);
    update(QRect(oldX - 8, 0, 17, height()));
    update(QRect(newX - 8, 0, 17, height()));
}

void Timeline::setDuration(double duration) {
    if (totalDuration != duration) {
        totalDuration = duration;
        pixelsPerSecond = std::min(pixelsPerSecond, scaleLimit());
        setMinimumWidth(contentWidth());
        update();
    }
}

void Timeline::setSnapDistancePx(int pixels) {
    snapDistancePx = std::clamp(pixels, 5, 50);
}

void Timeline::setTool(Tool tool) {
    if (currentTool == tool) return;
    currentTool = tool;
    razorTrack = -1;
    unsetCursor();
    if (tool == Tool::Razor) {
        const QPoint pos = mapFromGlobal(QCursor::pos());
        if (visibleRegion().contains(pos)) updateRazorHover(pos, QGuiApplication::keyboardModifiers());
    }
    update();
    emit toolChanged();
}

void Timeline::setSnappingEnabled(bool enabled) {
    if (snappingOn == enabled) return;
    snappingOn = enabled;
    emit snappingChanged(enabled);
}

void Timeline::setThumbnailMode(Thumbnails mode) {
    if (thumbnails == mode) return;
    thumbnails = mode;
    update();
}

// sample thumbnails through the clip time map, including holds and reverse
void Timeline::paintThumbnails(QPainter& painter, const ProjectClip& clip, const QRect& area, const QRect& exposed) {
    const int height = area.height();
    if (height < 14 || area.width() < 6) return;
    if (!clip.generator.empty()) {
        paintGeneratorPreview(painter, clip, area, exposed);
        return;
    }
    if (clip.filePath.empty()) return;
    const QString path = QString::fromStdString(clip.filePath);
    auto& cache = ThumbnailCache::instance();
    if (cache.failed(path)) return;
    double aspect = 16.0 / 9.0;
    int videoWidth = 0;
    int videoHeight = 0;
    if (VideoEngine::instance().getVideoSize(clip.mediaId.empty() ? clip.id : clip.mediaId, videoWidth, videoHeight) &&
        videoWidth > 0 && videoHeight > 0) {
        aspect = static_cast<double>(videoWidth) / videoHeight;
    }
    const int width = std::max(8, static_cast<int>(std::lround(height * aspect)));
    std::vector<std::pair<int, double>> frames; // x, timeline time shown
    const double end = clip.timelineStart + clip.sourceDuration;
    const double lastFrame = std::max(clip.timelineStart, end - 1.0 / sequenceFps);
    if (thumbnails == Thumbnails::Continuous) {
        const int first = area.left() + std::max(0, (exposed.left() - area.left()) / width) * width;
        for (int x = first; x <= std::min(area.right(), exposed.right()); x += width) {
            const double time = x == area.left() ? clip.timelineStart : std::min(lastFrame, xToTime(x));
            frames.emplace_back(x, time);
        }
    } else {
        frames.emplace_back(area.left(), clip.timelineStart);
        if (thumbnails == Thumbnails::HeadAndTail && area.width() >= 2 * width) frames.emplace_back(area.right() + 1 - width, lastFrame);
    }
    painter.save();
    painter.setClipRect(area.intersected(exposed));
    const auto map = clip.timeMap();
    using Sample = ThumbnailCache::Sample;
    for (const auto& [x, time] : frames) {
        const double source = map.sourceAt(time - clip.timelineStart);
        const bool edge = thumbnails != Thumbnails::Continuous || time == lastFrame ||
                          source - map.sourceStart() < 0.1 || map.sourceEnd() - source < 0.1;
        const auto sample = edge ? (map.reversed() ? Sample::Before : Sample::At) : Sample::Nearby;
        const QImage image = cache.thumbnail(path, source, height, !dragPending, sample);
        if (image.isNull()) continue;
        painter.drawImage(QPoint(x, area.top()), image);
    }
    painter.restore();
}

// a generated clip (text, matte, bars, leader) shows its own picture at the
// head; an adjustment layer shows a light hatch (it has no picture)
void Timeline::paintGeneratorPreview(QPainter& painter, const ProjectClip& clip, const QRect& area, const QRect& exposed) {
    painter.save();
    painter.setClipRect(area.intersected(exposed));
    if (clip.generator == Generators::kAdjustment) {
        painter.fillRect(area, QBrush(QColor(255, 255, 255, 22), Qt::Dense6Pattern));
        painter.restore();
        return;
    }
    if (clip.generator == Generators::kSpatial) {
        // a cube. the real picture needs the footage and a 3d renderer
        const double r = std::clamp(area.height() * 0.3, 3.0, 14.0);
        const QPointF c(area.left() + r * 1.6, area.center().y() + 0.5), side(r * 0.87, r * 0.5), down(0, r);
        const QPointF across(-side.x(), side.y());
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor(255, 255, 255, 170), 1.2));
        painter.drawPolygon(QPolygonF({c - down, c - down + side, c - down + side + down, c + down, c - down + across + down, c - down + across}));
        painter.drawLine(c, c + down);
        painter.drawLine(c, c - down + side);
        painter.drawLine(c, c - down + across);
        painter.restore();
        return;
    }
    const int height = area.height();
    const int width = std::max(8, static_cast<int>(std::lround(height * 16.0 / 9.0)));
    static QCache<QString, QImage> previews(48);
    QString key = QString::fromStdString(clip.generator) + '|' +
        QString::fromUtf8(QJsonDocument(clip.generatorSettings).toJson(QJsonDocument::Compact)) + '|' + QString::number(height);
    ProjectClip::GeneratorTime clock{};
    if (Generators::isAnimated(clip.generator, clip.generatorSettings)) {
        // moving titles enter from off screen; sample the middle of the visible piece
        const double local = clip.generator == Generators::kText ? clip.sourceDuration / 2.0 : 0.0;
        clock = clip.generatorTimeAt(clip.timelineStart + local);
        key += '|' + QString::number(clock.position, 'g', 17) + '|' + QString::number(clock.duration, 'g', 17);
    }
    QImage* preview = previews.object(key);
    if (!preview && dragPending) {
        painter.restore();
        return;
    }
    if (!preview) {
        QImage picture = Generators::renderImage(clip.generator, clip.generatorSettings, clock.position, clock.duration,
                                                 QSize(width * 3, height * 3))
                             .scaled(width, height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QImage framed(width, height, QImage::Format_ARGB32_Premultiplied);
        framed.fill(QColor(12, 12, 14));
        {
            QPainter framePainter(&framed);
            framePainter.drawImage(0, 0, picture);
        }
        preview = new QImage(std::move(framed));
        previews.insert(key, preview);
    }
    // one picture at the head; a matte fills the clip with its colour
    if (clip.generator == Generators::kColor) {
        // the picture's own colour (user content: never theme-remapped)
        painter.fillRect(area, preview->pixelColor(preview->width() / 2, preview->height() / 2));
    } else {
        painter.drawImage(QPoint(area.left(), area.top()), *preview);
    }
    painter.restore();
}

void Timeline::setLinkedSelection(bool enabled) {
    if (linkedSelectionOn == enabled) return;
    linkedSelectionOn = enabled;
    emit linkedSelectionChanged(enabled);
}

double Timeline::razorTimeAt(const QPoint& pos, Qt::KeyboardModifiers modifiers) const {
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFps);
    const double time = snapTimelineTime(std::max(0.0, xToTime(pos.x())), std::string(), modifiers);
    return grid.seconds(grid.nearest(std::max(0.0, time)));
}

void Timeline::updateRazorHover(const QPoint& pos, Qt::KeyboardModifiers modifiers) {
    const int oldTrack = razorTrack;
    const double oldTime = razorTime;
    const bool oldAll = razorAllTracks;
    int trackIndex = -1;
    int clipIndex = -1;
    double clipStart = 0.0;
    double clipDuration = 0.0;
    const bool overTracks = pos.y() >= kRulerHeight && pos.x() >= headerLeft() + kHeaderWidth;
    if (overTracks) setCursor(VectorIcon::razorCursor(devicePixelRatioF()));
    if (overTracks && hitTestClip(pos, trackIndex, clipIndex, clipStart, clipDuration)) {
        razorTrack = trackIndex;
        razorTime = razorTimeAt(pos, modifiers);
        razorAllTracks = modifiers & Qt::ShiftModifier;
    } else {
        razorTrack = -1;
    }
    if (razorTrack != oldTrack || razorTime != oldTime || razorAllTracks != oldAll) update();
}

void Timeline::setSequenceRate(double fps) {
    const double rate = Timecode::FrameGrid::fromRate(fps).fps();
    if (rate == sequenceFps) return;
    sequenceFps = rate;
    update();
}

double Timeline::scaleLimit() const {
    const double available = (QWIDGETSIZE_MAX - kHeaderWidth - 64.0) / std::max(1.0, totalDuration);
    return std::clamp(available, kMinScale, 1000.0);
}

void Timeline::centerTime(double time) {
    QTimer::singleShot(0, this, [this, time] {
        auto* area = scrollArea();
        if (!area) return;
        const int middle = (area->viewport()->width() + kHeaderWidth) / 2;
        area->horizontalScrollBar()->setValue(timeToX(time) - middle);
    });
}

bool Timeline::fitSelection() {
    double start = std::numeric_limits<double>::max();
    double end = 0.0;
    for (const auto& track : Project::instance().getTracks()) {
        for (const auto& clip : track.clips) {
            if (!selectedIds.count(clip.id)) continue;
            start = std::min(start, clip.timelineStart);
            end = std::max(end, clip.timelineStart + clip.sourceDuration);
        }
    }
    if (end <= start) return false;
    auto* area = scrollArea();
    zoomFit(area ? area->viewport()->width() : width(), end - start);
    centerTime((start + end) * 0.5);
    return true;
}

void Timeline::zoomPlayhead(bool frameLevel) {
    pixelsPerSecond = std::min(scaleLimit(), frameLevel ? std::max(pixelsPerSecond, 20.0 * sequenceFps)
                                                        : pixelsPerSecond * 2.0);
    setMinimumWidth(contentWidth());
    update();
    centerTime(playheadTime);
}

void Timeline::zoomIn() {
    const double old = pixelsPerSecond;
    pixelsPerSecond = std::clamp(pixelsPerSecond * 1.2, kMinScale, scaleLimit());
    if (pixelsPerSecond != old) {
        setMinimumWidth(contentWidth());
        update();
    }
}

void Timeline::zoomOut() {
    const double old = pixelsPerSecond;
    pixelsPerSecond = std::clamp(pixelsPerSecond / 1.2, kMinScale, scaleLimit());
    if (pixelsPerSecond != old) {
        setMinimumWidth(contentWidth());
        update();
    }
}

void Timeline::fitSequence() {
    // fit the footage, not the extra space after the final edit
    QScrollArea* area = scrollArea();
    zoomFit(area ? area->viewport()->width() : width(), Project::instance().getDuration());
    if (area) area->horizontalScrollBar()->setValue(0);
}

void Timeline::zoomFit(int viewWidth, double span) {
    if (span <= 0.0) span = totalDuration;
    if (span <= 0.0) return;
    const int availableWidth = std::max(200, viewWidth - kHeaderWidth - 60);
    pixelsPerSecond = std::clamp(static_cast<double>(availableWidth) / span, kMinScale, scaleLimit());
    setMinimumWidth(contentWidth());
    update();
}

QScrollArea* Timeline::scrollArea() const {
    for (QWidget* widget = parentWidget(); widget; widget = widget->parentWidget()) {
        if (auto* area = qobject_cast<QScrollArea*>(widget)) return area;
    }
    return nullptr;
}

void Timeline::zoomAt(double factor, int anchorX) {
    const double anchorTime = xToTime(anchorX);
    QScrollArea* area = scrollArea();
    const int viewportX = area ? anchorX - area->horizontalScrollBar()->value() : anchorX;
    const double old = pixelsPerSecond;
    pixelsPerSecond = std::clamp(pixelsPerSecond * factor, kMinScale, scaleLimit());
    if (pixelsPerSecond == old) return;
    setMinimumWidth(contentWidth());
    update();
    if (!area) return;
    // the scroll range follows the new width after the layout pass
    QPointer<Timeline> self(this);
    QTimer::singleShot(0, this, [self, area, anchorTime, viewportX] {
        if (!self) return;
        area->horizontalScrollBar()->setValue(self->timeToX(anchorTime) - viewportX);
    });
}

void Timeline::selectParameter(const QString& effectId, const QString& paramName, const QString& instanceId) {
    activeEffectInstance = instanceId;
    activeEffectId = effectId;
    activeParamName = paramName;
    update();
}

double Timeline::hoverTime() const {
    const QPoint cursorPos = mapFromGlobal(QCursor::pos());
    return xToTime(cursorPos.x());
}

void Timeline::wheelEvent(QWheelEvent* event) {
    if (draggingClip && event->modifiers().testFlag(Qt::AltModifier)) {
        event->accept();
        return;
    }
    if (event->modifiers() & Qt::AltModifier) {
        const double oldPixelsPerSecond = pixelsPerSecond;
        if (event->angleDelta().y() > 0) {
            pixelsPerSecond *= 1.2;
        } else {
            pixelsPerSecond /= 1.2;
        }
        pixelsPerSecond = std::clamp(pixelsPerSecond, kMinScale, scaleLimit());
        if (pixelsPerSecond != oldPixelsPerSecond) {
            setMinimumWidth(contentWidth());
            update();
        }
        event->accept();
    } else {
        QWidget::wheelEvent(event);
    }
}

bool Timeline::hitTestClip(const QPoint& pos, int& trackIndex, int& clipIndex, double& clipStart, double& clipDuration) const {
    const auto& tracks = Project::instance().getTracks();
    if (pos.x() < headerLeft() + kHeaderWidth || pos.y() < kRulerHeight) return false;
    const int idx = trackAtY(pos.y());
    if (idx < 0 || idx >= static_cast<int>(tracks.size())) return false;
    const auto& track = tracks[idx];
    for (int i = 0; i < static_cast<int>(track.clips.size()); ++i) {
        const auto& clip = track.clips[i];
        if (clipRect(idx, clip).contains(pos)) {
            trackIndex = idx;
            clipIndex = i;
            clipStart = clip.timelineStart;
            clipDuration = clip.sourceDuration;
            return true;
        }
    }
    return false;
}

void Timeline::paintMeter(QPainter& painter, const QRect& rect, const Meter& meter, bool vertical) const {
    // -60..0 dB, linear in dB; green to -12, amber to -3, red above
    const auto fraction = [](float level) {
        if (level <= 0.0f) return 0.0;
        return std::clamp((20.0 * std::log10(level) + 60.0) / 60.0, 0.0, 1.0);
    };
    painter.fillRect(rect, QColor(8, 8, 10, 255));
    const double f = fraction(meter.level);
    const double hold = fraction(meter.hold);
    const QColor green(80, 200, 120, 255);
    const QColor amber(232, 180, 60, 255);
    const QColor red(235, 70, 70, 255);
    const double dbLevel = meter.level > 0.0f ? 20.0 * std::log10(meter.level) : -100.0;
    const QColor bar = dbLevel > -3.0 ? red : (dbLevel > -12.0 ? amber : green);
    if (vertical) {
        const int h = static_cast<int>(std::round(f * rect.height()));
        if (h > 0) painter.fillRect(QRect(rect.left(), rect.bottom() - h + 1, rect.width(), h), bar);
        if (hold > 0.0) {
            const int y = rect.bottom() - static_cast<int>(std::round(hold * (rect.height() - 1)));
            painter.fillRect(QRect(rect.left(), y, rect.width(), 1), QColor(235, 235, 240, 220));
        }
        if (meter.clip) painter.fillRect(QRect(rect.left(), rect.top(), rect.width(), 3), red);
    } else {
        const int w = static_cast<int>(std::round(f * rect.width()));
        if (w > 0) painter.fillRect(QRect(rect.left(), rect.top(), w, rect.height()), bar);
        if (hold > 0.0) {
            const int x = rect.left() + static_cast<int>(std::round(hold * (rect.width() - 1)));
            painter.fillRect(QRect(x, rect.top(), 1, rect.height()), QColor(235, 235, 240, 220));
        }
        if (meter.clip) painter.fillRect(QRect(rect.right() - 2, rect.top(), 3, rect.height()), red);
    }
}

void Timeline::paintAudioClip(QPainter& painter, int trackIndex, const ProjectClip& clip, const QRect& rect, const QRect& exposed) {
    Q_UNUSED(trackIndex);
    const auto& colors = ThemeManager::instance().palette();
    const ClipEnvelope env = clip.envelope();
    const ClipTimeMap& map = env.map;
    const double duration = clip.sourceDuration;
    const int x0 = std::max(rect.left(), exposed.left() - 2);
    const int x1 = std::min(rect.left() + rect.width() - 1, exposed.right() + 2);
    if (x1 < x0) return;
    const auto localAt = [&](double x) {
        return std::clamp((x - kHeaderWidth) / pixelsPerSecond - clip.timelineStart, 0.0, duration);
    };

    // map each pixel column to its source interval before reading peaks
    const auto peaks = WaveformCache::instance().peaks(clip.filePath, !dragPending);
    painter.setRenderHint(QPainter::Antialiasing, false);
    if (peaks) {
        const bool twoLanes = peaks->channels() == 2 && rect.height() >= 44;
        const int lanes = twoLanes ? 2 : 1;
        const double laneHeight = (rect.height() - 2) / static_cast<double>(lanes);
        QVector<QLineF> lines;
        lines.reserve((x1 - x0 + 1) * lanes);
        for (int x = x0; x <= x1; ++x) {
            const double u0 = localAt(x);
            const double u1 = localAt(x + 1);
            if (u1 <= u0) continue;
            const double s0 = map.sourceAt(u0);
            const double s1 = map.sourceAt(u1);
            const double gain = env.gain(0.5 * (u0 + u1));
            for (int lane = 0; lane < lanes; ++lane) {
                float low = 0.0f;
                float high = 0.0f;
                if (!peaks->range(s0, s1, twoLanes ? lane : -1, low, high)) continue;
                const double centre = rect.top() + 1 + laneHeight * (lane + 0.5);
                const double half = laneHeight * 0.5 - 0.5;
                const double top = centre - std::clamp(high * gain, -1.0, 1.0) * half;
                const double bottom = centre - std::clamp(low * gain, -1.0, 1.0) * half;
                lines.append(QLineF(x + 0.5, top, x + 0.5, std::max(bottom, top + 1.0)));
            }
        }
        painter.setPen(QPen(translucent(colors.audio, 188), 1.0));
        painter.drawLines(lines);
        if (twoLanes) {
            painter.setPen(QPen(translucent(colors.audio, 60), 1.0));
            const int mid = rect.top() + 1 + static_cast<int>(laneHeight);
            painter.drawLine(x0, mid, x1, mid);
        }
        if (!peaks->complete()) {
            const double progress = WaveformCache::instance().progress(clip.filePath);
            painter.setPen(colors.ink);
            painter.setFont(timelineFont(10));
            painter.drawText(rect.adjusted(4, 0, -4, -2), Qt::AlignBottom | Qt::AlignRight,
                             QString("waveform %1%").arg(qRound(progress * 100.0)));
        }
    } else {
        const double progress = WaveformCache::instance().progress(clip.filePath);
        painter.setPen(colors.inkMuted);
        painter.setFont(timelineFont(10));
        painter.drawText(rect.adjusted(4, 0, -4, -2), Qt::AlignBottom | Qt::AlignRight,
                         progress < 0.0 ? QString("no audio") : QString("reading waveform…"));
    }
    painter.setRenderHint(QPainter::Antialiasing, true);

    // sample curves densely only where the gain line bends
    const QRect lane = volumeLane(rect);
    const auto append = [](QPolygonF& line, double x, double y, bool last) {
        const int n = line.size();
        if (n >= 2 && std::abs(line[n - 1].y() - y) < 0.2 && std::abs(line[n - 2].y() - y) < 0.2 && !last) {
            line[n - 1].setX(x); // extend the flat run
            return;
        }
        line << QPointF(x, y);
    };
    QPolygonF total;
    for (int x = x0; x <= x1 + 1; x += 2) {
        const double u = localAt(x);
        const double fade = env.fadeFactor(u);
        const double totalDb = fade <= 0.0 ? kSilenceDb : env.levelDb(u) + 20.0 * std::log10(fade);
        append(total, x, laneDbToY(lane, totalDb), x + 2 > x1 + 1);
    }
    const bool selectedClip = selectedIds.count(clip.id) > 0;
    // fade spans (timeline x) that intersect the drawn range
    const double inEnd = clip.timelineStart + visibleFade(env.fadeIn);
    const double outStart = clip.timelineStart + clip.sourceDuration - visibleFade(env.fadeOut);
    std::vector<std::pair<int, int>> fadeSpans;
    if (env.fadeIn.active()) fadeSpans.emplace_back(std::max(x0, rect.left()), std::min(x1 + 1, timeToX(inEnd) + 1));
    if (env.fadeOut.active()) fadeSpans.emplace_back(std::max(x0, timeToX(outStart) - 1), std::min(x1 + 1, rect.left() + rect.width()));
    for (const auto& [from, to] : fadeSpans) {
        if (to <= from) continue;
        // shade what the fade removes (between the level and the fade curve)
        QPolygonF level;
        QPolygonF faded;
        for (int x = from; x <= to; x += 2) {
            const double u = localAt(std::min(x, to));
            const double levelDb = env.levelDb(u);
            const double fade = env.fadeFactor(u);
            level << QPointF(x, laneDbToY(lane, levelDb));
            faded << QPointF(x, laneDbToY(lane, fade <= 0.0 ? kSilenceDb : levelDb + 20.0 * std::log10(fade)));
        }
        QPolygonF cut = level;
        for (int i = faded.size() - 1; i >= 0; --i) cut << faded[i];
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 90));
        painter.drawPolygon(cut);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(translucent(colors.audioLevel, 160), 1.0, Qt::DashLine));
        painter.drawPolyline(level);
    }
    painter.setPen(QPen(colors.audioLevel, selectedClip ? 1.6 : 1.25));
    painter.drawPolyline(total);

    // keyframes (pinned to footage): diamonds = straight, circles = eased
    for (int i = 0; i < static_cast<int>(clip.gainKeys.size()); ++i) {
        const GainKey& key = clip.gainKeys[static_cast<size_t>(i)];
        if (key.sourceTime < std::min(map.sourceStart(), map.sourceEnd()) - 1e-6 ||
            key.sourceTime > std::max(map.sourceStart(), map.sourceEnd()) + 1e-6) continue;
        const double kx = timeToX(clip.timelineStart + map.localAt(key.sourceTime));
        if (kx < exposed.left() - 8 || kx > exposed.right() + 8) continue;
        const double ky = laneDbToY(lane, key.gainDb);
        const bool selected = selectedPart == Part::GainKey && selectedPartClip == clip.id && selectedPartIndex == i;
        painter.setPen(QPen(colors.canvas, 1.0));
        painter.setBrush(selected ? colors.ink : colors.audioLevel);
        const double r = selected ? 5.0 : 4.0;
        if (key.smooth) {
            painter.drawEllipse(QPointF(kx, ky), r - 0.5, r - 0.5);
        } else {
            QPolygonF diamond;
            diamond << QPointF(kx, ky - r) << QPointF(kx + r, ky) << QPointF(kx, ky + r) << QPointF(kx - r, ky);
            painter.drawPolygon(diamond);
        }
    }
    painter.setBrush(Qt::NoBrush);

    // fade handles at the top corners (squares; filled when a fade exists)
    const auto drawHandle = [&](int x, bool active, bool selected) {
        const QRect handle(x - kHandle / 2, rect.top() + 1, kHandle, kHandle);
        painter.setPen(QPen(selected ? colors.ink : colors.audioLevel, selected ? 1.6 : 1.0));
        painter.setBrush(active ? colors.audioLevel : colors.audioFill);
        painter.drawRect(handle);
        painter.setBrush(Qt::NoBrush);
    };
    if (rect.width() >= 2 * kHandle + 4) {
        const int inX = rect.left() + std::min(rect.width() - kHandle,
            static_cast<int>(std::round(visibleFade(env.fadeIn) * pixelsPerSecond)) + kHandle / 2);
        const int outX = rect.left() + rect.width() - 1 - std::min(rect.width() - kHandle,
            static_cast<int>(std::round(visibleFade(env.fadeOut) * pixelsPerSecond)) + kHandle / 2);
        drawHandle(inX, env.fadeIn.active(), selectedPart == Part::FadeIn && selectedPartClip == clip.id);
        drawHandle(outX, env.fadeOut.active(), selectedPart == Part::FadeOut && selectedPartClip == clip.id);
    }
}

void Timeline::paintSpeedCurve(QPainter& painter, int trackIndex, const ProjectClip& clip, const QRect& rect, const QRect& exposed) {
    Q_UNUSED(trackIndex);
    const QRect lane = rect.adjusted(0, 3, 0, -3);
    const ClipTimeMap map = clip.timeMap();
    const int x0 = std::max(rect.left(), exposed.left() - 2);
    const int x1 = std::min(rect.left() + rect.width() - 1, exposed.right() + 2);
    painter.fillRect(rect.intersected(exposed.adjusted(-2, 0, 2, 0)), QColor(10, 10, 30, 110));
    // 1x reference line
    painter.setPen(QPen(QColor(160, 170, 255, 110), 1.0, Qt::DashLine));
    const double oneX = speedToY(lane, 1.0);
    painter.drawLine(QPointF(x0, oneX), QPointF(x1, oneX));
    QPolygonF curve;
    for (int x = x0; x <= x1 + 1; x += 2) {
        const double u = std::clamp((x - kHeaderWidth) / pixelsPerSecond - clip.timelineStart, 0.0, clip.sourceDuration);
        curve << QPointF(x, speedToY(lane, std::abs(map.speedAt(u))));
    }
    painter.setPen(QPen(QColor(150, 160, 255, 240), 1.6));
    painter.drawPolyline(curve);
    for (int i = 0; i < static_cast<int>(clip.speed.points.size()); ++i) {
        const SpeedPoint& point = clip.speed.points[static_cast<size_t>(i)];
        const double px = timeToX(clip.timelineStart + map.localAt(point.sourceTime));
        const double py = speedToY(lane, point.speed);
        const bool selected = selectedPart == Part::SpeedPoint && selectedPartClip == clip.id && selectedPartIndex == i;
        painter.setPen(QPen(QColor(20, 20, 50, 255), 1.0));
        painter.setBrush(selected ? QColor(255, 255, 255, 255) : QColor(150, 160, 255, 255));
        painter.drawEllipse(QPointF(px, py), selected ? 5.0 : 4.0, selected ? 5.0 : 4.0);
    }
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QColor(190, 195, 255, 230));
    painter.setFont(timelineFont(10));
    painter.drawText(lane.adjusted(4, 0, -4, 0), Qt::AlignTop | Qt::AlignLeft,
                     clip.speed.points.empty() ? QString("speed %1 · double-click to add a ramp point").arg(speedText(map.constantSpeed()))
                                               : QString("speed ramp · %1 points").arg(clip.speed.points.size()));
}

void Timeline::paintMasterStrip(QPainter& painter) {
    const auto& colors = ThemeManager::instance().palette();
    const int left = headerLeft();
    const QRect corner(left, 0, kHeaderWidth, kRulerHeight);
    painter.fillRect(corner, colors.surface);
    painter.setPen(colors.line);
    painter.drawLine(corner.right(), 0, corner.right(), kRulerHeight);
    painter.drawLine(left, kRulerHeight, corner.right(), kRulerHeight);
    painter.setFont(timelineFont(10, QFont::Bold));
    painter.setPen(colors.inkMuted);
    painter.drawText(QRect(left + 6, 2, 46, 12), Qt::AlignLeft | Qt::AlignVCenter, "MASTER");
    const double db = linearToFaderDb(Project::instance().getMasterVolume());
    painter.setFont(timelineFont(10));
    painter.setPen(colors.inkSubtle);
    painter.drawText(QRect(left + 6, 12, 46, 12), Qt::AlignLeft | Qt::AlignVCenter,
                     db <= kLineMinDb + 1e-9 ? QString::fromUtf8("\xE2\x88\x92\xE2\x88\x9E") : QString::number(db, 'f', 1));
    const QRect groove = masterFaderRect();
    painter.fillRect(QRect(groove.left(), groove.center().y() - 1, groove.width(), 3), colors.lineStrong);
    const int zeroX = groove.left() + static_cast<int>(std::round(faderFraction(0.0) * groove.width()));
    painter.fillRect(QRect(zeroX, groove.top(), 1, groove.height()), colors.inkSubtle);
    const int knobX = groove.left() + static_cast<int>(std::round(faderFraction(db) * groove.width()));
    painter.setPen(QPen(QColor(20, 20, 24, 255), 1.0));
    painter.setBrush(colors.accentLight);
    painter.drawRoundedRect(QRect(knobX - 3, groove.top() - 1, 7, groove.height() + 2), 2, 2);
    painter.setBrush(Qt::NoBrush);
    const QRect meters = masterMeterRect();
    Meter left0 = masterMeters[0];
    Meter right0 = masterMeters[1];
    left0.clip = left0.clip || masterClipped;
    right0.clip = right0.clip || masterClipped;
    paintMeter(painter, QRect(meters.left(), meters.top(), meters.width() / 2 - 1, meters.height()), left0, true);
    paintMeter(painter, QRect(meters.left() + meters.width() / 2 + 1, meters.top(), meters.width() / 2 - 1, meters.height()), right0, true);
}

void Timeline::paintHeaders(QPainter& painter, const QRect& exposed, const std::vector<int>& tops) {
    const auto& colors = ThemeManager::instance().palette();
    Q_UNUSED(exposed);
    const auto& tracks = Project::instance().getTracks();
    const int left = headerLeft();
    const int count = static_cast<int>(tracks.size());
    const int bottom = count > 0 ? tops.back() : kRulerHeight + kVideoTrackHeight;
    painter.fillRect(QRect(left, kRulerHeight, kHeaderWidth, std::max(bottom, height()) - kRulerHeight), colors.surface);
    const bool anySolo = std::any_of(tracks.begin(), tracks.end(), [&](const TimelineTrack& t) {
        return t.solo && (t.type == TimelineTrackType::Audio || legacyAudio());
    });
    const int videos = TrackLayout::videoCount(tracks);
    for (int row = 0; row < count; ++row) {
        const int i = TrackLayout::flipVideoBand(row, videos);
        const TimelineTrack& track = tracks[i];
        const QRect header(left, tops[row], kHeaderWidth, tops[row + 1] - tops[row]);
        const bool audio = track.type == TimelineTrackType::Audio;
        const int number = audio ? i - videos + 1 : i + 1;
        if (header.bottom() < exposed.top()) continue;
        if (header.top() > exposed.bottom()) break;
        const bool audible = audio || legacyAudio();
        const QString tag = (audio ? QString("A%1") : QString("V%1")).arg(number);
        const QColor trackColor = trackColorOf(track);
        if (i == selectedTrack) painter.fillRect(header, colors.accentSoft);
        // track colour strip (full strength on the selected track)
        QColor strip = trackColor;
        if (i != selectedTrack) strip.setAlpha(150);
        painter.fillRect(QRect(header.left(), header.top(), 4, std::max(1, header.height() - 1)), strip);
        painter.setPen(colors.line);
        painter.drawLine(header.left(), header.bottom(), header.right(), header.bottom());

        // silenced: muted, or another track is soloed
        const bool silenced = audible && (track.muted || (anySolo && !track.solo));
        const QStringList buttons = headerButtons(i);
        const int nameRight = buttons.isEmpty() ? header.right() - 6 : headerButtonRect(i, 0).left() - 3;
        painter.setFont(timelineFont(11, QFont::Bold));
        const QColor tagColor = !track.color.empty() ? LabelUi::readable(trackColor)
                                                     : (audio ? colors.audio : colors.accentHover);
        const QRect target(header.left() + 6, header.top() + 3, 26, 17);
        painter.setPen(track.targeted ? tagColor : colors.lineStrong);
        painter.setBrush(track.targeted ? tagColor : colors.raised);
        painter.drawRoundedRect(target, 3, 3);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(track.targeted ? (tagColor.lightnessF() < 0.48 ? QColor(Qt::white) : QColor(Qt::black)) : tagColor);
        painter.drawText(target, Qt::AlignCenter, tag);
        painter.setFont(timelineFont(11));
        painter.setPen(track.hidden || silenced ? colors.inkDisabled : colors.inkMuted);
        const QFontMetrics metrics(painter.font());
        const QString name = metrics.elidedText(QString::fromStdString(track.name).toUpper(), Qt::ElideRight,
                                                std::max(0, nameRight - (header.left() + 36)));
        painter.drawText(QRect(header.left() + 36, header.top() + 3, std::max(0, nameRight - (header.left() + 36)), 16),
                         Qt::AlignLeft | Qt::AlignVCenter, name);

        // toggle buttons: lit when on
        for (int slot = 0; slot < buttons.size(); ++slot) {
            const QString& what = buttons[slot];
            const QRect button = headerButtonRect(i, slot);
            bool on = false;
            QColor lit(232, 163, 58, 255);
            QString letter;
            if (what == "mute") { on = track.muted; letter = "M"; lit = QColor(232, 163, 58, 255); }
            else if (what == "solo") { on = track.solo; letter = "S"; lit = QColor(108, 203, 95, 255); }
            else if (what == "lock") { on = track.locked; letter = "L"; lit = QColor(150, 160, 255, 255); }
            else if (what == "hide") { on = track.hidden; letter = "H"; lit = QColor(170, 170, 178, 255); }
            if (what == "sync") {
                // sync lock: on by default, so it is drawn quietly when on and
                // crossed out when off (the state worth noticing)
                const bool syncOn = track.syncLocked && !track.locked;
                const QColor ink = track.syncLocked ? colors.audio : colors.inkSubtle;
                painter.setPen(QPen(track.syncLocked ? colors.audio : colors.lineStrong, 1.0));
                painter.setBrush(colors.raised);
                painter.drawRoundedRect(button, 3, 3);
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(ink, 1.2));
                const QPointF c = QRectF(button).center();
                painter.drawLine(QPointF(c.x() - 4.5, c.y() - 2), QPointF(c.x() + 4.5, c.y() - 2));
                painter.drawLine(QPointF(c.x() + 2.5, c.y() - 4), QPointF(c.x() + 4.5, c.y() - 2));
                painter.drawLine(QPointF(c.x() - 4.5, c.y() + 2), QPointF(c.x() + 4.5, c.y() + 2));
                painter.drawLine(QPointF(c.x() - 2.5, c.y() + 4), QPointF(c.x() - 4.5, c.y() + 2));
                if (!track.syncLocked) {
                    painter.setPen(QPen(QColor(232, 120, 90, 255), 1.3));
                    painter.drawLine(QPointF(button.left() + 3, button.bottom() - 2), QPointF(button.right() - 3, button.top() + 2));
                }
                Q_UNUSED(syncOn);
                continue;
            }
            painter.setPen(QPen(on ? lit : colors.lineStrong, 1.0));
            painter.setBrush(on ? lit : colors.raised);
            painter.drawRoundedRect(button, 3, 3);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(on ? QColor(Qt::black) : colors.inkMuted);
            painter.setFont(timelineFont(10, QFont::Bold));
            painter.drawText(button, Qt::AlignCenter, letter);
        }

        // second line: states that have no button, and layer effects
        const bool layerFx = !track.layerEffects.empty() || !track.layerMasks.empty();
        if (header.height() >= 32) {
            QStringList states;
            if (anySolo && audible && !track.solo && !track.muted) states << "SOLO'D OUT";
            if (layerFx) states << "LAYER FX";
            if (!states.isEmpty()) {
                painter.setFont(timelineFont(10));
                painter.setPen(colors.inkSubtle);
                painter.drawText(QRect(header.left() + 7, header.top() + 18, kHeaderWidth - 18, 10),
                                 Qt::AlignLeft | Qt::AlignVCenter, states.join(" · "));
            }
        }

        // track fader and meter
        const QRect fader = headerFaderRect(i);
        if (!fader.isNull()) {
            const double db = linearToFaderDb(track.volume);
            painter.fillRect(QRect(fader.left(), fader.center().y() - 1, fader.width(), 3), colors.lineStrong);
            const int zeroX = fader.left() + static_cast<int>(std::round(faderFraction(0.0) * fader.width()));
            painter.fillRect(QRect(zeroX, fader.top(), 1, fader.height()), colors.inkSubtle);
            const int knobX = fader.left() + static_cast<int>(std::round(faderFraction(db) * fader.width()));
            painter.setPen(QPen(QColor(20, 20, 24, 255), 1.0));
            painter.setBrush(silenced ? colors.inkDisabled : colors.audio);
            painter.drawRoundedRect(QRect(knobX - 3, fader.top() - 1, 7, fader.height() + 2), 2, 2);
            painter.setBrush(Qt::NoBrush);
            painter.setFont(timelineFont(10));
            painter.setPen(colors.inkSubtle);
            painter.drawText(QRect(fader.right() + 4, fader.top() - 3, 34, 14), Qt::AlignLeft | Qt::AlignVCenter,
                             db <= kLineMinDb + 1e-9 ? QString::fromUtf8("\xE2\x88\x92\xE2\x88\x9E") : QString::number(db, 'f', 1));
        }
        if (audible && i < static_cast<int>(trackMeters.size())) {
            paintMeter(painter, QRect(header.right() - 6, header.top() + 3, 4, header.height() - 6),
                       trackMeters[static_cast<size_t>(i)], true);
        }
    }
    painter.setPen(colors.line);
    painter.drawLine(left + kHeaderWidth, kRulerHeight, left + kHeaderWidth, height());
    paintMasterStrip(painter);
}

void Timeline::paintContents(QPainter& painter, const QRect& exposed, const std::vector<int>& tops, int tracksBottom) {
    const auto& colors = ThemeManager::instance().palette();
    const auto& tracks = Project::instance().getTracks();
    const int axisLeft = draggingClip ? kHeaderWidth : headerLeft() + kHeaderWidth;
    auto spanVisible = [&exposed](int left, int right, int margin) {
        return right + margin >= exposed.left() && left - margin <= exposed.right();
    };
    const std::map<std::string, std::vector<TimelineEdit::DuplicateRange>> duplicates =
        showDuplicateFrames ? TimelineEdit::duplicateFrames(Project::instance().getTracks())
                            : std::map<std::string, std::vector<TimelineEdit::DuplicateRange>>{};

    // fonts used inside the per-clip and per-transition loops, built once
    const QFont buttonFont = timelineFont(11, QFont::Bold);
    const QFont transitionLabelFont = timelineFont(10);
    const QFont clipFont = timelineFont(12);
    const QFont badgeFont = timelineFont(10, QFont::Bold);

    painter.fillRect(exposed, colors.canvas);

    // track rows: separators, plus a tint for the selected track
    const int videos = TrackLayout::videoCount(tracks);
    for (int row = 0; row < static_cast<int>(tracks.size()); ++row) {
        const int i = TrackLayout::flipVideoBand(row, videos);
        const int y = tops[row];
        const int h = tops[row + 1] - y;
        if (y + h < exposed.top()) continue;
        if (y > exposed.bottom()) break;
        if (i == selectedTrack) painter.fillRect(QRect(axisLeft, y, width() - axisLeft, h), translucent(colors.accent, 10));
        painter.setPen(colors.line);
        painter.drawLine(exposed.left(), y + h, exposed.right(), y + h);
    }

    // ruler
    painter.fillRect(QRect(exposed.left(), 0, exposed.width(), kRulerHeight), colors.surface);
    painter.setPen(colors.line);
    painter.drawLine(exposed.left(), kRulerHeight, exposed.right(), kRulerHeight);
    painter.setPen(colors.inkSubtle);
    painter.setFont(timelineFont(11));
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFps);
    const double framePixels = pixelsPerSecond / sequenceFps;
    const double labelWidth = painter.fontMetrics().horizontalAdvance("00:00:00:00") + 12;
    const qint64 base = grid.nominal();
    qint64 step = base;
    if (framePixels * base >= labelWidth) {
        for (const int n : {1, 2, 3, 4, 5, 6, 8, 10, 12, 15, 20, 24, 30, 60}) {
            if (base % n == 0 && n * framePixels >= labelWidth) {
                step = n;
                break;
            }
        }
    } else {
        for (const int seconds : {2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 14400}) {
            step = seconds * base;
            if (step * framePixels >= labelWidth) break;
        }
    }
    const auto start = std::max<qint64>(0, grid.containing(xToTime(exposed.left() - int(labelWidth))));
    const auto last = grid.containing(xToTime(exposed.right() + 16));
    const auto stride = framePixels >= 5.0 ? qint64(1) : step;
    for (auto frame = start / step * step; frame <= last; frame += stride) {
        const int x = timeToX(grid.seconds(frame));
        if (frame % step) {
            painter.setPen(colors.lineStrong);
            painter.drawLine(x, 21, x, kRulerHeight);
            continue;
        }
        painter.setPen(colors.inkMuted);
        painter.drawLine(x, 15, x, kRulerHeight);
        const auto label = Timecode::format(grid.seconds(frame), sequenceFps);
        painter.drawText(x + 2, 12, step < base ? label : label.left(label.lastIndexOf(':')));
    }

    for (const auto& track : tracks) {
        if (track.type == TimelineTrackType::Audio) continue;
        for (const auto& trans : track.transitions) {
            const int cutX = timeToX(trans.cutTime);
            const int startX = timeToX(trans.cutTime - trans.duration / 2.0);
            const int endX = timeToX(trans.cutTime + trans.duration / 2.0);
            if (!spanVisible(startX, endX, 6)) continue;
            painter.fillRect(QRect(startX, 19, std::max(2, endX - startX), 5), translucent(colors.accent, 220));
            QPolygon marker;
            marker << QPoint(cutX - 4, 2) << QPoint(cutX + 4, 2) << QPoint(cutX, 8);
            painter.setBrush(colors.accent);
            painter.setPen(Qt::NoPen);
            painter.drawPolygon(marker);
            painter.setPen(QPen(translucent(colors.accentHover, 180), 1));
            painter.drawLine(cutX, 8, cutX, kRulerHeight);
        }
    }

    // completed stacked previews sit above the transition strip in the ruler
    for (const auto& [begin, end] : stackRanges) {
        const int x1 = timeToX(begin);
        const int x2 = timeToX(end);
        if (spanVisible(x1, x2, 2)) {
            painter.fillRect(QRect(x1, 15, std::max(2, x2 - x1), 3), QColor(46, 185, 113));
        }
    }
    if (inPoint >= 0.0 && outPoint > inPoint) {
        const int x1 = timeToX(inPoint);
        const int x2 = timeToX(outPoint);
        painter.fillRect(QRect(x1, kRulerHeight, std::max(2, x2 - x1), height() - kRulerHeight), translucent(colors.accent, 30));
    }
    for (const auto& [point, colour] : {std::pair{inPoint, colors.accent}, std::pair{outPoint, colors.accentHover}}) {
        if (point < 0.0) continue;
        const int x = timeToX(point);
        painter.setPen(QPen(colour, 2));
        painter.drawLine(x, 0, x, height());
        QPolygon tri;
        tri << QPoint(x - 5, 0) << QPoint(x + 5, 0) << QPoint(x, 7);
        painter.setBrush(colour);
        painter.setPen(Qt::NoPen);
        painter.drawPolygon(tri);
    }

    const bool hasAnyClips = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& t) { return !t.clips.empty(); });
    if (!hasAnyClips) {
        QRect well = rect();
        if (const auto* area = scrollArea()) {
            const auto* viewport = area->viewport();
            well = well.intersected(QRect(mapFrom(viewport, QPoint()), viewport->size()));
        }
        well.setLeft(axisLeft);
        well.setTop(std::max(kRulerHeight, well.top()));
        well.adjust(12, 0, -12, 0);
        painter.setPen(colors.inkMuted);
        QFont hint = font();
        hint.setPixelSize(std::max(12, ThemeManager::instance().current().fontSize));
        painter.setFont(hint);
        const auto key = ShortcutManager::instance().displayText("file.import");
        const auto message = key.isEmpty() ? QString("Drop media here or choose File > Import")
                                           : QString("Drop media here or press %1 to import").arg(key);
        if (well.isValid()) {
            painter.drawText(well, Qt::AlignCenter, painter.fontMetrics().elidedText(message, Qt::ElideRight, well.width()));
        }
    }

    const bool anySolo = std::any_of(tracks.begin(), tracks.end(), [&](const TimelineTrack& t) {
        return t.solo && (t.type == TimelineTrackType::Audio || legacyAudio());
    });
    for (int row = 0; row < static_cast<int>(tracks.size()); ++row) {
        const size_t tIdx = static_cast<size_t>(TrackLayout::flipVideoBand(row, videos));
        const TimelineTrack& track = tracks[tIdx];
        const int y = tops[row];
        const int rowHeight = tops[row + 1] - y;
        if (y + rowHeight + 3 < exposed.top()) continue;
        if (y > exposed.bottom() + 3) break;
        const bool isAudioTrack = track.type == TimelineTrackType::Audio;
        const bool audible = isAudioTrack || legacyAudio();
        const bool silenced = audible && (track.muted || (anySolo && !track.solo));
        for (int cIdx = 0; cIdx < static_cast<int>(track.clips.size()); ++cIdx) {
            const auto& clip = track.clips[cIdx];
            const QRect rect = clipRectAt(y, rowHeight, isAudioTrack, clip);
            const bool clipVisible = spanVisible(rect.left(), rect.left() + rect.width(), 4);
            if (clipVisible) {
                // disabled clips (clip > enable off) stay visible but dimmed
                painter.setOpacity((track.hidden ? 0.35 : (silenced ? 0.5 : 1.0)) * (clip.enabled ? 1.0 : 0.45));
                // label colour (the clip's, else the track's): a dark tint of it
                // as the body and the colour itself as the border
                const bool labelled = !clip.label.empty() || !track.color.empty();
                const QColor labelColor = labelled ? QColor(LabelUi::color(effectiveLabel(track, clip), defaultTrackHex(track)))
                                                   : QColor(0, 0, 0, 0);
                if (labelled) {
                    const QColor body(8 + labelColor.red() * 30 / 100, 8 + labelColor.green() * 30 / 100,
                                      10 + labelColor.blue() * 30 / 100, 225);
                    painter.fillRect(rect, body);
                } else {
                    painter.fillRect(rect, isAudioTrack ? colors.audioFill : colors.accentSelected);
                }
                const bool showThumbnails = !isAudioTrack && thumbnails != Thumbnails::Off && rect.height() >= 14;
                if (showThumbnails) {
                    const bool bandAbove = rect.height() >= kNameBand + 16;
                    const QRect pictures = bandAbove
                        ? QRect(rect.left() + 1, rect.top() + kNameBand, rect.width() - 1, rect.height() - kNameBand)
                        : rect.adjusted(1, 1, 0, 0);
                    paintThumbnails(painter, clip, pictures, exposed);
                    const QColor edge = labelled ? labelColor : colors.accent;
                    painter.fillRect(QRect(rect.left(), rect.top(), rect.width(), std::min(kNameBand, rect.height())),
                                     QColor(edge.red() * 55 / 100, edge.green() * 55 / 100, edge.blue() * 55 / 100,
                                            bandAbove ? 255 : 190));
                }
                if (track.locked) painter.fillRect(rect, QBrush(QColor(255, 255, 255, 18), Qt::BDiagPattern));
                if (!clip.enabled) painter.fillRect(rect, QBrush(QColor(0, 0, 0, 150), Qt::FDiagPattern));
                const bool isSelected = selectedIds.count(clip.id) > 0;
                if (isSelected) painter.fillRect(rect, QColor(255, 255, 255, 26));

                if (isAudioTrack) paintAudioClip(painter, static_cast<int>(tIdx), clip, rect, exposed);

                if (isSelected) {
                    painter.setPen(QPen(colors.accentLight, clip.id == primaryId ? 2.5 : 2.0));
                } else if (labelled) {
                    painter.setPen(QPen(labelColor, 1.0));
                } else {
                    painter.setPen(QPen(isAudioTrack ? colors.audio : colors.accent, 1.0));
                }
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(rect);

                int nameInset = isAudioTrack ? kHandle + 4 : 5;
                const int textTop = rect.top();
                // with thumbnails, the name sits in the band above them
                const int textHeight = isAudioTrack ? kFadeBand + 6 : (showThumbnails ? kNameBand : rect.height());
                if (!clip.linkId.empty()) {
                    // chain glyph: this clip is linked (moves/selects with its partner)
                    const QPoint c(rect.left() + nameInset + 4, textTop + textHeight / 2);
                    painter.setPen(QPen(isSelected ? QColor("#FFFFFF") : colors.accentLight, 1.3));
                    painter.drawEllipse(QRect(c.x() - 5, c.y() - 3, 6, 6));
                    painter.drawEllipse(QRect(c.x() - 1, c.y() - 3, 6, 6));
                    nameInset += 13;
                }
                QString clipName = QString::fromStdString(clip.name);
                if (!clip.enabled) clipName = "[OFF] " + clipName;
                if (isAudioTrack && clip.gainKeys.empty() && std::abs(clip.volume - 1.0) > 1e-6) {
                    clipName += "  " + dbText(ClipGain::linearToDb(clip.volume));
                }
                // speed badge on the right: 2x, 0.5x, reversed, ramp
                int badgeWidth = 0;
                if (!clip.speed.isIdentity()) {
                    QString badge = clip.speed.hold ? QString("HOLD")
                                  : clip.speed.isRamp() ? QString("RAMP") : speedText(ClipTime::clampSpeed(clip.speed.speed));
                    if (clip.speed.reverse && !clip.speed.hold) badge = QString::fromUtf8("\xE2\x97\x80 ") + badge;
                    if (isAudioTrack && clip.preservePitch) badge += " PITCH";
                    painter.setFont(badgeFont);
                    const QFontMetrics fm(badgeFont);
                    badgeWidth = fm.horizontalAdvance(badge) + 8;
                    if (rect.width() > badgeWidth + 20) {
                        const QRect pill(rect.right() - badgeWidth - (isAudioTrack ? kHandle + 3 : 3), textTop + 2, badgeWidth, 11);
                        painter.setPen(Qt::NoPen);
                        painter.setBrush(QColor(40, 40, 90, 230));
                        painter.drawRoundedRect(pill, 3, 3);
                        painter.setBrush(Qt::NoBrush);
                        painter.setPen(QColor(200, 205, 255, 255));
                        painter.drawText(pill, Qt::AlignCenter, badge);
                    } else {
                        badgeWidth = 0;
                    }
                }
                painter.setFont(clipFont);
                const bool darkBand = labelled || showThumbnails;
                painter.setPen(darkBand ? QColor(Qt::white) : colors.ink);
                const QRect nameRect(rect.left() + nameInset, textTop, std::max(0, rect.width() - nameInset - badgeWidth - 30), textHeight);
                painter.drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(clipFont).elidedText(clipName, Qt::ElideRight, nameRect.width()));

                // [fx]: the clip has effects (its own, or its track's list in
                // older projects)
                if (!isAudioTrack && (clip.useClipEffects ? !clip.effects.empty() : !track.effects.empty())) {
                    painter.setPen(darkBand ? QColor(Qt::white) : colors.accentLight);
                    painter.drawText(QRect(rect.left(), textTop, std::max(0, rect.width() - 5 - badgeWidth), textHeight),
                                     Qt::AlignRight | Qt::AlignVCenter, "[FX]");
                }

                // mask keyframes as small diamonds along the clip's bottom edge
                // (content time, mapped to where that footage plays)
                if (!isAudioTrack && !clip.masks.empty()) {
                    // each mask's keys in that mask's colour
                    painter.setPen(Qt::NoPen);
                    const auto map = clip.timeMap();
                    for (const ClipMask& mask : clip.masks) {
                        painter.setBrush(maskColorOf(mask));
                        for (double keyTime : maskKeyTimes(mask)) {
                            if (!ClipTime::visibleKey(keyTime, map.sourceSpan(), map.reversed())) continue;
                            const int kx = timeToX(clip.timelineStart + map.localAt(clip.sourceStart + keyTime));
                            if (!spanVisible(kx - 4, kx + 4, 0)) continue;
                            const int ky = rect.bottom();
                            QPolygon diamond;
                            diamond << QPoint(kx, ky - 3) << QPoint(kx + 3, ky) << QPoint(kx, ky + 3) << QPoint(kx - 3, ky);
                            painter.drawPolygon(diamond);
                        }
                    }
                    painter.setBrush(Qt::NoBrush);
                }
                if (speedCurveClips.count(clip.id) && !clip.speed.hold) paintSpeedCurve(painter, static_cast<int>(tIdx), clip, rect, exposed);
                // duplicate frame markers: a stripe under footage another clip also shows
                if (!isAudioTrack && showDuplicateFrames) {
                    const auto found = duplicates.find(clip.id);
                    if (found != duplicates.end()) {
                        const QColor stripes[] = {colors.accent, colors.audio, "#E8B43C", "#8A7CFF",
                                                  "#51B858", "#FF8A3C", "#4FA3FF", "#E855F4"};
                        for (const auto& range : found->second) {
                            const int x0 = std::max(rect.left(), timeToX(range.start));
                            const int x1 = std::min(rect.left() + rect.width(), timeToX(range.end));
                            if (x1 <= x0) continue;
                            painter.fillRect(QRect(x0, rect.bottom() - 3, x1 - x0, 4), stripes[range.group % std::size(stripes)]);
                        }
                    }
                }
                painter.setOpacity(1.0);
            }
        }
        if (!track.locked && !isAudioTrack && currentTool == Tool::Selection && !draggingClip) {
            for (const auto& cut : TimelineEdit::transitionCuts(track)) {
                const int bx = timeToX(cut.time());
                if (!spanVisible(bx, bx, 9)) continue;
                const int by = y + 10;
                painter.setPen(QPen(colors.accent, 1.5));
                painter.setBrush(colors.accentSoft);
                painter.drawEllipse(QPoint(bx, by), 7, 7);
                painter.setPen(colors.accentLight);
                painter.setFont(buttonFont);
                painter.drawText(QRect(bx - 5, by - 6, 10, 12), Qt::AlignCenter, "+");
                painter.setBrush(Qt::NoBrush);
            }
        }
        if (isAudioTrack) {
            // crossfades: the two gain curves over the clips, and a lane box
            // with handles (drag to change the duration) as for video
            const int laneY = y + rowHeight - 9;
            const int laneH = 6;
            const int kHandleW = 5;
            for (int tIdx2 = 0; tIdx2 < static_cast<int>(track.transitions.size()); ++tIdx2) {
                const auto& trans = track.transitions[tIdx2];
                const AudioTransitions::Info* audioInfo = AudioTransitions::find(trans.pluginId);
                if (!audioInfo) continue;
                const double halfDur = trans.duration / 2.0;
                const int startX = timeToX(trans.cutTime - halfDur);
                const int endX = timeToX(trans.cutTime + halfDur);
                const int w = std::max(endX - startX, 8);
                if (!spanVisible(startX, startX + w, 4)) continue;
                const bool isSel = (static_cast<int>(tIdx) == selectedTransTrackIndex && tIdx2 == selectedTransIndex);
                const QRect area(startX, y + kFadeBand + 2, w, std::max(6, rowHeight - kFadeBand - 14));
                painter.fillRect(area, translucent(colors.audio, isSel ? 46 : 26));
                QPainterPath outPath;
                QPainterPath inPath;
                const int steps = std::clamp(w / 3, 8, 64);
                for (int s = 0; s <= steps; ++s) {
                    const double p = static_cast<double>(s) / steps;
                    const double x = area.left() + p * area.width();
                    const double yOut = area.bottom() - AudioTransitions::outgoing(audioInfo->curve, p) * (area.height() - 1);
                    const double yIn = area.bottom() - AudioTransitions::incoming(audioInfo->curve, p) * (area.height() - 1);
                    if (s == 0) {
                        outPath.moveTo(x, yOut);
                        inPath.moveTo(x, yIn);
                    } else {
                        outPath.lineTo(x, yOut);
                        inPath.lineTo(x, yIn);
                    }
                }
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(QColor(255, 184, 210, 210), 1.4));
                painter.drawPath(outPath);
                painter.setPen(QPen(QColor(130, 232, 232, 225), 1.4));
                painter.drawPath(inPath);
                painter.setRenderHint(QPainter::Antialiasing, false);

                const QRect transRect(startX, laneY, w, laneH);
                painter.fillRect(transRect, QColor(20, 70, 72, 220));
                painter.setPen(QPen(isSel ? colors.ink : colors.audio, isSel ? 2.0 : 1.0));
                painter.drawRect(transRect);
                if (w > 60) {
                    painter.setPen(colors.ink);
                    painter.setFont(transitionLabelFont);
                    const QFontMetrics fm(transitionLabelFont);
                    painter.drawText(QRect(startX + 3, laneY - 11, w - 6, 10), Qt::AlignCenter | Qt::TextSingleLine,
                                     fm.elidedText(QString::fromUtf8(audioInfo->name), Qt::ElideRight, w - 6));
                }
                for (const QRect& handle : {QRect(startX, laneY, kHandleW, laneH), QRect(endX - kHandleW, laneY, kHandleW, laneH)}) {
                    painter.fillRect(handle, translucent(colors.audio, 230));
                    painter.setPen(colors.audio);
                    painter.drawRect(handle);
                }
            }
            continue;
        }
        const int laneY = y + rowHeight - 9;
        const int laneH = 6;
        const int kHandleW = 5;
        for (int tIdx2 = 0; tIdx2 < static_cast<int>(track.transitions.size()); ++tIdx2) {
            const auto& trans = track.transitions[tIdx2];
            const double halfDur = trans.duration / 2.0;
            const int startX = timeToX(trans.cutTime - halfDur);
            const int endX = timeToX(trans.cutTime + halfDur);
            const int w = std::max(endX - startX, 8);
            const QRect transRect(startX, laneY, w, laneH);
            const int transCutX = timeToX(trans.cutTime);
            if (!spanVisible(std::min(startX, transCutX), std::max(startX + w, transCutX), 4)) continue;

            const bool isSel = (static_cast<int>(tIdx) == selectedTransTrackIndex && tIdx2 == selectedTransIndex);
            painter.fillRect(transRect, translucent(colors.accentSoftHover, 210));
            painter.setPen(QPen(isSel ? Qt::white : colors.accent, isSel ? 2.0 : 1.0));
            painter.drawRect(transRect);

            const auto statusIt = transitionStatus.find(trans.id);
            if (w > 60) {
                QString plugName = QString::fromStdString(trans.pluginId).section('/', -1);
                if (auto* pluginMeta = PluginManager::instance().findPlugin(trans.pluginId)) {
                    plugName = QString::fromStdString(pluginMeta->name);
                }
                if (statusIt != transitionStatus.end()) plugName += " · " + statusIt->second;
                painter.setPen(colors.accentLight);
                painter.setFont(transitionLabelFont);
                const QFontMetrics fm(transitionLabelFont);
                const QString elided = fm.elidedText(plugName, Qt::ElideRight, w - 6);
                painter.drawText(QRect(startX + 3, laneY - 11, w - 6, 10), Qt::AlignCenter | Qt::TextSingleLine, elided);
            }

            const QRect lHandle(startX, laneY, kHandleW, laneH);
            painter.fillRect(lHandle, translucent(colors.accent, 220));
            painter.setPen(colors.accentHover);
            painter.drawRect(lHandle);
            const QRect rHandle(endX - kHandleW, laneY, kHandleW, laneH);
            painter.fillRect(rHandle, translucent(colors.accent, 220));
            painter.setPen(colors.accentHover);
            painter.drawRect(rHandle);

            painter.setPen(QPen(translucent(colors.accentLight, 90), 1, Qt::DashLine));
            painter.drawLine(transCutX, y + 2, transCutX, y + rowHeight - 2);
        }
    }

    if (!activeEffectId.isEmpty() && !activeParamName.isEmpty()) {
        const int kfLaneY = tracksBottom + 10;
        const int kfLaneH = height() - kfLaneY - 10;
        if (kfLaneH > 15) {
            painter.fillRect(axisLeft, kfLaneY, width() - axisLeft, kfLaneH, colors.surface);
            painter.setPen(colors.line);
            painter.drawRect(axisLeft, kfLaneY, width() - axisLeft, kfLaneH);
            painter.setPen(colors.inkMuted);
            painter.drawText(axisLeft + 10, kfLaneY + 15, QString("Keyframes: %1 - %2").arg(activeEffectId, activeParamName));

            QList<QPointF> kfPoints;
            auto appendKeyframes = [&](const std::vector<AppliedEffect>& effects) {
                for (const auto& eff : effects) {
                    if (activeEffectInstance.isEmpty() ? QString::fromStdString(eff.pluginId) != activeEffectId
                                                       : QString::fromStdString(eff.instanceId) != activeEffectInstance) continue;
                    for (const auto& param : eff.parameters) {
                        if (QString::fromStdString(param.name) != activeParamName) continue;
                        for (const auto& kf : param.curve.getKeyframes()) {
                            const int kfX = timeToX(kf.time);
                            const double normVal = (param.maxVal > param.minVal)
                                ? (kf.value - param.minVal) / (param.maxVal - param.minVal)
                                : 0.5;
                            const int kfY = kfLaneY + kfLaneH - 10 - static_cast<int>(normVal * (kfLaneH - 20));
                            kfPoints.append(QPointF(kfX, kfY));
                        }
                    }
                }
            };
            for (const auto& track : tracks) {
                appendKeyframes(track.layerEffects);
                appendKeyframes(track.effects);
                for (const auto& clip : track.clips) {
                    if (clip.useClipEffects) appendKeyframes(clip.effects);
                }
            }
            std::sort(kfPoints.begin(), kfPoints.end(), [](const QPointF& a, const QPointF& b) { return a.x() < b.x(); });
            if (kfPoints.size() > 1) {
                painter.setPen(QPen(colors.accent, 1.0, Qt::DashLine));
                for (int i = 0; i < kfPoints.size() - 1; ++i) painter.drawLine(kfPoints[i], kfPoints[i + 1]);
            }
            for (const auto& pt : kfPoints) {
                const int kfX = static_cast<int>(pt.x());
                const int kfY = static_cast<int>(pt.y());
                QPolygon diamond;
                diamond << QPoint(kfX, kfY - 4) << QPoint(kfX + 4, kfY) << QPoint(kfX, kfY + 4) << QPoint(kfX - 4, kfY);
                painter.setBrush(colors.accentHover);
                painter.drawPolygon(diamond);
                painter.setBrush(Qt::NoBrush);
            }
        }
    }

    if (gapHighlightTrack >= 0 && gapHighlightTrack < static_cast<int>(tracks.size())) {
        const int x1 = timeToX(gapHighlightStart);
        const int x2 = timeToX(gapHighlightEnd);
        const int row = TrackLayout::flipVideoBand(gapHighlightTrack, videos);
        const int top = tops[row];
        const QRect gap(x1, top + 1, std::max(2, x2 - x1), tops[row + 1] - top - 2);
        painter.fillRect(gap, QColor(255, 236, 190, 38));
        painter.setPen(QPen(QColor(255, 236, 190, 160), 1.0, Qt::DashLine));
        painter.drawRect(gap);
        const QRect visible = gap.intersected(exposed).adjusted(7, 0, -5, 0);
        const QString caption = QString("Gap · %1 s").arg(gapHighlightEnd - gapHighlightStart, 0, 'f', 2);
        if (visible.width() > painter.fontMetrics().horizontalAdvance(caption)) {
            painter.drawText(visible, Qt::AlignVCenter | Qt::AlignLeft, caption);
        }
    }

    if (currentTool == Tool::Razor && razorTrack >= 0 && razorTrack < static_cast<int>(tracks.size())) {
        // where a click would cut: this track, or every track with shift
        const int x = timeToX(razorTime);
        const int row = TrackLayout::flipVideoBand(razorTrack, videos);
        const int top = razorAllTracks ? kRulerHeight : tops[row];
        const int bottom = razorAllTracks ? tracksBottom : tops[row + 1];
        painter.setPen(QPen(QColor(255, 236, 190, 230), 1.0, Qt::DashLine));
        painter.drawLine(x, top, x, bottom);
    }

    if (marqueeActive) {
        const QRect band = QRect(marqueeOrigin, marqueeCurrent).normalized();
        painter.setPen(QPen(colors.accentHover, 1.0, Qt::DashLine));
        painter.setBrush(translucent(colors.accent, 40));
        painter.drawRect(band);
        painter.setBrush(Qt::NoBrush);
    }
}

void Timeline::paintDragBackground(QPainter& painter, const QRect& exposed, const std::vector<int>& tops, int tracksBottom) {
    auto* area = scrollArea();
    if (!area) return paintContents(painter, exposed, tops, tracksBottom);
    const auto* viewport = area->viewport();
    const QRect view = QRect(mapFrom(viewport, QPoint()), viewport->size()).intersected(rect());
    if (view.isEmpty() || !view.contains(exposed)) return paintContents(painter, exposed, tops, tracksBottom);

    // cache one viewport, never a pixmap the length of the sequence
    const qreal dpr = devicePixelRatioF();
    QRegion dirty;
    if (dragView.size() != view.size() || dragBackground.devicePixelRatio() != dpr || dragScale != pixelsPerSecond) {
        dragBackground = QPixmap(static_cast<int>(std::ceil(view.width() * dpr)), static_cast<int>(std::ceil(view.height() * dpr)));
        if (dragBackground.isNull()) return paintContents(painter, exposed, tops, tracksBottom);
        dragBackground.setDevicePixelRatio(dpr);
        dragScale = pixelsPerSecond;
        dirty = view;
    } else if (view != dragView) {
        const QPointF offset = QPointF(dragView.topLeft() - view.topLeft()) * dpr;
        if (view.intersects(dragView) && QPointF(offset.toPoint()) == offset) {
            dragBackground.scroll(qRound(offset.x()), qRound(offset.y()), dragBackground.rect());
            dirty = QRegion(view).subtracted(dragView);
        } else {
            dirty = view;
        }
    }
    dragView = view;
    if (!dirty.isEmpty()) {
        QPainter background(&dragBackground);
        background.setRenderHint(QPainter::Antialiasing);
        background.translate(-view.topLeft());
        for (const auto& strip : dirty) {
            background.save();
            background.setClipRect(strip);
            paintContents(background, strip, tops, tracksBottom);
            background.restore();
        }
    }
    painter.drawPixmap(view.topLeft(), dragBackground);
}

void Timeline::paintDropPreview(QPainter& painter, const QRect& exposed, const std::vector<int>& tops) {
    const auto& colors = ThemeManager::instance().palette();
    const int axisLeft = headerLeft() + kHeaderWidth;
    const int count = static_cast<int>(tops.size()) - 1;
    const int videos = draggingClip ? dragVideos : TrackLayout::videoCount(Project::instance().getTracks());
    const QColor videoColor = colors.accentHover, audioColor = colors.audio;
    painter.save();
    painter.setClipRect(QRect(axisLeft, kRulerHeight, width() - axisLeft, height() - kRulerHeight), Qt::IntersectClip);
    const auto insertion = [&](int top, int left, int right, const QColor& color) {
        painter.fillRect(QRect(axisLeft, top - 5, width() - axisLeft, 11), QColor(18, 18, 24, 210));
        painter.fillRect(QRect(axisLeft, top, width() - axisLeft, 2), color);
        painter.fillRect(QRect(left, top - 4, std::max(3, right - left), 10).intersected(exposed), color);
    };
    if (mediaDropRow >= 0) {
        const int x = std::max(axisLeft, dragLabelPos.x());
        if (mediaDropRow >= count) {
            if (dropVideo) insertion(tops.front(), x - 3, x + 3, videoColor);
            if (dropAudio) insertion(tops.back(), x - 3, x + 3, audioColor);
        } else {
            const auto color = trackLocked(mediaDropRow) ? QColor("#E24A56") : (mediaDropRow >= videos ? audioColor : videoColor);
            const int row = TrackLayout::flipVideoBand(mediaDropRow, videos);
            const int top = tops[row], h = tops[row + 1] - top;
            painter.fillRect(QRect(axisLeft, top, width() - axisLeft, h), QColor(color.red(), color.green(), color.blue(), 32));
            painter.fillRect(QRect(x - 1, top, 3, h), color);
        }
    } else if (dragTargets.size() == dragSelectedSpans.size() && dragVideos <= count) {
        bool newVideo = false, newAudio = false;
        for (size_t i = 0; i < dragTargets.size(); ++i) {
            const auto [start, end] = dragSelectedSpans[i];
            const auto [row, audio, added] = dragTargets[i];
            const int left = timeToX(start + dragDelta);
            const int right = timeToX(end + dragDelta);
            const auto& accent = audio ? audioColor : videoColor;
            if (added) {
                const int top = audio ? tops.back() : tops.front();
                bool& drawn = audio ? newAudio : newVideo;
                if (!drawn) insertion(top, left, right, accent);
                else painter.fillRect(QRect(left, top - 4, std::max(3, right - left), 10).intersected(exposed), accent);
                drawn = true;
                continue;
            }
            if (row < 0 || row >= count || right < exposed.left() || left > exposed.right()) continue;
            const int display = TrackLayout::flipVideoBand(row, videos);
            const int h = tops[display + 1] - tops[display];
            const QRect ghost(left, tops[display] + 2, std::max(1, right - left), h - (audio ? 4 : 13));
            painter.fillRect(ghost.intersected(exposed), QColor(accent.red(), accent.green(), accent.blue(), 105));
            painter.setPen(QPen(accent, 1.5, dragCopy ? Qt::DashLine : Qt::SolidLine));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(ghost.intersected(exposed.adjusted(-4, -4, 4, 4)));
        }
        if (dragSnapTime >= 0.0) {
            const int x = timeToX(dragSnapTime);
            painter.setPen(QPen(QColor("#FFE19B"), 1.5, Qt::DashLine));
            painter.drawLine(x, kRulerHeight, x, height());
        }
    }
    painter.restore();
}

void Timeline::paintEvent(QPaintEvent* event) {
    const auto& colors = ThemeManager::instance().palette();
    // limit painting to the exposed area, not the full project width
    const QRect exposed = event->rect();
    const auto& tracks = Project::instance().getTracks();
    const int videos = TrackLayout::videoCount(tracks);
    std::vector<int> tops(tracks.size() + 1, kRulerHeight);
    for (int row = 0; row < static_cast<int>(tracks.size()); ++row) {
        tops[row + 1] = tops[row] + trackHeight(TrackLayout::flipVideoBand(row, videos));
    }
    const int tracksBottom = tracks.empty() ? kRulerHeight + kVideoTrackHeight : tops.back();
    const int neededHeight = tracksBottom + (!activeEffectId.isEmpty() ? 100 : 25);
    if (minimumHeight() != neededHeight) setMinimumHeight(neededHeight);
    if (minimumWidth() != contentWidth()) setMinimumWidth(contentWidth());
    const int axisLeft = headerLeft() + kHeaderWidth; // first time-axis pixel not under the header

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (draggingClip) paintDragBackground(painter, exposed, tops, tracksBottom);
    else paintContents(painter, exposed, tops, tracksBottom);
    if (draggingClip || mediaDropRow >= 0) paintDropPreview(painter, exposed, tops);
    paintMarkers(painter, exposed, tracksBottom);

    const int phX = timeToX(playheadTime);
    if (phX >= axisLeft) {
        painter.setPen(QPen(colors.accentLight, 1.5));
        painter.drawLine(phX, 0, phX, height());
        QPolygon playheadHead;
        playheadHead << QPoint(phX - 6, 0) << QPoint(phX + 6, 0) << QPoint(phX + 6, 12) << QPoint(phX, 18) << QPoint(phX - 6, 12);
        painter.setBrush(colors.accent);
        painter.drawPolygon(playheadHead);
        painter.setBrush(Qt::NoBrush);
    }

    // header column last: it stays put over the scrolled content
    if (exposed.intersects(QRect(headerLeft(), 0, kHeaderWidth, height()))) paintHeaders(painter, exposed, tops);

    // value next to the cursor while dragging (or hovering) a control
    const QString label = !dragLabel.isEmpty() ? dragLabel : hoverLabel;
    if (!label.isEmpty()) {
        const QPoint at = !dragLabel.isEmpty() ? dragLabelPos : hoverLabelPos;
        painter.setFont(timelineFont(11, QFont::Bold));
        const QFontMetrics fm(painter.font());
        QRect box(at.x() + 12, at.y() - 22, fm.horizontalAdvance(label) + 10, fm.height() + 4);
        const QRect visible = visibleRegion().boundingRect().adjusted(3, 3, -3, -3);
        if (box.right() > visible.right()) box.moveRight(at.x() - 12);
        if (box.top() < visible.top()) box.moveTop(at.y() + 14);
        box.moveLeft(std::clamp(box.left(), visible.left(), std::max(visible.left(), visible.right() - box.width())));
        box.moveTop(std::clamp(box.top(), visible.top(), std::max(visible.top(), visible.bottom() - box.height())));
        painter.setPen(QPen(QColor(255, 214, 120, 255), 1.0));
        painter.setBrush(QColor(20, 18, 14, 235));
        painter.drawRoundedRect(box, 3, 3);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QColor(255, 236, 190, 255));
        painter.drawText(box, Qt::AlignCenter, label);
    }
}

Timeline::Hit Timeline::hitTestControls(const QPoint& pos) const {
    Hit hit;
    const auto& tracks = Project::instance().getTracks();
    const int left = headerLeft();
    const int count = static_cast<int>(tracks.size());
    if (pos.x() >= left && pos.x() < left + kHeaderWidth) {
        if (pos.y() < kRulerHeight) {
            if (masterFaderRect().adjusted(-4, -5, 4, 5).contains(pos)) hit.part = Part::MasterFader;
            else if (masterMeterRect().adjusted(-2, -2, 2, 2).contains(pos)) hit.part = Part::MasterMeter;
            return hit;
        }
        const int above = trackAtY(pos.y() - 4);
        if (above >= 0 && above < count && std::abs(pos.y() - trackTop(above) - trackHeight(above)) <= 3) {
            hit.part = Part::HeaderResize;
            hit.track = above;
            return hit;
        }
        const int row = trackAtY(pos.y());
        if (row < 0 || row >= count) return hit;
        hit.track = row;
        if (QRect(left + 5, trackTop(row) + 2, 28, 19).contains(pos)) {
            hit.part = Part::HeaderButton;
            hit.button = "target";
            return hit;
        }
        const QStringList buttons = headerButtons(row);
        for (int slot = 0; slot < buttons.size(); ++slot) {
            if (headerButtonRect(row, slot).adjusted(-1, -1, 1, 1).contains(pos)) {
                hit.part = Part::HeaderButton;
                hit.button = buttons[slot];
                return hit;
            }
        }
        const QRect fader = headerFaderRect(row);
        if (!fader.isNull() && fader.adjusted(-4, -5, 4, 5).contains(pos)) {
            hit.part = Part::HeaderFader;
            return hit;
        }
        hit.part = Part::Header;
        return hit;
    }
    if (pos.x() < left + kHeaderWidth || pos.y() < kRulerHeight) return hit;
    const int row = trackAtY(pos.y());
    if (row < 0 || row >= count) return hit;
    const TimelineTrack& track = tracks[row];
    const bool audio = audioControls(row);
    for (int c = 0; c < static_cast<int>(track.clips.size()); ++c) {
        const ProjectClip& clip = track.clips[c];
        const QRect rect = clipRect(row, clip);
        if (!rect.adjusted(-kHandle, -2, kHandle, 2).contains(pos)) continue;
        const ClipTimeMap map = clip.timeMap();
        const double local = std::clamp((pos.x() - kHeaderWidth) / pixelsPerSecond - clip.timelineStart, 0.0, clip.sourceDuration);
        hit.track = row;
        hit.clip = c;
        if (speedCurveClips.count(clip.id) && !clip.speed.hold && rect.contains(pos)) {
            const QRect lane = rect.adjusted(0, 3, 0, -3);
            for (int i = 0; i < static_cast<int>(clip.speed.points.size()); ++i) {
                const SpeedPoint& point = clip.speed.points[static_cast<size_t>(i)];
                const double px = timeToX(clip.timelineStart + map.localAt(point.sourceTime));
                const double py = speedToY(lane, point.speed);
                if (std::abs(pos.x() - px) <= 5 && std::abs(pos.y() - py) <= 5) {
                    hit.part = Part::SpeedPoint;
                    hit.index = i;
                    return hit;
                }
            }
            const double curveY = speedToY(lane, std::abs(map.speedAt(local)));
            if (std::abs(pos.y() - curveY) <= 4) {
                hit.part = Part::SpeedLine;
                return hit;
            }
        }
        if (!audio) continue;
        // fade handles: the top band near each handle (they win over the trim edges)
        if (pos.y() <= rect.top() + kFadeBand + 2 && pos.y() >= rect.top() - 2 && rect.width() >= 2 * kHandle + 4) {
            const ClipEnvelope env = clip.envelope();
            const int inX = rect.left() + std::min(rect.width() - kHandle,
                static_cast<int>(std::round(visibleFade(env.fadeIn) * pixelsPerSecond)) + kHandle / 2);
            const int outX = rect.left() + rect.width() - 1 - std::min(rect.width() - kHandle,
                static_cast<int>(std::round(visibleFade(env.fadeOut) * pixelsPerSecond)) + kHandle / 2);
            const int dIn = std::abs(pos.x() - inX);
            const int dOut = std::abs(pos.x() - outX);
            if (std::min(dIn, dOut) <= kHandle) {
                hit.part = dIn <= dOut ? Part::FadeIn : Part::FadeOut;
                return hit;
            }
        }
        if (!rect.contains(pos) || speedCurveClips.count(clip.id)) continue;
        const QRect lane = volumeLane(rect);
        for (int i = 0; i < static_cast<int>(clip.gainKeys.size()); ++i) {
            const GainKey& key = clip.gainKeys[static_cast<size_t>(i)];
            const double kx = timeToX(clip.timelineStart + map.localAt(key.sourceTime));
            const double ky = laneDbToY(lane, key.gainDb);
            if (std::abs(pos.x() - kx) <= 5 && std::abs(pos.y() - ky) <= 5) {
                hit.part = Part::GainKey;
                hit.index = i;
                return hit;
            }
        }
        const ClipEnvelope env = clip.envelope();
        const double fade = env.fadeFactor(local);
        const double totalDb = fade <= 0.0 ? kSilenceDb : env.levelDb(local) + 20.0 * std::log10(fade);
        if (std::abs(pos.y() - laneDbToY(lane, totalDb)) <= 3) {
            hit.part = Part::GainLine;
            return hit;
        }
    }
    hit.track = -1;
    hit.clip = -1;
    return hit;
}

void Timeline::beginAudioGesture(const QString& description) {
    if (dragChanged) return;
    dragChanged = true;
    emit audioEditStarted(description);
}

void Timeline::changedAudio() {
    emit audioEditChanged();
}

void Timeline::finishAudioGesture() {
    if (dragChanged) emit audioEditFinished();
    dragChanged = false;
}

bool Timeline::pressControl(QMouseEvent* event) {
    const Hit hit = hitTestControls(event->pos());
    if (hit.part == Part::None) return false;
    auto& tracks = Project::instance().getTracks();
    dragOrigin = event->pos();
    lastDragLabelPos = event->pos();
    dragChanged = false;
    dragPart = Part::None;
    dragLabel.clear();
    switch (hit.part) {
    case Part::MasterMeter:
        masterClipped = false;
        masterMeters[0].clip = masterMeters[1].clip = false;
        update();
        return true;
    case Part::MasterFader:
        dragPart = Part::MasterFader;
        dragStartValue = linearToFaderDb(Project::instance().getMasterVolume());
        return true;
    case Part::HeaderResize:
        dragPart = Part::HeaderResize;
        dragTrack = hit.track;
        dragStartValue = trackHeight(hit.track);
        return true;
    case Part::HeaderButton:
        emit trackToggleRequested(hit.track, hit.button);
        return true;
    case Part::HeaderFader:
        dragPart = Part::HeaderFader;
        dragTrack = hit.track;
        dragStartValue = linearToFaderDb(tracks[hit.track].volume);
        return true;
    case Part::Header:
        if (hit.track < static_cast<int>(trackMeters.size())) trackMeters[static_cast<size_t>(hit.track)].clip = false;
        emit trackHeaderClicked(hit.track);
        update();
        return true;
    default:
        break;
    }

    // clip controls. locked tracks only select
    if (hit.track < 0 || hit.clip < 0 || trackLocked(hit.track)) return false;
    const ProjectClip& clip = tracks[hit.track].clips[hit.clip];
    if (!selectedIds.count(clip.id)) {
        selectClipAt(hit.track, hit.clip, Qt::NoModifier);
        emitSelection();
    }
    dragClipId = clip.id;
    dragTrack = hit.track;
    dragIndex = hit.index;
    dragStartKeys = clip.gainKeys;
    dragStartSpeed = clip.speed;
    dragStartMap = clip.timeMap();
    dragStartClipStart = clip.timelineStart;
    selectedPartClip = clip.id;
    switch (hit.part) {
    case Part::FadeIn:
    case Part::FadeOut:
        selectedPart = hit.part;
        selectedPartIndex = -1;
        dragPart = hit.part;
        // visible length (a split remnant's fade may start beyond the edge)
        dragStartValue = hit.part == Part::FadeIn ? std::max(0.0, clip.fadeIn - clip.fadeInOutside)
                                                  : std::max(0.0, clip.fadeOut - clip.fadeOutOutside);
        break;
    case Part::GainKey:
        selectedPart = Part::GainKey;
        selectedPartIndex = hit.index;
        dragPart = Part::GainKey;
        break;
    case Part::GainLine:
        if (event->modifiers() & Qt::ControlModifier) {
            // ctrl-click on the line adds a keyframe (and drags it)
            addGainKeyAt(hit.track, hit.clip, xToTime(event->pos().x()));
            const ProjectClip& updated = tracks[hit.track].clips[hit.clip];
            dragStartKeys = updated.gainKeys;
            dragIndex = selectedPartIndex;
            dragPart = Part::GainKey;
        } else {
            selectedPart = Part::None;
            dragPart = Part::GainLine;
            dragStartValue = ClipGain::linearToDb(clip.volume);
            // the segment under the cursor: the key before it (-1: before the first)
            const double source = dragStartMap.sourceAt(std::clamp(
                (event->pos().x() - kHeaderWidth) / pixelsPerSecond - clip.timelineStart, 0.0, clip.sourceDuration));
            dragIndex = -1;
            for (int i = 0; i < static_cast<int>(clip.gainKeys.size()); ++i) {
                if (clip.gainKeys[static_cast<size_t>(i)].sourceTime <= source) dragIndex = i;
            }
        }
        break;
    case Part::SpeedPoint:
        selectedPart = Part::SpeedPoint;
        selectedPartIndex = hit.index;
        dragPart = Part::SpeedPoint;
        break;
    case Part::SpeedLine:
        if (event->modifiers() & Qt::ControlModifier) {
            addSpeedPointAt(hit.track, hit.clip, xToTime(event->pos().x()));
        } else if (clip.speed.points.empty()) {
            dragPart = Part::SpeedLine; // drag the constant speed up or down
        }
        break;
    default:
        return false;
    }
    update();
    return true;
}

void Timeline::dragControl(QMouseEvent* event) {
    auto& tracks = Project::instance().getTracks();
    const QPoint pos = event->pos();
    const bool fine = event->modifiers() & Qt::ShiftModifier;
    dragLabelPos = pos;
    switch (dragPart) {
    case Part::HeaderResize: {
        if (dragTrack < 0 || dragTrack >= static_cast<int>(tracks.size())) return;
        const int h = std::clamp(static_cast<int>(dragStartValue) + pos.y() - dragOrigin.y(), kMinTrackHeight, kMaxTrackHeight);
        if (h != trackHeight(dragTrack)) {
            beginAudioGesture("Track height");
            tracks[dragTrack].collapsed = false;
            tracks[dragTrack].height = h;
            update();
        }
        dragLabel = QString("Height %1 px").arg(h);
        break;
    }
    case Part::HeaderFader:
    case Part::MasterFader: {
        const QRect groove = dragPart == Part::MasterFader ? masterFaderRect() : headerFaderRect(dragTrack);
        if (groove.width() <= 0) return;
        const double dbPerPixel = (kLineMaxDb - kLineMinDb) / groove.width() * (fine ? 0.1 : 1.0);
        const double db = std::clamp(dragStartValue + (pos.x() - dragOrigin.x()) * dbPerPixel, kLineMinDb, kLineMaxDb);
        const double gain = faderDbToLinear(db);
        if (dragPart == Part::MasterFader) {
            if (std::abs(Project::instance().getMasterVolume() - gain) > 1e-12) {
                beginAudioGesture("Master volume");
                Project::instance().setMasterVolume(gain);
                changedAudio();
            }
            dragLabel = "Master " + dbText(gain > 0.0 ? db : kSilenceDb);
        } else {
            if (std::abs(tracks[dragTrack].volume - gain) > 1e-12) {
                beginAudioGesture("Track volume");
                tracks[dragTrack].volume = gain;
                changedAudio();
            }
            dragLabel = "Track " + dbText(gain > 0.0 ? db : kSilenceDb);
        }
        break;
    }
    case Part::FadeIn:
    case Part::FadeOut: {
        const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, dragClipId);
        if (!at) return;
        ProjectClip& clip = tracks[at.track].clips[at.clip];
        const QRect rect = clipRect(at.track, clip);
        const bool fadeIn = dragPart == Part::FadeIn;
        Q_UNUSED(rect);
        // relative to where the handle was grabbed (the handle sits a few
        // pixels inside the clip, so absolute positions would jump)
        const double dx = (pos.x() - dragOrigin.x()) / pixelsPerSecond;
        double length = dragStartValue + (fadeIn ? dx : -dx);
        // snap the fade's inner end to the playhead (ctrl: no snapping)
        if (!(event->modifiers() & Qt::ControlModifier)) {
            const double end = fadeIn ? clip.timelineStart + length : clip.timelineStart + clip.sourceDuration - length;
            if (snappingOn && std::abs(end - playheadTime) * pixelsPerSecond <= snapDistancePx) {
                length = fadeIn ? playheadTime - clip.timelineStart : clip.timelineStart + clip.sourceDuration - playheadTime;
            }
        }
        if (fine) length = std::round(length * 100.0) / 100.0;
        // the two fades may meet but never overlap past each other
        const double other = fadeIn ? visibleFade({clip.fadeOut, clip.fadeOutOutside, clip.fadeOutShape})
                                    : visibleFade({clip.fadeIn, clip.fadeInOutside, clip.fadeInShape});
        length = std::clamp(length, 0.0, std::max(0.0, clip.sourceDuration - other));
        if (length < 2.0 / pixelsPerSecond) length = 0.0; // dragged back to the corner: no fade
        double& target = fadeIn ? clip.fadeIn : clip.fadeOut;
        double& outside = fadeIn ? clip.fadeInOutside : clip.fadeOutOutside;
        if (std::abs(target - length) > 1e-9 || outside != 0.0) {
            beginAudioGesture(fadeIn ? "Fade in" : "Fade out");
            target = length;
            outside = 0.0; // a dragged fade starts at the clip edge
            changedAudio();
        }
        const FadeShape shape = fadeIn ? clip.fadeInShape : clip.fadeOutShape;
        dragLabel = QString("%1 %2 s · %3").arg(fadeIn ? "Fade in" : "Fade out").arg(length, 0, 'f', 2)
                        .arg(shape == FadeShape::EqualPower ? "equal power" : "linear");
        break;
    }
    case Part::GainKey: {
        const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, dragClipId);
        if (!at || dragIndex < 0 || dragIndex >= static_cast<int>(dragStartKeys.size())) return;
        ProjectClip& clip = tracks[at.track].clips[at.clip];
        const QRect lane = volumeLane(clipRect(at.track, clip));
        std::vector<GainKey> keys = dragStartKeys;
        GainKey& key = keys[static_cast<size_t>(dragIndex)];
        const GainKey original = dragStartKeys[static_cast<size_t>(dragIndex)];
        const double startY = laneDbToY(lane, original.gainDb);
        const double dy = (pos.y() - dragOrigin.y()) * (fine ? 0.1 : 1.0);
        key.gainDb = ClipGain::clampDb(laneYToDb(lane, startY + dy));
        if (original.gainDb <= kSilenceDb && dy == 0.0) key.gainDb = original.gainDb;
        if (!fine) {
            // horizontal: timing, pinned to footage, between the neighbours
            const double t = snapTimelineTime((pos.x() - kHeaderWidth) / pixelsPerSecond, clip.id, event->modifiers());
            const double local = std::clamp(t - clip.timelineStart, 0.0, clip.sourceDuration);
            double source = dragStartMap.sourceAt(local);
            const double lo = std::min(dragStartMap.sourceStart(), dragStartMap.sourceEnd());
            const double hi = std::max(dragStartMap.sourceStart(), dragStartMap.sourceEnd());
            double minSource = lo;
            double maxSource = hi;
            if (dragIndex > 0) minSource = std::max(minSource, dragStartKeys[static_cast<size_t>(dragIndex) - 1].sourceTime + 1e-3);
            if (dragIndex + 1 < static_cast<int>(dragStartKeys.size())) {
                maxSource = std::min(maxSource, dragStartKeys[static_cast<size_t>(dragIndex) + 1].sourceTime - 1e-3);
            }
            if (minSource <= maxSource) source = std::clamp(source, minSource, maxSource);
            key.sourceTime = source;
        }
        if (keys != clip.gainKeys) {
            beginAudioGesture("Volume keyframe");
            clip.gainKeys = keys;
            changedAudio();
        }
        dragLabel = QString("%1 · %2").arg(dbText(key.gainDb))
                        .arg(timeText(clip.timelineStart + clip.timeMap().localAt(key.sourceTime)));
        break;
    }
    case Part::GainLine: {
        const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, dragClipId);
        if (!at) return;
        ProjectClip& clip = tracks[at.track].clips[at.clip];
        const QRect lane = volumeLane(clipRect(at.track, clip));
        const double dy = (pos.y() - dragOrigin.y()) * (fine ? 0.1 : 1.0);
        if (dragStartKeys.empty()) {
            // no keyframes: the line is the clip volume
            const double startDb = std::max(kLineMinDb, dragStartValue);
            const double db = laneYToDb(lane, laneDbToY(lane, startDb) + dy);
            const double gain = ClipGain::dbToLinear(db);
            if (std::abs(clip.volume - gain) > 1e-12) {
                beginAudioGesture("Clip volume");
                clip.volume = gain;
                changedAudio();
            }
            dragLabel = "Clip " + dbText(db);
        } else {
            // keyframed: move the segment (its two keys) up or down together
            std::vector<GainKey> keys = dragStartKeys;
            const double reference = keys[static_cast<size_t>(std::max(0, dragIndex))].gainDb;
            const double offset = laneYToDb(lane, laneDbToY(lane, std::max(kLineMinDb, reference)) + dy) - std::max(kLineMinDb, reference);
            for (int i : {dragIndex, dragIndex + 1}) {
                if (i < 0 || i >= static_cast<int>(keys.size())) continue;
                keys[static_cast<size_t>(i)].gainDb = ClipGain::clampDb(keys[static_cast<size_t>(i)].gainDb + offset);
            }
            if (keys != clip.gainKeys) {
                beginAudioGesture("Volume segment");
                clip.gainKeys = keys;
                changedAudio();
            }
            dragLabel = QString("Segment %1%2 dB").arg(offset >= 0 ? "+" : "").arg(offset, 0, 'f', 1);
        }
        break;
    }
    case Part::SpeedPoint:
    case Part::SpeedLine: {
        const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, dragClipId);
        if (!at) return;
        const ProjectClip& clip = tracks[at.track].clips[at.clip];
        const QRect lane = clipRect(at.track, clip).adjusted(0, 3, 0, -3);
        ClipSpeed speed = dragStartSpeed;
        double value = 1.0;
        const double startY = dragPart == Part::SpeedLine ? speedToY(lane, ClipTime::clampSpeed(dragStartSpeed.speed))
                                                          : speedToY(lane, dragStartSpeed.points[static_cast<size_t>(dragIndex)].speed);
        value = yToSpeed(lane, startY + (pos.y() - dragOrigin.y()) * (fine ? 0.1 : 1.0));
        // detent at 1x (scaled to the lane, so short tracks still reach 2x)
        const double detent = std::min(4.0, lane.height() * 0.04);
        if (std::abs(speedToY(lane, value) - speedToY(lane, 1.0)) <= detent && !fine) value = 1.0;
        value = std::round(value * 100.0) / 100.0;
        if (dragPart == Part::SpeedLine) {
            speed.speed = value;
        } else {
            SpeedPoint& point = speed.points[static_cast<size_t>(dragIndex)];
            point.speed = value;
            if (!fine) {
                // source time from the map as it was when the drag began
                // (snapped like keyframes; ctrl disables snapping)
                const double t = snapTimelineTime((pos.x() - kHeaderWidth) / pixelsPerSecond, dragClipId, event->modifiers());
                const double local = std::clamp(t - dragStartClipStart, 0.0, dragStartMap.duration());
                double source = dragStartMap.sourceAt(local);
                const double lo = std::min(dragStartMap.sourceStart(), dragStartMap.sourceEnd());
                const double hi = std::max(dragStartMap.sourceStart(), dragStartMap.sourceEnd());
                double minSource = lo;
                double maxSource = hi;
                if (dragIndex > 0) minSource = std::max(minSource, dragStartSpeed.points[static_cast<size_t>(dragIndex) - 1].sourceTime + 1e-3);
                if (dragIndex + 1 < static_cast<int>(dragStartSpeed.points.size())) {
                    maxSource = std::min(maxSource, dragStartSpeed.points[static_cast<size_t>(dragIndex) + 1].sourceTime - 1e-3);
                }
                if (minSource <= maxSource) point.sourceTime = std::clamp(source, minSource, maxSource);
            }
        }
        if (!(speed == clip.speed)) {
            if (!dragChanged) {
                dragChanged = true;
                emit speedEditStarted(QString::fromStdString(dragClipId));
            }
            emit speedEditRequested(QString::fromStdString(dragClipId), speed);
        }
        dragLabel = QString("Speed %1").arg(speedText(value));
        break;
    }
    default:
        return;
    }
    // repaint what the gesture changed, plus the value label
    QRect dirty;
    if (dragPart == Part::HeaderResize || dragPart == Part::SpeedPoint || dragPart == Part::SpeedLine) {
        dirty = rect(); // rows below move / the clip's length changes
    } else if (dragPart == Part::HeaderFader) {
        dirty = QRect(headerLeft(), 0, kHeaderWidth, height());
    } else if (dragPart == Part::MasterFader) {
        dirty = QRect(headerLeft(), 0, kHeaderWidth, kRulerHeight + 1);
    } else if (const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, dragClipId)) {
        dirty = clipRect(at.track, tracks[at.track].clips[at.clip]).adjusted(-kHandle - 2, -4, kHandle + 2, 4);
    } else {
        dirty = rect();
    }
    update(dirty);
    update(QRect(lastDragLabelPos.x() - 280, lastDragLabelPos.y() - 44, 560, 88));
    update(QRect(pos.x() - 280, pos.y() - 44, 560, 88));
    lastDragLabelPos = pos;
}

void Timeline::addGainKeyAt(int trackIndex, int clipIndex, double timelineTime) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || trackLocked(trackIndex)) return;
    ProjectClip& clip = tracks[trackIndex].clips[clipIndex];
    const ClipEnvelope env = clip.envelope();
    const double local = std::clamp(timelineTime - clip.timelineStart, 0.0, clip.sourceDuration);
    const double source = env.map.sourceAt(local);
    // the key takes the current level there, so adding it changes nothing audible
    const double db = env.levelDb(local);
    for (int i = 0; i < static_cast<int>(clip.gainKeys.size()); ++i) {
        if (std::abs(clip.gainKeys[static_cast<size_t>(i)].sourceTime - source) < 1e-3) {
            selectedPart = Part::GainKey;
            selectedPartClip = clip.id;
            selectedPartIndex = i;
            update();
            return;
        }
    }
    const bool hadGesture = dragChanged;
    beginAudioGesture("Add volume keyframe");
    clip.gainKeys.push_back({source, ClipGain::clampDb(db), false});
    ClipGain::sortKeys(clip.gainKeys);
    for (int i = 0; i < static_cast<int>(clip.gainKeys.size()); ++i) {
        if (std::abs(clip.gainKeys[static_cast<size_t>(i)].sourceTime - source) < 1e-9) selectedPartIndex = i;
    }
    selectedPart = Part::GainKey;
    selectedPartClip = clip.id;
    changedAudio();
    update();
    if (!hadGesture && dragPart == Part::None) finishAudioGesture();
}

void Timeline::addSpeedPointAt(int trackIndex, int clipIndex, double timelineTime) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || trackLocked(trackIndex)) return;
    const ProjectClip& clip = tracks[trackIndex].clips[clipIndex];
    // the edit moves clips around, the reference is dead after it
    const std::string id = clip.id;
    const ClipTimeMap map = clip.timeMap();
    const double local = std::clamp(timelineTime - clip.timelineStart, 0.0, clip.sourceDuration);
    ClipSpeed speed = clip.speed;
    const double source = map.sourceAt(local);
    // keep the current speed there; a first point keeps the constant speed
    speed.points.push_back({source, std::abs(map.speedAt(local))});
    speed = ClipTime::sanitized(speed);
    emit speedEditStarted(QString::fromStdString(id));
    emit speedEditRequested(QString::fromStdString(id), speed);
    emit speedEditFinished();
    selectedPart = Part::SpeedPoint;
    selectedPartClip = id;
    selectedPartIndex = -1;
    for (int i = 0; i < static_cast<int>(speed.points.size()); ++i) {
        if (std::abs(speed.points[static_cast<size_t>(i)].sourceTime - source) < 1e-9) selectedPartIndex = i;
    }
    update();
}

void Timeline::deleteSelectedPart() {
    auto& tracks = Project::instance().getTracks();
    const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, selectedPartClip);
    if (!at || trackLocked(at.track)) return;
    ProjectClip& clip = tracks[at.track].clips[at.clip];
    switch (selectedPart) {
    case Part::GainKey: {
        if (selectedPartIndex < 0 || selectedPartIndex >= static_cast<int>(clip.gainKeys.size())) return;
        dragChanged = false;
        beginAudioGesture("Delete volume keyframe");
        const GainKey removed = clip.gainKeys[static_cast<size_t>(selectedPartIndex)];
        clip.gainKeys.erase(clip.gainKeys.begin() + selectedPartIndex);
        // removing the last key keeps its level as the clip volume
        if (clip.gainKeys.empty()) clip.volume = ClipGain::dbToLinear(removed.gainDb);
        selectedPart = Part::None;
        changedAudio();
        finishAudioGesture();
        break;
    }
    case Part::FadeIn:
    case Part::FadeOut: {
        dragChanged = false;
        beginAudioGesture(selectedPart == Part::FadeIn ? "Remove fade in" : "Remove fade out");
        if (selectedPart == Part::FadeIn) {
            clip.fadeIn = 0.0;
            clip.fadeInOutside = 0.0;
        } else {
            clip.fadeOut = 0.0;
            clip.fadeOutOutside = 0.0;
        }
        changedAudio();
        finishAudioGesture();
        break;
    }
    case Part::SpeedPoint: {
        if (selectedPartIndex < 0 || selectedPartIndex >= static_cast<int>(clip.speed.points.size())) return;
        ClipSpeed speed = clip.speed;
        const SpeedPoint removed = speed.points[static_cast<size_t>(selectedPartIndex)];
        speed.points.erase(speed.points.begin() + selectedPartIndex);
        if (speed.points.empty()) speed.speed = removed.speed;
        const QString id = QString::fromStdString(clip.id);
        emit speedEditStarted(id);
        emit speedEditRequested(id, speed);
        emit speedEditFinished();
        selectedPart = Part::None;
        break;
    }
    default:
        break;
    }
    update();
}

void Timeline::nudgeSelectedPart(int key, Qt::KeyboardModifiers modifiers) {
    auto& tracks = Project::instance().getTracks();
    const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, selectedPartClip);
    if (!at || trackLocked(at.track)) return;
    ProjectClip& clip = tracks[at.track].clips[at.clip];
    const bool big = modifiers & Qt::ShiftModifier;
    dragChanged = false;
    switch (selectedPart) {
    case Part::FadeIn:
    case Part::FadeOut: {
        if (key != Qt::Key_Left && key != Qt::Key_Right) return;
        const bool fadeIn = selectedPart == Part::FadeIn;
        const double step = big ? 0.1 : 0.01;
        // towards the clip's middle lengthens the fade
        const double delta = ((key == Qt::Key_Right) == fadeIn) ? step : -step;
        double& length = fadeIn ? clip.fadeIn : clip.fadeOut;
        const double other = fadeIn ? visibleFade({clip.fadeOut, clip.fadeOutOutside, clip.fadeOutShape})
                                    : visibleFade({clip.fadeIn, clip.fadeInOutside, clip.fadeInShape});
        const double outside = fadeIn ? clip.fadeInOutside : clip.fadeOutOutside;
        const double next = std::clamp(length - outside + delta, 0.0, std::max(0.0, clip.sourceDuration - other));
        beginAudioGesture(fadeIn ? "Fade in" : "Fade out");
        length = next;
        (fadeIn ? clip.fadeInOutside : clip.fadeOutOutside) = 0.0;
        changedAudio();
        finishAudioGesture();
        hoverLabel = QString("%1 %2 s").arg(fadeIn ? "Fade in" : "Fade out").arg(next, 0, 'f', 2);
        break;
    }
    case Part::GainKey: {
        if (selectedPartIndex < 0 || selectedPartIndex >= static_cast<int>(clip.gainKeys.size())) return;
        std::vector<GainKey> keys = clip.gainKeys;
        GainKey& gk = keys[static_cast<size_t>(selectedPartIndex)];
        if (key == Qt::Key_Up || key == Qt::Key_Down) {
            const double step = big ? 3.0 : 0.5;
            gk.gainDb = ClipGain::clampDb(std::max(kLineMinDb, gk.gainDb) + (key == Qt::Key_Up ? step : -step));
        } else {
            const double step = big ? 0.1 : 1.0 / 30.0;
            const ClipTimeMap map = clip.timeMap();
            const double local = std::clamp(map.localAt(gk.sourceTime) + (key == Qt::Key_Right ? step : -step), 0.0, clip.sourceDuration);
            double source = map.sourceAt(local);
            if (selectedPartIndex > 0) source = std::max(source, keys[static_cast<size_t>(selectedPartIndex) - 1].sourceTime + 1e-3);
            if (selectedPartIndex + 1 < static_cast<int>(keys.size())) {
                source = std::min(source, keys[static_cast<size_t>(selectedPartIndex) + 1].sourceTime - 1e-3);
            }
            gk.sourceTime = source;
        }
        beginAudioGesture("Volume keyframe");
        clip.gainKeys = keys;
        changedAudio();
        finishAudioGesture();
        hoverLabel = dbText(gk.gainDb);
        break;
    }
    case Part::SpeedPoint: {
        if (key != Qt::Key_Up && key != Qt::Key_Down) return;
        if (selectedPartIndex < 0 || selectedPartIndex >= static_cast<int>(clip.speed.points.size())) return;
        ClipSpeed speed = clip.speed;
        SpeedPoint& point = speed.points[static_cast<size_t>(selectedPartIndex)];
        const double factor = big ? 1.25 : 1.05;
        point.speed = ClipTime::clampSpeed(key == Qt::Key_Up ? point.speed * factor : point.speed / factor);
        const QString id = QString::fromStdString(clip.id);
        emit speedEditStarted(id);
        emit speedEditRequested(id, speed);
        emit speedEditFinished();
        hoverLabel = QString("Speed %1").arg(speedText(point.speed));
        break;
    }
    default:
        return;
    }
    update();
}

void Timeline::showControlMenu(const QPoint& globalPos, const Hit& hit) {
    auto& tracks = Project::instance().getTracks();
    QMenu menu(this);
    const auto keyLabel = [](const QString& text, const QString& key) { return key.isEmpty() ? text : text + "\t" + key; };
    if (hit.part == Part::MasterFader || hit.part == Part::MasterMeter) {
        QAction* reset = menu.addAction("Reset Master Volume (0 dB)");
        QAction* clip = menu.addAction("Reset Clip Indicators");
        QAction* chosen = menu.exec(globalPos);
        if (chosen == reset) {
            dragChanged = false;
            beginAudioGesture("Master volume");
            Project::instance().setMasterVolume(1.0);
            changedAudio();
            finishAudioGesture();
        } else if (chosen == clip) {
            masterClipped = false;
            for (auto& meter : masterMeters) meter.clip = false;
            for (auto& meter : trackMeters) meter.clip = false;
            update();
        }
        return;
    }
    if (hit.part == Part::Header || hit.part == Part::HeaderFader || hit.part == Part::HeaderButton || hit.part == Part::HeaderResize) {
        if (hit.track < 0 || hit.track >= static_cast<int>(tracks.size())) return;
        const TimelineTrack& track = tracks[hit.track];
        const QStringList buttons = headerButtons(hit.track);
        auto* target = menu.addAction("Target Track");
        target->setCheckable(true);
        target->setChecked(track.targeted);
        auto* collapse = menu.addAction(track.collapsed ? "Expand Track" : "Collapse Track");
        QAction* opacity = nullptr;
        QMap<QAction*, BlendMode> blends;
        if (track.type == TimelineTrackType::Video) {
            opacity = menu.addAction(QString("Track Opacity…  %1%").arg(track.opacity * 100.0, 0, 'f', 1));
            opacity->setEnabled(!track.locked);
            auto* blendMenu = menu.addMenu("Track Blend Mode");
            blendMenu->setEnabled(!track.locked);
            for (const auto& info : Blend::all()) {
                auto* mode = blendMenu->addAction(info.mode == BlendMode::Normal ? QString("Use clip blend")
                                                                               : QString::fromLatin1(Blend::name(info.mode)));
                mode->setCheckable(true);
                mode->setChecked(track.blend == info.mode);
                blends.insert(mode, info.mode);
            }
        }
        menu.addSeparator();
        QAction* rename = menu.addAction("Rename Track…");
        QMenu* colorMenu = menu.addMenu(LabelUi::swatch(trackColorOf(track)), "Track Color");
        const auto colorActions = LabelUi::addColorActions(colorMenu, track.color,
            track.type == TimelineTrackType::Audio ? "Default (Teal)" : "Default (Pink)",
            LabelUi::color(std::string(), defaultTrackHex(track)));
        const bool anyClipLabel = std::any_of(track.clips.begin(), track.clips.end(),
            [](const ProjectClip& c) { return !c.label.empty(); });
        QAction* resetLabels = anyClipLabel ? menu.addAction("Clip Labels Follow Track Color") : nullptr;
        menu.addSeparator();
        QMap<QAction*, QString> toggles;
        QStringList toggleNames = buttons;
        if (!toggleNames.contains("sync")) toggleNames << "sync";
        for (const QString& what : toggleNames) {
            const QString text = what == "mute" ? "Mute" : what == "solo" ? "Solo" : what == "lock" ? "Lock"
                               : what == "sync" ? "Sync Lock" : "Hide";
            QAction* action = menu.addAction(text);
            action->setCheckable(true);
            action->setChecked(what == "mute" ? track.muted : what == "solo" ? track.solo : what == "lock" ? track.locked
                               : what == "sync" ? track.syncLocked : track.hidden);
            toggles.insert(action, what);
        }
        menu.addSeparator();
        QAction* resetVolume = (track.type == TimelineTrackType::Audio || legacyAudio()) ? menu.addAction("Reset Track Volume (0 dB)") : nullptr;
        QAction* resetHeight = menu.addAction("Default Track Height");
        const std::string currentColor = track.color;
        QAction* chosen = menu.exec(globalPos);
        if (!chosen) return;
        if (chosen == target) {
            emit trackToggleRequested(hit.track, "target");
        } else if (chosen == collapse) {
            applyEdit(track.collapsed ? "Expand track" : "Collapse track", [&] {
                tracks[hit.track].collapsed = !track.collapsed;
            });
        } else if (chosen == opacity && !track.locked) {
            bool ok = false;
            const double level = QInputDialog::getDouble(this, "Track Opacity", "Opacity (%)", track.opacity * 100.0,
                                                         0.0, 100.0, 1, &ok) / 100.0;
            if (ok && std::abs(level - track.opacity) > 1e-9) {
                applyEdit("Track opacity", [&] { tracks[hit.track].opacity = level; });
            }
        } else if (blends.contains(chosen) && !track.locked) {
            const BlendMode mode = blends.value(chosen);
            if (mode != track.blend) applyEdit("Track blend", [&] { tracks[hit.track].blend = mode; });
        } else if (chosen == rename) {
            beginTrackRename(hit.track);
        } else if (chosen == resetLabels) {
            applyEdit("Clip labels follow the track", [&tracks, &hit] {
                for (auto& c : tracks[hit.track].clips) c.label.clear();
            });
        } else if (colorActions.contains(chosen)) {
            const auto hex = LabelUi::resolve(this, chosen, colorActions, currentColor, "Track Color");
            if (hex && *hex != currentColor) {
                applyEdit("Track color", [&tracks, &hit, &hex] { tracks[hit.track].color = *hex; });
            }
        } else if (toggles.contains(chosen)) {
            emit trackToggleRequested(hit.track, toggles.value(chosen));
        } else if (chosen && chosen == resetVolume) {
            dragChanged = false;
            beginAudioGesture("Track volume");
            tracks[hit.track].volume = 1.0;
            changedAudio();
            finishAudioGesture();
        } else if (chosen == resetHeight) {
            dragChanged = false;
            beginAudioGesture("Track height");
            tracks[hit.track].collapsed = false;
            tracks[hit.track].height = 0;
            changedAudio();
            finishAudioGesture();
        }
        return;
    }
    if (hit.track < 0 || hit.clip < 0) return;
    ProjectClip& clip = tracks[hit.track].clips[hit.clip];
    const bool locked = trackLocked(hit.track);
    const QString clipId = QString::fromStdString(clip.id);
    if (hit.part == Part::GainKey && hit.index >= 0 && hit.index < static_cast<int>(clip.gainKeys.size())) {
        selectedPart = Part::GainKey;
        selectedPartClip = clip.id;
        selectedPartIndex = hit.index;
        update();
        const GainKey key = clip.gainKeys[static_cast<size_t>(hit.index)];
        QAction* straight = menu.addAction("Straight (linear dB) to the next keyframe");
        QAction* eased = menu.addAction("Smooth (eased) to the next keyframe");
        straight->setCheckable(true);
        eased->setCheckable(true);
        straight->setChecked(!key.smooth);
        eased->setChecked(key.smooth);
        QAction* setValue = menu.addAction("Set Gain…");
        menu.addSeparator();
        QAction* remove = menu.addAction(keyLabel("Delete Keyframe", "Del"));
        for (QAction* action : {straight, eased, setValue, remove}) action->setEnabled(!locked);
        QAction* chosen = menu.exec(globalPos);
        if (!chosen) return;
        if (chosen == remove) {
            deleteSelectedPart();
            return;
        }
        dragChanged = false;
        if (chosen == straight || chosen == eased) {
            beginAudioGesture("Keyframe interpolation");
            clip.gainKeys[static_cast<size_t>(hit.index)].smooth = chosen == eased;
            changedAudio();
            finishAudioGesture();
        } else if (chosen == setValue) {
            bool ok = false;
            const double db = QInputDialog::getDouble(this, "Volume Keyframe", "Gain (dB, -96 = silence):",
                                                      std::max(kSilenceDb, key.gainDb), kSilenceDb, kMaxGainDb, 1, &ok);
            if (!ok) return;
            beginAudioGesture("Volume keyframe");
            clip.gainKeys[static_cast<size_t>(hit.index)].gainDb = ClipGain::clampDb(db);
            changedAudio();
            finishAudioGesture();
        }
        return;
    }
    if (hit.part == Part::FadeIn || hit.part == Part::FadeOut) {
        const bool fadeIn = hit.part == Part::FadeIn;
        selectedPart = hit.part;
        selectedPartClip = clip.id;
        update();
        FadeShape& shape = fadeIn ? clip.fadeInShape : clip.fadeOutShape;
        QAction* linear = menu.addAction("Linear (amplitude)");
        QAction* power = menu.addAction("Equal power (constant loudness crossfades)");
        linear->setCheckable(true);
        power->setCheckable(true);
        linear->setChecked(shape == FadeShape::Linear);
        power->setChecked(shape == FadeShape::EqualPower);
        QAction* setLength = menu.addAction("Set Length…");
        QAction* remove = menu.addAction(keyLabel(fadeIn ? "Remove Fade In" : "Remove Fade Out", "Del"));
        for (QAction* action : {linear, power, setLength, remove}) action->setEnabled(!locked);
        QAction* chosen = menu.exec(globalPos);
        if (!chosen) return;
        dragChanged = false;
        if (chosen == remove) {
            deleteSelectedPart();
        } else if (chosen == linear || chosen == power) {
            beginAudioGesture("Fade shape");
            shape = chosen == power ? FadeShape::EqualPower : FadeShape::Linear;
            changedAudio();
            finishAudioGesture();
        } else if (chosen == setLength) {
            const double other = fadeIn ? visibleFade({clip.fadeOut, clip.fadeOutOutside, clip.fadeOutShape})
                                        : visibleFade({clip.fadeIn, clip.fadeInOutside, clip.fadeInShape});
            const double current = fadeIn ? visibleFade({clip.fadeIn, clip.fadeInOutside, clip.fadeInShape})
                                          : visibleFade({clip.fadeOut, clip.fadeOutOutside, clip.fadeOutShape});
            bool ok = false;
            const double length = QInputDialog::getDouble(this, fadeIn ? "Fade In" : "Fade Out", "Length (seconds):", current, 0.0,
                                                          std::max(0.0, clip.sourceDuration - other), 3, &ok);
            if (!ok) return;
            beginAudioGesture(fadeIn ? "Fade in" : "Fade out");
            (fadeIn ? clip.fadeIn : clip.fadeOut) = length;
            (fadeIn ? clip.fadeInOutside : clip.fadeOutOutside) = 0.0;
            changedAudio();
            finishAudioGesture();
        }
        return;
    }
    if (hit.part == Part::SpeedPoint && hit.index >= 0 && hit.index < static_cast<int>(clip.speed.points.size())) {
        selectedPart = Part::SpeedPoint;
        selectedPartClip = clip.id;
        selectedPartIndex = hit.index;
        update();
        QAction* setValue = menu.addAction("Set Speed…");
        QAction* remove = menu.addAction(keyLabel("Delete Speed Point", "Del"));
        setValue->setEnabled(!locked);
        remove->setEnabled(!locked);
        QAction* chosen = menu.exec(globalPos);
        if (chosen == remove) {
            deleteSelectedPart();
        } else if (chosen == setValue) {
            bool ok = false;
            const double value = QInputDialog::getDouble(this, "Speed Point", "Speed (x):", clip.speed.points[static_cast<size_t>(hit.index)].speed,
                                                         kMinClipSpeed, kMaxClipSpeed, 2, &ok);
            if (!ok) return;
            ClipSpeed speed = clip.speed;
            speed.points[static_cast<size_t>(hit.index)].speed = value;
            emit speedEditStarted(clipId);
            emit speedEditRequested(clipId, speed);
            emit speedEditFinished();
        }
        return;
    }
    if (hit.part == Part::SpeedLine) {
        QAction* add = menu.addAction("Add Speed Point Here");
        QAction* clear = menu.addAction("Remove Ramp (keep the average speed)");
        clear->setEnabled(clip.speed.isRamp() && !locked);
        add->setEnabled(!locked);
        menu.addSeparator();
        QAction* hide = menu.addAction("Hide Speed Curve");
        QAction* dialog = menu.addAction("Speed/Duration…");
        const double clickTime = xToTime(mapFromGlobal(globalPos).x());
        QAction* chosen = menu.exec(globalPos);
        if (chosen == add) {
            addSpeedPointAt(hit.track, hit.clip, clickTime);
        } else if (chosen == clear) {
            ClipSpeed speed = clip.speed;
            const double span = clip.sourceSpan();
            speed.speed = clip.sourceDuration > 0.0 ? ClipTime::clampSpeed(span / clip.sourceDuration) : 1.0;
            speed.points.clear();
            emit speedEditStarted(clipId);
            emit speedEditRequested(clipId, speed);
            emit speedEditFinished();
        } else if (chosen == hide) {
            setSpeedCurveVisible(clip.id, false);
        } else if (chosen == dialog) {
            emit editCommandRequested("speed");
        }
        return;
    }
    if (hit.part == Part::GainLine) {
        QAction* add = menu.addAction("Add Volume Keyframe Here");
        QAction* reset = menu.addAction("Reset Clip Volume (0 dB, no keyframes)");
        QAction* clear = menu.addAction("Clear Volume Keyframes");
        clear->setEnabled(!clip.gainKeys.empty());
        menu.addSeparator();
        QAction* dialog = menu.addAction("Clip Volume && Fades…");
        for (QAction* action : {add, reset, clear, dialog}) action->setEnabled(action->isEnabled() && !locked);
        const double clickTime = xToTime(mapFromGlobal(globalPos).x());
        QAction* chosen = menu.exec(globalPos);
        dragChanged = false;
        if (chosen == add) {
            addGainKeyAt(hit.track, hit.clip, clickTime);
        } else if (chosen == reset || chosen == clear) {
            beginAudioGesture(chosen == reset ? "Reset clip volume" : "Clear volume keyframes");
            if (chosen == reset) clip.volume = 1.0;
            else if (!clip.gainKeys.empty()) clip.volume = ClipGain::dbToLinear(clip.envelope().levelDb(
                std::clamp(clickTime - clip.timelineStart, 0.0, clip.sourceDuration)));
            clip.gainKeys.clear();
            changedAudio();
            finishAudioGesture();
        } else if (chosen == dialog) {
            emit editCommandRequested("volume");
        }
        return;
    }
}

void Timeline::applyEdit(const QString& description, const std::function<void()>& change) {
    dragChanged = false;
    beginAudioGesture(description);
    change();
    changedAudio();
    finishAudioGesture();
    update();
}

void Timeline::beginTrackRename(int trackIndex) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return;
    if (!renameEditor) {
        renameEditor = new QLineEdit(this);
        renameEditor->setObjectName("trackRenameEditor");
        renameEditor->setFrame(false);
        renameEditor->installEventFilter(this);
        connect(renameEditor, &QLineEdit::editingFinished, this, &Timeline::commitTrackRename);
    }
    renameTrackIndex = trackIndex;
    renameEditor->setText(QString::fromStdString(tracks[trackIndex].name));
    renameEditor->setGeometry(headerNameRect(trackIndex).adjusted(-3, 0, 0, 0));
    renameEditor->show();
    renameEditor->raise();
    renameEditor->setFocus(Qt::OtherFocusReason);
    renameEditor->selectAll();
}

void Timeline::commitTrackRename() {
    if (renameTrackIndex < 0 || !renameEditor) return;
    const int index = renameTrackIndex;
    renameTrackIndex = -1; // before hiding: hiding ends editing again
    const QString text = renameEditor->text().trimmed();
    renameEditor->hide();
    setFocus(Qt::OtherFocusReason);
    auto& tracks = Project::instance().getTracks();
    if (index >= static_cast<int>(tracks.size()) || text.isEmpty() || text.toStdString() == tracks[index].name) {
        update();
        return;
    }
    applyEdit("Rename track", [&tracks, index, &text] { tracks[index].name = text.toStdString(); });
}

void Timeline::cancelTrackRename() {
    if (renameTrackIndex < 0 || !renameEditor) return;
    renameTrackIndex = -1;
    renameEditor->hide();
    setFocus(Qt::OtherFocusReason);
    update();
}

bool Timeline::eventFilter(QObject* watched, QEvent* event) {
    if (watched == renameEditor && event->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        cancelTrackRename();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void Timeline::setSelectionLabel(const std::string& hex) {
    if (selectedIds.empty()) return;
    applyEdit(hex.empty() ? QString("Clip label: track color") : QString("Clip label"), [this, &hex] {
        for (auto& track : Project::instance().getTracks()) {
            for (auto& clip : track.clips) {
                if (selectedIds.count(clip.id)) clip.label = hex;
            }
        }
    });
}

void Timeline::selectLabelGroup(int trackIndex, int clipIndex) {
    const auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) ||
        clipIndex < 0 || clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) return;
    const ProjectClip& clicked = tracks[trackIndex].clips[clipIndex];
    const std::string wanted = Labels::normalized(effectiveLabel(tracks[trackIndex], clicked));
    std::set<std::string> group;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (Labels::normalized(effectiveLabel(track, clip)) == wanted) group.insert(clip.id);
        }
    }
    setSelection(group, clicked.id);
    emitSelection();
}

int Timeline::hitTestMarker(const QPoint& pos) const {
    if (pos.y() < 0 || pos.y() > 14 || pos.x() < headerLeft() + kHeaderWidth) return -1;
    const auto& markers = Project::instance().getMarkers();
    int best = -1;
    int bestDistance = 7;
    for (size_t i = 0; i < markers.size(); ++i) {
        const int distance = std::abs(pos.x() - timeToX(markers[i].time));
        if (distance < bestDistance) {
            best = static_cast<int>(i);
            bestDistance = distance;
        }
    }
    return best;
}

void Timeline::deleteMarker(std::string markerId) { // by value: callers pass selectedMarkerId
    auto& markers = Project::instance().getMarkers();
    if (std::none_of(markers.begin(), markers.end(), [&markerId](const TimelineMarker& m) { return m.id == markerId; })) return;
    if (selectedMarkerId == markerId) selectedMarkerId.clear();
    applyEdit("Delete marker", [&markers, &markerId] {
        markers.erase(std::remove_if(markers.begin(), markers.end(),
            [&markerId](const TimelineMarker& m) { return m.id == markerId; }), markers.end());
    });
}

void Timeline::showMarkerMenu(const QPoint& globalPos, int markerIndex, double clickTime) {
    auto& markers = Project::instance().getMarkers();
    QMenu menu(this);
    const auto keyLabel = [](const QString& text, const QString& shortcutId) {
        const QString key = ShortcutManager::instance().displayText(shortcutId);
        return key.isEmpty() ? text : text + "\t" + key;
    };
    if (markerIndex >= 0 && markerIndex < static_cast<int>(markers.size())) {
        const TimelineMarker marker = markers[static_cast<size_t>(markerIndex)];
        QAction* edit = menu.addAction("Edit Marker…");
        QMenu* colorMenu = menu.addMenu(LabelUi::swatch(markerColorOf(marker)), "Marker Color");
        const auto colors = LabelUi::addColorActions(colorMenu, marker.color, "Default (Forest)",
            LabelUi::color(std::string(), Labels::kDefaultMarker));
        QAction* remove = menu.addAction(keyLabel("Delete Marker", QString()) + "\tDel");
        menu.addSeparator();
        QAction* clearAll = menu.addAction(keyLabel("Clear All Markers", "marker.clear"));
        QAction* chosen = menu.exec(globalPos);
        if (!chosen) return;
        if (chosen == edit) {
            emit markerEditRequested(QString::fromStdString(marker.id));
        } else if (chosen == remove) {
            deleteMarker(marker.id);
        } else if (chosen == clearAll) {
            selectedMarkerId.clear();
            applyEdit("Clear markers", [&markers] { markers.clear(); });
        } else if (const auto hex = LabelUi::resolve(this, chosen, colors, marker.color, "Marker Color")) {
            applyEdit("Marker color", [&markers, &marker, &hex] {
                for (auto& m : markers) {
                    if (m.id == marker.id) m.color = *hex;
                }
            });
        }
        return;
    }
    QAction* add = menu.addAction(keyLabel("Add Marker Here", "marker.add"));
    QAction* clearAll = menu.addAction(keyLabel("Clear All Markers", "marker.clear"));
    clearAll->setEnabled(!markers.empty());
    QAction* chosen = menu.exec(globalPos);
    if (chosen == add) {
        emit markerAddRequested(clickTime);
    } else if (chosen == clearAll) {
        selectedMarkerId.clear();
        applyEdit("Clear markers", [&markers] { markers.clear(); });
    }
}

void Timeline::paintMarkers(QPainter& painter, const QRect& exposed, int tracksBottom) {
    const auto& markers = Project::instance().getMarkers();
    if (markers.empty()) return;
    const int axisLeft = headerLeft() + kHeaderWidth;
    const QFont nameFont("JetBrains Mono", 7);
    const QFontMetrics metrics(nameFont);
    painter.save();
    painter.setFont(nameFont);
    for (size_t i = 0; i < markers.size(); ++i) {
        const TimelineMarker& marker = markers[i];
        const int x = timeToX(marker.time);
        // its name may run up to the next marker
        const int nextX = i + 1 < markers.size() ? timeToX(markers[i + 1].time) : x + 400;
        // the headers are painted over anything left of the time axis
        const int endX = marker.duration > 0.0 ? timeToX(marker.time + marker.duration) : x;
        if (std::max(x + 6, endX) < axisLeft - 6 || x - 6 > exposed.right() ||
            std::max({x + 6, nextX, endX}) < exposed.left()) continue;
        const QColor color = markerColorOf(marker);
        const bool selected = marker.id == selectedMarkerId;
        QColor line = color;
        line.setAlpha(selected ? 190 : 80);
        painter.setPen(QPen(line, 1.0, selected ? Qt::SolidLine : Qt::DashLine));
        painter.drawLine(x, kRulerHeight, x, tracksBottom);
        if (marker.duration > 0.0) {
            // a range marker: a band on the ruler to its out point
            QColor band = color;
            band.setAlpha(selected ? 150 : 105);
            painter.fillRect(QRect(x, 3, std::max(1, endX - x), 6), band);
            painter.drawLine(endX, kRulerHeight, endX, tracksBottom);
            painter.setPen(QPen(color, 1.5));
            painter.drawLine(endX, 1, endX, 11);
        }
        QPolygon glyph;
        glyph << QPoint(x - 5, 1) << QPoint(x + 5, 1) << QPoint(x + 5, 8) << QPoint(x, 13) << QPoint(x - 5, 8);
        painter.setPen(QPen(selected ? QColor(Qt::white) : QColor(0, 0, 0, 170), selected ? 1.5 : 1.0));
        painter.setBrush(color);
        painter.drawPolygon(glyph);
        painter.setBrush(Qt::NoBrush);
        if (!marker.name.empty()) {
            const int room = std::min(nextX - x - 12, 180);
            if (room >= 24) {
                // lower half of the ruler, clear of the time labels
                const QString text = metrics.elidedText(QString::fromStdString(marker.name), Qt::ElideRight, room - 6);
                const QRect box(x + 7, 13, metrics.horizontalAdvance(text) + 6, 11);
                painter.fillRect(box, QColor(17, 17, 22, 230));
                painter.setPen(LabelUi::readable(color));
                painter.drawText(box.adjusted(3, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, text);
            }
        }
    }
    painter.restore();
}

bool Timeline::hitTestTransition(const QPoint& pos, int& trackIndex, int& transIndex, bool& isLeftEdge) const {
    const auto& tracks = Project::instance().getTracks();
    const int kHandleW = 8;
    if (pos.x() < headerLeft() + kHeaderWidth || pos.y() < kRulerHeight) return false;
    const int tIdx = trackAtY(pos.y());
    if (tIdx < 0 || tIdx >= static_cast<int>(tracks.size())) return false;
    const int bodyY = trackTop(tIdx) + trackHeight(tIdx) - 9;
    for (int i = 0; i < static_cast<int>(tracks[tIdx].transitions.size()); ++i) {
        const auto& trans = tracks[tIdx].transitions[i];
        const double halfDur = trans.duration / 2.0;
        const int startX = timeToX(trans.cutTime - halfDur);
        const int endX = timeToX(trans.cutTime + halfDur);
        const QRect bodyRect(startX, bodyY - 3, endX - startX, 6 + 6);
        if (!bodyRect.contains(pos)) continue;
        trackIndex = tIdx;
        transIndex = i;
        // left handle zone, right handle zone; a body hit is used for selection
        isLeftEdge = pos.x() <= startX + kHandleW;
        return true;
    }
    return false;
}

bool Timeline::hitTestCutEdge(const QPoint& pos, int& trackIndex, double& cutTime) const {
    const auto& tracks = Project::instance().getTracks();
    if (pos.x() < headerLeft() + kHeaderWidth || pos.y() < kRulerHeight) return false;
    const int tIdx = trackAtY(pos.y());
    if (tIdx < 0 || tIdx >= static_cast<int>(tracks.size())) return false;
    const auto& track = tracks[tIdx];
    if (track.clips.size() < 2) return false;
    if (track.locked) return false;
    const auto match = TimelineEdit::nearestTransitionCut(track, xToTime(pos.x()));
    if (!match || std::abs(pos.x() - timeToX(match.time())) > 14) return false;
    trackIndex = tIdx;
    cutTime = match.time();
    return true;
}

bool Timeline::hitTestTransitionButton(const QPoint& pos, int& trackIndex, double& cutTime) const {
    const auto& tracks = Project::instance().getTracks();
    if (pos.x() < headerLeft() + kHeaderWidth || pos.y() < kRulerHeight) return false;
    const int tIdx = trackAtY(pos.y());
    if (tIdx < 0 || tIdx >= static_cast<int>(tracks.size())) return false;
    const auto& track = tracks[tIdx];
    if (track.type == TimelineTrackType::Audio) return false;
    constexpr int radius = 9;
    const int dy = std::abs(pos.y() - (trackTop(tIdx) + 10));
    if (dy > radius) return false;
    if (track.locked) return false;
    const auto match = TimelineEdit::nearestTransitionCut(track, xToTime(pos.x()));
    if (!match) return false;
    const int dx = std::abs(pos.x() - timeToX(match.time()));
    if (dx > radius || dx * dx + dy * dy > radius * radius) return false;
    trackIndex = tIdx;
    cutTime = match.time();
    return true;
}

void Timeline::mousePressEvent(QMouseEvent* event) {
    if (gapHighlightTrack >= 0) {
        gapHighlightTrack = -1;
        update();
    }
    const QPoint pos = event->pos();
    hoverLabel.clear();
    if (event->button() == Qt::LeftButton) {
        if (currentTool == Tool::Hand && pos.x() >= headerLeft() + kHeaderWidth) {
            // hand: drag the view (the edit stays as it is)
            handDragging = true;
            handOrigin = event->globalPosition().toPoint();
            if (QScrollArea* area = scrollArea()) {
                handStartX = area->horizontalScrollBar()->value();
                handStartY = area->verticalScrollBar()->value();
            }
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (currentTool == Tool::Zoom && pos.x() >= headerLeft() + kHeaderWidth) {
            // zoom: in where clicked, alt: out
            zoomAt((event->modifiers() & Qt::AltModifier) ? 0.5 : 2.0, pos.x());
            return;
        }
        if (currentTool == Tool::Razor && pos.y() >= kRulerHeight && pos.x() >= headerLeft() + kHeaderWidth) {
            // razor: a click on a clip cuts it there (shift: every track,
            // alt: not its linked clips). nothing else happens on the tracks
            int trackIndex = -1;
            int clipIndex = -1;
            double clipStart = 0.0;
            double clipDuration = 0.0;
            if (hitTestClip(pos, trackIndex, clipIndex, clipStart, clipDuration)) {
                emit razorRequested(trackIndex, razorTimeAt(pos, event->modifiers()),
                                    event->modifiers() & Qt::ShiftModifier,
                                    (event->modifiers() & Qt::AltModifier) || !linkedSelectionOn);
            }
            return;
        }
        if ((currentTool == Tool::Slip || currentTool == Tool::Slide) && pos.y() >= kRulerHeight &&
            pos.x() >= headerLeft() + kHeaderWidth) {
            // slip: other footage in the same clip; slide: move the clip
            // between its neighbours
            int trackIndex = -1;
            int clipIndex = -1;
            double clipStart = 0.0;
            double clipDuration = 0.0;
            if (hitTestClip(pos, trackIndex, clipIndex, clipStart, clipDuration) && !trackLocked(trackIndex)) {
                const auto& tracks = Project::instance().getTracks();
                const ProjectClip& clip = tracks[trackIndex].clips[clipIndex];
                selectClipAt(trackIndex, clipIndex, event->modifiers() & Qt::AltModifier);
                trimming = true;
                trimLeftEdge = true;
                trimMode = currentTool == Tool::Slip ? TrimSlip : TrimSlide;
                trimEdgeTime = clip.timelineStart;
                trimEdgeTime2 = clip.timelineStart + clip.sourceDuration;
                dragPressTime = static_cast<double>(pos.x() - kHeaderWidth) / pixelsPerSecond;
                trimSnapEdges.clear();
                trimSnapEdges.push_back(playheadTime);
                for (const auto& marker : Project::instance().getMarkers()) {
                    trimSnapEdges.push_back(marker.time);
                    if (marker.duration > 0.0) trimSnapEdges.push_back(marker.time + marker.duration);
                }
                for (const auto& track : tracks) {
                    for (const auto& c : track.clips) {
                        if (selectedIds.count(c.id)) continue;
                        trimSnapEdges.push_back(c.timelineStart);
                        trimSnapEdges.push_back(c.timelineStart + c.sourceDuration);
                    }
                }
                emitSelection();
                emit trimStarted(QString::fromStdString(clip.id), true, trimMode);
            }
            return;
        }
        // give controls priority over clip drags and trims
        if (pressControl(event)) return;
        selectedPart = Part::None;

        // markers on the ruler: click jumps to one, drag moves it
        const int markerIndex = hitTestMarker(pos);
        if (markerIndex >= 0) {
            const TimelineMarker& marker = Project::instance().getMarkers()[static_cast<size_t>(markerIndex)];
            selectedMarkerId = marker.id;
            dragMarkerId = marker.id;
            markerPressed = true;
            markerDragging = false;
            markerPressPos = pos;
            dragChanged = false;
            update();
            return;
        }
        if (!selectedMarkerId.empty()) {
            selectedMarkerId.clear();
            update();
        }

        if ((currentTool == Tool::TrackSelectForward || currentTool == Tool::TrackSelectBackward) &&
            pos.y() >= kRulerHeight && pos.x() >= headerLeft() + kHeaderWidth) {
            const double t = xToTime(pos.x());
            const bool forward = currentTool == Tool::TrackSelectForward;
            const bool oneTrack = event->modifiers() & Qt::ShiftModifier;
            const int clickedTrack = trackAtY(pos.y());
            auto& tracks = Project::instance().getTracks();
            std::set<std::string> picked;
            for (int ti = 0; ti < static_cast<int>(tracks.size()); ++ti) {
                if ((oneTrack && ti != clickedTrack) || trackLocked(ti)) continue;
                for (const auto& c : tracks[static_cast<size_t>(ti)].clips) {
                    const bool include = forward ? c.timelineStart + c.sourceDuration > t + 1e-9 : c.timelineStart < t - 1e-9;
                    if (include) picked.insert(c.id);
                }
            }
            if (!oneTrack || linkedSelectionOn) {
                picked = TimelineEdit::expandGroups(tracks, picked);
                if (linkedSelectionOn) picked = TimelineEdit::expandLinked(tracks, picked);
            }
            selectedIds = picked;
            selectedTransTrackIndex = -1;
            selectedTransIndex = -1;
            int trackIndex = -1;
            int clipIndex = -1;
            double clipStart = 0.0;
            double clipDuration = 0.0;
            const bool onClip = hitTestClip(pos, trackIndex, clipIndex, clipStart, clipDuration) &&
                                picked.count(tracks[static_cast<size_t>(trackIndex)].clips[static_cast<size_t>(clipIndex)].id);
            primaryId = onClip ? tracks[static_cast<size_t>(trackIndex)].clips[static_cast<size_t>(clipIndex)].id
                               : (picked.empty() ? std::string() : *picked.begin());
            if (onClip) beginDrag(pos, trackIndex, clipIndex, event->modifiers());
            else emitSelection();
            update();
            return;
        }

        int btnTrack = -1;
        double btnCutTime = 0.0;
        // the "+" transition button only exists for the selection tool: with
        // a trim tool the cut itself is what gets dragged
        if (currentTool == Tool::Selection && hitTestTransitionButton(pos, btnTrack, btnCutTime)) {
            QMenu quickMenu(this);
            QMap<QAction*, QString> actionToId = addTransitionActions(&quickMenu);
            QAction* chosen = quickMenu.exec(event->globalPosition().toPoint());
            if (actionToId.contains(chosen)) {
                emit transitionApplyRequested(btnTrack, btnCutTime, actionToId.value(chosen));
            }
            return;
        }

        int transTrack = -1, transIdx = -1;
        bool isLeftEdge = false;
        if (hitTestTransition(pos, transTrack, transIdx, isLeftEdge)) {
            selectedIds.clear();
            primaryId.clear();
            selectedTransTrackIndex = transTrack;
            selectedTransIndex = transIdx;
            emit transitionSelected(transTrack, transIdx);
            emit selectionChanged();
            auto& tracks = Project::instance().getTracks();
            if (transTrack < static_cast<int>(tracks.size()) && transIdx < static_cast<int>(tracks[transTrack].transitions.size())) {
                const auto& trans = tracks[transTrack].transitions[transIdx];
                const double halfDur = trans.duration / 2.0;
                const int startX = timeToX(trans.cutTime - halfDur);
                const int endX = timeToX(trans.cutTime + halfDur);
                const int kHandleW = 8;
                const bool inLeftHandle = pos.x() <= startX + kHandleW;
                const bool inRightHandle = pos.x() >= endX - kHandleW;
                if ((inLeftHandle || inRightHandle) && !trackLocked(transTrack)) {
                    draggingTransitionEdge = true;
                    dragChanged = false;
                    dragTransTrackIndex = transTrack;
                    dragTransIndex = transIdx;
                    dragTransLeftEdge = inLeftHandle;
                    dragTransOriginalDuration = trans.duration;
                    dragTransOriginalCutTime = trans.cutTime;
                    dragTransAnchorX = pos.x();
                }
            }
            update();
            return;
        }

        int edgeTrack = -1;
        int edgeClip = -1;
        bool leftEdge = false;
        if (hitTestClipEdge(pos, edgeTrack, edgeClip, leftEdge) && !trackLocked(edgeTrack)) {
            // trim: the clip (and its linked partners) edge follows the mouse
            const auto& tracks = Project::instance().getTracks();
            const ProjectClip& clip = tracks[edgeTrack].clips[edgeClip];
            selectClipAt(edgeTrack, edgeClip, event->modifiers() & Qt::AltModifier);
            trimming = true;
            trimLeftEdge = leftEdge;
            trimMode = currentTool == Tool::Ripple ? TrimRipple
                     : currentTool == Tool::Rolling ? TrimRoll
                     : currentTool == Tool::RateStretch ? TrimRateStretch
                                                        : TrimNormal;
            trimEdgeTime = leftEdge ? clip.timelineStart : clip.timelineStart + clip.sourceDuration;
            dragPressTime = static_cast<double>(pos.x() - kHeaderWidth) / pixelsPerSecond;
            trimSnapEdges.clear();
            trimSnapEdges.push_back(playheadTime);
            for (const auto& marker : Project::instance().getMarkers()) {
                    trimSnapEdges.push_back(marker.time);
                    if (marker.duration > 0.0) trimSnapEdges.push_back(marker.time + marker.duration);
                }
            const auto group = ((event->modifiers() & Qt::AltModifier) || !linkedSelectionOn)
                ? std::set<std::string>{clip.id} : TimelineEdit::expandLinked(tracks, {clip.id});
            for (const auto& track : tracks) {
                for (const auto& c : track.clips) {
                    if (group.count(c.id)) continue;
                    trimSnapEdges.push_back(c.timelineStart);
                    trimSnapEdges.push_back(c.timelineStart + c.sourceDuration);
                }
            }
            emitSelection();
            emit trimStarted(QString::fromStdString(clip.id), leftEdge, trimMode);
            return;
        }

        int trackIndex = -1;
        int clipIndex = -1;
        double clipStart = 0.0;
        double clipDuration = 0.0;
        if (hitTestClip(pos, trackIndex, clipIndex, clipStart, clipDuration)) {
            collapseOnRelease = false;
            selectClipAt(trackIndex, clipIndex, event->modifiers());
            const std::string clickedId = Project::instance().getTracks()[trackIndex].clips[clipIndex].id;
            if (selectedIds.count(clickedId) && currentTool == Tool::Selection) {
                beginDrag(pos, trackIndex, clipIndex, event->modifiers());
                update();
            } else {
                emitSelection();
            }
            return;
        }

        if (pos.y() < kRulerHeight || pos.x() < headerLeft() + kHeaderWidth) {
            // ruler: scrub (the selection stays); shift snaps to edits and markers
            const double t = xToTime(pos.x());
            emit scrubbed((event->modifiers() & Qt::ShiftModifier) ? snapPlayheadTime(t) : t);
            return;
        }

        // empty track space: a click clears the selection and moves the
        // playhead; a drag draws a selection box (ctrl adds to the selection)
        marqueePending = true;
        marqueeActive = false;
        marqueeOrigin = pos;
        marqueeCurrent = pos;
        marqueeAdditive = event->modifiers() & Qt::ControlModifier;
        marqueeBase = marqueeAdditive ? selectedIds : std::set<std::string>{};
        selectedTransTrackIndex = -1;
        selectedTransIndex = -1;
        if (!marqueeAdditive && (!selectedIds.empty() || !primaryId.empty())) {
            selectedIds.clear();
            primaryId.clear();
            emit selectionChanged();
        }
        update();
        emit scrubbed(xToTime(pos.x()));

    } else if (event->button() == Qt::RightButton) {
        const int markerIndex = hitTestMarker(pos);
        if (markerIndex >= 0 || (pos.y() < kRulerHeight && pos.x() >= headerLeft() + kHeaderWidth)) {
            if (markerIndex >= 0) {
                selectedMarkerId = Project::instance().getMarkers()[static_cast<size_t>(markerIndex)].id;
                update();
            }
            showMarkerMenu(event->globalPosition().toPoint(), markerIndex, xToTime(pos.x()));
            return;
        }
        const Hit control = hitTestControls(pos);
        if (control.part != Part::None) {
            showControlMenu(event->globalPosition().toPoint(), control);
            return;
        }
        int transTrack = -1, transIdx = -1;
        bool isLeftEdge = false;
        if (hitTestTransition(pos, transTrack, transIdx, isLeftEdge)) {
            clearSelection();
            selectedTransTrackIndex = transTrack;
            selectedTransIndex = transIdx;
            emit transitionSelected(transTrack, transIdx);
            emit selectionChanged();
            QMenu contextMenu(this);
            QAction* propertiesAction = contextMenu.addAction("Transition Properties…");
            QMenu* changeTypeMenu = contextMenu.addMenu("Change Transition Type");
            const bool audioTrackTransition = Project::instance().getTracks()[static_cast<size_t>(transTrack)].type == TimelineTrackType::Audio;
            QMap<QAction*, QString> changeTypeActions = audioTrackTransition ? addAudioTransitionActions(changeTypeMenu)
                                                                             : addTransitionActions(changeTypeMenu);
            QAction* deleteAction = contextMenu.addAction("Delete Transition");
            const bool editable = !trackLocked(transTrack);
            propertiesAction->setEnabled(editable);
            changeTypeMenu->setEnabled(editable);
            deleteAction->setEnabled(editable);
            QAction* chosen = contextMenu.exec(event->globalPosition().toPoint());
            if (changeTypeActions.contains(chosen)) {
                const auto& tracks = Project::instance().getTracks();
                if (transTrack >= 0 && transTrack < static_cast<int>(tracks.size()) &&
                    transIdx >= 0 && transIdx < static_cast<int>(tracks[transTrack].transitions.size())) {
                    const auto& trans = tracks[transTrack].transitions[transIdx];
                    const auto* right = TimelineEdit::clipById(tracks, trans.rightClipId);
                    emit transitionApplyRequested(transTrack, right ? right->timelineStart : trans.cutTime, changeTypeActions.value(chosen));
                }
            } else if (chosen == deleteAction) {
                emit deleteTransitionRequested(transTrack, transIdx);
            } else if (chosen == propertiesAction) {
                emit transitionEditRequested(transTrack, transIdx);
            }
            return;
        }

        int cutTrack = -1;
        double cutTime = 0.0;
        if (hitTestCutEdge(pos, cutTrack, cutTime)) {
            QMenu contextMenu(this);
            const bool audioCut = Project::instance().getTracks()[static_cast<size_t>(cutTrack)].type == TimelineTrackType::Audio;
            QMenu* applyMenu = contextMenu.addMenu(audioCut ? "Add Audio Transition" : "Add Transition");
            QMap<QAction*, QString> applyActions = audioCut ? addAudioTransitionActions(applyMenu) : addTransitionActions(applyMenu);
            QAction* chosen = contextMenu.exec(event->globalPosition().toPoint());
            if (applyActions.contains(chosen)) {
                emit transitionApplyRequested(cutTrack, cutTime, applyActions.value(chosen));
            }
            return;
        }

        int trackIndex = -1;
        int clipIndex = -1;
        double clipStart = 0.0;
        double clipDuration = 0.0;
        if (hitTestClip(pos, trackIndex, clipIndex, clipStart, clipDuration)) {
            const std::string clickedId = Project::instance().getTracks()[trackIndex].clips[clipIndex].id;
            if (!selectedIds.count(clickedId)) {
                selectClipAt(trackIndex, clipIndex, event->modifiers() & Qt::AltModifier);
            } else {
                primaryId = clickedId;
            }
            emitSelection();
            showClipContextMenu(event->globalPosition().toPoint(), trackIndex, clipIndex, xToTime(pos.x()));
            return;
        }

        // empty space: close the gap, paste,
        // select all
        QMenu contextMenu(this);
        const auto label = [](const QString& text, const QString& shortcutId) {
            const QString key = ShortcutManager::instance().displayText(shortcutId);
            return key.isEmpty() ? text : text + "\t" + key;
        };
        double gapStart = 0.0;
        double gapEnd = 0.0;
        const int gapTrack = pos.y() >= kRulerHeight ? trackAtY(pos.y()) : -1;
        QAction* gapAction = nullptr;
        if (gapTrack >= 0 && TimelineEdit::gapAt(Project::instance().getTracks(), gapTrack, xToTime(pos.x()), gapStart, gapEnd)) {
            gapAction = contextMenu.addAction(QString("Ripple Delete Gap (%1 s)").arg(gapEnd - gapStart, 0, 'f', 2));
            gapAction->setToolTip("Closes this gap: later clips on this track and on sync-locked tracks move earlier.");
            gapAction->setEnabled(!trackLocked(gapTrack));
            contextMenu.addSeparator();
            gapHighlightTrack = gapTrack;
            gapHighlightStart = gapStart;
            gapHighlightEnd = gapEnd;
            update();
        }
        QAction* pasteAction = contextMenu.addAction(label("Paste at Playhead", "edit.paste"));
        pasteAction->setEnabled(pasteAvailable);
        QAction* selectAllAction = contextMenu.addAction(label("Select All Clips", "edit.select_all"));
        QAction* chosen = contextMenu.exec(event->globalPosition().toPoint());
        if (gapHighlightTrack >= 0) {
            gapHighlightTrack = -1;
            update();
        }
        if (chosen == pasteAction) emit editCommandRequested("paste");
        else if (chosen == selectAllAction) emit editCommandRequested("select_all");
        else if (chosen && chosen == gapAction) emit rippleDeleteGapRequested(gapTrack, gapStart, gapEnd);
    }
}

void Timeline::showClipContextMenu(const QPoint& globalPos, int trackIndex, int clipIndex, double clickTime) {
    const auto& tracks = Project::instance().getTracks();
    const int count = static_cast<int>(selectedIds.size());
    const bool locked = TimelineEdit::anyOnLockedTrack(tracks, selectedIds);
    const auto label = [](const QString& text, const QString& shortcutId) {
        const QString key = ShortcutManager::instance().displayText(shortcutId);
        return key.isEmpty() ? text : text + "\t" + key;
    };
    const QString noun = count > 1 ? QString("%1 Clips").arg(count) : QString("Clip");

    QMenu contextMenu(this);
    contextMenu.setToolTipsVisible(true);
    contextMenu.setObjectName("clipContextMenu");
    const bool oneTarget = count == 1 || TimelineEdit::isLinkedPair(tracks, selectedIds);
    const bool video = tracks[trackIndex].type == TimelineTrackType::Video;
    const auto& target = tracks[trackIndex].clips[clipIndex];
    auto* splitAction = contextMenu.addAction(label("Split at Playhead", "edit.cut_clip"));
    const bool canSplit = target.canSplitAt(playheadTime);
    splitAction->setEnabled(!locked && canSplit);
    splitAction->setToolTip(locked ? "Unlock selected tracks to split" :
        canSplit ? "Split selected clips that cross the playhead" : "Move the playhead inside this clip to split it");
    auto* propertiesAction = contextMenu.addAction(label(oneTarget ? "Clip Properties" : "Selection Properties", "view.effect_controls"));
    QAction* renderAction = video ? contextMenu.addAction("Pre-render Stacked Clips") : nullptr;
    if (renderAction) {
        renderAction->setToolTip("Cache the whole picture wherever selected clips overlap other video layers.");
    }
    QAction* effectsAction = nullptr;
    QMap<QAction*, QString> addActions;
    double transitionTime = -1.0;
    if (oneTarget && video) {
        effectsAction = contextMenu.addAction(label("Browse Effects…", "view.effects"));
        effectsAction->setEnabled(!tracks[trackIndex].locked);
    }
    if (oneTarget) {
        const auto cut = TimelineEdit::nearestTransitionCut(tracks[trackIndex], clickTime, &target);
        auto* menu = contextMenu.addMenu(video ? "Add Transition" : "Add Audio Transition");
        menu->setEnabled(!tracks[trackIndex].locked && bool(cut));
        if (cut) {
            transitionTime = cut.time();
            addActions = video ? addTransitionActions(menu) : addAudioTransitionActions(menu);
        } else {
            menu->menuAction()->setToolTip("Place another clip next to this one to create a transition.");
        }
    }
    contextMenu.addSeparator();
    QAction* cutAction = contextMenu.addAction(label("Cut", "edit.cut_selection"));
    QAction* copyAction = contextMenu.addAction(label("Copy", "edit.copy"));
    QAction* pasteAction = contextMenu.addAction(label("Paste at Playhead", "edit.paste"));
    QAction* pasteAttributesAction = contextMenu.addAction(label("Paste Attributes…", "edit.paste_attributes"));
    QAction* removeAttributesAction = contextMenu.addAction("Remove Attributes…");
    QAction* duplicateAction = contextMenu.addAction(label("Duplicate", "edit.duplicate"));
    cutAction->setEnabled(!locked);
    duplicateAction->setEnabled(!locked);
    pasteAction->setEnabled(pasteAvailable);
    pasteAttributesAction->setEnabled(pasteAvailable && !locked);
    removeAttributesAction->setEnabled(!locked);
    contextMenu.addSeparator();
    QAction* enableAction = contextMenu.addAction(label("Enable", "edit.enable_clip"));
    enableAction->setCheckable(true);
    enableAction->setChecked(tracks[trackIndex].clips[clipIndex].enabled);
    enableAction->setEnabled(!locked);
    QAction* groupAction = nullptr;
    QAction* ungroupAction = nullptr;
    if (TimelineEdit::canGroup(tracks, selectedIds)) groupAction = contextMenu.addAction(label("Group", "edit.group"));
    if (TimelineEdit::canUngroup(tracks, selectedIds)) ungroupAction = contextMenu.addAction(label("Ungroup", "edit.ungroup"));
    QAction* holdAction = nullptr;
    QAction* insertHoldAction = nullptr;
    if (tracks[trackIndex].type == TimelineTrackType::Video) {
        QMenu* holdMenu = contextMenu.addMenu("Frame Hold");
        holdMenu->setToolTipsVisible(true);
        holdAction = holdMenu->addAction(label("Add Frame Hold", "edit.frame_hold"));
        holdAction->setToolTip("From the playhead to the end of the clip, show the frame at the playhead.");
        insertHoldAction = holdMenu->addAction(label("Insert Frame Hold Segment", "edit.insert_frame_hold"));
        insertHoldAction->setToolTip("Insert a 2-second still of the frame at the playhead; later clips move.");
        const ProjectClip& clicked = tracks[trackIndex].clips[clipIndex];
        const bool underPlayhead = playheadTime > clicked.timelineStart && playheadTime < clicked.timelineStart + clicked.sourceDuration;
        holdAction->setEnabled(!locked && underPlayhead && !clicked.speed.hold);
        insertHoldAction->setEnabled(!locked && underPlayhead && !clicked.speed.hold);
    }
    QAction* fitFrameAction = nullptr;
    QAction* fillFrameAction = nullptr;
    QAction* replaceAction = nullptr;
    if (oneTarget && target.generator.empty()) {
        replaceAction = contextMenu.addAction("Replace from Source Monitor");
        replaceAction->setEnabled(!locked);
        replaceAction->setToolTip("Keep this clip's timing, effects and links. Use the Source Monitor In point.");
    }
    QAction* matchFrameAction = nullptr;
    QAction* alphaAction = nullptr;
    QAction* sceneDetectAction = nullptr;
    QAction* stabilizeAction = nullptr;
    if (oneTarget && video) {
        const ProjectClip& clicked = tracks[trackIndex].clips[clipIndex];
        QMenu* videoMenu = contextMenu.addMenu("Video Options");
        videoMenu->setToolTipsVisible(true);
        fitFrameAction = videoMenu->addAction("Set to Frame Size (fit)");
        fitFrameAction->setToolTip("Scale 100%: the whole picture fits inside the frame.");
        fillFrameAction = videoMenu->addAction("Fill Frame");
        fillFrameAction->setToolTip("Scale until the picture covers the frame (the overflow is cropped).");
        fitFrameAction->setEnabled(!locked);
        fillFrameAction->setEnabled(!locked);
        if (clicked.generator.empty()) {
            alphaAction = videoMenu->addAction("Premultiplied Alpha");
            alphaAction->setCheckable(true);
            alphaAction->setChecked(clicked.premultipliedAlpha);
            alphaAction->setEnabled(!locked);
            alphaAction->setToolTip("Off: straight alpha. Turn on for footage whose RGB is already multiplied by alpha.");
        }
        matchFrameAction = videoMenu->addAction(label("Match Frame", "edit.match_frame"));
        matchFrameAction->setToolTip("Open the clip's media in the Source Monitor at the frame under the playhead.");
        sceneDetectAction = videoMenu->addAction("Scene Edit Detection…");
        sceneDetectAction->setToolTip("Find the hard cuts in the footage and cut the clip into its shots (or add markers).");
        sceneDetectAction->setEnabled(!locked && clicked.generator.empty());
        stabilizeAction = videoMenu->addAction("Warp Stabilizer…");
        stabilizeAction->setToolTip("Smooth camera shake (written as Motion keyframes).");
        stabilizeAction->setEnabled(!locked && clicked.generator.empty());
    }
    contextMenu.addSeparator();

    // only offer link operations that are valid for this selection
    QAction* linkAction = nullptr;
    QAction* unlinkAction = nullptr;
    if (TimelineEdit::canUnlink(tracks, selectedIds)) unlinkAction = contextMenu.addAction(label("Unlink Clips", "edit.unlink"));
    if (TimelineEdit::canLink(tracks, selectedIds)) linkAction = contextMenu.addAction(label("Link Clips", "edit.link"));
    if (linkAction) linkAction->setEnabled(!locked);
    if (unlinkAction) unlinkAction->setEnabled(!locked);

    bool anyAudible = false;
    const bool dedicatedAudio = anyAudioTrack();
    for (const auto& track : tracks) {
        if (dedicatedAudio && track.type != TimelineTrackType::Audio) continue;
        for (const auto& clip : track.clips) anyAudible = anyAudible || selectedIds.count(clip.id);
    }
    QAction* volumeAction = nullptr;
    QAction* gainAction = nullptr;
    QAction* duckAction = nullptr;
    QAction* channelsAction = nullptr;
    QAction* silenceAction = nullptr;
    if (anyAudible) {
        auto* audioMenu = contextMenu.addMenu("Audio");
        audioMenu->setToolTipsVisible(true);
        volumeAction = audioMenu->addAction("Clip Volume && Fades…");
        volumeAction->setEnabled(!locked);
        gainAction = audioMenu->addAction(label("Audio Gain…", "edit.audio_gain"));
        gainAction->setToolTip("Set, adjust or normalize the clips' gain (Premiere's Audio Gain).");
        gainAction->setEnabled(!locked);
        silenceAction = audioMenu->addAction("Remove Silence…");
        silenceAction->setToolTip("Cut the quiet stretches out of these clips and close the gaps (jump cuts).");
        silenceAction->setEnabled(!locked);
        channelsAction = audioMenu->addAction("Audio Channels && Pan…");
        channelsAction->setToolTip("Fill Left / Right, Swap Channels or Mono, and the clip's own pan.");
        channelsAction->setEnabled(!locked);
        if (dedicatedAudio) {
            duckAction = audioMenu->addAction("Auto Duck Under Dialogue…");
            duckAction->setToolTip("Lower these (music) clips wherever the dialogue tracks speak, with volume keyframes.");
            duckAction->setEnabled(!locked);
        }
    }
    QAction* speedAction = contextMenu.addAction(label("Speed/Duration…", "edit.speed"));
    const ProjectClip& clicked = tracks[trackIndex].clips[clipIndex];
    speedAction->setEnabled(!locked && !clicked.speed.hold);
    if (clicked.speed.hold) speedAction->setToolTip("Trim the edges to change the length of a frame hold.");
    QAction* curveAction = contextMenu.addAction("Show Speed Ramp Curve");
    curveAction->setCheckable(true);
    curveAction->setChecked(speedCurveClips.count(clicked.id) > 0);
    curveAction->setEnabled(!clicked.speed.hold);
    contextMenu.addSeparator();
    QAction* renameAction = contextMenu.addAction("Rename Clip");
    renameAction->setEnabled(oneTarget && !locked);
    // labels affect every selected clip. track color follows the track
    QMenu* labelMenu = contextMenu.addMenu(
        LabelUi::swatch(LabelUi::color(effectiveLabel(tracks[trackIndex], clicked), defaultTrackHex(tracks[trackIndex]))),
        count > 1 ? QString("Label %1 Clips").arg(count) : QString("Label"));
    const auto labelActions = LabelUi::addColorActions(labelMenu, clicked.label, "Track Color",
        trackColorOf(tracks[trackIndex]));
    QAction* labelGroupAction = contextMenu.addAction("Select Label Group");
    QAction* deleteAction = contextMenu.addAction(label("Delete " + noun, "edit.delete_clip"));
    deleteAction->setEnabled(!locked);
    QAction* rippleDeleteAction = contextMenu.addAction(label("Ripple Delete", "edit.ripple_delete"));
    rippleDeleteAction->setToolTip("Delete and close the gap: later clips move earlier.");
    rippleDeleteAction->setEnabled(!locked);

    const std::string clickedLabel = clicked.label;
    QAction* chosen = contextMenu.exec(globalPos);
    if (!chosen) return;
    if (chosen == splitAction) {
        emit editCommandRequested("split");
    } else if (chosen == renderAction) {
        emit editCommandRequested("prerender_selection");
    } else if (chosen == effectsAction) {
        emit editCommandRequested("open_effects");
    } else if (chosen == propertiesAction) {
        emit editCommandRequested("properties");
    } else if (addActions.contains(chosen)) {
        emit transitionApplyRequested(trackIndex, transitionTime, addActions.value(chosen));
    } else if (chosen == renameAction) {
        emit renameClipRequested(trackIndex, clipIndex);
    } else if (labelActions.contains(chosen)) {
        const auto hex = LabelUi::resolve(this, chosen, labelActions, clickedLabel, "Clip Label");
        if (hex) setSelectionLabel(*hex);
    } else if (chosen == labelGroupAction) {
        selectLabelGroup(trackIndex, clipIndex);
    } else if (chosen == cutAction) {
        emit editCommandRequested("cut");
    } else if (chosen == copyAction) {
        emit editCommandRequested("copy");
    } else if (chosen == pasteAction) {
        emit editCommandRequested("paste");
    } else if (chosen == duplicateAction) {
        emit editCommandRequested("duplicate");
    } else if (chosen == linkAction) {
        emit editCommandRequested("link");
    } else if (chosen == unlinkAction) {
        emit editCommandRequested("unlink");
    } else if (chosen == volumeAction) {
        emit editCommandRequested("volume");
    } else if (chosen && chosen == gainAction) {
        emit editCommandRequested("audio_gain");
    } else if (chosen && chosen == duckAction) {
        emit editCommandRequested("auto_duck");
    } else if (chosen && chosen == channelsAction) {
        emit editCommandRequested("audio_channels");
    } else if (chosen && chosen == silenceAction) {
        emit editCommandRequested("remove_silence");
    } else if (chosen == speedAction) {
        emit editCommandRequested("speed");
    } else if (chosen == curveAction) {
        setSpeedCurveVisible(clicked.id, curveAction->isChecked());
    } else if (chosen == deleteAction) {
        emit editCommandRequested("delete");
    } else if (chosen == rippleDeleteAction) {
        emit editCommandRequested("ripple_delete");
    } else if (chosen == enableAction) {
        emit editCommandRequested("enable");
    } else if (chosen && chosen == groupAction) {
        emit editCommandRequested("group");
    } else if (chosen && chosen == ungroupAction) {
        emit editCommandRequested("ungroup");
    } else if (chosen && chosen == holdAction) {
        emit editCommandRequested("frame_hold");
    } else if (chosen && chosen == insertHoldAction) {
        emit editCommandRequested("insert_frame_hold");
    } else if (chosen == pasteAttributesAction) {
        emit editCommandRequested("paste_attributes");
    } else if (chosen == removeAttributesAction) {
        emit editCommandRequested("remove_attributes");
    } else if (chosen && chosen == fitFrameAction) {
        emit editCommandRequested("fit_frame");
    } else if (chosen && chosen == fillFrameAction) {
        emit editCommandRequested("fill_frame");
    } else if (chosen && chosen == alphaAction && !locked) {
        const bool premultiplied = alphaAction->isChecked();
        applyEdit("Interpret clip alpha", [&] {
            for (auto& track : Project::instance().getTracks()) {
                if (track.locked || track.type != TimelineTrackType::Video) continue;
                for (auto& clip : track.clips) {
                    if (selectedIds.count(clip.id) && clip.generator.empty()) clip.premultipliedAlpha = premultiplied;
                }
            }
        });
    } else if (chosen && chosen == replaceAction) {
        emit editCommandRequested("replace_source");
    } else if (chosen && chosen == matchFrameAction) {
        emit editCommandRequested("match_frame");
    } else if (chosen && chosen == sceneDetectAction) {
        emit editCommandRequested("scene_detect");
    } else if (chosen && chosen == stabilizeAction) {
        emit editCommandRequested("stabilize");
    }
}

void Timeline::mouseMoveEvent(QMouseEvent* event) {
    if (handDragging) {
        if (QScrollArea* area = scrollArea()) {
            const QPoint delta = event->globalPosition().toPoint() - handOrigin;
            area->horizontalScrollBar()->setValue(handStartX - delta.x());
            area->verticalScrollBar()->setValue(handStartY - delta.y());
        }
        return;
    }
    if (markerPressed && (event->buttons() & Qt::LeftButton)) {
        auto& markers = Project::instance().getMarkers();
        const auto marker = std::find_if(markers.begin(), markers.end(),
            [this](const TimelineMarker& m) { return m.id == dragMarkerId; });
        if (marker == markers.end()) {
            markerPressed = false;
            return;
        }
        if (!markerDragging && (event->pos() - markerPressPos).manhattanLength() < 3) return;
        if (!markerDragging) {
            markerDragging = true;
            dragChanged = false;
            beginAudioGesture("Move marker");
        }
        double time = xToTime(event->pos().x());
        if (!(event->modifiers() & Qt::ControlModifier)) {
            // snap to the playhead, clip edges and the in/out marks (ctrl: free)
            double best = static_cast<double>(snapPx()) / pixelsPerSecond;
            const auto consider = [&](double candidate) {
                if (candidate >= 0.0 && std::abs(candidate - time) < best) {
                    best = std::abs(candidate - time);
                    time = candidate;
                }
            };
            consider(playheadTime);
            consider(inPoint);
            consider(outPoint);
            for (const auto& track : Project::instance().getTracks()) {
                for (const auto& c : track.clips) {
                    consider(c.timelineStart);
                    consider(c.timelineStart + c.sourceDuration);
                }
            }
        }
        marker->time = std::max(0.0, time);
        dragLabel = (marker->name.empty() ? QString("Marker") : QString::fromStdString(marker->name)) + "  " + timeText(marker->time);
        dragLabelPos = event->pos();
        Project::instance().sortMarkers();
        update();
        return;
    }
    if (dragPart != Part::None && (event->buttons() & Qt::LeftButton)) {
        dragControl(event);
        return;
    }
    if (draggingTransitionEdge && (event->buttons() & Qt::LeftButton)) {
        auto& tracks = Project::instance().getTracks();
        if (dragTransTrackIndex >= 0 && dragTransTrackIndex < static_cast<int>(tracks.size())) {
            auto& trans = tracks[dragTransTrackIndex].transitions[dragTransIndex];
            const double deltaT = (event->pos().x() - dragTransAnchorX) / pixelsPerSecond;
            const double kMinDur = 0.1;
            double newDuration = trans.duration;
            double newCenter = trans.cutTime;
            if (dragTransLeftEdge) {
                // left edge drag: the right edge (cutTime + dur/2) stays fixed
                const double origLeftTime = dragTransOriginalCutTime - dragTransOriginalDuration / 2.0;
                const double fixedRight = dragTransOriginalCutTime + dragTransOriginalDuration / 2.0;
                newDuration = std::max(kMinDur, fixedRight - (origLeftTime + deltaT));
                newCenter = fixedRight - newDuration / 2.0;
            } else {
                // right edge drag: the left edge (cutTime - dur/2) stays fixed
                const double origRightTime = dragTransOriginalCutTime + dragTransOriginalDuration / 2.0;
                const double fixedLeft = dragTransOriginalCutTime - dragTransOriginalDuration / 2.0;
                newDuration = std::max(kMinDur, origRightTime + deltaT - fixedLeft);
                newCenter = fixedLeft + newDuration / 2.0;
            }
            // one undo step per drag; playback (crossfades) follows at once
            if (std::abs(newDuration - trans.duration) > 1e-9 || std::abs(newCenter - trans.cutTime) > 1e-9) {
                beginAudioGesture("Transition duration");
                trans.duration = newDuration;
                trans.cutTime = newCenter;
                changedAudio();
            }
            dragLabel = QString("Duration %1 s").arg(newDuration, 0, 'f', 2);
            dragLabelPos = event->pos();
        }
        update();
        return;
    }

    if (trimming && (event->buttons() & Qt::LeftButton)) {
        double delta = static_cast<double>(event->pos().x() - kHeaderWidth) / pixelsPerSecond - dragPressTime;
        // slip moves footage, not edges: nothing to snap
        if (trimMode != TrimSlip && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) {
            double best = static_cast<double>(snapPx()) / pixelsPerSecond;
            const double raw = delta;
            for (double edge : trimSnapEdges) {
                for (double own : trimMode == TrimSlide ? std::vector<double>{trimEdgeTime, trimEdgeTime2}
                                                         : std::vector<double>{trimEdgeTime}) {
                    const double diff = std::abs(own + raw - edge);
                    if (diff < best) {
                        best = diff;
                        delta = edge - own;
                    }
                }
            }
        }
        if (trimMode != TrimNormal) {
            static const char* const names[] = {"Trim", "Ripple", "Roll", "Slip", "Slide", "Rate Stretch"};
            const QString sign = delta >= 0.0 ? "+" : QString::fromUtf8("\xE2\x88\x92");
            dragLabel = QString("%1 %2%3 s").arg(names[std::clamp(trimMode, 0, 5)], sign).arg(std::abs(delta), 0, 'f', 2);
            dragLabelPos = event->pos();
        }
        emit trimRequested(delta);
        update();
        return;
    }
    if (!(event->buttons() & Qt::LeftButton)) {
        // hover: cursor and value of whatever the mouse is over
        const Hit hit = hitTestControls(event->pos());
        const QString previous = hoverLabel;
        const QPoint previousPos = hoverLabelPos;
        hoverLabel.clear();
        hoverLabelPos = event->pos();
        Qt::CursorShape cursor = Qt::ArrowCursor;
        const auto& tracks = Project::instance().getTracks();
        const ProjectClip* clip = (hit.track >= 0 && hit.clip >= 0 && hit.track < static_cast<int>(tracks.size()))
            ? &tracks[hit.track].clips[hit.clip] : nullptr;
        switch (hit.part) {
        case Part::HeaderResize: cursor = Qt::SplitVCursor; break;
        case Part::HeaderFader:
        case Part::MasterFader: cursor = Qt::SizeHorCursor; break;
        case Part::HeaderButton:
        case Part::MasterMeter: cursor = Qt::PointingHandCursor; break;
        case Part::FadeIn:
        case Part::FadeOut:
            if (clip) {
                cursor = Qt::SizeHorCursor;
                const bool fadeIn = hit.part == Part::FadeIn;
                const double length = fadeIn ? visibleFade({clip->fadeIn, clip->fadeInOutside, clip->fadeInShape})
                                             : visibleFade({clip->fadeOut, clip->fadeOutOutside, clip->fadeOutShape});
                hoverLabel = QString("%1 %2 s").arg(fadeIn ? "Fade in" : "Fade out").arg(length, 0, 'f', 2);
            }
            break;
        case Part::GainKey:
            if (clip && hit.index < static_cast<int>(clip->gainKeys.size())) {
                cursor = Qt::SizeAllCursor;
                hoverLabel = "Clip " + dbText(clip->gainKeys[static_cast<size_t>(hit.index)].gainDb);
            }
            break;
        case Part::GainLine:
            if (clip) {
                cursor = Qt::SizeVerCursor;
                const double local = std::clamp(xToTime(event->pos().x()) - clip->timelineStart, 0.0, clip->sourceDuration);
                hoverLabel = "Clip " + dbText(clip->envelope().levelDb(local));
            }
            break;
        case Part::SpeedPoint:
            if (clip && hit.index < static_cast<int>(clip->speed.points.size())) {
                cursor = Qt::SizeAllCursor;
                hoverLabel = "Speed " + speedText(clip->speed.points[static_cast<size_t>(hit.index)].speed);
            }
            break;
        case Part::SpeedLine:
            if (clip) {
                cursor = Qt::SizeVerCursor;
                const double local = std::clamp(xToTime(event->pos().x()) - clip->timelineStart, 0.0, clip->sourceDuration);
                hoverLabel = "Speed " + speedText(std::abs(clip->timeMap().speedAt(local)));
            }
            break;
        default: {
            int t = -1;
            int c = -1;
            bool left = false;
            double start = 0.0;
            double duration = 0.0;
            if (currentTool == Tool::Slip || currentTool == Tool::Slide) {
                if (hitTestClip(event->pos(), t, c, start, duration) && !trackLocked(t)) {
                    cursor = currentTool == Tool::Slip ? Qt::SizeHorCursor : Qt::SizeAllCursor;
                }
            } else if (hitTestClipEdge(event->pos(), t, c, left) && !trackLocked(t)) {
                cursor = currentTool == Tool::Rolling ? Qt::SplitHCursor : Qt::SizeHorCursor;
            }
            break;
        }
        }
        setCursor(cursor);
        if ((currentTool == Tool::Hand || currentTool == Tool::Zoom) && event->pos().x() >= headerLeft() + kHeaderWidth) {
            setCursor(currentTool == Tool::Hand ? Qt::OpenHandCursor : Qt::CrossCursor);
        }
        if (currentTool == Tool::Razor) {
            updateRazorHover(event->pos(), event->modifiers());
        }
        if (hoverLabel != previous || !hoverLabel.isEmpty()) {
            update(QRect(previousPos.x() - 280, previousPos.y() - 44, 560, 88));
            update(QRect(hoverLabelPos.x() - 280, hoverLabelPos.y() - 44, 560, 88));
        }
    }
    if ((dragPending || draggingClip) && (event->buttons() & Qt::LeftButton)) {
        updateDrag(event->pos(), event->modifiers());
        update();
        return;
    }

    if (marqueePending && (event->buttons() & Qt::LeftButton)) {
        if (!marqueeActive && (event->pos() - marqueeOrigin).manhattanLength() >= 4) marqueeActive = true;
        if (marqueeActive) updateMarquee(event->pos());
        return;
    }

    if (event->buttons() & Qt::LeftButton) {
        // shift: the playhead snaps to edits, markers and in/out
        const double t = xToTime(event->pos().x());
        emit scrubbed((event->modifiers() & Qt::ShiftModifier) ? snapPlayheadTime(t) : t);
    }
}

void Timeline::mouseReleaseEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    if (handDragging) {
        handDragging = false;
        setCursor(Qt::OpenHandCursor);
        return;
    }
    if (markerPressed) {
        markerPressed = false;
        dragLabel.clear();
        if (markerDragging) {
            markerDragging = false;
            finishAudioGesture();
        } else {
            // a click on a marker moves the playhead to it
            for (const auto& marker : Project::instance().getMarkers()) {
                if (marker.id == dragMarkerId) {
                    emit scrubbed(marker.time);
                    break;
                }
            }
        }
        update();
        return;
    }
    if (dragPart != Part::None) {
        const Part finished = dragPart;
        dragPart = Part::None;
        dragLabel.clear();
        if (finished == Part::SpeedPoint || finished == Part::SpeedLine) {
            if (dragChanged) emit speedEditFinished();
            dragChanged = false;
        } else {
            finishAudioGesture();
        }
        update();
        return;
    }
    if (trimming) {
        trimming = false;
        trimMode = TrimNormal;
        dragLabel.clear();
        emit trimFinished();
        update();
    }
    if (draggingClip) {
        updateDrag(event->pos(), event->modifiers());
        if (!draggingClip) return;
        const bool commit = dragError.isEmpty() && dragTargets.size() == dragSelectedSpans.size() &&
                            (std::abs(dragDelta) > 1e-9 || dragSteps != 0);
        const bool copy = dragCopy;
        cancelClipDrag(!commit);
        if (commit) emit selectionMoveRequested(dragDelta, dragSteps, copy);
    } else if (collapseOnRelease && !primaryId.empty()) {
        // plain click (no drag) on a clip inside a multi-selection: that
        // clip with its group and (with linked selection) linked clips
        const auto& tracks = Project::instance().getTracks();
        selectedIds = {primaryId};
        if (!collapseAlone) {
            selectedIds = TimelineEdit::expandGroups(tracks, selectedIds);
            if (linkedSelectionOn) selectedIds = TimelineEdit::expandLinked(tracks, selectedIds);
        }
        emitSelection();
    } else if (dragPending) {
        emitSelection();
    }
    if (marqueeActive) {
        marqueeActive = false;
        emitSelection();
    } else if (marqueePending && !marqueeAdditive && currentTool == Tool::Selection) {
        selectGapAt(trackAtY(marqueeOrigin.y()), xToTime(marqueeOrigin.x()));
    }
    marqueePending = false;
    collapseOnRelease = false;
    dragPending = false;
    draggingClip = false;
    dragAnchorTrack = -1;
    dragAnchorId.clear();
    if (draggingTransitionEdge) {
        dragLabel.clear();
        finishAudioGesture();
    }
    draggingTransitionEdge = false;
    dragTransTrackIndex = -1;
    dragTransIndex = -1;
    update();
}

void Timeline::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        QWidget::mouseDoubleClickEvent(event);
        return;
    }
    const int markerIndex = hitTestMarker(event->pos());
    if (markerIndex >= 0) {
        markerPressed = false;
        markerDragging = false;
        emit markerEditRequested(QString::fromStdString(Project::instance().getMarkers()[static_cast<size_t>(markerIndex)].id));
        return;
    }
    int transTrack = -1;
    int transIdx = -1;
    bool isLeftEdge = false;
    if (hitTestTransition(event->pos(), transTrack, transIdx, isLeftEdge)) {
        draggingTransitionEdge = false;
        emit transitionEditRequested(transTrack, transIdx);
        return;
    }
    auto& tracks = Project::instance().getTracks();
    const Hit hit = hitTestControls(event->pos());
    dragPart = Part::None;
    dragLabel.clear();
    dragChanged = false;
    switch (hit.part) {
    case Part::MasterFader:
        beginAudioGesture("Master volume");
        Project::instance().setMasterVolume(1.0);
        changedAudio();
        finishAudioGesture();
        return;
    case Part::HeaderFader:
        beginAudioGesture("Track volume");
        tracks[hit.track].volume = 1.0;
        changedAudio();
        finishAudioGesture();
        return;
    case Part::HeaderResize:
        beginAudioGesture("Track height");
        tracks[hit.track].collapsed = false;
        tracks[hit.track].height = 0;
        changedAudio();
        finishAudioGesture();
        return;
    case Part::Header:
        beginTrackRename(hit.track);
        return;
    case Part::FadeIn:
    case Part::FadeOut: {
        if (trackLocked(hit.track)) return;
        ProjectClip& clip = tracks[hit.track].clips[hit.clip];
        const bool fadeIn = hit.part == Part::FadeIn;
        const double current = fadeIn ? clip.fadeIn : clip.fadeOut;
        if (current <= 1e-9) {
            // default fade: half a second, at most a third of the clip
            const double other = fadeIn ? clip.fadeOut : clip.fadeIn;
            const double length = std::max(0.0, std::min({0.5, clip.sourceDuration / 3.0, clip.sourceDuration - other}));
            beginAudioGesture(fadeIn ? "Fade in" : "Fade out");
            (fadeIn ? clip.fadeIn : clip.fadeOut) = length;
            (fadeIn ? clip.fadeInOutside : clip.fadeOutOutside) = 0.0;
            changedAudio();
            finishAudioGesture();
        } else {
            showControlMenu(event->globalPosition().toPoint(), hit);
        }
        return;
    }
    case Part::GainKey:
    case Part::SpeedPoint:
        showControlMenu(event->globalPosition().toPoint(), hit);
        return;
    case Part::SpeedLine:
        addSpeedPointAt(hit.track, hit.clip, xToTime(event->pos().x()));
        return;
    case Part::GainLine:
        addGainKeyAt(hit.track, hit.clip, xToTime(event->pos().x()));
        return;
    default:
        break;
    }
    // anywhere else in an audio clip: add a volume keyframe there
    int trackIndex = -1;
    int clipIndex = -1;
    double clipStart = 0.0;
    double clipDuration = 0.0;
    if (hitTestClip(event->pos(), trackIndex, clipIndex, clipStart, clipDuration) && audioControls(trackIndex) &&
        !speedCurveClips.count(tracks[trackIndex].clips[clipIndex].id)) {
        addGainKeyAt(trackIndex, clipIndex, xToTime(event->pos().x()));
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void Timeline::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape && (dragPending || draggingClip)) {
        cancelClipDrag();
        event->accept();
        return;
    }
    // selected keyframes and markers take precedence over window shortcuts
    if (!selectedMarkerId.empty() && selectedPart == Part::None) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            deleteMarker(selectedMarkerId);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            selectedMarkerId.clear();
            update();
            event->accept();
            return;
        }
    }
    if (selectedPart != Part::None) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            deleteSelectedPart();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right || event->key() == Qt::Key_Up || event->key() == Qt::Key_Down) {
            nudgeSelectedPart(event->key(), event->modifiers());
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            selectedPart = Part::None;
            update();
            event->accept();
            return;
        }
    }
    if (event->key() == Qt::Key_Escape && (gapHighlightTrack >= 0 || !selectedIds.empty() || selectedTransIndex >= 0)) {
        gapHighlightTrack = -1;
        selectedIds.clear();
        primaryId.clear();
        selectedTransTrackIndex = -1;
        selectedTransIndex = -1;
        emit selectionChanged();
        update();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

bool Timeline::event(QEvent* event) {
    if (draggingClip && (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease)) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Alt || key->key() == Qt::Key_Control || key->key() == Qt::Key_Shift) {
            const auto modifier = key->key() == Qt::Key_Alt ? Qt::AltModifier :
                                  (key->key() == Qt::Key_Control ? Qt::ControlModifier : Qt::ShiftModifier);
            auto modifiers = key->modifiers();
            modifiers.setFlag(modifier, event->type() == QEvent::KeyPress);
            updateDrag(dragLabelPos, modifiers);
            update();
            return true;
        }
    }
    if ((dragPending || draggingClip) && event->type() == QEvent::ShortcutOverride &&
        static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        event->accept();
        return true;
    }
    if ((dragPending || draggingClip) && (event->type() == QEvent::UngrabMouse ||
        event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Hide)) {
        cancelClipDrag();
    }
    if (event->type() == QEvent::ShortcutOverride && selectedPart == Part::None && !selectedMarkerId.empty()) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace || key->key() == Qt::Key_Escape) {
            event->accept(); // the selected marker, not the window's delete action
            return true;
        }
    }
    if (event->type() == QEvent::ShortcutOverride && selectedPart != Part::None) {
        auto* key = static_cast<QKeyEvent*>(event);
        switch (key->key()) {
        case Qt::Key_Delete:
        case Qt::Key_Backspace:
        case Qt::Key_Left:
        case Qt::Key_Right:
        case Qt::Key_Up:
        case Qt::Key_Down:
        case Qt::Key_Escape:
            event->accept(); // handled in keyPressEvent instead of the window action
            return true;
        default:
            break;
        }
    }
    if (event->type() == QEvent::ToolTip) {
        auto* help = static_cast<QHelpEvent*>(event);
        const Hit hit = hitTestControls(help->pos());
        QString tip;
        const auto& tracks = Project::instance().getTracks();
        switch (hit.part) {
        case Part::HeaderButton:
            if (hit.button == "target") tip = tracks[hit.track].targeted
                ? "Targeted for paste, source edits, Match Frame and edit navigation. Click to untarget."
                : "Click to target this track. With no targets, edits use their original destinations.";
            else if (hit.button == "mute") tip = "Mute this track (silent in playback and export)";
            else if (hit.button == "solo") tip = "Solo: while any track is soloed, only soloed tracks are heard";
            else if (hit.button == "lock") tip = "Lock: clips on this track can't be moved, trimmed or edited";
            else if (hit.button == "sync") tip = tracks[hit.track].syncLocked
                ? "Sync Lock on: ripple edits on other tracks (Ripple Delete, Extract, Q/W trims) shift this track too, so it stays in sync. Click to turn off."
                : "Sync Lock off: ripple edits on other tracks leave this track where it is. Click to turn on.";
            else tip = "Hide this video track (preview and export)";
            break;
        case Part::HeaderFader:
            tip = QString("Track volume %1 (applies to every clip on the track). Drag; Shift = fine; double-click = 0 dB.")
                      .arg(dbText(tracks[hit.track].volume > 0.0 ? ClipGain::linearToDb(tracks[hit.track].volume) : kSilenceDb));
            break;
        case Part::HeaderResize:
            tip = "Drag to resize the track; double-click for the default height";
            break;
        case Part::MasterFader:
            tip = QString("Master volume %1 (after all tracks; preview and export). Double-click = 0 dB.")
                      .arg(dbText(ClipGain::linearToDb(Project::instance().getMasterVolume())));
            break;
        case Part::MasterMeter:
            tip = "Master peak meter (-60 to 0 dBFS). Red cap = a sample reached full scale; click to reset.";
            break;
        case Part::FadeIn:
        case Part::FadeOut:
            tip = "Drag to set the fade; double-click adds a default fade; right-click for the curve shape. "
                  "Arrow keys adjust a selected handle (Shift = 100 ms).";
            break;
        case Part::GainKey:
            tip = "Clip volume keyframe: drag (Shift = vertical only, fine); right-click for interpolation; Delete removes it.";
            break;
        case Part::GainLine:
            tip = "Clip volume (this clip only). Drag to change; double-click or Ctrl-click adds a keyframe.";
            break;
        case Part::SpeedPoint:
            tip = "Speed point: drag up/down for speed, left/right to move it on the footage; Delete removes it.";
            break;
        case Part::SpeedLine:
            tip = "Speed curve: double-click adds a point. Ramps keep the footage range; the clip's duration follows.";
            break;
        default:
            break;
        }
        if (tip.isEmpty() && currentTool == Tool::Selection && !draggingClip) {
            int row = -1, clip = -1;
            double start = 0, duration = 0;
            if (hitTestClip(help->pos(), row, clip, start, duration)) {
                tip = audioControls(row) ? "Drag below the audio tracks to create a new track."
                                         : "Drag below the last video track to create a new video track.";
                tip += "\nHold Alt after starting a drag to copy. Esc cancels.";
            }
        }
        if (!tip.isEmpty() && !draggingClip) QToolTip::showText(help->globalPos(), tip, this);
        else QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

void Timeline::leaveEvent(QEvent* event) {
    if (!hoverLabel.isEmpty() || razorTrack >= 0) {
        hoverLabel.clear();
        razorTrack = -1;
        update();
    }
    QWidget::leaveEvent(event);
}

int Timeline::mediaRowAt(const QPoint& pos) const {
    if (pos.y() < kRulerHeight) return -1;
    const auto& tracks = Project::instance().getTracks();
    const int count = static_cast<int>(tracks.size());
    const int videos = TrackLayout::videoCount(tracks);
    if (videos > 0 && pos.y() < kRulerHeight + 5) return count;
    if (videos < count && std::abs(pos.y() - trackTop(videos)) <= 6) return count;
    return std::min(trackAtY(pos.y()), count);
}

void Timeline::updateMediaDrag(const QPoint& pos, Qt::KeyboardModifiers modifiers) {
    const auto& tracks = Project::instance().getTracks();
    mediaDropRow = mediaRowAt(pos);
    dragLabelPos = pos;
    dragLabel.clear();
    if (mediaDropRow >= static_cast<int>(tracks.size())) {
        const int videos = TrackLayout::videoCount(tracks);
        QStringList lanes;
        if (dropVideo) lanes << QString("New V%1").arg(videos + 1);
        if (dropAudio) lanes << QString("New A%1").arg(static_cast<int>(tracks.size()) - videos + 1);
        dragLabel = fileDropCount ? "Import on new tracks" : "Add → " + lanes.join(" + ");
    } else if (mediaDropRow >= 0) {
        const int videos = TrackLayout::videoCount(tracks);
        const bool audio = mediaDropRow >= videos;
        const auto lane = audio ? QString("A%1").arg(mediaDropRow - videos + 1) : QString("V%1").arg(mediaDropRow + 1);
        if (tracks[mediaDropRow].locked) dragLabel = lane + " is locked";
        else if (fileDropCount) dragLabel = (audio ? "Audio only → " : "Import → ") + lane;
        else dragLabel = (modifiers.testFlag(Qt::ControlModifier) ? "Insert → " : "Overwrite → ") + lane;
    }
    if (fileDropCount > 1 && mediaDropRow >= 0 && !trackLocked(mediaDropRow)) {
        dragLabel += QString(" · %1 in sequence").arg(fileDropCount);
    }
    trackDragPointer(pos, modifiers);
    update();
}

void Timeline::endMediaDrag() {
    if (draggingClip) return;
    dragScroll.stop();
    fileDropCount = 0;
    mediaDropRow = -1;
    dragLabel.clear();
    update();
}

void Timeline::dragEnterEvent(QDragEnterEvent* event) {
    const QMimeData* data = event->mimeData();
    fileDropCount = MediaPool::droppedMedia(data).size();
    if (data->hasUrls() && !fileDropCount) return;
    if (fileDropCount || data->hasFormat(MediaPool::kMediaMime)) {
        const auto* item = fileDropCount ? nullptr : Project::instance().findMedia(data->data(MediaPool::kMediaMime).toStdString());
        dropVideo = !item || item->hasVideo;
        dropAudio = item && item->hasAudio;
        if (fileDropCount) {
            // sound files land on audio tracks, everything else on video tracks
            const auto paths = MediaPool::droppedMedia(data);
            const auto sound = [](const QString& path) { return MediaTypes::audioSuffixes().contains(QFileInfo(path).suffix().toLower()); };
            dropAudio = std::any_of(paths.begin(), paths.end(), sound);
            dropVideo = !std::all_of(paths.begin(), paths.end(), sound);
        }
        updateMediaDrag(event->position().toPoint(), event->modifiers());
        event->acceptProposedAction();
    } else if (data->hasText() || data->hasFormat("application/x-qabstractitemmodeldatalist")) {
        event->acceptProposedAction();
    }
}

void Timeline::dragMoveEvent(QDragMoveEvent* event) {
    const QMimeData* data = event->mimeData();
    if (data->hasUrls() || data->hasFormat(MediaPool::kMediaMime)) {
        updateMediaDrag(event->position().toPoint(), event->modifiers());
        if (mediaDropRow < 0 || trackLocked(mediaDropRow)) event->ignore();
        else event->acceptProposedAction();
    } else if (data->hasText() || data->hasFormat("application/x-qabstractitemmodeldatalist")) {
        event->acceptProposedAction();
    }
}

void Timeline::dragLeaveEvent(QDragLeaveEvent* event) {
    endMediaDrag();
    event->accept();
}

void Timeline::dropEvent(QDropEvent* event) {
    const QPoint point = event->position().toPoint();
    const bool media = event->mimeData()->hasUrls() || event->mimeData()->hasFormat(MediaPool::kMediaMime);
    endMediaDrag();
    if (point.y() < kRulerHeight) return;
    const int trackIndex = media ? mediaRowAt(point) : trackAtY(point.y());
    double dropTime = (point.x() - kHeaderWidth) / pixelsPerSecond;
    if (dropTime < 0) dropTime = 0;
    if (trackLocked(trackIndex)) {
        event->ignore();
        return;
    }

    // a media item from the project panel: overwrite there (ctrl: insert)
    if (event->mimeData()->hasFormat(MediaPool::kMediaMime)) {
        const QString mediaId = QString::fromUtf8(event->mimeData()->data(MediaPool::kMediaMime));
        if (!mediaId.isEmpty()) {
            emit mediaDropped(trackIndex, dropTime, mediaId, event->modifiers().testFlag(Qt::ControlModifier));
            event->acceptProposedAction();
        }
        return;
    }

    if (event->mimeData()->hasUrls()) {
        const auto paths = MediaPool::droppedMedia(event->mimeData());
        if (!paths.isEmpty()) {
            event->acceptProposedAction();
            emit filesDropped(trackIndex, dropTime, paths);
        }
        return;
    }

    QString effectName;
    if (event->mimeData()->hasText()) {
        effectName = event->mimeData()->text();
    } else if (event->mimeData()->hasFormat("application/x-qabstractitemmodeldatalist")) {
        QByteArray encoded = event->mimeData()->data("application/x-qabstractitemmodeldatalist");
        QDataStream stream(&encoded, QIODevice::ReadOnly);
        while (!stream.atEnd()) {
            int row, col;
            QMap<int, QVariant> roleDataMap;
            stream >> row >> col >> roleDataMap;
            if (roleDataMap.contains(Qt::UserRole)) {
                effectName = roleDataMap.value(Qt::UserRole).toString();
                break;
            }
            if (roleDataMap.contains(Qt::DisplayRole)) {
                effectName = roleDataMap.value(Qt::DisplayRole).toString();
                break;
            }
        }
    }
    if (!effectName.isEmpty()) {
        emit effectDropped(trackIndex, dropTime, effectName);
    }
    event->acceptProposedAction();
}
