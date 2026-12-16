#include "timeline.h"
#include "core/project.h"
#include "core/audiotransitions.h"
#include "core/timelineedit.h"
#include "core/shortcutmanager.h"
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

// Painting colours follow the active theme (see ThemedColor).
#define QColor ThemedColor

namespace {
// Media items dragged from the Project panel (MediaPool::kMediaMime).
constexpr const char* kMediaItemMime = "application/x-z-media";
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
        // Basic transitions first, then the others alphabetically.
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
    // Grouped by category: "Transitions/Glitch" goes in a "Glitch" submenu.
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

// Razor tool cursor: a blade whose tip (the hot spot) marks the cut.
QCursor razorCursor() {
    static const QCursor cursor = [] {
        QPixmap pixmap(24, 24);
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        QPainterPath blade;
        blade.moveTo(12, 1);
        blade.lineTo(16, 8);
        blade.lineTo(16, 14);
        blade.lineTo(8, 14);
        blade.lineTo(8, 8);
        blade.closeSubpath();
        p.setPen(QPen(QColor(16, 16, 20, 255), 1.4));
        p.setBrush(QColor(236, 236, 242, 255));
        p.drawPath(blade);
        p.setBrush(QColor(255, 79, 145, 255));
        p.drawRoundedRect(QRectF(9, 14, 6, 9), 2, 2);
        p.end();
        return QCursor(pixmap, 12, 1);
    }();
    return cursor;
}

// All keyframe times of a mask, in content time (footage seconds).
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

// Visible part of a fade (its length minus the part beyond the clip edge).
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

// A track's colour: its header strip and the colour of unlabelled clips.
QColor trackColorOf(const TimelineTrack& track) {
    return LabelUi::color(track.color, defaultTrackHex(track));
}

// The colour a clip shows: its label, else its track's colour.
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
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAcceptDrops(true);
    // Waveforms arrive in the background; repaint as they grow.
    connect(&WaveformCache::instance(), &WaveformCache::updated, this, [this](const QString&) { update(); });
    connect(&ThumbnailCache::instance(), &ThumbnailCache::updated, this, [this](const QString&) { update(); });
}

// ------------------------------------------------------------------ geometry

int Timeline::trackHeight(int index) const {
    const auto& tracks = Project::instance().getTracks();
    if (index < 0 || index >= static_cast<int>(tracks.size())) return kVideoTrackHeight;
    const TimelineTrack& track = tracks[index];
    if (track.height > 0) return std::clamp(track.height, kMinTrackHeight, kMaxTrackHeight);
    return track.type == TimelineTrackType::Audio ? kAudioTrackHeight : kVideoTrackHeight;
}

int Timeline::trackTop(int index) const {
    int y = kRulerHeight;
    for (int i = 0; i < index; ++i) y += trackHeight(i);
    return y;
}

int Timeline::trackAtY(int y) const {
    if (y < kRulerHeight) return -1;
    const int count = static_cast<int>(Project::instance().getTracks().size());
    int top = kRulerHeight;
    for (int i = 0; i < count; ++i) {
        const int h = trackHeight(i);
        if (y < top + h) return i;
        top += h;
    }
    // Below the last track: rows of default height (drop / move targets).
    return count + (y - top) / kVideoTrackHeight;
}

int Timeline::headerLeft() const {
    const QRect visible = visibleRegion().boundingRect();
    return visible.isEmpty() ? 0 : std::max(0, visible.left());
}

QRect Timeline::clipRect(int trackIndex, const ProjectClip& clip) const {
    const int top = trackTop(trackIndex);
    const int h = trackHeight(trackIndex);
    const int x0 = timeToX(clip.timelineStart);
    const int x1 = timeToX(clip.timelineStart + clip.sourceDuration);
    const int w = std::max(1, x1 - x0);
    // Video rows keep a lane under the clips for transitions.
    return audioControls(trackIndex) ? QRect(x0, top + 2, w, h - 4) : QRect(x0, top + 3, w, h - 14);
}

int Timeline::timeToX(double time) const {
    return kHeaderWidth + static_cast<int>(time * pixelsPerSecond);
}

double Timeline::xToTime(int x) const {
    if (x < kHeaderWidth) return 0.0;
    return std::clamp(static_cast<double>(x - kHeaderWidth) / pixelsPerSecond, 0.0, totalDuration);
}

int Timeline::contentWidth() const {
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
    return QRect(header.left() + 28, header.top() + 2, std::max(24, right - (header.left() + 28)), 18);
}

QRect Timeline::markerRect(const TimelineMarker& marker) const {
    const int x = timeToX(marker.time);
    return QRect(x - 6, 0, 13, 14);
}

QStringList Timeline::headerButtons(int trackIndex) const {
    const auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return {};
    if (tracks[trackIndex].type == TimelineTrackType::Audio) return {"mute", "solo", "lock", "sync"};
    // Projects without audio tracks hear their video tracks (Sync Lock stays
    // in the header menu there: the header has no room for a fifth button).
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

// Snaps a timeline time to the playhead, clip edges and the clip's own keys
// (Ctrl disables snapping, as for clip drags).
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

// ------------------------------------------------------------------ selection

void Timeline::clearSelection() {
    selectedIds.clear();
    primaryId.clear();
    selectedTransTrackIndex = -1;
    selectedTransIndex = -1;
    selectedPart = Part::None;
    update();
}

void Timeline::setSelection(const std::set<std::string>& ids, const std::string& primary) {
    selectedIds = TimelineEdit::existingOnly(Project::instance().getTracks(), ids);
    primaryId = selectedIds.count(primary) ? primary : (selectedIds.empty() ? std::string() : *selectedIds.begin());
    if (!primaryId.empty()) rangeAnchorId = primaryId;
    selectedTransTrackIndex = -1;
    selectedTransIndex = -1;
    update();
}

void Timeline::pruneSelection() {
    const auto& tracks = Project::instance().getTracks();
    selectedIds = TimelineEdit::existingOnly(tracks, selectedIds);
    if (!selectedIds.count(primaryId)) primaryId = selectedIds.empty() ? std::string() : *selectedIds.begin();
    if (selectedTransTrackIndex >= static_cast<int>(tracks.size()) ||
        (selectedTransTrackIndex >= 0 && selectedTransIndex >= static_cast<int>(tracks[selectedTransTrackIndex].transitions.size()))) {
        selectedTransTrackIndex = -1;
        selectedTransIndex = -1;
    }
    // Automation selection: drop it when its clip or element is gone.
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
    if (selectedTrack == index) return;
    selectedTrack = index;
    update();
}

void Timeline::setSpeedCurveVisible(const std::string& clipId, bool visible) {
    if (visible) {
        speedCurveClips.insert(clipId);
        // A speed curve needs room: grow a short track (one undo step).
        auto& tracks = Project::instance().getTracks();
        const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, clipId);
        constexpr int kSpeedCurveHeight = 96;
        if (at && trackHeight(at.track) < kSpeedCurveHeight) {
            dragChanged = false;
            beginAudioGesture("Track height (speed curve)");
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
        // Audio clips keep their top band for the fade handles.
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
    // Alt (or Linked Selection off) selects one clip of a linked pair on its
    // own; Alt also selects one clip of a group.
    const bool ignoreLinks = (modifiers & Qt::AltModifier) || !linkedSelectionOn;
    std::set<std::string> group{clip.id};
    if (!(modifiers & Qt::AltModifier)) group = TimelineEdit::expandGroups(tracks, group);
    if (!ignoreLinks) group = TimelineEdit::expandLinked(tracks, group);
    selectedTransTrackIndex = -1;
    selectedTransIndex = -1;
    if (modifiers & Qt::ControlModifier) {
        // Toggle the clip (and its link group) in or out of the selection.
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
        // Range: every clip between the anchor and this clip, across the tracks in between.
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
    if (selectedIds.count(clip.id) && selectedIds.size() > group.size()) {
        // Clicking inside a multi-selection keeps it for a group drag; a
        // click without dragging collapses to this clip on release (just
        // this clip with Alt).
        collapseOnRelease = true;
        collapseAlone = modifiers & Qt::AltModifier;
    } else {
        selectedIds = group;
    }
    primaryId = clip.id;
    rangeAnchorId = clip.id;
}

void Timeline::beginDrag(const QPoint& pos, int trackIndex, int clipIndex) {
    const auto& tracks = Project::instance().getTracks();
    dragPending = !selectedIds.empty() && !TimelineEdit::anyOnLockedTrack(tracks, selectedIds);
    draggingClip = false;
    dragPressPos = pos;
    dragPressTime = static_cast<double>(pos.x() - kHeaderWidth) / pixelsPerSecond;
    dragAnchorTrack = trackIndex;
    dragAnchorId = tracks[trackIndex].clips[clipIndex].id;
    dragSelectedSpans.clear();
    dragSnapEdges.clear();
    dragSnapEdges.push_back(playheadTime);
    for (const auto& marker : Project::instance().getMarkers()) {
        dragSnapEdges.push_back(marker.time);
        if (marker.duration > 0.0) dragSnapEdges.push_back(marker.time + marker.duration);
    }
    for (const auto& track : tracks) {
        for (const auto& c : track.clips) {
            const double end = c.timelineStart + c.sourceDuration;
            if (selectedIds.count(c.id)) {
                dragSelectedSpans.emplace_back(c.timelineStart, end);
            } else {
                dragSnapEdges.push_back(c.timelineStart);
                dragSnapEdges.push_back(end);
            }
        }
    }
    lastEmittedDelta = 0.0;
    lastEmittedSteps = 0;
}

void Timeline::updateDrag(QMouseEvent* event) {
    const QPoint pos = event->pos();
    if (dragPending && !draggingClip) {
        if ((pos - dragPressPos).manhattanLength() < 4) return;
        draggingClip = true;
        collapseOnRelease = false;
        emit selectionMoveStarted();
    }
    double delta = static_cast<double>(pos.x() - kHeaderWidth) / pixelsPerSecond - dragPressTime;
    // Snap the whole group: the closest edge of any selected clip to any
    // other clip edge or the playhead (Ctrl/Shift drag disables snapping).
    if (!(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) {
        const double threshold = static_cast<double>(snapPx()) / pixelsPerSecond;
        double best = threshold;
        double snapped = delta;
        for (const auto& [start, end] : dragSelectedSpans) {
            for (double edge : dragSnapEdges) {
                for (double own : {start, end}) {
                    const double diff = std::abs(own + delta - edge);
                    if (diff < best) {
                        best = diff;
                        snapped = edge - own;
                    }
                }
            }
        }
        delta = snapped;
    }
    double earliest = std::numeric_limits<double>::max();
    for (const auto& span : dragSelectedSpans) earliest = std::min(earliest, span.first);
    if (earliest != std::numeric_limits<double>::max()) delta = std::max(delta, -earliest);

    // Track change, counted in tracks of the anchor clip's type.
    const auto& tracks = Project::instance().getTracks();
    int steps = lastEmittedSteps;
    const int row = trackAtY(pos.y());
    if (dragAnchorTrack >= 0 && dragAnchorTrack < static_cast<int>(tracks.size()) && row >= 0) {
        const TimelineTrackType type = tracks[dragAnchorTrack].type;
        auto countUpTo = [&](int index) {
            int count = 0;
            for (int t = 0; t < index && t < static_cast<int>(tracks.size()); ++t) count += tracks[t].type == type ? 1 : 0;
            return count;
        };
        if (row < static_cast<int>(tracks.size())) {
            if (tracks[row].type == type && !tracks[row].locked) steps = countUpTo(row) - countUpTo(dragAnchorTrack);
        } else {
            // Below the last track: one new track of this type.
            steps = countUpTo(static_cast<int>(tracks.size())) - countUpTo(dragAnchorTrack);
        }
    }
    if (std::abs(delta - lastEmittedDelta) < 1e-9 && steps == lastEmittedSteps) return;
    lastEmittedDelta = delta;
    lastEmittedSteps = steps;
    emit selectionMoveRequested(delta, steps);
    // Track indices of the anchor may change when a new track is created;
    // the anchor's original row stays valid because tracks only append.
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
    // Only the strips under the old and the new playhead change (the head is
    // 12 px wide): playback moves the playhead every frame, and repainting
    // every waveform and automation line for it would be wasted work.
    const int oldX = timeToX(playheadTime);
    playheadTime = time;
    const int newX = timeToX(playheadTime);
    update(QRect(oldX - 8, 0, 17, height()));
    update(QRect(newX - 8, 0, 17, height()));
}

void Timeline::setDuration(double duration) {
    if (totalDuration != duration) {
        totalDuration = duration;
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
    unsetCursor(); // the next hover picks the tool's cursor
    if (tool == Tool::Razor) {
        const QPoint pos = mapFromGlobal(QCursor::pos());
        if (rect().contains(pos)) updateRazorHover(pos, QGuiApplication::keyboardModifiers());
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

// Frames of a video clip along its body: at its start, at both ends, or one
// after another (each as wide as the picture's aspect at the track height).
// Each frame is the footage the clip shows at that point (speed, reverse and
// frame holds included); frames still being decoded fill in when ready.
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
    const double lastFrame = std::max(clip.timelineStart, end - 1.0 / 30.0);
    if (thumbnails == Thumbnails::Continuous) {
        const int first = area.left() + std::max(0, (exposed.left() - area.left()) / width) * width;
        for (int x = first; x <= std::min(area.right(), exposed.right()); x += width) {
            frames.emplace_back(x, std::min(lastFrame, xToTime(x)));
        }
    } else {
        frames.emplace_back(area.left(), clip.timelineStart);
        if (thumbnails == Thumbnails::HeadAndTail && area.width() >= 2 * width) frames.emplace_back(area.right() + 1 - width, lastFrame);
    }
    painter.save();
    painter.setClipRect(area.intersected(exposed));
    for (const auto& [x, time] : frames) {
        const QImage image = cache.thumbnail(path, clip.sourceAtTimeline(time), height);
        if (image.isNull()) continue;
        painter.drawImage(QPoint(x, area.top()), image);
    }
    painter.restore();
}

// A generated clip (text, matte, bars, leader) shows its own picture at the
// head; an adjustment layer shows a light hatch (it has no picture).
void Timeline::paintGeneratorPreview(QPainter& painter, const ProjectClip& clip, const QRect& area, const QRect& exposed) {
    painter.save();
    painter.setClipRect(area.intersected(exposed));
    if (clip.generator == Generators::kAdjustment) {
        painter.fillRect(area, QBrush(QColor(255, 255, 255, 22), Qt::Dense6Pattern));
        painter.restore();
        return;
    }
    const int height = area.height();
    const int width = std::max(8, static_cast<int>(std::lround(height * 16.0 / 9.0)));
    static QCache<QString, QImage> previews(48);
    const QString key = QString::fromStdString(clip.generator) + '|' +
        QString::fromUtf8(QJsonDocument(clip.generatorSettings).toJson(QJsonDocument::Compact)) + '|' + QString::number(height);
    QImage* preview = previews.object(key);
    if (!preview) {
        // A rolling title starts below the frame: show it half way instead.
        const bool rolls = Generators::isAnimated(clip.generator, clip.generatorSettings) && clip.generator == Generators::kText;
        const double span = std::max(0.0, clip.sourceSpan());
        QImage picture = Generators::renderImage(clip.generator, clip.generatorSettings, rolls ? span / 2.0 : 0.0, span,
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
    // One picture at the head; a matte fills the clip with its colour.
    if (clip.generator == Generators::kColor) {
        // The picture's own colour (user content: never theme-remapped).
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
    // Snaps like a clip drag (Ctrl: free).
    return std::max(0.0, snapTimelineTime(std::max(0.0, xToTime(pos.x())), std::string(), modifiers));
}

void Timeline::updateRazorHover(const QPoint& pos, Qt::KeyboardModifiers modifiers) {
    const int oldTrack = razorTrack;
    const double oldTime = razorTime;
    const bool oldAll = razorAllTracks;
    int trackIndex = -1;
    int clipIndex = -1;
    double clipStart = 0.0;
    double clipDuration = 0.0;
    if (currentTool == Tool::Razor && pos.y() >= kRulerHeight && pos.x() >= headerLeft() + kHeaderWidth &&
        hitTestClip(pos, trackIndex, clipIndex, clipStart, clipDuration)) {
        razorTrack = trackIndex;
        razorTime = razorTimeAt(pos, modifiers);
        razorAllTracks = modifiers & Qt::ShiftModifier;
    } else {
        razorTrack = -1;
    }
    if (razorTrack != oldTrack || razorTime != oldTime || razorAllTracks != oldAll) update();
}

void Timeline::zoomIn() {
    const double old = pixelsPerSecond;
    pixelsPerSecond = std::clamp(pixelsPerSecond * 1.2, 1.0, 1000.0);
    if (pixelsPerSecond != old) {
        setMinimumWidth(contentWidth());
        update();
    }
}

void Timeline::zoomOut() {
    const double old = pixelsPerSecond;
    pixelsPerSecond = std::clamp(pixelsPerSecond / 1.2, 1.0, 1000.0);
    if (pixelsPerSecond != old) {
        setMinimumWidth(contentWidth());
        update();
    }
}

void Timeline::zoomFit(int viewWidth) {
    if (totalDuration <= 0.0) return;
    const int availableWidth = std::max(200, viewWidth - kHeaderWidth - 60);
    pixelsPerSecond = std::clamp(static_cast<double>(availableWidth) / totalDuration, 1.0, 1000.0);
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
    pixelsPerSecond = std::clamp(pixelsPerSecond * factor, 1.0, 1000.0);
    if (pixelsPerSecond == old) return;
    setMinimumWidth(contentWidth());
    update();
    if (!area) return;
    // The scroll range follows the new width after the layout pass.
    QPointer<Timeline> self(this);
    QTimer::singleShot(0, this, [self, area, anchorTime, viewportX] {
        if (!self) return;
        area->horizontalScrollBar()->setValue(self->timeToX(anchorTime) - viewportX);
    });
}

void Timeline::selectParameter(const QString& effectId, const QString& paramName) {
    activeEffectId = effectId;
    activeParamName = paramName;
    update();
}

double Timeline::hoverTime() const {
    const QPoint cursorPos = mapFromGlobal(QCursor::pos());
    return xToTime(cursorPos.x());
}

void Timeline::wheelEvent(QWheelEvent* event) {
    if (event->modifiers() & Qt::AltModifier) {
        const double oldPixelsPerSecond = pixelsPerSecond;
        if (event->angleDelta().y() > 0) {
            pixelsPerSecond *= 1.2;
        } else {
            pixelsPerSecond /= 1.2;
        }
        pixelsPerSecond = std::clamp(pixelsPerSecond, 1.0, 1000.0);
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

// ------------------------------------------------------------------ painting

void Timeline::paintMeter(QPainter& painter, const QRect& rect, const Meter& meter, bool vertical) const {
    // -60..0 dB, linear in dB; green to -12, amber to -3, red above.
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
    const ClipEnvelope env = clip.envelope();
    const ClipTimeMap& map = env.map;
    const double duration = clip.sourceDuration;
    const int x0 = std::max(rect.left(), exposed.left() - 2);
    const int x1 = std::min(rect.left() + rect.width() - 1, exposed.right() + 2);
    if (x1 < x0) return;
    const auto localAt = [&](double x) {
        return std::clamp((x - kHeaderWidth) / pixelsPerSecond - clip.timelineStart, 0.0, duration);
    };

    // Waveform: the source amplitudes under each pixel column (through the
    // time map, so trims, splits, speed and reverse line up), scaled by the
    // clip's gain envelope (what this clip contributes, before the track fader).
    const auto peaks = WaveformCache::instance().peaks(clip.filePath);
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
        painter.setPen(QPen(QColor(70, 205, 200, 170), 1.0));
        painter.drawLines(lines);
        if (twoLanes) {
            painter.setPen(QPen(QColor(45, 190, 191, 60), 1.0));
            const int mid = rect.top() + 1 + static_cast<int>(laneHeight);
            painter.drawLine(x0, mid, x1, mid);
        }
        if (!peaks->complete()) {
            const double progress = WaveformCache::instance().progress(clip.filePath);
            painter.setPen(QColor(150, 220, 220, 200));
            painter.setFont(QFont("JetBrains Mono", 7));
            painter.drawText(rect.adjusted(4, 0, -4, -2), Qt::AlignBottom | Qt::AlignRight,
                             QString("waveform %1%").arg(qRound(progress * 100.0)));
        }
    } else {
        const double progress = WaveformCache::instance().progress(clip.filePath);
        painter.setPen(QColor(150, 200, 200, 160));
        painter.setFont(QFont("JetBrains Mono", 7));
        painter.drawText(rect.adjusted(4, 0, -4, -2), Qt::AlignBottom | Qt::AlignRight,
                         progress < 0.0 ? QString("no audio") : QString("reading waveform…"));
    }
    painter.setRenderHint(QPainter::Antialiasing, true);

    // Volume line: the clip's total gain (keyframes or clip volume, times the
    // fades). Inside a fade the keyframe level continues as a dashed line.
    // Flat runs are compressed to their end points (a clip without keys is
    // one straight line), which keeps antialiased stroking cheap.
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
    // Fade spans (timeline x) that intersect the drawn range.
    const double inEnd = clip.timelineStart + visibleFade(env.fadeIn);
    const double outStart = clip.timelineStart + clip.sourceDuration - visibleFade(env.fadeOut);
    std::vector<std::pair<int, int>> fadeSpans;
    if (env.fadeIn.active()) fadeSpans.emplace_back(std::max(x0, rect.left()), std::min(x1 + 1, timeToX(inEnd) + 1));
    if (env.fadeOut.active()) fadeSpans.emplace_back(std::max(x0, timeToX(outStart) - 1), std::min(x1 + 1, rect.left() + rect.width()));
    for (const auto& [from, to] : fadeSpans) {
        if (to <= from) continue;
        // Shade what the fade removes (between the level and the fade curve).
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
        painter.setPen(QPen(QColor(255, 225, 140, 120), 1.0, Qt::DashLine));
        painter.drawPolyline(level);
    }
    painter.setPen(QPen(selectedClip ? QColor(255, 228, 150, 255) : QColor(255, 214, 120, 220), 1.4));
    painter.drawPolyline(total);

    // Keyframes (pinned to footage): diamonds = straight, circles = eased.
    for (int i = 0; i < static_cast<int>(clip.gainKeys.size()); ++i) {
        const GainKey& key = clip.gainKeys[static_cast<size_t>(i)];
        if (key.sourceTime < std::min(map.sourceStart(), map.sourceEnd()) - 1e-6 ||
            key.sourceTime > std::max(map.sourceStart(), map.sourceEnd()) + 1e-6) continue;
        const double kx = timeToX(clip.timelineStart + map.localAt(key.sourceTime));
        if (kx < exposed.left() - 8 || kx > exposed.right() + 8) continue;
        const double ky = laneDbToY(lane, key.gainDb);
        const bool selected = selectedPart == Part::GainKey && selectedPartClip == clip.id && selectedPartIndex == i;
        painter.setPen(QPen(QColor(40, 30, 10, 255), 1.0));
        painter.setBrush(selected ? QColor(255, 255, 255, 255) : QColor(255, 214, 120, 255));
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

    // Fade handles at the top corners (squares; filled when a fade exists).
    const auto drawHandle = [&](int x, bool active, bool selected) {
        const QRect handle(x - kHandle / 2, rect.top() + 1, kHandle, kHandle);
        painter.setPen(QPen(selected ? QColor(255, 255, 255, 255) : QColor(255, 225, 150, 230), selected ? 1.6 : 1.0));
        painter.setBrush(active ? QColor(255, 214, 120, 235) : QColor(20, 40, 44, 230));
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
    // 1x reference line.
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
    painter.setFont(QFont("JetBrains Mono", 7));
    painter.drawText(lane.adjusted(4, 0, -4, 0), Qt::AlignTop | Qt::AlignLeft,
                     clip.speed.points.empty() ? QString("speed %1 · double-click to add a ramp point").arg(speedText(map.constantSpeed()))
                                               : QString("speed ramp · %1 points").arg(clip.speed.points.size()));
}

void Timeline::paintMasterStrip(QPainter& painter) {
    const int left = headerLeft();
    const QRect corner(left, 0, kHeaderWidth, kRulerHeight);
    painter.fillRect(corner, QColor("#111116"));
    painter.setPen(QColor("#303036"));
    painter.drawLine(corner.right(), 0, corner.right(), kRulerHeight);
    painter.drawLine(left, kRulerHeight, corner.right(), kRulerHeight);
    painter.setFont(QFont("JetBrains Mono", 7, QFont::Bold));
    painter.setPen(QColor("#C3BEC3"));
    painter.drawText(QRect(left + 6, 2, 46, 12), Qt::AlignLeft | Qt::AlignVCenter, "MASTER");
    const double db = linearToFaderDb(Project::instance().getMasterVolume());
    painter.setFont(QFont("JetBrains Mono", 7));
    painter.setPen(QColor("#918B92"));
    painter.drawText(QRect(left + 6, 12, 46, 12), Qt::AlignLeft | Qt::AlignVCenter,
                     db <= kLineMinDb + 1e-9 ? QString::fromUtf8("\xE2\x88\x92\xE2\x88\x9E") : QString::number(db, 'f', 1));
    const QRect groove = masterFaderRect();
    painter.fillRect(QRect(groove.left(), groove.center().y() - 1, groove.width(), 3), QColor(40, 40, 46, 255));
    const int zeroX = groove.left() + static_cast<int>(std::round(faderFraction(0.0) * groove.width()));
    painter.fillRect(QRect(zeroX, groove.top(), 1, groove.height()), QColor(110, 110, 120, 255));
    const int knobX = groove.left() + static_cast<int>(std::round(faderFraction(db) * groove.width()));
    painter.setPen(QPen(QColor(20, 20, 24, 255), 1.0));
    painter.setBrush(QColor(255, 184, 210, 255));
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

void Timeline::paintHeaders(QPainter& painter, const QRect& exposed) {
    Q_UNUSED(exposed);
    const auto& tracks = Project::instance().getTracks();
    const int left = headerLeft();
    const int count = static_cast<int>(tracks.size());
    const int bottom = count > 0 ? trackTop(count) : kRulerHeight + kVideoTrackHeight;
    painter.fillRect(QRect(left, kRulerHeight, kHeaderWidth, std::max(bottom, height()) - kRulerHeight), QColor("#111116"));
    const bool anySolo = std::any_of(tracks.begin(), tracks.end(), [&](const TimelineTrack& t) {
        return t.solo && (t.type == TimelineTrackType::Audio || legacyAudio());
    });
    int videoNumber = 0;
    int audioNumber = 0;
    for (int i = 0; i < count; ++i) {
        const TimelineTrack& track = tracks[i];
        const QRect header = headerRect(i);
        const bool audio = track.type == TimelineTrackType::Audio;
        const bool audible = audio || legacyAudio();
        const QString tag = audio ? QString("A%1").arg(++audioNumber) : QString("V%1").arg(++videoNumber);
        const QColor trackColor = trackColorOf(track);
        if (i == selectedTrack) painter.fillRect(header, QColor(46, 24, 36, 255));
        // Track colour strip (full strength on the selected track).
        QColor strip = trackColor;
        if (i != selectedTrack) strip.setAlpha(150);
        painter.fillRect(QRect(header.left(), header.top(), 4, std::max(1, header.height() - 1)), strip);
        painter.setPen(QColor("#303036"));
        painter.drawLine(header.left(), header.bottom(), header.right(), header.bottom());

        // Silenced: muted, or another track is soloed.
        const bool silenced = audible && (track.muted || (anySolo && !track.solo));
        const QStringList buttons = headerButtons(i);
        const int nameRight = buttons.isEmpty() ? header.right() - 6 : headerButtonRect(i, 0).left() - 3;
        painter.setFont(QFont("JetBrains Mono", 8, QFont::Bold));
        const QColor tagColor = !track.color.empty() ? QColor(LabelUi::readable(trackColor))
                                                     : (audio ? QColor(90, 210, 205, 255) : QColor("#FF72AA"));
        painter.setPen(track.hidden || silenced ? QColor("#5E5860") : tagColor);
        painter.drawText(QRect(header.left() + 7, header.top() + 3, 24, 16), Qt::AlignLeft | Qt::AlignVCenter, tag);
        painter.setFont(QFont("JetBrains Mono", 8));
        painter.setPen(track.hidden || silenced ? QColor("#5E5860") : QColor("#C3BEC3"));
        const QFontMetrics metrics(painter.font());
        const QString name = metrics.elidedText(QString::fromStdString(track.name).toUpper(), Qt::ElideRight,
                                                std::max(0, nameRight - (header.left() + 30)));
        painter.drawText(QRect(header.left() + 30, header.top() + 3, std::max(0, nameRight - (header.left() + 30)), 16),
                         Qt::AlignLeft | Qt::AlignVCenter, name);

        // Toggle buttons: lit when on.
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
                // Sync Lock: on by default, so it is drawn quietly when on and
                // crossed out when off (the state worth noticing).
                const bool syncOn = track.syncLocked && !track.locked;
                const QColor ink = track.syncLocked ? QColor(120, 200, 190, 255) : QColor("#77727A");
                painter.setPen(QPen(track.syncLocked ? QColor(60, 110, 104, 255) : QColor("#3A3A42"), 1.0));
                painter.setBrush(QColor(24, 24, 30, 255));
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
            painter.setPen(QPen(on ? lit : QColor("#3A3A42"), 1.0));
            painter.setBrush(on ? QColor(lit.red(), lit.green(), lit.blue(), 70) : QColor(24, 24, 30, 255));
            painter.drawRoundedRect(button, 3, 3);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(on ? lit : QColor("#77727A"));
            painter.setFont(QFont("JetBrains Mono", 7, QFont::Bold));
            painter.drawText(button, Qt::AlignCenter, letter);
        }

        // Second line: states that have no button, and layer effects.
        const bool layerFx = !track.layerEffects.empty() || !track.layerMasks.empty();
        if (header.height() >= 32) {
            QStringList states;
            if (anySolo && audible && !track.solo && !track.muted) states << "SOLO'D OUT";
            if (layerFx) states << "LAYER FX";
            if (!states.isEmpty()) {
                painter.setFont(QFont("JetBrains Mono", 6));
                painter.setPen(QColor("#918B92"));
                painter.drawText(QRect(header.left() + 7, header.top() + 18, kHeaderWidth - 18, 10),
                                 Qt::AlignLeft | Qt::AlignVCenter, states.join(" · "));
            }
        }

        // Track fader and meter.
        const QRect fader = headerFaderRect(i);
        if (!fader.isNull()) {
            const double db = linearToFaderDb(track.volume);
            painter.fillRect(QRect(fader.left(), fader.center().y() - 1, fader.width(), 3), QColor(40, 40, 46, 255));
            const int zeroX = fader.left() + static_cast<int>(std::round(faderFraction(0.0) * fader.width()));
            painter.fillRect(QRect(zeroX, fader.top(), 1, fader.height()), QColor(110, 110, 120, 255));
            const int knobX = fader.left() + static_cast<int>(std::round(faderFraction(db) * fader.width()));
            painter.setPen(QPen(QColor(20, 20, 24, 255), 1.0));
            painter.setBrush(silenced ? QColor(120, 120, 128, 255) : QColor(90, 210, 205, 255));
            painter.drawRoundedRect(QRect(knobX - 3, fader.top() - 1, 7, fader.height() + 2), 2, 2);
            painter.setBrush(Qt::NoBrush);
            painter.setFont(QFont("JetBrains Mono", 7));
            painter.setPen(QColor("#918B92"));
            painter.drawText(QRect(fader.right() + 4, fader.top() - 3, 34, 14), Qt::AlignLeft | Qt::AlignVCenter,
                             db <= kLineMinDb + 1e-9 ? QString::fromUtf8("\xE2\x88\x92\xE2\x88\x9E") : QString::number(db, 'f', 1));
        }
        if (audible && i < static_cast<int>(trackMeters.size())) {
            paintMeter(painter, QRect(header.right() - 6, header.top() + 3, 4, header.height() - 6),
                       trackMeters[static_cast<size_t>(i)], true);
        }
    }
    painter.setPen(QColor("#303036"));
    painter.drawLine(left + kHeaderWidth, kRulerHeight, left + kHeaderWidth, height());
    paintMasterStrip(painter);
}

void Timeline::paintEvent(QPaintEvent* event) {
    // The timeline is as wide as the whole project; only the exposed part
    // (event->rect(), usually the scroll area's viewport) is drawn. Clips,
    // ticks and transitions entirely outside it are skipped: their text
    // layout and antialiased shapes were most of the paint cost, and the
    // painter clips them away anyway.
    const QRect exposed = event->rect();
    auto spanVisible = [&exposed](int left, int right, int margin) {
        return right + margin >= exposed.left() && left - margin <= exposed.right();
    };
    const std::map<std::string, std::vector<TimelineEdit::DuplicateRange>> duplicates =
        showDuplicateFrames ? TimelineEdit::duplicateFrames(Project::instance().getTracks())
                            : std::map<std::string, std::vector<TimelineEdit::DuplicateRange>>{};

    // Fonts used inside the per-clip and per-transition loops, built once.
    const QFont buttonFont("JetBrains Mono", 8, QFont::Bold);
    const QFont transitionLabelFont("JetBrains Mono", 7);
    const QFont clipFont("JetBrains Mono", 9);
    const QFont badgeFont("JetBrains Mono", 7, QFont::Bold);

    const auto& tracks = Project::instance().getTracks();
    std::vector<int> tops(tracks.size() + 1, kRulerHeight);
    for (size_t i = 0; i < tracks.size(); ++i) tops[i + 1] = tops[i] + trackHeight(static_cast<int>(i));
    const int tracksBottom = tracks.empty() ? kRulerHeight + kVideoTrackHeight : tops.back();
    const int neededHeight = tracksBottom + (!activeEffectId.isEmpty() ? 100 : 25);
    if (minimumHeight() != neededHeight) setMinimumHeight(neededHeight);
    if (minimumWidth() != contentWidth()) setMinimumWidth(contentWidth());
    const int axisLeft = headerLeft() + kHeaderWidth; // first time-axis pixel not under the header

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(exposed, QColor("#08080A"));

    // Track rows: separators, plus a tint for the selected track.
    for (int i = 0; i < static_cast<int>(tracks.size()); ++i) {
        const int y = tops[static_cast<size_t>(i)];
        const int h = tops[static_cast<size_t>(i) + 1] - y;
        if (i == selectedTrack) painter.fillRect(QRect(axisLeft, y, width() - axisLeft, h), QColor(255, 79, 145, 10));
        painter.setPen(QColor("#303036"));
        painter.drawLine(exposed.left(), y + h, exposed.right(), y + h);
    }

    // Ruler.
    painter.fillRect(QRect(exposed.left(), 0, exposed.width(), kRulerHeight), QColor("#111116"));
    painter.setPen(QColor("#303036"));
    painter.drawLine(exposed.left(), kRulerHeight, exposed.right(), kRulerHeight);
    painter.setPen(QColor("#918B92"));
    painter.setFont(QFont("JetBrains Mono", 8));
    const double minTickSecs = 80.0 / pixelsPerSecond;
    const double niceSteps[] = {0.1, 0.5, 1.0, 2.0, 5.0, 10.0, 30.0, 60.0, 120.0, 300.0};
    double tickStep = niceSteps[0];
    for (double step : niceSteps) {
        if (step >= minTickSecs) {
            tickStep = step;
            break;
        }
    }
    const double firstTick = std::max(0.0, std::floor(((exposed.left() - kHeaderWidth - 80) / pixelsPerSecond) / tickStep) * tickStep);
    for (double t = firstTick; t <= totalDuration; t += tickStep) {
        const int x = timeToX(t);
        if (x - 15 > exposed.right()) break;
        // Labels start 15 px left of the tick and are about 60 px wide.
        if (!spanVisible(x - 15, x + 60, 2)) continue;
        painter.drawLine(x, 15, x, kRulerHeight);
        const int totalMs = static_cast<int>(t * 1000.0 + 0.5);
        const int m = totalMs / 60000;
        const int s = (totalMs / 1000) % 60;
        const int ms = totalMs % 1000;
        QString timeStr;
        if (tickStep < 1.0) {
            timeStr = QString("%1:%2.%3").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0')).arg(ms / 10, 2, 10, QChar('0'));
        } else {
            timeStr = QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
        }
        painter.drawText(x - 15, 12, timeStr);
    }

    for (const auto& track : tracks) {
        if (track.type == TimelineTrackType::Audio) continue;
        for (const auto& trans : track.transitions) {
            const int cutX = timeToX(trans.cutTime);
            const int startX = timeToX(trans.cutTime - trans.duration / 2.0);
            const int endX = timeToX(trans.cutTime + trans.duration / 2.0);
            if (!spanVisible(startX, endX, 6)) continue;
            painter.fillRect(QRect(startX, 19, std::max(2, endX - startX), 5), QColor(255, 79, 145, 220));
            QPolygon marker;
            marker << QPoint(cutX - 4, 2) << QPoint(cutX + 4, 2) << QPoint(cutX, 8);
            painter.setBrush(QColor("#FF4F91"));
            painter.setPen(Qt::NoPen);
            painter.drawPolygon(marker);
            painter.setPen(QPen(QColor(255, 114, 170, 180), 1));
            painter.drawLine(cutX, 8, cutX, kRulerHeight);
        }
    }

    if (inPoint >= 0.0 && outPoint > inPoint) {
        const int x1 = timeToX(inPoint);
        const int x2 = timeToX(outPoint);
        painter.fillRect(QRect(x1, kRulerHeight, std::max(2, x2 - x1), height() - kRulerHeight), QColor(255, 79, 145, 30));
    }
    for (const auto& [point, colour] : {std::pair<double, const char*>{inPoint, "#FF4F91"}, std::pair<double, const char*>{outPoint, "#FF72AA"}}) {
        if (point < 0.0) continue;
        const int x = timeToX(point);
        painter.setPen(QPen(QColor(colour), 2));
        painter.drawLine(x, 0, x, height());
        QPolygon tri;
        tri << QPoint(x - 5, 0) << QPoint(x + 5, 0) << QPoint(x, 7);
        painter.setBrush(QColor(colour));
        painter.setPen(Qt::NoPen);
        painter.drawPolygon(tri);
    }

    const bool hasAnyClips = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& t) { return !t.clips.empty(); });
    if (!hasAnyClips) {
        painter.setPen(QColor("#918B92"));
        painter.setFont(QFont("Segoe UI", 11, QFont::DemiBold));
        const QString key = ShortcutManager::instance().displayText("file.import");
        painter.drawText(QRect(axisLeft, kRulerHeight, std::max(0, width() - axisLeft), height() - kRulerHeight), Qt::AlignCenter,
                         key.isEmpty() ? QString("Drag video files here or use File > Import to add media")
                                       : QString("Drag video files here or press %1 to import media").arg(key));
    }

    const bool anySolo = std::any_of(tracks.begin(), tracks.end(), [&](const TimelineTrack& t) {
        return t.solo && (t.type == TimelineTrackType::Audio || legacyAudio());
    });
    for (size_t tIdx = 0; tIdx < tracks.size(); ++tIdx) {
        const TimelineTrack& track = tracks[tIdx];
        const int y = tops[tIdx];
        const int rowHeight = tops[tIdx + 1] - y;
        const bool isAudioTrack = track.type == TimelineTrackType::Audio;
        const bool audible = isAudioTrack || legacyAudio();
        const bool silenced = audible && (track.muted || (anySolo && !track.solo));
        for (int cIdx = 0; cIdx < static_cast<int>(track.clips.size()); ++cIdx) {
            const auto& clip = track.clips[cIdx];
            const QRect rect = clipRect(static_cast<int>(tIdx), clip);

            const double clipEnd = clip.timelineStart + clip.sourceDuration;
            const ProjectClip* nextClip = nullptr;
            double bestNextStart = std::numeric_limits<double>::max();
            for (const auto& other : track.clips) {
                if (other.id == clip.id) continue;
                if (other.timelineStart >= clipEnd - 0.6 && other.timelineStart < bestNextStart) {
                    bestNextStart = other.timelineStart;
                    nextClip = &other;
                }
            }
            // Skip clips outside the exposed area; the transition button
            // drawn at the next clip's start (radius 7) is checked separately
            // because a gap can put it far from this clip.
            const bool clipVisible = spanVisible(rect.left(), rect.left() + rect.width(), 4);
            const bool buttonVisible = currentTool == Tool::Selection && !isAudioTrack && nextClip &&
                spanVisible(timeToX(nextClip->timelineStart), timeToX(nextClip->timelineStart), 9);
            if (clipVisible) {
                // Disabled clips (Clip > Enable off) stay visible but dimmed.
                painter.setOpacity((track.hidden ? 0.35 : (silenced ? 0.5 : 1.0)) * (clip.enabled ? 1.0 : 0.45));
                // Label colour (the clip's, else the track's): a dark tint of it
                // as the body and the colour itself as the border.
                const bool labelled = !clip.label.empty() || !track.color.empty();
                const QColor labelColor = labelled ? QColor(LabelUi::color(effectiveLabel(track, clip), defaultTrackHex(track)))
                                                   : QColor(0, 0, 0, 0);
                if (labelled) {
                    const QColor body(8 + labelColor.red() * 30 / 100, 8 + labelColor.green() * 30 / 100,
                                      10 + labelColor.blue() * 30 / 100, 225);
                    painter.fillRect(rect, body);
                } else {
                    painter.fillRect(rect, isAudioTrack ? QColor(16, 51, 58, 200) : QColor(61, 18, 38, 220));
                }
                // Thumbnails keep a name band in the label colour at the top, so
                // the colour still reads at a glance: above the pictures when the
                // track is tall enough, else over them (translucent).
                const bool showThumbnails = !isAudioTrack && thumbnails != Thumbnails::Off && rect.height() >= 14;
                if (showThumbnails) {
                    const bool bandAbove = rect.height() >= kNameBand + 16;
                    const QRect pictures = bandAbove
                        ? QRect(rect.left() + 1, rect.top() + kNameBand, rect.width() - 1, rect.height() - kNameBand)
                        : rect.adjusted(1, 1, 0, 0);
                    paintThumbnails(painter, clip, pictures, exposed);
                    const QColor edge = labelled ? labelColor : QColor("#FF4F91");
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
                    painter.setPen(QPen(QColor("#FFB8D2"), clip.id == primaryId ? 2.5 : 2.0));
                } else if (labelled) {
                    painter.setPen(QPen(labelColor, 1.0));
                } else {
                    painter.setPen(QPen(isAudioTrack ? QColor(45, 190, 191) : QColor("#FF4F91"), 1.0));
                }
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(rect);

                int nameInset = isAudioTrack ? kHandle + 4 : 5;
                const int textTop = isAudioTrack ? rect.top() : rect.top();
                // With thumbnails, the name sits in the band above them.
                const int textHeight = isAudioTrack ? kFadeBand + 6 : (showThumbnails ? kNameBand : rect.height());
                if (!clip.linkId.empty()) {
                    // Chain glyph: this clip is linked (moves/selects with its partner).
                    const QPoint c(rect.left() + nameInset + 4, textTop + textHeight / 2);
                    painter.setPen(QPen(isSelected ? QColor("#FFFFFF") : QColor("#FFB8D2"), 1.3));
                    painter.drawEllipse(QRect(c.x() - 5, c.y() - 3, 6, 6));
                    painter.drawEllipse(QRect(c.x() - 1, c.y() - 3, 6, 6));
                    nameInset += 13;
                }
                QString clipName = QString::fromStdString(clip.name);
                if (!clip.enabled) clipName = "[OFF] " + clipName;
                if (isAudioTrack && clip.gainKeys.empty() && std::abs(clip.volume - 1.0) > 1e-6) {
                    clipName += "  " + dbText(ClipGain::linearToDb(clip.volume));
                }
                // Speed badge on the right: 2x, 0.5x, reversed, ramp.
                int badgeWidth = 0;
                if (!clip.speed.isIdentity()) {
                    QString badge = clip.speed.hold ? QString("HOLD")
                                  : clip.speed.isRamp() ? QString("RAMP") : speedText(ClipTime::clampSpeed(clip.speed.speed));
                    if (clip.speed.reverse) badge = QString::fromUtf8("\xE2\x97\x80 ") + badge;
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
                painter.setPen(Qt::white);
                const QRect nameRect(rect.left() + nameInset, textTop, std::max(0, rect.width() - nameInset - badgeWidth - 30), textHeight);
                painter.drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter, QFontMetrics(clipFont).elidedText(clipName, Qt::ElideRight, nameRect.width()));

                // [FX]: the clip has effects (its own, or its track's list in
                // older projects).
                if (!isAudioTrack && (clip.useClipEffects ? !clip.effects.empty() : !track.effects.empty())) {
                    painter.setPen(QColor("#FFB8D2"));
                    painter.drawText(QRect(rect.left(), textTop, std::max(0, rect.width() - 5 - badgeWidth), textHeight),
                                     Qt::AlignRight | Qt::AlignVCenter, "[FX]");
                }

                // Mask keyframes as small diamonds along the clip's bottom edge
                // (content time, mapped to where that footage plays).
                if (!isAudioTrack && !clip.masks.empty()) {
                    // Each mask's keys in that mask's colour.
                    painter.setPen(Qt::NoPen);
                    const double span = clip.sourceSpan();
                    for (const ClipMask& mask : clip.masks) {
                        painter.setBrush(maskColorOf(mask));
                        for (double keyTime : maskKeyTimes(mask)) {
                            if (keyTime < -1e-3 || keyTime > span + 1e-3) continue;
                            const int kx = timeToX(clip.timelineAtContent(keyTime));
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
                // Duplicate frame markers: a stripe under footage another clip also shows.
                if (!isAudioTrack && showDuplicateFrames) {
                    const auto found = duplicates.find(clip.id);
                    if (found != duplicates.end()) {
                        static const QColor stripes[] = {QColor("#FF4F91"), QColor("#2DBEBF"), QColor("#E8B43C"), QColor("#8A7CFF"),
                                                         QColor("#51B858"), QColor("#FF8A3C"), QColor("#4FA3FF"), QColor("#E855F4")};
                        for (const auto& range : found->second) {
                            const int x0 = std::max(rect.left(), timeToX(range.start));
                            const int x1 = std::min(rect.left() + rect.width(), timeToX(range.end));
                            if (x1 <= x0) continue;
                            painter.fillRect(QRect(x0, rect.bottom() - 3, x1 - x0, 4), stripes[range.group % 8]);
                        }
                    }
                }
                painter.setOpacity(1.0);
            }

            if (buttonVisible) {
                const int bx = timeToX(nextClip->timelineStart);
                const int by = y + 10;
                painter.setPen(QPen(QColor("#FF4F91"), 1.5));
                painter.setBrush(QColor("#32101F"));
                painter.drawEllipse(QPoint(bx, by), 7, 7);
                painter.setPen(QColor("#FFB8D2"));
                painter.setFont(buttonFont);
                painter.drawText(QRect(bx - 5, by - 6, 10, 12), Qt::AlignCenter, "+");
                painter.setBrush(Qt::NoBrush);
            }
        }
        if (isAudioTrack) {
            // Crossfades: the two gain curves over the clips, and a lane box
            // with handles (drag to change the duration) as for video.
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
                painter.fillRect(area, QColor(45, 190, 191, isSel ? 46 : 26));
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
                painter.setPen(QPen(isSel ? Qt::white : QColor("#2DBEBF"), isSel ? 2.0 : 1.0));
                painter.drawRect(transRect);
                if (w > 60) {
                    painter.setPen(QColor("#BFF3F3"));
                    painter.setFont(transitionLabelFont);
                    const QFontMetrics fm(transitionLabelFont);
                    painter.drawText(QRect(startX + 3, laneY - 11, w - 6, 10), Qt::AlignCenter | Qt::TextSingleLine,
                                     fm.elidedText(QString::fromUtf8(audioInfo->name), Qt::ElideRight, w - 6));
                }
                for (const QRect& handle : {QRect(startX, laneY, kHandleW, laneH), QRect(endX - kHandleW, laneY, kHandleW, laneH)}) {
                    painter.fillRect(handle, QColor(45, 190, 191, 230));
                    painter.setPen(QColor("#7FE0E0"));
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
            painter.fillRect(transRect, QColor(92, 30, 56, 210));
            painter.setPen(QPen(isSel ? Qt::white : QColor("#FF4F91"), isSel ? 2.0 : 1.0));
            painter.drawRect(transRect);

            const auto statusIt = transitionStatus.find(trans.id);
            if (w > 60) {
                QString plugName = QString::fromStdString(trans.pluginId).section('/', -1);
                if (auto* pluginMeta = PluginManager::instance().findPlugin(trans.pluginId)) {
                    plugName = QString::fromStdString(pluginMeta->name);
                }
                if (statusIt != transitionStatus.end()) plugName += " · " + statusIt->second;
                painter.setPen(QColor("#FFB8D2"));
                painter.setFont(transitionLabelFont);
                const QFontMetrics fm(transitionLabelFont);
                const QString elided = fm.elidedText(plugName, Qt::ElideRight, w - 6);
                painter.drawText(QRect(startX + 3, laneY - 11, w - 6, 10), Qt::AlignCenter | Qt::TextSingleLine, elided);
            }

            const QRect lHandle(startX, laneY, kHandleW, laneH);
            painter.fillRect(lHandle, QColor(255, 79, 145, 220));
            painter.setPen(QColor("#FF72AA"));
            painter.drawRect(lHandle);
            const QRect rHandle(endX - kHandleW, laneY, kHandleW, laneH);
            painter.fillRect(rHandle, QColor(255, 79, 145, 220));
            painter.setPen(QColor("#FF72AA"));
            painter.drawRect(rHandle);

            painter.setPen(QPen(QColor(255, 184, 210, 90), 1, Qt::DashLine));
            painter.drawLine(transCutX, y + 2, transCutX, y + rowHeight - 2);
        }
    }

    if (!activeEffectId.isEmpty() && !activeParamName.isEmpty()) {
        const int kfLaneY = tracksBottom + 10;
        const int kfLaneH = height() - kfLaneY - 10;
        if (kfLaneH > 15) {
            painter.fillRect(axisLeft, kfLaneY, width() - axisLeft, kfLaneH, QColor("#111116"));
            painter.setPen(QColor("#303036"));
            painter.drawRect(axisLeft, kfLaneY, width() - axisLeft, kfLaneH);
            painter.setPen(QColor("#C3BEC3"));
            painter.drawText(axisLeft + 10, kfLaneY + 15, QString("Keyframes: %1 - %2").arg(activeEffectId, activeParamName));

            QList<QPointF> kfPoints;
            auto appendKeyframes = [&](const std::vector<AppliedEffect>& effects) {
                for (const auto& eff : effects) {
                    if (QString::fromStdString(eff.pluginId) != activeEffectId) continue;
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
                appendKeyframes(track.effects);
                for (const auto& clip : track.clips) {
                    if (clip.useClipEffects) appendKeyframes(clip.effects);
                }
            }
            std::sort(kfPoints.begin(), kfPoints.end(), [](const QPointF& a, const QPointF& b) { return a.x() < b.x(); });
            if (kfPoints.size() > 1) {
                painter.setPen(QPen(QColor("#FF4F91"), 1.0, Qt::DashLine));
                for (int i = 0; i < kfPoints.size() - 1; ++i) painter.drawLine(kfPoints[i], kfPoints[i + 1]);
            }
            for (const auto& pt : kfPoints) {
                const int kfX = static_cast<int>(pt.x());
                const int kfY = static_cast<int>(pt.y());
                QPolygon diamond;
                diamond << QPoint(kfX, kfY - 4) << QPoint(kfX + 4, kfY) << QPoint(kfX, kfY + 4) << QPoint(kfX - 4, kfY);
                painter.setBrush(QColor("#FF72AA"));
                painter.drawPolygon(diamond);
                painter.setBrush(Qt::NoBrush);
            }
        }
    }

    if (gapHighlightTrack >= 0 && gapHighlightTrack < static_cast<int>(tracks.size())) {
        const int x1 = timeToX(gapHighlightStart);
        const int x2 = timeToX(gapHighlightEnd);
        const int top = tops[static_cast<size_t>(gapHighlightTrack)];
        const QRect gap(x1, top + 1, std::max(2, x2 - x1), tops[static_cast<size_t>(gapHighlightTrack) + 1] - top - 2);
        painter.fillRect(gap, QColor(255, 236, 190, 38));
        painter.setPen(QPen(QColor(255, 236, 190, 160), 1.0, Qt::DashLine));
        painter.drawRect(gap);
    }

    if (currentTool == Tool::Razor && razorTrack >= 0 && razorTrack < static_cast<int>(tracks.size())) {
        // Where a click would cut: this track, or every track with Shift.
        const int x = timeToX(razorTime);
        const int top = razorAllTracks ? kRulerHeight : tops[static_cast<size_t>(razorTrack)];
        const int bottom = razorAllTracks ? tracksBottom : tops[static_cast<size_t>(razorTrack) + 1];
        painter.setPen(QPen(QColor(255, 236, 190, 230), 1.0, Qt::DashLine));
        painter.drawLine(x, top, x, bottom);
    }

    if (marqueeActive) {
        const QRect band = QRect(marqueeOrigin, marqueeCurrent).normalized();
        painter.setPen(QPen(QColor("#FF72AA"), 1.0, Qt::DashLine));
        painter.setBrush(QColor(255, 79, 145, 40));
        painter.drawRect(band);
        painter.setBrush(Qt::NoBrush);
    }

    paintMarkers(painter, exposed, tracksBottom);

    const int phX = timeToX(playheadTime);
    if (phX >= axisLeft) {
        painter.setPen(QPen(QColor("#FFB8D2"), 1.5));
        painter.drawLine(phX, 0, phX, height());
        QPolygon playheadHead;
        playheadHead << QPoint(phX - 6, 0) << QPoint(phX + 6, 0) << QPoint(phX + 6, 12) << QPoint(phX, 18) << QPoint(phX - 6, 12);
        painter.setBrush(QColor("#FF4F91"));
        painter.drawPolygon(playheadHead);
        painter.setBrush(Qt::NoBrush);
    }

    // Header column last: it stays put over the scrolled content.
    if (exposed.intersects(QRect(headerLeft(), 0, kHeaderWidth, height()))) paintHeaders(painter, exposed);

    // Value next to the cursor while dragging (or hovering) a control.
    const QString label = !dragLabel.isEmpty() ? dragLabel : hoverLabel;
    if (!label.isEmpty()) {
        const QPoint at = !dragLabel.isEmpty() ? dragLabelPos : hoverLabelPos;
        painter.setFont(QFont("JetBrains Mono", 8, QFont::Bold));
        const QFontMetrics fm(painter.font());
        QRect box(at.x() + 12, at.y() - 22, fm.horizontalAdvance(label) + 10, fm.height() + 4);
        if (box.right() > width() - 2) box.moveRight(at.x() - 12);
        if (box.top() < 0) box.moveTop(at.y() + 14);
        painter.setPen(QPen(QColor(255, 214, 120, 255), 1.0));
        painter.setBrush(QColor(20, 18, 14, 235));
        painter.drawRoundedRect(box, 3, 3);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QColor(255, 236, 190, 255));
        painter.drawText(box, Qt::AlignCenter, label);
    }
}

// ------------------------------------------------------------------ controls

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
        for (int i = 0; i < count; ++i) {
            const int bottom = trackTop(i) + trackHeight(i);
            if (std::abs(pos.y() - bottom) <= 3) {
                hit.part = Part::HeaderResize;
                hit.track = i;
                return hit;
            }
        }
        const int row = trackAtY(pos.y());
        if (row < 0 || row >= count) return hit;
        hit.track = row;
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
        // Fade handles: the top band near each handle (they win over the trim edges).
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

    // Clip controls. Locked tracks only select.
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
        // Visible length (a split remnant's fade may start beyond the edge).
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
            // Ctrl-click on the line adds a keyframe (and drags it).
            addGainKeyAt(hit.track, hit.clip, xToTime(event->pos().x()));
            const ProjectClip& updated = tracks[hit.track].clips[hit.clip];
            dragStartKeys = updated.gainKeys;
            dragIndex = selectedPartIndex;
            dragPart = Part::GainKey;
        } else {
            selectedPart = Part::None;
            dragPart = Part::GainLine;
            dragStartValue = ClipGain::linearToDb(clip.volume);
            // The segment under the cursor: the key before it (-1: before the first).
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
        // Relative to where the handle was grabbed (the handle sits a few
        // pixels inside the clip, so absolute positions would jump).
        const double dx = (pos.x() - dragOrigin.x()) / pixelsPerSecond;
        double length = dragStartValue + (fadeIn ? dx : -dx);
        // Snap the fade's inner end to the playhead (Ctrl: no snapping).
        if (!(event->modifiers() & Qt::ControlModifier)) {
            const double end = fadeIn ? clip.timelineStart + length : clip.timelineStart + clip.sourceDuration - length;
            if (snappingOn && std::abs(end - playheadTime) * pixelsPerSecond <= snapDistancePx) {
                length = fadeIn ? playheadTime - clip.timelineStart : clip.timelineStart + clip.sourceDuration - playheadTime;
            }
        }
        if (fine) length = std::round(length * 100.0) / 100.0;
        // The two fades may meet but never overlap past each other.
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
            // Horizontal: timing, pinned to footage, between the neighbours.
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
            // No keyframes: the line is the clip volume.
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
            // Keyframed: move the segment (its two keys) up or down together.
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
        // Detent at 1x (scaled to the lane, so short tracks still reach 2x).
        const double detent = std::min(4.0, lane.height() * 0.04);
        if (std::abs(speedToY(lane, value) - speedToY(lane, 1.0)) <= detent && !fine) value = 1.0;
        value = std::round(value * 100.0) / 100.0;
        if (dragPart == Part::SpeedLine) {
            speed.speed = value;
        } else {
            SpeedPoint& point = speed.points[static_cast<size_t>(dragIndex)];
            point.speed = value;
            if (!fine) {
                // Source time from the map as it was when the drag began
                // (snapped like keyframes; Ctrl disables snapping).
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
    // Repaint what the gesture changed, plus the value label.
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
    // The key takes the current level there, so adding it changes nothing audible.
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
    const ClipTimeMap map = clip.timeMap();
    const double local = std::clamp(timelineTime - clip.timelineStart, 0.0, clip.sourceDuration);
    ClipSpeed speed = clip.speed;
    const double source = map.sourceAt(local);
    // Keep the current speed there; a first point keeps the constant speed.
    speed.points.push_back({source, std::abs(map.speedAt(local))});
    speed = ClipTime::sanitized(speed);
    emit speedEditStarted(QString::fromStdString(clip.id));
    emit speedEditRequested(QString::fromStdString(clip.id), speed);
    emit speedEditFinished();
    selectedPart = Part::SpeedPoint;
    selectedPartClip = clip.id;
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
        // Removing the last key keeps its level as the clip volume.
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
        emit speedEditStarted(QString::fromStdString(clip.id));
        emit speedEditRequested(QString::fromStdString(clip.id), speed);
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
        // Towards the clip's middle lengthens the fade.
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
        emit speedEditStarted(QString::fromStdString(clip.id));
        emit speedEditRequested(QString::fromStdString(clip.id), speed);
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
        if (chosen == rename) {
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

// ------------------------------------------------------------------ names, labels, markers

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
        renameEditor->setStyleSheet("QLineEdit { background: #1C1C24; color: #F2EEF2; border: 1px solid #FF4F91; "
                                    "border-radius: 2px; padding: 0 3px; font-family: 'JetBrains Mono'; font-size: 8pt; }");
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
        // Its name may run up to the next marker.
        const int nextX = i + 1 < markers.size() ? timeToX(markers[i + 1].time) : x + 400;
        // The headers are painted over anything left of the time axis.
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
            // A range marker: a band on the ruler to its out point.
            QColor band = color;
            band.setAlpha(selected ? 150 : 105);
            painter.fillRect(QRect(x, 3, std::max(1, endX - x), 6), band);
            painter.drawLine(endX, kRulerHeight, endX, tracksBottom);
            painter.setPen(QPen(color, 1.5));
            painter.drawLine(endX, 1, endX, 11);
        }
        // Premiere's marker glyph on the ruler.
        QPolygon glyph;
        glyph << QPoint(x - 5, 1) << QPoint(x + 5, 1) << QPoint(x + 5, 8) << QPoint(x, 13) << QPoint(x - 5, 8);
        painter.setPen(QPen(selected ? QColor(Qt::white) : QColor(0, 0, 0, 170), selected ? 1.5 : 1.0));
        painter.setBrush(color);
        painter.drawPolygon(glyph);
        painter.setBrush(Qt::NoBrush);
        if (!marker.name.empty()) {
            const int room = std::min(nextX - x - 12, 180);
            if (room >= 24) {
                // Lower half of the ruler, clear of the time labels.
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

// ------------------------------------------------------------------ transitions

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
        // Left handle zone, right handle zone; a body hit is used for selection.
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
    // Audio crossfades need the clips to touch.
    const double tolerance = track.type == TimelineTrackType::Audio ? 1e-3 : 0.35;
    const int snapPx = 14;
    bool found = false;
    int bestDx = std::numeric_limits<int>::max();
    double bestCut = 0.0;
    for (const auto& a : track.clips) {
        const double endA = a.timelineStart + a.sourceDuration;
        for (const auto& b : track.clips) {
            if (a.id == b.id) continue;
            if (std::abs(endA - b.timelineStart) > tolerance) continue;
            const int cutX = timeToX(b.timelineStart);
            const int dx = std::abs(pos.x() - cutX);
            if (dx <= snapPx && dx < bestDx) {
                bestDx = dx;
                bestCut = b.timelineStart;
                found = true;
            }
        }
    }
    if (!found) return false;
    trackIndex = tIdx;
    cutTime = bestCut;
    return true;
}

bool Timeline::hitTestTransitionButton(const QPoint& pos, int& trackIndex, double& cutTime) const {
    const auto& tracks = Project::instance().getTracks();
    if (pos.x() < headerLeft() + kHeaderWidth || pos.y() < kRulerHeight) return false;
    const int tIdx = trackAtY(pos.y());
    if (tIdx < 0 || tIdx >= static_cast<int>(tracks.size())) return false;
    const auto& track = tracks[tIdx];
    if (track.type == TimelineTrackType::Audio) return false;
    const int buttonR = 7;
    for (const auto& clip : track.clips) {
        const double clipEnd = clip.timelineStart + clip.sourceDuration;
        const ProjectClip* nextClip = nullptr;
        double bestNextStart = std::numeric_limits<double>::max();
        for (const auto& other : track.clips) {
            if (other.id == clip.id) continue;
            if (other.timelineStart >= clipEnd - 0.6 && other.timelineStart < bestNextStart) {
                bestNextStart = other.timelineStart;
                nextClip = &other;
            }
        }
        if (!nextClip) continue;
        const int x = timeToX(nextClip->timelineStart);
        const int y = trackTop(tIdx) + 10;
        const int dx = pos.x() - x;
        const int dy = pos.y() - y;
        if (dx * dx + dy * dy <= (buttonR + 2) * (buttonR + 2)) {
            trackIndex = tIdx;
            cutTime = nextClip->timelineStart;
            return true;
        }
    }
    return false;
}

// ------------------------------------------------------------------ mouse

void Timeline::mousePressEvent(QMouseEvent* event) {
    const QPoint pos = event->pos();
    hoverLabel.clear();
    if (event->button() == Qt::LeftButton) {
        if (currentTool == Tool::Hand && pos.x() >= headerLeft() + kHeaderWidth) {
            // Hand: drag the view (the edit stays as it is).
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
            // Zoom: in where clicked, Alt: out.
            zoomAt((event->modifiers() & Qt::AltModifier) ? 0.5 : 2.0, pos.x());
            return;
        }
        if (currentTool == Tool::Razor && pos.y() >= kRulerHeight && pos.x() >= headerLeft() + kHeaderWidth) {
            // Razor: a click on a clip cuts it there (Shift: every track,
            // Alt: not its linked clips). Nothing else happens on the tracks.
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
            // Slip: other footage in the same clip; Slide: move the clip
            // between its neighbours.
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
        // Header column, master strip, fade handles, keyframes, the volume
        // line and speed points come first: editing them never moves or
        // trims the clip.
        if (pressControl(event)) return;
        selectedPart = Part::None;

        // Markers on the ruler: click jumps to one, drag moves it.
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
            emitSelection();
            // Dragging a selected clip moves the whole selection.
            if (onClip) beginDrag(pos, trackIndex, clipIndex);
            update();
            return;
        }

        int btnTrack = -1;
        double btnCutTime = 0.0;
        // The "+" transition button only exists for the Selection tool: with
        // a trim tool the cut itself is what gets dragged.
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
            // Trim: the clip (and its linked partners) edge follows the mouse.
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
            // Locked clips can be selected but not dragged; a Ctrl-click
            // that removed the clip from the selection doesn't drag either.
            // The trim tools only select on a clip body.
            if (selectedIds.count(clickedId) && currentTool == Tool::Selection) beginDrag(pos, trackIndex, clipIndex);
            emitSelection();
            return;
        }

        if (pos.y() < kRulerHeight || pos.x() < headerLeft() + kHeaderWidth) {
            // Ruler: scrub (the selection stays); Shift snaps to edits and markers.
            const double t = xToTime(pos.x());
            emit scrubbed((event->modifiers() & Qt::ShiftModifier) ? snapPlayheadTime(t) : t);
            return;
        }

        // Empty track space: a click clears the selection and moves the
        // playhead; a drag draws a selection box (Ctrl adds to the selection).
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
            selectedTransTrackIndex = transTrack;
            selectedTransIndex = transIdx;
            update();
            QMenu contextMenu(this);
            QAction* propertiesAction = contextMenu.addAction("Transition Properties...");
            QMenu* changeTypeMenu = contextMenu.addMenu("Change Transition Type");
            const bool audioTrackTransition = Project::instance().getTracks()[static_cast<size_t>(transTrack)].type == TimelineTrackType::Audio;
            QMap<QAction*, QString> changeTypeActions = audioTrackTransition ? addAudioTransitionActions(changeTypeMenu)
                                                                             : addTransitionActions(changeTypeMenu);
            QAction* deleteAction = contextMenu.addAction("Delete Transition");
            deleteAction->setEnabled(!trackLocked(transTrack));
            QAction* chosen = contextMenu.exec(event->globalPosition().toPoint());
            if (changeTypeActions.contains(chosen)) {
                const auto& tracks = Project::instance().getTracks();
                if (transTrack >= 0 && transTrack < static_cast<int>(tracks.size()) &&
                    transIdx >= 0 && transIdx < static_cast<int>(tracks[transTrack].transitions.size())) {
                    emit transitionApplyRequested(transTrack, tracks[transTrack].transitions[transIdx].cutTime, changeTypeActions.value(chosen));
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

        // Empty space: close the gap (Premiere's gap Ripple Delete), paste,
        // select all.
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
    QMap<QAction*, QString> addActions;
    if (count == 1 && tracks[trackIndex].type == TimelineTrackType::Video) {
        QMenu* addTransitionMenu = contextMenu.addMenu("Add Transition");
        addActions = addTransitionActions(addTransitionMenu);
        contextMenu.addSeparator();
    }
    QAction* cutAction = contextMenu.addAction(label("Cut", "edit.cut_selection"));
    QAction* copyAction = contextMenu.addAction(label("Copy", "edit.copy"));
    QAction* pasteAction = contextMenu.addAction(label("Paste at Playhead", "edit.paste"));
    QAction* pasteAttributesAction = contextMenu.addAction(label("Paste Attributes...", "edit.paste_attributes"));
    QAction* removeAttributesAction = contextMenu.addAction("Remove Attributes...");
    QAction* duplicateAction = contextMenu.addAction(label("Duplicate", "edit.duplicate"));
    cutAction->setEnabled(!locked);
    duplicateAction->setEnabled(!locked);
    pasteAction->setEnabled(pasteAvailable);
    pasteAttributesAction->setEnabled(pasteAvailable && !locked);
    removeAttributesAction->setEnabled(!locked);
    contextMenu.addSeparator();
    // Premiere's Clip > Enable: checked while the clicked clip is enabled.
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
    QAction* matchFrameAction = nullptr;
    QAction* sceneDetectAction = nullptr;
    QAction* stabilizeAction = nullptr;
    if (tracks[trackIndex].type == TimelineTrackType::Video) {
        const ProjectClip& clicked = tracks[trackIndex].clips[clipIndex];
        QMenu* videoMenu = contextMenu.addMenu("Video Options");
        videoMenu->setToolTipsVisible(true);
        fitFrameAction = videoMenu->addAction("Set to Frame Size (fit)");
        fitFrameAction->setToolTip("Scale 100%: the whole picture fits inside the frame.");
        fillFrameAction = videoMenu->addAction("Fill Frame");
        fillFrameAction->setToolTip("Scale until the picture covers the frame (the overflow is cropped).");
        fitFrameAction->setEnabled(!locked);
        fillFrameAction->setEnabled(!locked);
        matchFrameAction = videoMenu->addAction(label("Match Frame", "edit.match_frame"));
        matchFrameAction->setToolTip("Open the clip's media in the Source Monitor at the frame under the playhead.");
        sceneDetectAction = videoMenu->addAction("Scene Edit Detection...");
        sceneDetectAction->setToolTip("Find the hard cuts in the footage and cut the clip into its shots (or add markers).");
        sceneDetectAction->setEnabled(!locked && clicked.generator.empty());
        stabilizeAction = videoMenu->addAction("Warp Stabilizer...");
        stabilizeAction->setToolTip("Smooth camera shake (written as Motion keyframes).");
        stabilizeAction->setEnabled(!locked && clicked.generator.empty());
    }
    contextMenu.addSeparator();

    // Only offer link operations that are valid for this selection.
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
        volumeAction = contextMenu.addAction("Clip Volume && Fades...");
        volumeAction->setEnabled(!locked);
        gainAction = contextMenu.addAction(label("Audio Gain...", "edit.audio_gain"));
        gainAction->setToolTip("Set, adjust or normalize the clips' gain (Premiere's Audio Gain).");
        gainAction->setEnabled(!locked);
        silenceAction = contextMenu.addAction("Remove Silence...");
        silenceAction->setToolTip("Cut the quiet stretches out of these clips and close the gaps (jump cuts).");
        silenceAction->setEnabled(!locked);
        channelsAction = contextMenu.addAction("Audio Channels && Pan...");
        channelsAction->setToolTip("Fill Left / Right, Swap Channels or Mono, and the clip's own pan.");
        channelsAction->setEnabled(!locked);
        if (dedicatedAudio) {
            duckAction = contextMenu.addAction("Auto Duck Under Dialogue...");
            duckAction->setToolTip("Lower these (music) clips wherever the dialogue tracks speak, with volume keyframes.");
            duckAction->setEnabled(!locked);
        }
    }
    QAction* speedAction = contextMenu.addAction(label("Speed/Duration...", "edit.speed"));
    speedAction->setEnabled(!locked);
    const ProjectClip& clicked = tracks[trackIndex].clips[clipIndex];
    QAction* curveAction = contextMenu.addAction("Show Speed Ramp Curve");
    curveAction->setCheckable(true);
    curveAction->setChecked(speedCurveClips.count(clicked.id) > 0);
    curveAction->setEnabled(!clicked.speed.hold);
    contextMenu.addSeparator();
    QAction* renameAction = contextMenu.addAction("Rename Clip");
    renameAction->setEnabled(count == 1);
    // Premiere-style labels: for every selected clip; "Track Color" follows the track.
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
    if (addActions.contains(chosen)) {
        if (trackIndex >= 0 && trackIndex < static_cast<int>(tracks.size()) &&
            clipIndex >= 0 && clipIndex < static_cast<int>(tracks[trackIndex].clips.size())) {
            const auto& clip = tracks[trackIndex].clips[clipIndex];
            const double leftEdgeTime = clip.timelineStart;
            const double rightEdgeTime = clip.timelineStart + clip.sourceDuration;
            const double cutTime = (std::abs(clickTime - leftEdgeTime) < std::abs(clickTime - rightEdgeTime)) ? leftEdgeTime : rightEdgeTime;
            emit transitionApplyRequested(trackIndex, cutTime, addActions.value(chosen));
        }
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
            // Snap to the playhead, clip edges and the In/Out marks (Ctrl: free).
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
                // Left edge drag: the right edge (cutTime + dur/2) stays fixed.
                const double origLeftTime = dragTransOriginalCutTime - dragTransOriginalDuration / 2.0;
                const double fixedRight = dragTransOriginalCutTime + dragTransOriginalDuration / 2.0;
                newDuration = std::max(kMinDur, fixedRight - (origLeftTime + deltaT));
                newCenter = fixedRight - newDuration / 2.0;
            } else {
                // Right edge drag: the left edge (cutTime - dur/2) stays fixed.
                const double origRightTime = dragTransOriginalCutTime + dragTransOriginalDuration / 2.0;
                const double fixedLeft = dragTransOriginalCutTime - dragTransOriginalDuration / 2.0;
                newDuration = std::max(kMinDur, origRightTime + deltaT - fixedLeft);
                newCenter = fixedLeft + newDuration / 2.0;
            }
            // One undo step per drag; playback (crossfades) follows at once.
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
        // Slip moves footage, not edges: nothing to snap.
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
        // Hover: cursor and value of whatever the mouse is over.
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
            if (event->pos().y() >= kRulerHeight && event->pos().x() >= headerLeft() + kHeaderWidth) setCursor(razorCursor());
        }
        if (hoverLabel != previous || !hoverLabel.isEmpty()) {
            update(QRect(previousPos.x() - 280, previousPos.y() - 44, 560, 88));
            update(QRect(hoverLabelPos.x() - 280, hoverLabelPos.y() - 44, 560, 88));
        }
    }
    if ((dragPending || draggingClip) && (event->buttons() & Qt::LeftButton)) {
        updateDrag(event);
        update();
        return;
    }

    if (marqueePending && (event->buttons() & Qt::LeftButton)) {
        if (!marqueeActive && (event->pos() - marqueeOrigin).manhattanLength() >= 4) marqueeActive = true;
        if (marqueeActive) updateMarquee(event->pos());
        return;
    }

    if (event->buttons() & Qt::LeftButton) {
        // Shift: the playhead snaps to edits, markers and In/Out (Premiere).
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
            // A click on a marker moves the playhead to it.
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
        emit selectionMoveFinished();
    } else if (collapseOnRelease && !primaryId.empty()) {
        // Plain click (no drag) on a clip inside a multi-selection: that
        // clip with its group and (with Linked Selection) linked clips.
        const auto& tracks = Project::instance().getTracks();
        selectedIds = {primaryId};
        if (!collapseAlone) {
            selectedIds = TimelineEdit::expandGroups(tracks, selectedIds);
            if (linkedSelectionOn) selectedIds = TimelineEdit::expandLinked(tracks, selectedIds);
        }
        emitSelection();
    }
    if (marqueeActive) {
        marqueeActive = false;
        emitSelection();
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
            // Default fade: half a second, at most a third of the clip.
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
    // Anywhere else in an audio clip: add a volume keyframe there.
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
    // Delete, copy, nudge etc. are window actions with user-configurable
    // shortcuts (ShortcutManager). A selected keyframe, fade handle or speed
    // point takes Delete and the arrow keys (see event()), as does a
    // selected marker.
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
    if (event->key() == Qt::Key_Escape && (!selectedIds.empty() || selectedTransIndex >= 0)) {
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
    if (event->type() == QEvent::ShortcutOverride && selectedPart == Part::None && !selectedMarkerId.empty()) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace || key->key() == Qt::Key_Escape) {
            event->accept(); // the selected marker, not the window's Delete action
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
            if (hit.button == "mute") tip = "Mute this track (silent in playback and export)";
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
        if (!tip.isEmpty()) QToolTip::showText(help->globalPos(), tip, this);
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

// ------------------------------------------------------------------ drag & drop

void Timeline::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasFormat(kMediaItemMime) || event->mimeData()->hasText() ||
        event->mimeData()->hasFormat("application/x-qabstractitemmodeldatalist") || event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void Timeline::dragMoveEvent(QDragMoveEvent* event) {
    if (event->mimeData()->hasFormat(kMediaItemMime) || event->mimeData()->hasText() ||
        event->mimeData()->hasFormat("application/x-qabstractitemmodeldatalist") || event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void Timeline::dropEvent(QDropEvent* event) {
    const QPoint point = event->position().toPoint();
    if (point.y() < kRulerHeight) return;
    const int trackIndex = trackAtY(point.y());
    double dropTime = (point.x() - kHeaderWidth) / pixelsPerSecond;
    if (dropTime < 0) dropTime = 0;
    if (trackLocked(trackIndex)) {
        event->ignore();
        return;
    }

    // A media item from the Project panel: overwrite there (Ctrl: insert).
    if (event->mimeData()->hasFormat(kMediaItemMime)) {
        const QString mediaId = QString::fromUtf8(event->mimeData()->data(kMediaItemMime));
        if (!mediaId.isEmpty()) {
            emit mediaDropped(trackIndex, dropTime, mediaId, event->modifiers().testFlag(Qt::ControlModifier));
            event->acceptProposedAction();
        }
        return;
    }

    if (event->mimeData()->hasUrls()) {
        const QList<QUrl> urls = event->mimeData()->urls();
        for (const QUrl& url : urls) {
            if (url.isLocalFile()) {
                const QString path = url.toLocalFile();
                const QString ext = QFileInfo(path).suffix().toLower();
                if (ext == "mp4" || ext == "m4v" || ext == "mov" || ext == "avi" || ext == "mkv" || ext == "webm" || ext == "flv" || ext == "ts") {
                    emit fileDropped(trackIndex, dropTime, path);
                    event->acceptProposedAction();
                    return;
                }
            }
        }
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
