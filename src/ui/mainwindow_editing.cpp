#include "mainwindow.h"
#include "ui/editorcontrols.h"
#include "ui/dialoglayout.h"
#include "core/appstate.h"
#include "core/shortcutmanager.h"
#include "core/timecode.h"
#include "core/timelineedit.h"
#include "core/labels.h"
#include "ui/labelui.h"
#include "ui/components/audiomixerpanel.h"
#include "engine/compositing.h"
#include "engine/videoengine.h"
#include "engine/thumbnailcache.h"
#include "engine/waveformcache.h"
#include "engine/loudness.h"
#include "core/audiotimeline.h"

#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QKeyEvent>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>
#include <QButtonGroup>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QTreeWidget>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QSettings>
#include <QRadioButton>
#include <QStandardPaths>
#include <QTimer>
#include <QStatusBar>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <set>
#include <cmath>
#include <limits>

namespace {

// edit a copy so failed commands leave the project and undo history unchanged
template <typename Edit>
TimelineEdit::RippleResult tryTrackEdit(Edit&& edit) {
    std::vector<TimelineTrack> work = Project::instance().getTracks();
    TimelineEdit::RippleResult result = edit(work);
    if (result.ok) {
        AppState::instance().pushUndoState();
        Project::instance().getTracks() = std::move(work);
    }
    return result;
}

QString seconds(double value) {
    return QString::number(value, 'f', 2) + " s";
}

QString clipCount(int count) {
    return count == 1 ? QStringLiteral("1 clip") : QString("%1 clips").arg(count);
}

// leave navigation keys to focused editors and lists
class NavigationKeyGuard : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() != QEvent::ShortcutOverride) return QObject::eventFilter(watched, event);
        auto* key = static_cast<QKeyEvent*>(event);
        const Qt::KeyboardModifiers modifiers = key->modifiers() & ~Qt::KeypadModifier;
        if (modifiers != Qt::NoModifier && modifiers != Qt::ShiftModifier) return false;
        switch (key->key()) {
        case Qt::Key_Up:
        case Qt::Key_Down:
        case Qt::Key_Left:
        case Qt::Key_Right:
        case Qt::Key_Home:
        case Qt::Key_End:
        case Qt::Key_PageUp:
        case Qt::Key_PageDown:
            break;
        default:
            return false;
        }
        if (qobject_cast<QAbstractItemView*>(watched) || qobject_cast<QAbstractSlider*>(watched) ||
            qobject_cast<QAbstractSpinBox*>(watched) || qobject_cast<QComboBox*>(watched)) {
            event->accept(); // the widget gets the key, not the window shortcut
            return true;
        }
        return false;
    }
};

// the timecode field: clicking it selects the time for typing over; esc
// puts the playhead time back and returns to the timeline
class TimecodeFieldFilter : public QObject {
public:
    TimecodeFieldFilter(QLineEdit* field, std::function<void()> cancel)
        : QObject(field), field(field), cancel(std::move(cancel)) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == field && event->type() == QEvent::FocusIn) {
            QTimer::singleShot(0, field, [field = field] { field->selectAll(); });
        } else if (watched == field && event->type() == QEvent::KeyPress &&
                   static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            cancel();
            return true;
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QLineEdit* field;
    std::function<void()> cancel;
};

} // namespace

void MainWindow::setupTimecodeField() {
    if (!timecodeLabel) return;
    const auto backToTimeline = [this] {
        if (timelinePanel) timelinePanel->setFocus();
        else timecodeLabel->clearFocus();
        updateTimecodeDisplay(currentPlayhead);
    };
    timecodeLabel->installEventFilter(new TimecodeFieldFilter(timecodeLabel, backToTimeline));
    timecodeLabel->setToolTip("Playhead position. Click and type a time, then Enter: 00:00:05:12, 512 (5 s 12 frames), "
                              "1:02.5 or 62.5s (seconds), +15 / -15 (frames from here).");
    connect(timecodeLabel, &QLineEdit::returnPressed, this, [this] { jumpToTypedTimecode(); });
    // leaving the field without enter shows the playhead time again
    connect(timecodeLabel, &QLineEdit::editingFinished, this, [this] {
        if (!timecodeLabel->hasFocus()) updateTimecodeDisplay(currentPlayhead);
    });
}

void MainWindow::jumpToTypedTimecode() {
    double target = 0.0;
    const QString typed = timecodeLabel->text();
    const bool ok = Timecode::parse(typed, 1.0 / frameDuration(), currentPlayhead, target);
    if (timelinePanel) timelinePanel->setFocus();
    else timecodeLabel->clearFocus();
    if (!ok) {
        statusBar()->showMessage(QString("Couldn't read \"%1\" as a time. Try 00:00:05:12, 512, 1:02.5 or +15.").arg(typed), 4000);
        updateTimecodeDisplay(currentPlayhead);
        return;
    }
    onTimelineScrubbed(std::clamp(target, 0.0, std::max(0.0, Project::instance().getDuration())));
}

void MainWindow::installNavigationKeyGuard() {
    qApp->installEventFilter(new NavigationKeyGuard(this));
}

double MainWindow::frameDuration() const {
    return Timecode::FrameGrid::fromRate(sequenceFrameRate()).seconds(1);
}

double MainWindow::trimLength(const ProjectClip& clip) {
    const auto& id = clip.mediaId.empty() ? clip.id : clip.mediaId;
    auto& engine = VideoEngine::instance();
    return engine.isStill(id) ? TimelineEdit::kStillMedia : engine.getDuration(id);
}

void MainWindow::stepFrames(int frames) {
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    const double end = std::max(0.0, Project::instance().getDuration());
    onTimelineScrubbed(std::clamp(grid.seconds(grid.nearest(currentPlayhead) + frames), 0.0, end));
}

void MainWindow::setMarks(double in, double out) {
    markIn = std::max(0.0, in);
    markOut = std::max(markIn, out);
    if (timelinePanel) timelinePanel->setInOutPoints(markIn, markOut);
}

bool MainWindow::finishRippleEdit(const TimelineEdit::RippleResult& result, const QString& done) {
    if (!result.ok) {
        statusBar()->showMessage(QString::fromStdString(result.error), 7000);
        return false;
    }
    afterTimelineEdit();
    statusBar()->showMessage(done, 3500);
    return true;
}

void MainWindow::rippleDeleteSelection() {
    if (timelinePanel && timelinePanel->closeSelectedGap()) return;
    const std::set<std::string> selection = currentSelection();
    if (selection.empty()) {
        statusBar()->showMessage("Select the clips to ripple delete, or right-click a gap to close it.", 3500);
        return;
    }
    if (!confirmLargeRemoval(selection.size())) return;
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& tracks) {
        return TimelineEdit::rippleDeleteClips(tracks, selection);
    });
    if (result.ok) {
        if (selection.count(activeClipId.toStdString())) {
            activeClipId.clear();
            activeFilePath.clear();
        }
        applySelection({}, {});
        if (inspectorPanel) inspectorPanel->clearInspector();
    }
    finishRippleEdit(result, QString("Ripple deleted %1 and closed %2.").arg(clipCount(result.clipsRemoved), seconds(result.closed)));
}

void MainWindow::goToGap(int direction) {
    if (!timelinePanel) return;
    const auto& tracks = Project::instance().getTracks();
    const bool targeted = TimelineEdit::hasTargets(tracks);
    const int selected = std::max(0, trackControl ? trackControl->getSelectedTrack() : 0);
    int row = -1;
    double best = 0.0;
    double start = 0.0, end = 0.0;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (targeted ? !tracks[t].targeted : t != selected) continue;
        if (direction == 0) {
            if (!TimelineEdit::gapAt(tracks, t, currentPlayhead, start, end)) continue;
            if (row < 0 || t == selected) row = t;
            continue;
        }
        const double time = TimelineEdit::adjacentGap(tracks[t], currentPlayhead, direction);
        if (!std::isfinite(time)) continue;
        if (row < 0 || (time == best && t == selected) || (direction > 0 ? time < best : time > best)) {
            best = time;
            row = t;
        }
    }
    if (row < 0) {
        statusBar()->showMessage(targeted ? "No matching gap on the targeted tracks." : "No matching gap on the current track.", 3000);
        return;
    }
    if (direction == 0) {
        if (TimelineEdit::gapAt(tracks, row, currentPlayhead, start, end)) rippleDeleteGap(row, start, end);
        return;
    }
    if (timelinePanel->selectGapAt(row, best)) {
        onTimelineScrubbed(best);
        statusBar()->showMessage("Gap selected. Delete closes it on this track and unlocked Sync Lock tracks.", 3500);
    }
}

void MainWindow::rippleDeleteGap(int trackIndex, double gapStart, double gapEnd) {
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& tracks) {
        return TimelineEdit::rippleDeleteGap(tracks, trackIndex, gapStart, gapEnd);
    });
    if (result.ok && currentPlayhead >= gapStart && currentPlayhead < gapEnd) {
        if (isPlaying) togglePlayback();
        currentPlayhead = gapStart;
    }
    finishRippleEdit(result, QString("Closed a %1 gap.").arg(seconds(result.closed)));
}

void MainWindow::liftOrExtract(bool extract) {
    if (!(markIn >= 0.0 && markOut > markIn + 1e-6)) {
        const auto& sm = ShortcutManager::instance();
        statusBar()->showMessage(QString("%1 works on the In/Out range: set an In point (%2) and an Out point (%3) first.")
            .arg(extract ? "Extract" : "Lift", sm.displayText("playback.mark_in"), sm.displayText("playback.mark_out")), 4000);
        return;
    }
    const double in = markIn;
    const double out = markOut;
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& tracks) {
        return extract ? TimelineEdit::extractRange(tracks, in, out) : TimelineEdit::liftRange(tracks, in, out);
    });
    if (result.ok) {
        // the range is gone, so are its marks; the playhead
        // waits at the edit
        markIn = -1.0;
        markOut = -1.0;
        if (timelinePanel) timelinePanel->clearInOutPoints();
        currentPlayhead = in;
    }
    finishRippleEdit(result, extract
        ? QString("Extracted %1 (%2 removed); later clips moved up.").arg(seconds(out - in), clipCount(result.clipsRemoved))
        : QString("Lifted %1 (%2 removed), leaving a gap.").arg(seconds(out - in), clipCount(result.clipsRemoved)));
}

void MainWindow::rippleTrimToPlayhead(bool trimStart) {
    const auto& tracks = Project::instance().getTracks();
    const double time = currentPlayhead;
    // the clips to trim: selected ones under the playhead, else the one on
    // the current track, else every clip under the playhead
    std::set<std::string> targets;
    for (const std::string& id : currentSelection()) {
        const ProjectClip* clip = TimelineEdit::clipById(tracks, id);
        if (clip && clip->canSplitAt(time)) targets.insert(id);
    }
    const int trackIndex = trackControl ? trackControl->getSelectedTrack() : -1;
    if (targets.empty() && trackIndex >= 0 && trackIndex < static_cast<int>(tracks.size())) {
        for (const auto& clip : tracks[static_cast<size_t>(trackIndex)].clips) {
            if (clip.canSplitAt(time)) targets.insert(clip.id);
        }
    }
    if (targets.empty()) {
        for (const auto& track : tracks) {
            if (track.locked) continue;
            for (const auto& clip : track.clips) {
                if (clip.canSplitAt(time)) targets.insert(clip.id);
            }
        }
    }
    if (targets.empty()) {
        statusBar()->showMessage("Put the playhead over the clip to trim.", 3000);
        return;
    }
    if (!timelinePanel || timelinePanel->linkedSelection()) targets = TimelineEdit::expandLinked(tracks, targets);
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& work) {
        return TimelineEdit::rippleTrimToTime(work, targets, time, trimStart);
    });
    if (result.ok && trimStart) currentPlayhead = std::max(0.0, time - result.closed);
    finishRippleEdit(result, QString("Ripple trimmed %1 %2 the playhead.").arg(seconds(result.closed), trimStart ? "before" : "after"));
}

void MainWindow::addEditToAllTracks() {
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    const double time = grid.seconds(grid.containing(currentPlayhead));
    SplitIds rightIds;
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& tracks) {
        TimelineEdit::RippleResult r;
        r.clipsRemoved = TimelineEdit::addEdit(tracks, time, {}, &rightIds);
        r.ok = r.clipsRemoved > 0;
        if (!r.ok) r.error = "There is no clip under the playhead on an unlocked track.";
        return r;
    });
    if (result.ok) selectCutResult(rightIds, selectedClipId.toStdString());
    finishRippleEdit(result, QString("Added an edit to %1 at the playhead.").arg(clipCount(result.clipsRemoved)));
}

void MainWindow::razorCut(int trackIndex, double time, bool allTracks, bool alone) {
    const auto& tracks = Project::instance().getTracks();
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return;
    const TimelineTrack& track = tracks[static_cast<size_t>(trackIndex)];
    const ProjectClip* clip = nullptr;
    for (const auto& candidate : track.clips) {
        if (time >= candidate.timelineStart && time < candidate.timelineStart + candidate.sourceDuration) clip = &candidate;
    }
    if (!clip) return;
    if (track.locked) {
        rejectIfTrackLocked(trackIndex);
        return;
    }
    const auto grid = Timecode::FrameGrid::fromRate(sequenceFrameRate());
    const double cutTime = grid.seconds(grid.nearest(time));
    if (!clip->canSplitAt(cutTime)) return;

    const auto cutId = clip->id;
    SplitIds rightIds;
    std::set<std::string> targets;
    if (!allTracks) {
        targets = alone ? std::set<std::string>{cutId} : TimelineEdit::expandLinked(tracks, {cutId});
        if (TimelineEdit::anyOnLockedTrack(tracks, targets)) {
            statusBar()->showMessage("Unlock linked tracks before splitting.", 2500);
            return;
        }
    }
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& work) {
        TimelineEdit::RippleResult r;
        if (allTracks) {
            r.clipsRemoved = TimelineEdit::addEdit(work, cutTime, {}, &rightIds);
        } else {
            splitClipsAt(work, cutTime, {}, &rightIds, [&](const ProjectClip& c) { return targets.contains(c.id); });
            r.clipsRemoved = static_cast<int>(rightIds.size());
        }
        r.ok = r.clipsRemoved > 0;
        if (!r.ok) r.error = "Nothing to cut there.";
        return r;
    });
    if (result.ok) selectCutResult(rightIds, cutId);
    finishRippleEdit(result, QString("Cut %1 at %2.").arg(clipCount(result.clipsRemoved), seconds(cutTime)));
}

void MainWindow::toggleSelectionEnabled() {
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    if (selection.empty()) {
        statusBar()->showMessage("Select the clips to enable or disable.", 2500);
        return;
    }
    if (TimelineEdit::anyOnLockedTrack(tracks, selection)) {
        statusBar()->showMessage("A selected clip is on a locked track. Unlock the track to edit it.", 3500);
        return;
    }
    // all enabled: disable them; otherwise enable them all
    bool allEnabled = true;
    for (const std::string& id : selection) {
        if (const ProjectClip* clip = TimelineEdit::clipById(tracks, id)) allEnabled = allEnabled && clip->enabled;
    }
    AppState::instance().pushUndoState();
    const int changed = TimelineEdit::setClipsEnabled(tracks, selection, !allEnabled);
    afterTimelineEdit();
    statusBar()->showMessage(allEnabled
        ? QString("Disabled %1: still on the timeline, but not shown or heard.").arg(clipCount(changed))
        : QString("Enabled %1.").arg(clipCount(changed)), 3500);
}

bool MainWindow::chooseAttributes(const QString& title, const ProjectClip* source, TimelineEdit::ClipAttributes& what) {
    QDialog dialog(this);
    dialog.setObjectName("attributesDialog");
    dialog.setWindowTitle(title);
    auto* layout = new QVBoxLayout(&dialog);
    auto* intro = new QLabel(source
        ? QString("Attributes of \"%1\" to paste:").arg(QString::fromStdString(source->name))
        : QString("Attributes to remove from the selected clips:"), &dialog);
    layout->addWidget(intro);
    const auto box = [&](const char* name, const QString& text, bool checked) {
        auto* check = new QCheckBox(text, &dialog);
        check->setObjectName(name);
        check->setChecked(checked);
        layout->addWidget(check);
        return check;
    };
    const bool hasEffects = !source || !source->effects.empty();
    const bool hasMasks = !source || !source->masks.empty();
    const bool hasVolume = !source || !source->gainKeys.empty() || std::abs(source->volume - 1.0) > 1e-9 ||
                           source->fadeIn > 0.0 || source->fadeOut > 0.0;
    const bool hasSpeed = !source || !source->speed.isIdentity();
    QString speedText = "Speed / time remapping";
    if (source && !source->speed.isIdentity()) {
        speedText += source->speed.isRamp() ? QString(" (ramp)")
                                            : QString(" (%1%)").arg(source->speed.speed * 100.0, 0, 'f', 0);
    }
    QCheckBox* effects = box("attrEffects", source ? QString("Effects (%1)").arg(source->effects.size()) : QString("Effects"), hasEffects);
    QCheckBox* masks = box("attrMasks", source ? QString("Masks (%1)").arg(source->masks.size()) : QString("Masks"), hasMasks);
    QCheckBox* volume = box("attrVolume", "Volume, volume keyframes and fades", hasVolume);
    QCheckBox* speed = box("attrSpeed", speedText, source ? hasSpeed : false);
    const bool hasMotion = !source || source->transform.hasMotion();
    const bool hasOpacity = !source || source->transform.animated(ClipTransform::Opacity) ||
                            std::abs(source->transform.values[ClipTransform::Opacity] - 100.0) > 1e-9 ||
                            source->transform.blend != BlendMode::Normal;
    QCheckBox* motion = box("attrMotion", "Motion (position, scale, rotation, anchor point)", hasMotion);
    QCheckBox* opacity = box("attrOpacity", "Opacity and blend mode", hasOpacity);
    if (source) {
        auto* note = new QLabel("Effects and masks are added after the clips' own. Keyframes keep their place "
                                "relative to the clip start. A speed change moves later clips.", &dialog);
        note->setWordWrap(true);
        note->setProperty("zRole", "hint");
        layout->addWidget(note);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) return false;
    what.effects = effects->isChecked();
    what.masks = masks->isChecked();
    what.volume = volume->isChecked();
    what.speed = speed->isChecked();
    what.motion = motion->isChecked();
    what.opacity = opacity->isChecked();
    if (!what.any()) {
        statusBar()->showMessage("No attributes chosen.", 2000);
        return false;
    }
    return true;
}

void MainWindow::pasteAttributesToSelection() {
    if (clipClipboard.empty()) {
        const auto& sm = ShortcutManager::instance();
        statusBar()->showMessage(QString("Copy a clip first (%1), then select the clips to paste its attributes to.")
            .arg(sm.displayText("edit.copy")), 4000);
        return;
    }
    const auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    if (selection.empty()) {
        statusBar()->showMessage("Select the clips to paste the attributes to.", 3000);
        return;
    }
    // a copied linked pair pastes video attributes to video clips and audio
    // attributes to audio clips
    const auto sourceFor = [this](TimelineTrackType type) -> const ProjectClip& {
        for (const auto& entry : clipClipboard.clips) {
            if (entry.trackType == type) return entry.clip;
        }
        return clipClipboard.clips.front().clip;
    };
    std::map<TimelineTrackType, std::set<std::string>> byType;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (selection.count(clip.id)) byType[track.type].insert(clip.id);
        }
    }
    const ProjectClip& shown = sourceFor(byType.count(TimelineTrackType::Video) ? TimelineTrackType::Video : TimelineTrackType::Audio);
    TimelineEdit::ClipAttributes what;
    if (!chooseAttributes("Paste Attributes", &shown, what)) return;
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& work) {
        TimelineEdit::RippleResult total;
        for (const auto& [type, ids] : byType) {
            const auto part = TimelineEdit::pasteAttributes(work, sourceFor(type), ids, what, frameDuration());
            if (!part.ok) return part;
        }
        total.ok = true;
        return total;
    });
    finishRippleEdit(result, QString("Pasted attributes to %1.").arg(clipCount(static_cast<int>(selection.size()))));
    if (result.ok) {
        refreshActiveEffectsList();
    }
}

void MainWindow::removeAttributesFromSelection() {
    const std::set<std::string> selection = currentSelection();
    if (selection.empty()) {
        statusBar()->showMessage("Select the clips to remove attributes from.", 3000);
        return;
    }
    TimelineEdit::ClipAttributes what;
    if (!chooseAttributes("Remove Attributes", nullptr, what)) return;
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& tracks) {
        return TimelineEdit::removeAttributes(tracks, selection, what, frameDuration());
    });
    finishRippleEdit(result, QString("Removed attributes from %1.").arg(clipCount(static_cast<int>(selection.size()))));
    if (result.ok) {
        refreshActiveEffectsList();
    }
}

void MainWindow::goToEditPoint(int direction) {
    const auto& tracks = Project::instance().getTracks();
    const bool targeted = TimelineEdit::hasTargets(tracks);
    const auto points = TimelineEdit::editPoints(tracks, [&](int i) { return !targeted || tracks[i].targeted; });
    double target = direction > 0 ? TimelineEdit::nextEditPoint(points, currentPlayhead)
                                  : TimelineEdit::previousEditPoint(points, currentPlayhead);
    if (direction < 0 && std::isnan(target) && currentPlayhead > 1e-3) target = 0.0;
    if (std::isnan(target)) return;
    onTimelineScrubbed(target);
}

void MainWindow::markClip() {
    const auto& tracks = Project::instance().getTracks();
    const ProjectClip* chosen = nullptr;
    const std::string primary = timelinePanel ? timelinePanel->primaryClip() : std::string();
    // the selected clip under the playhead (the primary one first), else the
    // clip on the current track, else the front-most clip there
    for (const std::string& id : currentSelection()) {
        const ProjectClip* clip = TimelineEdit::clipById(tracks, id);
        if (!clip || currentPlayhead < clip->timelineStart || currentPlayhead >= clip->timelineStart + clip->sourceDuration) continue;
        if (!chosen || id == primary) chosen = clip;
    }
    const int trackIndex = trackControl ? trackControl->getSelectedTrack() : -1;
    if (!chosen && trackIndex >= 0 && trackIndex < static_cast<int>(tracks.size())) {
        chosen = clipAtTime(tracks[static_cast<size_t>(trackIndex)], currentPlayhead);
    }
    for (auto track = tracks.rbegin(); !chosen && track != tracks.rend(); ++track) {
        chosen = clipAtTime(*track, currentPlayhead);
    }
    if (!chosen) {
        statusBar()->showMessage("There is no clip under the playhead to mark.", 2500);
        return;
    }
    setMarks(chosen->timelineStart, chosen->timelineStart + chosen->sourceDuration);
    statusBar()->showMessage(QString("Marked \"%1\" (%2).").arg(QString::fromStdString(chosen->name), seconds(chosen->sourceDuration)), 2500);
}

void MainWindow::markSelection() {
    const auto& tracks = Project::instance().getTracks();
    double start = std::numeric_limits<double>::max();
    double end = -1.0;
    for (const std::string& id : currentSelection()) {
        if (const ProjectClip* clip = TimelineEdit::clipById(tracks, id)) {
            start = std::min(start, clip->timelineStart);
            end = std::max(end, clip->timelineStart + clip->sourceDuration);
        }
    }
    if (end < 0.0) {
        statusBar()->showMessage("Select clips to mark their range.", 2500);
        return;
    }
    setMarks(start, end);
    statusBar()->showMessage(QString("Marked the selection (%1).").arg(seconds(end - start)), 2500);
}

void MainWindow::extendSelectedEdit() {
    auto& tracks = Project::instance().getTracks();
    std::set<std::string> selection = currentSelection();
    if (selection.empty()) {
        statusBar()->showMessage("Select a clip whose edge should move to the playhead.", 2500);
        return;
    }
    if (TimelineEdit::anyOnLockedTrack(tracks, selection)) {
        statusBar()->showMessage("A selected clip is on a locked track. Unlock it to trim.", 2500);
        return;
    }
    // the edge nearest the playhead of the primary clip decides the edit
    const std::string primaryId = timelinePanel && selection.count(timelinePanel->primaryClip())
        ? timelinePanel->primaryClip() : *selection.begin();
    const ProjectClip* primary = TimelineEdit::clipById(tracks, primaryId);
    if (!primary) return;
    const double start = primary->timelineStart;
    const double end = primary->timelineStart + primary->sourceDuration;
    const bool left = currentPlayhead < start || (currentPlayhead <= end && currentPlayhead - start < end - currentPlayhead);
    double delta = currentPlayhead - (left ? start : end);
    if (std::abs(delta) < 1e-9) return;
    if (timelinePanel && timelinePanel->linkedSelection()) selection = TimelineEdit::expandLinked(tracks, selection);
    // never into a neighbouring clip
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!selection.count(clip.id)) continue;
            const double clipStart = clip.timelineStart;
            const double clipEnd = clip.timelineStart + clip.sourceDuration;
            for (const auto& other : track.clips) {
                if (selection.count(other.id)) continue;
                const double otherStart = other.timelineStart;
                const double otherEnd = other.timelineStart + other.sourceDuration;
                if (!left && delta > 0.0 && otherStart >= clipEnd - 1e-9) delta = std::min(delta, otherStart - clipEnd);
                if (left && delta < 0.0 && otherEnd <= clipStart + 1e-9) delta = std::max(delta, otherEnd - clipStart);
            }
        }
    }
    if (std::abs(delta) < 1e-9) {
        statusBar()->showMessage("The neighbouring clip leaves no room to extend.", 2500);
        return;
    }
    std::vector<TimelineTrack> trimmed = tracks;
    const auto media = &MainWindow::trimLength;
    const auto result = TimelineEdit::trimClips(trimmed, selection, left ? TimelineEdit::TrimEdge::Left : TimelineEdit::TrimEdge::Right,
                                                delta, media, frameDuration());
    if (!result.ok || std::abs(result.appliedDelta) < 1e-9) {
        statusBar()->showMessage(result.error.empty() ? QString("The clip has no more media in that direction.")
                                                      : QString::fromStdString(result.error), 2500);
        return;
    }
    AppState::instance().pushUndoState("Extend Edit");
    tracks = std::move(trimmed);
    afterTimelineEdit();
    statusBar()->showMessage(QString("Extended the %1 edge %2 s%3.").arg(left ? "start" : "end")
                                 .arg(result.appliedDelta, 0, 'f', 2)
                                 .arg(std::abs(result.appliedDelta - delta) > 1e-6 ? QString(" (limited by the media)") : QString()), 2500);
}

void MainWindow::moveSelectionToTrack(int steps) {
    if (!steps) return;
    const auto& tracks = Project::instance().getTracks();
    const auto primary = timelinePanel->primaryClip();
    const auto at = TimelineEdit::findClip(tracks, primary.empty() ? selectedClipId.toStdString() : primary);
    if (!at) return;
    const int distance = tracks[at.track].type == TimelineTrackType::Video ? -steps : steps;
    commitSelectionMove(0.0, distance, false);
}

void MainWindow::commitSelectionMove(double delta, int steps, bool copy) {
    auto& tracks = Project::instance().getTracks();
    const auto selection = currentSelection();
    if (selection.empty()) return;
    auto primary = timelinePanel->primaryClip();
    if (!selection.count(primary)) primary = *selection.begin();
    std::vector<TimelineEdit::MoveTarget> targets;
    const auto plan = TimelineEdit::planMove(tracks, selection, delta, steps, targets);
    if (!plan.ok) {
        statusBar()->showMessage(QString::fromStdString(plan.error), 2500);
        return;
    }
    if (std::abs(plan.appliedDelta) < 1e-9 && steps == 0) return;
    const auto before = visibleEditView();
    const QString action = copy ? "Duplicate" : "Move";
    AppState::instance().pushUndoState(selection.size() == 1 ? action + " clip" : action + QString(" %1 clips").arg(selection.size()));
    if (copy) {
        const auto copies = TimelineEdit::duplicateAtDrop(tracks, selection, plan.appliedDelta, steps, primary);
        timelinePanel->setSelection(copies, primary);
    } else {
        TimelineEdit::moveClips(tracks, selection, plan.appliedDelta, steps);
    }
    selectedClipId = QString::fromStdString(primary);
    const auto at = TimelineEdit::findClip(tracks, primary);
    const bool addedTracks = plan.newVideoTracks || plan.newAudioTracks;
    if (at) {
        if (!addedTracks) trackControl->selectTrack(at.track);
        timelinePanel->setSelectedTrack(at.track);
        const auto& clip = tracks[at.track].clips[at.clip];
        if (mediaPool) mediaPool->selectMedia(QString::fromStdString(clip.mediaId.empty() ? clip.id : clip.mediaId));
    }
    afterTimelineEdit(&before, addedTracks ? ClipEdit::TrackLayout : ClipEdit::Move);
    refreshInspectorForSelectedEffect();
    if (at && (steps != 0 || copy)) timelinePanel->revealTrack(at.track);
}

void MainWindow::setTimelineTool(Timeline::Tool tool) {
    if (timelinePanel) timelinePanel->setTool(tool);
    const std::pair<QAction*, Timeline::Tool> actions[] = {
        {selectionToolAct, Timeline::Tool::Selection}, {razorToolAct, Timeline::Tool::Razor},
        {rippleToolAct, Timeline::Tool::Ripple}, {rollingToolAct, Timeline::Tool::Rolling},
        {slipToolAct, Timeline::Tool::Slip}, {slideToolAct, Timeline::Tool::Slide},
        {rateStretchToolAct, Timeline::Tool::RateStretch},
        {trackSelectForwardToolAct, Timeline::Tool::TrackSelectForward},
        {trackSelectBackwardToolAct, Timeline::Tool::TrackSelectBackward},
        {handToolAct, Timeline::Tool::Hand},
        {zoomToolAct, Timeline::Tool::Zoom},
    };
    for (const auto& [action, actionTool] : actions) {
        if (action) action->setChecked(actionTool == tool);
    }
    updateToolHint();
}

void MainWindow::updateToolHint() {
    if (!toolHint) return;
    for (QAction* tool : {selectionToolAct, razorToolAct, rippleToolAct, rollingToolAct, slipToolAct,
                          slideToolAct, rateStretchToolAct, trackSelectForwardToolAct, trackSelectBackwardToolAct,
                          handToolAct, zoomToolAct}) {
        if (!tool || !tool->isChecked()) continue;
        const QString key = tool->shortcut().toString(QKeySequence::NativeText);
        const QString name = tool->text() + (key.isEmpty() ? QString() : " (" + key + ")");
        const QString tip = tool->property("toolHelp").toString().section(": ", 1);
        QString help = name + "   ·   " + tip;
        const QString back = ShortcutManager::instance().displayText("tool.selection");
        if (tool != selectionToolAct && !back.isEmpty()) help += "   ·   " + back + " to select";
        QString shortTip = tool == selectionToolAct ? "Drag to move  ·  Edge to trim  ·  Alt-drag to copy" : tip.section(';', 0, 0);
        if (!shortTip.isEmpty()) shortTip[0] = shortTip[0].toUpper();
        toolHint->setText(name + "   ·   " + shortTip);
        toolHint->setToolTip(help);
        return;
    }
}

const ProjectClip* MainWindow::videoClipAtPlayhead() const {
    const auto& tracks = Project::instance().getTracks();
    const auto under = [this](const ProjectClip& clip) {
        return currentPlayhead >= clip.timelineStart && currentPlayhead < clip.timelineStart + clip.sourceDuration;
    };
    const std::string primary = timelinePanel ? timelinePanel->primaryClip() : std::string();
    const ProjectClip* chosen = nullptr;
    for (const std::string& id : currentSelection()) {
        const TimelineEdit::ClipLocation at = TimelineEdit::findClip(tracks, id);
        if (!at || tracks[static_cast<size_t>(at.track)].type != TimelineTrackType::Video) continue;
        const ProjectClip& clip = tracks[static_cast<size_t>(at.track)].clips[static_cast<size_t>(at.clip)];
        if (under(clip) && (!chosen || id == primary)) chosen = &clip;
    }
    for (auto track = tracks.rbegin(); !chosen && track != tracks.rend(); ++track) {
        if (track->type != TimelineTrackType::Video || track->hidden) continue;
        for (const auto& clip : track->clips) {
            if (clip.enabled && under(clip)) {
                chosen = &clip;
                break;
            }
        }
    }
    return chosen;
}

void MainWindow::groupSelection(bool group) {
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    if (group ? !TimelineEdit::canGroup(tracks, selection) : !TimelineEdit::canUngroup(tracks, selection)) {
        statusBar()->showMessage(group ? "Select two or more clips to group." : "The selected clips are not grouped.", 2500);
        return;
    }
    AppState::instance().pushUndoState();
    if (group) TimelineEdit::groupClips(tracks, selection);
    else TimelineEdit::ungroupClips(tracks, selection);
    afterTimelineEdit();
    applySelection(selection, timelinePanel ? timelinePanel->primaryClip() : std::string());
    statusBar()->showMessage(group ? QString("Grouped %1: they select and move together (Alt-click selects one).")
                                         .arg(clipCount(static_cast<int>(selection.size())))
                                   : QString("Ungrouped."), 3000);
}

void MainWindow::frameHold(bool insertSegment) {
    const ProjectClip* clip = videoClipAtPlayhead();
    if (!clip) {
        statusBar()->showMessage("Put the playhead over a video clip to hold its frame.", 3000);
        return;
    }
    const std::string clipId = clip->id;
    // hold the frame that is on screen: snap to the frame grid
    const double frame = frameDuration();
    const double time = std::max(clip->timelineStart, std::floor((currentPlayhead + 1e-5) / frame) * frame);
    constexpr double kHoldSeconds = 2.0;
    const auto result = tryTrackEdit([&](std::vector<TimelineTrack>& tracks) {
        return insertSegment ? TimelineEdit::insertFrameHold(tracks, clipId, time, kHoldSeconds)
                             : TimelineEdit::addFrameHold(tracks, clipId, time);
    });
    if (result.ok) applySelection({result.clip}, result.clip);
    finishRippleEdit(result, insertSegment
        ? QString("Inserted a %1 frame hold; later clips moved.").arg(seconds(kHoldSeconds))
        : QString("Added a frame hold: the clip holds this frame from the playhead on."));
}


void MainWindow::toggleSelectedTrackSyncLock() {
    auto& tracks = Project::instance().getTracks();
    const int index = trackControl ? trackControl->getSelectedTrack() : -1;
    if (index < 0 || index >= static_cast<int>(tracks.size())) return;
    AppState::instance().pushUndoState();
    tracks[static_cast<size_t>(index)].syncLocked = !tracks[static_cast<size_t>(index)].syncLocked;
    refreshTrackList();
    trackControl->selectTrack(index);
    if (timelinePanel) timelinePanel->update();
    statusBar()->showMessage(tracks[static_cast<size_t>(index)].syncLocked
        ? "Sync Lock on: ripple edits on other tracks shift this track too."
        : "Sync Lock off: ripple edits on other tracks leave this track where it is.", 3500);
}

bool MainWindow::exportFrameTo(const QString& path, QString* error) {
    const auto fail = [error](const QString& why) {
        if (error) *error = why;
        return false;
    };
    // the frame size: the front-most visible clip's own size at the playhead
    const auto& tracks = Project::instance().getTracks();
    const ProjectClip* front = nullptr;
    for (auto track = tracks.rbegin(); track != tracks.rend() && !front; ++track) {
        if (track->type == TimelineTrackType::Audio || track->hidden) continue;
        for (const auto& clip : track->clips) {
            if (clip.enabled && currentPlayhead >= clip.timelineStart && currentPlayhead < clip.timelineStart + clip.sourceDuration) {
                front = &clip;
                break;
            }
        }
    }
    if (!front) return fail("There is no video at the playhead.");
    int width = 0;
    int height = 0;
    if (!VideoEngine::instance().getVideoSize(front->mediaId.empty() ? front->id : front->mediaId, width, height) ||
        width <= 0 || height <= 0) {
        // titles and scenes are drawn as large as the preview needs them
        const QSize sequence = sequenceFrameSize();
        width = sequence.width();
        height = sequence.height();
    }
    if (width <= 0 || height <= 0) return fail("The frame size is unknown.");

    const bool wasPlaying = isPlaying;
    if (wasPlaying) togglePlayback();
    // full resolution and an exact, synchronously decoded frame (the preview
    // may be at a lower quality or still waiting for the frame)
    const int quality = VideoEngine::instance().playbackQuality();
    const bool asyncDecode = VideoEngine::instance().isAsyncDecodeEnabled();
    VideoEngine::instance().setPlaybackQuality(1);
    VideoEngine::instance().setAsyncDecodeEnabled(false);
    waitForModels = true;
    onTimelineScrubbed(currentPlayhead);
    waitForModels = false;
    std::vector<uint8_t> rgba;
    const bool rendered = glWidget->renderExportFrame(width, height, rgba);
    glWidget->releaseExportTargets();
    VideoEngine::instance().setAsyncDecodeEnabled(asyncDecode);
    VideoEngine::instance().setPlaybackQuality(quality);
    onTimelineScrubbed(currentPlayhead);
    if (wasPlaying) togglePlayback();
    if (!rendered) return fail("The frame could not be rendered.");

    // as the video export: flattened onto black
    flattenRgbaOntoBlack(rgba.data(), rgba.size() / 4);
    const QImage frame = QImage(rgba.data(), width, height, width * 4, QImage::Format_RGBA8888).convertToFormat(QImage::Format_RGB888);
    QImageWriter writer(path);
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == "jpg" || suffix == "jpeg") writer.setQuality(95);
    if (!writer.write(frame)) return fail(writer.errorString());
    return true;
}

void MainWindow::exportFrame() {
    if (lastExportFrameDir.isEmpty() || !QDir(lastExportFrameDir).exists()) {
        lastExportFrameDir = !currentProjectPath.isEmpty() ? QFileInfo(currentProjectPath).absolutePath()
                                                           : QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    }
    const double frame = frameDuration();
    const int frameNumber = static_cast<int>(std::floor(currentPlayhead / frame + 1e-6));
    const QString base = !currentProjectPath.isEmpty() ? QFileInfo(currentProjectPath).completeBaseName() : QString("Z Frame");
    const QString suggested = QDir(lastExportFrameDir).filePath(QString("%1 frame %2.png").arg(base).arg(frameNumber));
    const QString path = QFileDialog::getSaveFileName(this, "Export Frame", suggested,
        "PNG image (*.png);;JPEG image (*.jpg *.jpeg);;TIFF image (*.tif *.tiff);;BMP image (*.bmp)");
    if (path.isEmpty()) return;
    lastExportFrameDir = QFileInfo(path).absolutePath();
    QString error;
    if (exportFrameTo(path, &error)) {
        statusBar()->showMessage("Exported the frame to " + QDir::toNativeSeparators(path), 5000);
    } else {
        statusBar()->showMessage("Export Frame failed: " + error, 7000);
    }
}

void MainWindow::audioGainDialog() {
    auto& tracks = Project::instance().getTracks();
    const std::set<std::string> selection = currentSelection();
    // clips that carry sound: those on audio tracks (or, in projects without
    // audio tracks, the video clips)
    const bool dedicatedAudio = std::any_of(tracks.begin(), tracks.end(),
        [](const TimelineTrack& track) { return track.type == TimelineTrackType::Audio; });
    std::vector<std::string> targets;
    for (const auto& track : tracks) {
        if (dedicatedAudio && track.type != TimelineTrackType::Audio) continue;
        for (const auto& clip : track.clips) {
            if (selection.count(clip.id) && !clip.speed.hold) targets.push_back(clip.id);
        }
    }
    if (targets.empty()) {
        statusBar()->showMessage("Select audio clips to change their gain.", 3000);
        return;
    }
    if (TimelineEdit::anyOnLockedTrack(tracks, {targets.begin(), targets.end()})) {
        statusBar()->showMessage("A selected clip is on a locked track. Unlock the track to edit it.", 3500);
        return;
    }
    // peak sample amplitude of each clip's footage (from the waveform
    // peaks; amplitude, not loudness), plus the clip's own level
    struct Peak {
        bool ready = false;
        double footageDb = kSilenceDb;
        double outputDb = kSilenceDb;
    };
    const auto peakOf = [](const ProjectClip& clip) {
        Peak peak;
        const auto peaks = WaveformCache::instance().peaks(clip.filePath);
        if (!peaks) return peak;
        const ClipTimeMap map = clip.timeMap();
        float low = 0.0f;
        float high = 0.0f;
        if (!peaks->range(std::min(map.sourceStart(), map.sourceEnd()), std::max(map.sourceStart(), map.sourceEnd()), -1, low, high)) {
            return peak;
        }
        peak.ready = true;
        peak.footageDb = ClipGain::linearToDb(std::max(std::abs(low), std::abs(high)));
        peak.outputDb = peak.footageDb + TimelineEdit::clipLevelDb(clip);
        return peak;
    };
    const auto findTarget = [&tracks](const std::string& id) { return TimelineEdit::clipById(tracks, id); };

    QDialog dialog(this);
    dialog.setObjectName("audioGainDialog");
    dialog.setWindowTitle(targets.size() == 1 ? QString("Audio Gain") : QString("Audio Gain (%1 clips)").arg(targets.size()));
    auto* layout = new QGridLayout(&dialog);
    auto* group = new QButtonGroup(&dialog);
    const auto option = [&](int row, const char* name, const QString& text, double value, double low, double high,
                            const QString& suffix, const QString& tip) {
        auto* radio = new QRadioButton(text, &dialog);
        radio->setObjectName(name);
        radio->setToolTip(tip);
        auto* spin = new FocusWheel<QDoubleSpinBox>(&dialog);
        spin->setObjectName(QString(name) + "Value");
        spin->setRange(low, high);
        spin->setDecimals(1);
        spin->setSingleStep(0.5);
        spin->setSuffix(suffix);
        spin->setValue(value);
        group->addButton(radio, row);
        layout->addWidget(radio, row, 0);
        layout->addWidget(spin, row, 1);
        connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), radio, [radio] { radio->setChecked(true); });
        return std::make_pair(radio, spin);
    };
    const ProjectClip* first = findTarget(targets.front());
    const auto setOption = option(0, "gainSet", "Set Gain to:", TimelineEdit::clipLevelDb(*first), kSilenceDb, kMaxGainDb,
        " dB", "The clip level (its volume, or its loudest volume keyframe) becomes this value.");
    const auto adjustOption = option(1, "gainAdjust", "Adjust Gain by:", 0.0, -96.0, 24.0, " dB",
        "Raise or lower the volume and every volume keyframe by this much.");
    const auto maxOption = option(2, "gainNormalizeMax", "Normalize Max Peak to:", 0.0, -60.0, 0.0, " dBFS",
        "Changes all the selected clips by the same amount, so the loudest peak among them reaches this level.");
    const auto allOption = option(3, "gainNormalizeAll", "Normalize All Peaks to:", 0.0, -60.0, 0.0, " dBFS",
        "Changes each clip on its own, so each clip's peak reaches this level.");
    const auto loudnessOption = option(4, "gainNormalizeLoudness", "Normalize Loudness to:", -23.0, -60.0, 0.0, " LUFS",
        "Changes each clip on its own, so its integrated loudness (ITU-R BS.1770 / EBU R128, gated) "
        "reaches this level: -23 LUFS for broadcast (R128), around -14 to -16 LUFS for streaming.");
    QRadioButton* setRadio = setOption.first;
    QDoubleSpinBox* setSpin = setOption.second;
    QRadioButton* adjustRadio = adjustOption.first;
    QDoubleSpinBox* adjustSpin = adjustOption.second;
    QRadioButton* maxRadio = maxOption.first;
    QDoubleSpinBox* maxSpin = maxOption.second;
    QRadioButton* allRadio = allOption.first;
    QDoubleSpinBox* allSpin = allOption.second;
    QRadioButton* loudnessRadio = loudnessOption.first;
    QDoubleSpinBox* loudnessSpin = loudnessOption.second;
    adjustRadio->setChecked(true);
    auto* peakLabel = new QLabel(&dialog);
    peakLabel->setObjectName("gainPeakLabel");
    peakLabel->setProperty("zRole", "hint");
    layout->addWidget(peakLabel, 5, 0, 1, 2);
    auto* loudnessLabel = new QLabel(&dialog);
    loudnessLabel->setObjectName("gainLoudnessLabel");
    loudnessLabel->setProperty("zRole", "hint");
    layout->addWidget(loudnessLabel, 6, 0, 1, 2);
    auto* note = new QLabel("Peaks are sample amplitudes (dBFS); loudness is perceived level (LUFS). "
                            "Gain is limited to +12 dB.", &dialog);
    note->setWordWrap(true);
    note->setProperty("zRole", "hint");
    layout->addWidget(note, 7, 0, 1, 2);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons, 8, 0, 1, 2);

    // measure clip automation and fades without track or master gain
    std::vector<std::vector<AudioTimelineSegment>> clipSegments;
    std::vector<std::pair<double, double>> clipRanges;
    for (const std::string& id : targets) {
        TimelineTrack alone;
        alone.type = TimelineTrackType::Audio;
        const ProjectClip* clip = findTarget(id);
        if (clip) alone.clips.push_back(*clip);
        clipSegments.push_back(AudioTimeline::build({alone}));
        clipRanges.emplace_back(clip ? clip->timelineStart : 0.0, clip ? clip->sourceDuration : 0.0);
    }
    auto cancelLoudness = std::make_shared<std::atomic<bool>>(false);
    auto loudnessJob = runAsync([clipSegments, clipRanges, cancelLoudness] {
        std::vector<double> values;
        for (size_t i = 0; i < clipSegments.size(); ++i) {
            const Loudness::Result result = Loudness::measure(clipSegments[i], clipRanges[i].first, clipRanges[i].second, 1.0f,
                [&cancelLoudness](double) { return !cancelLoudness->load(); });
            if (result.cancelled) break;
            values.push_back(result.ok ? result.integrated : Loudness::kSilent);
        }
        return values;
    });
    std::vector<double> clipLoudness;
    bool loudnessReady = false;
    const auto refreshLoudness = [&] {
        if (!loudnessReady && loudnessJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            clipLoudness = loudnessJob.get();
            loudnessReady = true;
        }
        loudnessRadio->setEnabled(loudnessReady && clipLoudness.size() == targets.size());
        if (!loudnessReady) {
            loudnessLabel->setText("Loudness: measuring…");
            return false;
        }
        double low = std::numeric_limits<double>::max();
        double high = -std::numeric_limits<double>::max();
        for (double value : clipLoudness) {
            if (!std::isfinite(value)) continue;
            low = std::min(low, value);
            high = std::max(high, value);
        }
        if (low > high) loudnessLabel->setText("Loudness: silent");
        else if (high - low < 0.05) loudnessLabel->setText(QString("Loudness: %1 LUFS integrated").arg(high, 0, 'f', 1));
        else loudnessLabel->setText(QString("Loudness: %1 to %2 LUFS integrated").arg(low, 0, 'f', 1).arg(high, 0, 'f', 1));
        return true;
    };
    refreshLoudness();
    // normalizing needs the peaks: until the waveforms are analysed the
    // options wait (they are decoded in the background)
    const auto refreshPeaks = [&] {
        bool ready = true;
        double loudest = kSilenceDb;
        for (const std::string& id : targets) {
            const ProjectClip* clip = findTarget(id);
            const Peak peak = clip ? peakOf(*clip) : Peak{};
            ready = ready && peak.ready;
            loudest = std::max(loudest, peak.outputDb);
        }
        maxRadio->setEnabled(ready);
        allRadio->setEnabled(ready);
        peakLabel->setText(ready ? QString("Peak amplitude: %1 dBFS").arg(loudest <= kSilenceDb ? QString("-inf") : QString::number(loudest, 'f', 1))
                                 : QString("Peak amplitude: analysing the audio…"));
        return ready;
    };
    QTimer poll;
    connect(&poll, &QTimer::timeout, &dialog, [&] {
        const bool peaksDone = refreshPeaks();
        const bool loudnessDone = refreshLoudness();
        if (peaksDone && loudnessDone) poll.stop();
    });
    if (!refreshPeaks() || !loudnessReady) poll.start(150);
    const int answer = dialog.exec();
    poll.stop();
    if (!loudnessReady) {
        cancelLoudness->store(true); // stops at its next 0.1 s block
        loudnessJob.wait();
    }
    if (answer != QDialog::Accepted) return;
    if (loudnessRadio->isChecked() && clipLoudness.size() != targets.size()) {
        statusBar()->showMessage("The loudness was not measured yet; nothing changed.", 4000);
        return;
    }
    if (loudnessRadio->isChecked() &&
        std::none_of(clipLoudness.begin(), clipLoudness.end(), [](double value) { return std::isfinite(value); })) {
        statusBar()->showMessage("The selected clips are silent: their gain was not changed.", 5000);
        return;
    }

    AppState::instance().pushUndoState();
    double loudest = kSilenceDb;
    for (const std::string& id : targets) {
        if (const ProjectClip* clip = findTarget(id)) loudest = std::max(loudest, peakOf(*clip).outputDb);
    }
    double smallest = std::numeric_limits<double>::max();
    double largest = -std::numeric_limits<double>::max();
    bool limited = false;
    int silent = 0;
    for (size_t targetIndex = 0; targetIndex < targets.size(); ++targetIndex) {
        const std::string& id = targets[targetIndex];
        ProjectClip* clip = const_cast<ProjectClip*>(findTarget(id));
        if (!clip) continue;
        double wanted = 0.0;
        double applied = 0.0;
        if (loudnessRadio->isChecked()) {
            const double measured = clipLoudness[targetIndex];
            if (!std::isfinite(measured)) {
                ++silent; // nothing audible: no gain reaches a loudness
                continue;
            }
            wanted = loudnessSpin->value() - measured;
            applied = TimelineEdit::adjustClipGain(*clip, wanted);
        } else if (setRadio->isChecked()) {
            wanted = setSpin->value() - TimelineEdit::clipLevelDb(*clip);
            applied = TimelineEdit::setClipGain(*clip, setSpin->value());
        } else if (adjustRadio->isChecked()) {
            wanted = adjustSpin->value();
            applied = TimelineEdit::adjustClipGain(*clip, wanted);
        } else if (maxRadio->isChecked()) {
            wanted = maxSpin->value() - loudest;
            applied = TimelineEdit::adjustClipGain(*clip, wanted);
        } else {
            wanted = allSpin->value() - peakOf(*clip).outputDb;
            applied = TimelineEdit::adjustClipGain(*clip, wanted);
        }
        limited = limited || std::abs(applied - wanted) > 0.05;
        smallest = std::min(smallest, applied);
        largest = std::max(largest, applied);
    }
    afterTimelineEdit();
    if (smallest > largest) {
        statusBar()->showMessage("The selected clips are silent: their gain was not changed.", 5000);
        return;
    }
    const auto dbText = [](double db) { return QString("%1%2 dB").arg(db >= 0.0 ? "+" : "").arg(db, 0, 'f', 1); };
    const QString change = std::abs(largest - smallest) < 0.05 ? dbText(largest)
                                                               : QString("%1 to %2").arg(dbText(smallest), dbText(largest));
    statusBar()->showMessage(QString("Audio gain %1 on %2.%3%4").arg(change, clipCount(static_cast<int>(targets.size())),
                             limited ? QString(" (limited: a clip can't go above +12 dB)") : QString(),
                             silent > 0 ? QString(" %1 silent clip(s) left as they were.").arg(silent) : QString()), 5000);
}

// history panel, J/K/L shuttle, thumbnails

void MainWindow::watchHistoryNames() {
    // a step recorded without a name takes the message its edit shows right
    // after (in the same event-loop turn): "Ripple deleted 2 clips", ...
    connect(&AppState::instance(), &AppState::historyChanged, this, [this] {
        refreshHistoryPanel();
    });
    connect(&AppState::instance(), &AppState::stepRecorded, this, [this] {
        if (AppState::instance().lastStepNamed() || historyNamingOpen) return;
        historyNamingOpen = true;
        QTimer::singleShot(0, this, [this] { historyNamingOpen = false; });
    });
    connect(statusBar(), &QStatusBar::messageChanged, this, [this](const QString& message) {
        if (!historyNamingOpen || message.trimmed().isEmpty()) return;
        historyNamingOpen = false;
        QString name = message.trimmed();
        // "Linked 2 clips: they now select and move together." -> "Linked 2 clips"
        const int colon = name.indexOf(": ");
        if (colon >= 6) name = name.left(colon);
        while (name.endsWith('.')) name.chop(1);
        if (name.size() > 64) name = name.left(63) + QString::fromUtf8("…");
        AppState::instance().nameLastStep(name);
    });
}

void MainWindow::createHistoryPanel(QDockWidget* tabWith) {
    auto* dock = new QDockWidget("History", this);
    dock->setObjectName("panelHistory");
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(dock);
    historyList = new QListWidget(dock);
    historyList->setObjectName("historyList");
    historyList->setToolTip("Every edit since the project was opened (the last 50). Click a step to go back to it; "
                            "later steps stay in italics until you make a new edit. Press Enter to go to the selected step.");
    historyList->setContextMenuPolicy(Qt::CustomContextMenu);
    const auto goToStep = [this](QListWidgetItem* item) {
        if (!item) return;
        const int delta = item->data(Qt::UserRole).toInt() - AppState::instance().undoStackSize();
        if (delta) stepHistory(delta);
    };
    connect(historyList, &QListWidget::itemClicked, this, goToStep);
    connect(historyList, &QListWidget::itemActivated, this, goToStep);
    connect(historyList, &QListWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QMenu menu(historyList);
        QAction* clear = menu.addAction("Clear History");
        clear->setEnabled(AppState::instance().undoStackSize() + AppState::instance().redoStackSize() > 0);
        if (menu.exec(historyList->viewport()->mapToGlobal(pos)) != clear) return;
        if (QMessageBox::question(this, "Clear History",
                "Forget every step in the History panel? The project stays as it is, but you can no longer undo "
                "these edits.") != QMessageBox::Yes) {
            return;
        }
        AppState::instance().clearHistory();
        updateStatusBar();
        statusBar()->showMessage("History cleared.", 2000);
    });
    dock->setWidget(historyList);
    addDockWidget(Qt::RightDockWidgetArea, dock);
    if (tabWith) {
        tabifyDockWidget(tabWith, dock);
        tabWith->raise();
    }
    refreshHistoryPanel();
}

void MainWindow::updateHistoryActions() {
    auto& state = AppState::instance();
    const auto updateAction = [](QAction* action, const QString& step, const QString& binding) {
        action->setEnabled(!step.isEmpty());
        const QString label = step.isEmpty() ? "Nothing to " + action->text().toLower() : action->text() + ": " + step;
        action->setToolTip(ShortcutManager::instance().withShortcut(label, binding));
    };
    const QStringList done = state.undoStepNames();
    updateAction(undoAct, done.isEmpty() ? QString() : done.last(), "edit.undo");
    updateAction(redoAct, state.redoStepNames().value(0), "edit.redo");
}

void MainWindow::refreshHistoryPanel() {
    updateHistoryActions();
    if (!historyList) return;
    const auto& state = AppState::instance();
    const QStringList done = state.undoStepNames();
    const QStringList undone = state.redoStepNames();
    const QSignalBlocker block(historyList);
    historyList->clear();
    auto* base = new QListWidgetItem(state.historyTrimmed() ? "Earlier changes" : "Open", historyList);
    base->setData(Qt::UserRole, 0);
    base->setToolTip("The project before the first step listed.");
    int index = 1;
    for (const QString& name : done) {
        auto* item = new QListWidgetItem(name, historyList);
        item->setData(Qt::UserRole, index++);
    }
    for (const QString& name : undone) {
        auto* item = new QListWidgetItem(name, historyList);
        item->setData(Qt::UserRole, index++);
        QFont font = item->font();
        font.setItalic(true);
        item->setFont(font);
        item->setToolTip("Undone: click to redo up to here.");
    }
    historyList->setCurrentRow(static_cast<int>(done.size()));
    if (QListWidgetItem* current = historyList->currentItem()) {
        QFont font = current->font();
        font.setBold(true);
        current->setFont(font);
        historyList->scrollToItem(current);
    }
}

namespace {

// delete / backspace in the markers list delete markers instead of clips:
// the list takes the key before the window's shortcuts see it
class MarkerListKeys : public QObject {
public:
    MarkerListKeys(QObject* parent, std::function<void()> onDelete)
        : QObject(parent), onDelete(std::move(onDelete)) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            if ((key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace) && key->modifiers() == Qt::NoModifier) {
                event->accept();
                if (event->type() == QEvent::KeyPress) onDelete();
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    std::function<void()> onDelete;
};

const TimelineMarker* findMarker(const QString& id) {
    const std::string wanted = id.toStdString();
    for (const auto& marker : Project::instance().getMarkers()) {
        if (marker.id == wanted) return &marker;
    }
    return nullptr;
}

} // namespace

void MainWindow::createMarkersPanel(QDockWidget* tabWith) {
    auto* dock = new QDockWidget("Markers", this);
    dock->setObjectName("panelMarkers");
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(dock);
    auto* panel = new QWidget(dock);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    auto* filters = new QHBoxLayout();
    filters->setSpacing(4);
    markersSearch = new QLineEdit(panel);
    markersSearch->setObjectName("markersSearch");
    markersSearch->setAccessibleName("Search marker names and comments");
    markersSearch->setPlaceholderText("Search names and comments");
    enableClearButton(markersSearch, "Clear marker search");
    markersColorFilter = new FocusWheel<QComboBox>(panel);
    markersColorFilter->setObjectName("markersColorFilter");
    markersColorFilter->setToolTip("Show only markers of one color.");
    markersColorFilter->addItem("All colors", QStringLiteral("*"));
    markersColorFilter->addItem(LabelUi::swatch(LabelUi::color(std::string(), Labels::kDefaultMarker)), "Default (Forest)", QString());
    for (const Labels::Label& label : Labels::kPalette) {
        markersColorFilter->addItem(LabelUi::swatch(QColor(label.hex)), label.name, QString::fromLatin1(label.hex));
    }
    filters->addWidget(markersSearch, 1);
    filters->addWidget(markersColorFilter);
    layout->addLayout(filters);

    markersList = new QTreeWidget(panel);
    markersList->setObjectName("markersList");
    markersList->setColumnCount(5);
    markersList->setHeaderLabels({"Name", "In", "Out", "Duration", "Comment"});
    markersList->setRootIsDecorated(false);
    markersList->setUniformRowHeights(true);
    markersList->setAllColumnsShowFocus(true);
    markersList->setSelectionMode(QAbstractItemView::ExtendedSelection);
    markersList->setContextMenuPolicy(Qt::CustomContextMenu);
    markersList->header()->setStretchLastSection(true);
    markersList->setToolTip("Sequence markers. Click one to move the playhead there, double-click to edit it, "
                            "Delete removes the selected markers.");
    layout->addWidget(markersList, 1);
    dock->setWidget(DialogLayout::scrollPage(panel, "markersScroll"));
    addDockWidget(Qt::RightDockWidgetArea, dock);
    if (tabWith) {
        tabifyDockWidget(tabWith, dock);
        tabWith->raise();
    }

    const auto refilter = [this] {
        markersShownSignature.clear();
        refreshMarkersPanel();
    };
    connect(markersSearch, &QLineEdit::textChanged, this, refilter);
    connect(markersColorFilter, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refilter);
    connect(markersList, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        const TimelineMarker* marker = item ? findMarker(item->data(0, Qt::UserRole).toString()) : nullptr;
        if (!marker) return;
        const double time = marker->time;
        if (timelinePanel) timelinePanel->setSelectedMarker(marker->id);
        onTimelineScrubbed(time);
    });
    connect(markersList, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
        const QString id = item ? item->data(0, Qt::UserRole).toString() : QString();
        if (id.isEmpty()) return;
        editMarker(id);
        refreshMarkersPanel();
    });
    markersList->installEventFilter(new MarkerListKeys(markersList, [this] { deleteMarkers(selectedPanelMarkers()); }));
    connect(markersList, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QTreeWidgetItem* under = markersList->itemAt(pos);
        if (under && !under->isSelected()) {
            markersList->clearSelection();
            under->setSelected(true);
        }
        const QStringList ids = selectedPanelMarkers();
        const TimelineMarker* single = ids.size() == 1 ? findMarker(ids.first()) : nullptr;
        QMenu menu(markersList);
        QAction* edit = menu.addAction("Edit Marker…");
        edit->setEnabled(single != nullptr);
        QAction* setRange = menu.addAction("Set In/Out to Marker");
        setRange->setEnabled(single != nullptr);
        setRange->setToolTip("In at the marker; Out at its end (range markers) or the same frame.");
        menu.addSeparator();
        QAction* remove = menu.addAction(ids.size() > 1 ? QString("Delete %1 Markers\tDel").arg(ids.size()) : QString("Delete Marker\tDel"));
        remove->setEnabled(!ids.isEmpty());
        QAction* clearAll = menu.addAction("Clear All Markers");
        clearAll->setEnabled(!Project::instance().getMarkers().empty());
        QAction* chosen = menu.exec(markersList->viewport()->mapToGlobal(pos));
        if (!chosen) return;
        if (chosen == edit && single) {
            editMarker(QString::fromStdString(single->id));
            refreshMarkersPanel();
        } else if (chosen == setRange && single) {
            setInOutToMarker(QString::fromStdString(single->id));
        } else if (chosen == remove) {
            deleteMarkers(ids);
        } else if (chosen == clearAll) {
            clearMarkers();
            refreshMarkersPanel();
        }
    });

    // markers change through the timeline, dialogs, undo and project loads;
    // each of those records or replaces history, or ends a timeline gesture
    connect(&AppState::instance(), &AppState::historyChanged, this, &MainWindow::scheduleMarkersRefresh);
    if (timelinePanel) {
        connect(timelinePanel, &Timeline::audioEditFinished, this, &MainWindow::scheduleMarkersRefresh);
    }
    connect(dock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) scheduleMarkersRefresh();
    });
    refreshMarkersPanel();
}

void MainWindow::setInOutToMarker(const QString& markerId) {
    // in at the marker; out at its end (a range marker) or on the same frame
    const TimelineMarker* marker = findMarker(markerId);
    if (!marker) return;
    const QString name = marker->name.empty() ? QStringLiteral("the marker") : QString::fromStdString(marker->name);
    setMarks(marker->time, marker->time + std::max(0.0, marker->duration));
    statusBar()->showMessage(QString("In/Out set to %1.").arg(name), 2500);
}

void MainWindow::scheduleMarkersRefresh() {
    if (markersRefreshScheduled) return;
    markersRefreshScheduled = true;
    QTimer::singleShot(0, this, [this] {
        markersRefreshScheduled = false;
        refreshMarkersPanel();
    });
}

QStringList MainWindow::selectedPanelMarkers() const {
    QStringList ids;
    if (!markersList) return ids;
    for (QTreeWidgetItem* item : markersList->selectedItems()) {
        const QString id = item->data(0, Qt::UserRole).toString();
        if (!id.isEmpty()) ids << id;
    }
    return ids;
}

void MainWindow::refreshMarkersPanel() {
    if (!markersList) return;
    const auto& markers = Project::instance().getMarkers();
    const double fps = 1.0 / frameDuration();
    const QString search = markersSearch ? markersSearch->text().trimmed() : QString();
    const QString colorFilter = markersColorFilter ? markersColorFilter->currentData().toString() : QStringLiteral("*");
    QString signature = QString("%1|%2|%3|%4").arg(timecodeFormat).arg(fps, 0, 'g', 8).arg(search, colorFilter);
    for (const auto& marker : markers) {
        signature += QString("|%1,%2,%3,%4,%5,%6").arg(QString::fromStdString(marker.id)).arg(marker.time, 0, 'g', 12)
                         .arg(marker.duration, 0, 'g', 12).arg(QString::fromStdString(marker.name),
                              QString::fromStdString(marker.color), QString::fromStdString(marker.comment));
    }
    if (signature == markersShownSignature) return;
    markersShownSignature = signature;

    const QStringList selected = selectedPanelMarkers();
    const QSignalBlocker block(markersList);
    markersList->clear();
    int shown = 0;
    for (const auto& marker : markers) {
        const QString color = QString::fromStdString(Labels::normalized(marker.color));
        if (colorFilter != QStringLiteral("*") && color.compare(colorFilter, Qt::CaseInsensitive) != 0) continue;
        const QString name = QString::fromStdString(marker.name);
        const QString comment = QString::fromStdString(marker.comment);
        if (!search.isEmpty() && !name.contains(search, Qt::CaseInsensitive) && !comment.contains(search, Qt::CaseInsensitive)) {
            continue;
        }
        auto* item = new QTreeWidgetItem(markersList);
        item->setIcon(0, LabelUi::swatch(LabelUi::color(marker.color, Labels::kDefaultMarker)));
        item->setText(0, name.isEmpty() ? QStringLiteral("(unnamed)") : name);
        item->setToolTip(0, name);
        item->setText(1, Timecode::format(marker.time, fps, timecodeFormat));
        if (marker.duration > 0.0) {
            item->setText(2, Timecode::format(marker.time + marker.duration, fps, timecodeFormat));
            item->setText(3, Timecode::format(marker.duration, fps, timecodeFormat));
        }
        item->setText(4, comment.section('\n', 0, 0));
        if (!comment.isEmpty()) item->setToolTip(4, comment);
        item->setData(0, Qt::UserRole, QString::fromStdString(marker.id));
        if (selected.contains(QString::fromStdString(marker.id))) item->setSelected(true);
        ++shown;
    }
    if (shown == 0) {
        // empty state: what to do (or why nothing matches)
        auto* hint = new QTreeWidgetItem(markersList);
        const QString key = ShortcutManager::instance().displayText("marker.add");
        const QString emptyHint = key.isEmpty() ? tr("No markers yet. Choose Markers > Add Marker.")
                                                : tr("No markers yet. Press %1 at the playhead.").arg(key);
        hint->setText(0, markers.empty() ? emptyHint : tr("No markers match. Clear the filters."));
        hint->setToolTip(0, hint->text(0));
        hint->setFlags(Qt::NoItemFlags);
        hint->setFirstColumnSpanned(true);
    }
    for (int column = 0; column < 4; ++column) markersList->resizeColumnToContents(column);
    markersList->setColumnWidth(0, std::min(240, markersList->columnWidth(0)));
}

void MainWindow::deleteMarkers(const QStringList& markerIds) {
    if (markerIds.isEmpty()) return;
    auto& markers = Project::instance().getMarkers();
    std::set<std::string> doomed;
    for (const QString& id : markerIds) doomed.insert(id.toStdString());
    const auto before = markers.size();
    if (std::none_of(markers.begin(), markers.end(), [&doomed](const TimelineMarker& m) { return doomed.count(m.id) > 0; })) return;
    AppState::instance().pushUndoState(doomed.size() == 1 ? QString("Delete marker") : QString("Delete %1 markers").arg(doomed.size()));
    markers.erase(std::remove_if(markers.begin(), markers.end(), [&doomed](const TimelineMarker& m) { return doomed.count(m.id) > 0; }),
                  markers.end());
    if (timelinePanel) {
        if (doomed.count(timelinePanel->selectedMarker())) timelinePanel->setSelectedMarker(std::string());
        timelinePanel->update();
    }
    const auto removed = before - markers.size();
    statusBar()->showMessage(QString("Deleted %1 marker%2. Undo restores %3.").arg(removed).arg(removed == 1 ? "" : "s")
                                 .arg(removed == 1 ? "it" : "them"), 3000);
    refreshMarkersPanel();
}

void MainWindow::stepHistory(int steps) {
    if (steps == 0) return;
    if (audioMixerPanel) audioMixerPanel->finishGesture(); // a pending wheel gesture ends first
    auto& state = AppState::instance();
    QString last;
    int done = 0;
    for (int i = 0; i < std::abs(steps); ++i) {
        const QStringList names = steps < 0 ? state.undoStepNames() : state.redoStepNames();
        const QString name = names.isEmpty() ? QString() : (steps < 0 ? names.last() : names.first());
        if (!(steps < 0 ? state.undo() : state.redo())) break;
        last = name;
        ++done;
    }
    if (done == 0) return;
    syncSelectionAfterModelChange();
    updateTransitionStatusLabels();
    refreshTrackList();
    refreshActiveEffectsList();
    refreshInspectorForSelectedEffect();
    refreshProjectPanel();
    if (timelinePanel) {
        timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
        timelinePanel->update();
    }
    onTimelineScrubbed(currentPlayhead);
    statusBar()->showMessage(done == 1 ? QString("%1: %2").arg(steps < 0 ? "Undo" : "Redo", last)
                                       : QString("%1 %2 steps.").arg(steps < 0 ? "Undid" : "Redid").arg(done), 2500);
    updateStatusBar();
}

void MainWindow::shuttle(int direction) {
    if (direction == 0) {
        if (isPlaying) togglePlayback();
        return;
    }
    double rate = direction;
    if (isPlaying && (shuttleRate > 0.0) == (direction > 0)) rate = std::clamp(shuttleRate * 2.0, -8.0, 8.0);
    setPlaybackRate(rate);
}

void MainWindow::setPlaybackRate(double rate) {
    if (isPlaying) togglePlayback(); // stops (and resets the rate)
    shuttleRate = rate;
    togglePlayback();
    if (std::abs(rate - 1.0) > 1e-9) {
        statusBar()->showMessage(QString("Shuttle %1 %2x (no sound)").arg(rate < 0.0 ? "backward" : "forward")
                                     .arg(std::abs(rate), 0, 'g', 3), 2500);
    }
}

void MainWindow::setThumbnailMode(int mode) {
    mode = std::clamp(mode, 0, 3);
    QSettings().setValue("Timeline/Thumbnails", mode);
    if (timelinePanel) timelinePanel->setThumbnailMode(static_cast<Timeline::Thumbnails>(mode));
}
