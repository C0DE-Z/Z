#include "editor_harness.h"

#include "core/appstate.h"
#include "engine/generators.h"
#include "engine/glwidget.h"
#include "engine/thumbnailcache.h"
#include "ui/components/timeline.h"
#include "ui/components/motionpanel.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QToolButton>
#include <QWindow>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include <cmath>
#include <cstdio>

namespace {
class CutSession {
public:
    CutSession(EditorHarness& editor, const QString& root) : h(editor), folder(root) {}

    void check(bool ok, const char* message) {
        if (ok) return;
        std::printf("[FAIL] Continuity: %s\n", message);
        ++failures;
    }

    bool open(const QString& name, std::vector<TimelineTrack> tracks, double fps = 30.0) {
        auto fixture = Project::instance();
        fixture.clear();
        fixture.sequence() = {640, 360, fps};
        fixture.getTracks() = std::move(tracks);
        const auto path = folder + "/" + name + ".json";
        const bool ready = fixture.save(path.toStdString()) && h.openProject(path);
        check(ready, "open a private project");
        h.pump(60);
        return ready;
    }

    void press(Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::ControlModifier) {
        h.timeline()->setFocus();
        QTest::keyClick(h.timeline(), key, modifiers);
        h.pump(35);
    }

    using Frame = std::vector<uint8_t>;
    Frame pictureAt(double time) {
        Frame rgba;
        const auto error = h.prepareExport(time, QSize(320, 180));
        if (!error.isEmpty()) std::printf("[FRAME] %.6f s: %s\n", time, qPrintable(error));
        check(error.isEmpty() && h.gl()->renderExportFrame(320, 180, rgba) && rgba.size() == 320 * 180 * 4,
              "render at an exact sequence time");
        return rgba;
    }

    std::vector<Frame> pictures() {
        std::vector<Frame> samples;
        for (const double time : {0.75, 1.5, 2.25, 3.5, 4.25, 5.5}) samples.push_back(pictureAt(time));
        return samples;
    }

    void checkReverse(TimelineTrack row) {
        if (!open("frame-order", {row})) return;
        const std::vector<int> indices{0, 1, 29, 30, 59, 60, 89, 90, 91, 120, 178, 179};
        std::vector<Frame> expected;
        for (const int index : indices) expected.push_back(pictureAt((179 - index) / 30.0));
        check(expected.front() != expected.back(), "reference frames are distinguishable");
        row.clips[0].speed.reverse = true;
        if (!open("reverse-frame-order", {row})) return;
        h.scrub(0.0);
        check(h.waitUntil([&] { return !h.pendingPreview() && h.activeClipId() == "picture" &&
                                      h.gl()->getLastFrameWidth() > 0; }, 3000), "reverse opens on a visible frame");
        size_t different = 0;
        size_t wrongPreview = 0;
        for (size_t i = 0; i < indices.size(); ++i) {
            const double time = indices[i] / 30.0;
            h.scrub(time);
            const bool ready = h.waitUntil([&] { return !h.pendingPreview(); }, 3000);
            h.gl()->renderFrameNow();
            const double shown = h.gl()->displayedSourceTimestamp();
            if (!ready || !std::isfinite(shown) || std::abs(shown - (179 - indices[i]) / 30.0) > 1e-6) ++wrongPreview;
            if (pictureAt(time) != expected[i]) ++different;
        }
        std::printf("[REVERSE] %zu/%zu different frames, %zu wrong preview timestamps\n", different, indices.size(), wrongPreview);
        check(!wrongPreview, "backward preview and export sample the same side of each frame boundary");
        check(!different, "reverse starts inside the source out-point and reaches the first frame");
        h.selectClip(0, 0);
        h.scrub(3.0);
        h.editCommand("insert_frame_hold");
        const auto& clips = Project::instance().getTracks().front().clips;
        check(clips.size() == 3 && clips[1].speed.hold, "a still is inserted between both moving pieces");
        const auto held = expected[7]; // sequence frame 90
        check(pictureAt(3.0) == held && pictureAt(4.5) == held && pictureAt(5.0) == held,
              "the inserted hold shows the selected picture, with the same frame on resume");
        const auto path = folder + "/reverse-hold.json";
        check(h.saveProjectTo(path) && h.openProject(path) && pictureAt(3.75) == held && pictureAt(5.0) == held,
              "reopening a hold keeps the exact frame and the correct side of its boundary");
        h.markSaved();
    }

    void checkCuts(const QString& name, TimelineTrack row) {
        if (!open(name, {std::move(row)})) return;
        const auto original = Project::instance().toJson();
        const auto expected = pictures();
        check(expected.front() != expected[3], "the reference picture changes over time");
        h.selectClip(0, 0);
        for (const double time : {1.5, 4.0}) {
            h.scrub(time);
            press(Qt::Key_K);
        }
        const auto& tracks = Project::instance().getTracks();
        if (tracks.size() != 1 || tracks[0].clips.size() != 3) {
            check(false, "two keyboard cuts produce three pieces");
            return;
        }
        const auto edited = Project::instance().toJson();
        const auto cut = pictures();
        press(Qt::Key_Z);
        press(Qt::Key_Z);
        check(Project::instance().toJson() == original, "two undos restore the intact animation");
        press(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        press(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        check(Project::instance().toJson() == edited, "two redos restore both cuts");
        const QString path = folder + "/" + name + "-cuts.json";
        check(h.saveProjectTo(path) && h.openProject(path), "save and reopen animated cuts");
        const auto reopened = pictures();
        int changed = 0;
        for (size_t i = 0; i < expected.size(); ++i) {
            if (cut[i] != expected[i] || reopened[i] != expected[i]) ++changed;
        }
        std::printf("[CONTINUITY] %s: %d/%zu mismatched samples after cuts or reopen\n", qPrintable(name), changed, expected.size());
        check(changed == 0, "the pictures on both sides of each cut match the uncut export");
    }

    int thumbnailLevel(const ProjectClip& clip) {
        auto* timeline = h.timeline();
        const QRect rect = timeline->clipRect(0, clip);
        // Sample the right half of the wipe, clear of the numeral, lines and badge.
        const QImage frame = timeline->grab().toImage();
        const auto scale = frame.devicePixelRatio();
        const QRect patch(qRound((rect.left() + 70) * scale), qRound((rect.bottom() - 11) * scale), 6, 6);
        if (!frame.rect().contains(patch) || rect.width() < 80) {
            check(false, "the thumbnail patch fits inside the clip");
            return -1;
        }
        int total = 0;
        for (int y = patch.top(); y <= patch.bottom(); ++y) {
            for (int x = patch.left(); x <= patch.right(); ++x) total += qGray(frame.pixel(x, y));
        }
        return total / (patch.width() * patch.height());
    }

    void checkShotBoundary(TimelineTrack row, const QString& flash) {
        // The flash starts at frame 60. The two clips share the same source
        // boundary but should show opposite sides of it.
        row.height = 76;
        auto reverse = row.clips.front();
        reverse.filePath = flash.toStdString();
        reverse.sourceDuration = 2.0;
        reverse.speed.reverse = true;
        auto forward = reverse;
        forward.id = "flash";
        forward.sourceStart = forward.timelineStart = 2.0;
        forward.speed.reverse = false;
        row.clips = {reverse, forward};
        if (!open("thumbnail-boundary", {row})) return;
        auto* timeline = h.timeline();
        const auto mode = timeline->thumbnailMode();
        timeline->setThumbnailMode(Timeline::Thumbnails::Head);
        timeline->clearSelection();
        h.scrub(1.0);
        timeline->fitSequence();
        h.pump(70);
        timeline->repaint();
        check(ThumbnailCache::instance().waitIdle(5000), "both heads finish decoding");
        h.pump(50);
        const int dark = thumbnailLevel(reverse);
        const int light = thumbnailLevel(forward);
        std::printf("[THUMBNAILS] reverse and forward heads at 2 s: levels %d, %d\n", dark, light);
        check(dark >= 0 && dark < 35 && light > 220, "the reversed thumbnail cannot show the following flash");
        timeline->setThumbnailMode(mode);
        h.markSaved();
    }

    void checkLeaderHold(TimelineTrack row) {
        row.height = 76;
        if (!open("leader-hold", {row})) return;
        const auto expected = pictureAt(2.5);
        h.selectClip(0, 0);
        h.scrub(2.5);
        h.editCommand("insert_frame_hold");
        h.pump(50);
        check(pictureAt(2.5) == expected && pictureAt(4.25) == expected && pictureAt(4.5) == expected,
              "the leader pauses and resumes at the original number");
        const QString path = folder + "/leader-frozen.json";
        if (!h.saveProjectTo(path) || !h.openProject(path)) {
            check(false, "reopen the frozen leader");
            return;
        }
        check(pictureAt(3.0) == expected && pictureAt(4.5) == expected && pictureAt(5.0) != expected,
              "the leader restarts motion only after the hold after reopen");
        auto* timeline = h.timeline();
        const auto mode = timeline->thumbnailMode();
        timeline->setThumbnailMode(Timeline::Thumbnails::Head);
        timeline->clearSelection();
        h.scrub(1.0);
        timeline->fitSequence();
        h.pump(70);
        const auto& clips = Project::instance().getTracks().front().clips;
        check(clips.size() == 3, "inserted a leader hold and kept both sides");
        if (clips.size() == 3) {
            const int first = thumbnailLevel(clips[0]);
            const int frozen = thumbnailLevel(clips[1]);
            const int resumed = thumbnailLevel(clips[2]);
            std::printf("[THUMBNAILS] leader at start, hold and resume: levels %d, %d, %d\n", first, frozen, resumed);
            check(frozen > first + 20 && std::abs(frozen - resumed) <= 2,
                  "the held and resumed thumbnails show the same later phase, not the start");
        }
        timeline->setThumbnailMode(mode);
        h.markSaved();
    }

    void checkNavigation(TimelineTrack row) {
        auto& c = row.clips[0];
        c.speed.reverse = true;
        auto& x = c.transform.curves[ClipTransform::PositionX];
        for (double t : {1.0, 3.0, 5.0}) x.insertKeyframe(t, 0.5);
        if (!open("reverse-motion", {row})) return;
        if (!h.effectControlsDock()) {
            check(false, "effect controls dock present");
            return;
        }
        h.effectControlsDock()->show();
        h.effectControlsDock()->raise();
        h.selectClip(0, 0);
        auto* back = h.window().findChild<QToolButton*>("motionPrev_positionX");
        auto* next = h.window().findChild<QToolButton*>("motionNext_positionX");
        if (!back || !next) {
            check(false, "motion navigation controls present");
            return;
        }
        h.scrub(2.0);
        h.refreshMotionPanel();
        const auto* panel = h.motionPanel();
        check(panel && panel->lanePoint(ClipTransform::PositionX, 5.0).x() < panel->lanePoint(ClipTransform::PositionX, 1.0).x(),
              "reversed keys run left to right in playback order");
        next->click();
        check(std::abs(h.playhead() - 3.0) < 1e-6, "Next jumps forward in the sequence on reversed footage");
        h.scrub(2.0);
        h.refreshMotionPanel();
        back->click();
        check(std::abs(h.playhead() - 1.0) < 1e-6, "Previous jumps back in the sequence on reversed footage");
        h.scrub(4.0);
        press(Qt::Key_K);
        h.selectClip(0, 0);
        h.scrub(3.5);
        h.refreshMotionPanel();
        const auto& pieces = Project::instance().getTracks().front().clips;
        check(pieces.size() == 2, "the reversed clip was split");
        next->click();
        check(!next->isEnabled() && back->isEnabled() && std::abs(h.playhead() - 3.5) < 1e-6,
              "navigation stops at the cut, not in another clip");
        h.markSaved();
    }

    struct SpeedDialog {
        bool shown = false;
        bool linkOptions = false;
        bool keepPitch = false;
    };

    SpeedDialog changeSpeed(double rate, int audioMode = -1) {
        SpeedDialog result;
        h.setDialogHandler([&](QWidget* widget) {
            auto* dialog = qobject_cast<QDialog*>(widget);
            if (!dialog || !dialog->windowTitle().startsWith("Clip Speed / Duration")) return false;
            for (auto* speed : dialog->findChildren<QDoubleSpinBox*>()) {
                if (!speed->suffix().contains(QChar(0x00D7))) continue;
                speed->setValue(rate);
                result.shown = true;
            }
            for (auto* combo : dialog->findChildren<QComboBox*>()) {
                if (!combo->itemText(0).contains("pitch", Qt::CaseInsensitive)) continue;
                result.linkOptions = combo->findData(3) >= 0;
                result.keepPitch = combo->currentData().toInt() == 1;
                if (audioMode >= 0 && combo->findData(audioMode) >= 0) combo->setCurrentIndex(combo->findData(audioMode));
            }
            dialog->accept();
            return true;
        });
        h.editCommand("speed");
        h.setDialogHandler({});
        h.window().activateWindow();
        check(h.waitUntil([&] { return h.window().isActiveWindow(); }, 1500), "editor regains focus after speed dialog");
        return result;
    }

    void checkSpeedSafety(TimelineTrack picture) {
        auto& v = picture.clips.front();
        v.sourceDuration = 2.0;
        auto audio = picture;
        audio.type = TimelineTrackType::Audio;
        audio.id = 2;
        audio.name = "Sound";
        auto& a = audio.clips.front();
        a.id = "music";
        a.preservePitch = true;
        if (!open("speed-independent", {picture, audio})) return;
        h.timeline()->setSelection({v.id, a.id}, v.id);
        const auto independent = changeSpeed(2.0);
        const auto& tracks = Project::instance().getTracks();
        check(independent.shown && !independent.linkOptions && independent.keepPitch,
              "separately selected music has its own pitch setting, no misleading unlink option");
        check(tracks[0].clips[0].sourceDuration == 1.0 && tracks[1].clips[0].sourceDuration == 1.0 &&
              tracks[1].clips[0].preservePitch, "retiming independent music preserves its pitch choice");
        h.markSaved();

        v.linkId = a.linkId = "locked-partner";
        audio.locked = true;
        if (!open("speed-locked-partner", {picture, audio})) return;
        h.timeline()->setSelection({v.id}, v.id);
        const auto before = Project::instance().toJson();
        const int history = AppState::instance().undoStackSize();
        changeSpeed(2.0, 3);
        check(Project::instance().toJson() == before && AppState::instance().undoStackSize() == history,
              "speed dialog cannot unlink a locked partner or write partial history");
        h.markSaved();

        if (!open("unlink-locked", {picture, audio})) return;
        h.timeline()->setSelection({v.id}, v.id);
        const auto locked = Project::instance().toJson();
        const auto revision = AppState::instance().undoStackSize();
        h.editCommand("unlink");
        check(Project::instance().toJson() == locked && AppState::instance().undoStackSize() == revision,
              "direct Unlink also respects a locked partner outside the selection");
        h.markSaved();

        if (!open("speed-ramp-locked", {picture, audio})) return;
        const auto saved = Project::instance().toJson();
        h.timeline()->speedEditStarted("picture");
        h.timeline()->speedEditRequested("picture", ClipSpeed{2.0});
        h.timeline()->speedEditFinished();
        check(Project::instance().toJson() == saved && AppState::instance().undoStackSize() == 0,
              "a rejected speed ramp leaves no undo step");
        h.markSaved();

        v.linkId.clear();
        v.speed.hold = true;
        v.sourceStart = 1.0;
        if (!open("speed-hold", {picture})) return;
        h.timeline()->setSelection({v.id}, v.id);
        const auto frozen = Project::instance().toJson();
        changeSpeed(1.0);
        check(Project::instance().toJson() == frozen && AppState::instance().undoStackSize() == 0,
              "accepting a speed edit cannot silently unfreeze a frame hold");
        h.markSaved();
    }

    void checkFrameLimit(TimelineTrack row) {
        auto& v = row.clips[0];
        for (const int fps : {24, 60}) {
            const double frame = 1.0 / fps;
            v.sourceDuration = 2.0 * frame;
            if (!open(QString("frame-limit-%1").arg(fps), {row}, fps)) return;
            auto* timeline = h.timeline();
            timeline->setSelection({v.id}, v.id);
            const auto before = Project::instance().toJson();
            const auto edit = changeSpeed(fps == 60 ? 2.0 : 2.25);
            check(edit.shown, "speed dialog opens on a two-frame edit");
            const auto duration = [] { return Project::instance().getTracks()[0].clips[0].sourceDuration; };
            const double changed = duration();
            if (fps == 60) {
                check(std::abs(changed - frame) < 1e-8, "60 fps permits a one-frame speed edit");
            } else {
                check(Project::instance().toJson() == before && AppState::instance().undoStackSize() == 0,
                      "24 fps refuses an edit shorter than one frame without changing history");
            }
            if (Project::instance().toJson() != before) press(Qt::Key_Z);
            timeline->trimStarted(QString::fromStdString(v.id), false, Timeline::TrimNormal);
            timeline->trimRequested(-1.0);
            timeline->trimFinished();
            std::printf("[FRAME LIMIT] %d fps, speed %.9f s, trim %.9f s\n", fps, changed, duration());
            check(std::abs(duration() - frame) < 1e-8, "trim stops at one sequence frame");
            h.markSaved();
        }
    }

    void checkRipple(TimelineTrack row) {
        const auto source = row.clips.front();
        row.clips.clear();
        for (const auto* id : {"first", "second", "last"}) {
            auto c = source;
            c.id = id;
            c.timelineStart = c.sourceStart = 2.0 * row.clips.size();
            c.sourceDuration = 2.0;
            row.clips.push_back(c);
        }
        if (!open("speed-batch", {row})) return;
        const auto before = Project::instance().toJson();
        h.timeline()->setSelection({"first", "second"}, "first");
        const auto applied = changeSpeed(0.5);
        const auto& clips = Project::instance().getTracks().front().clips;
        check(applied.shown && clips.size() == 3 && clips[0].sourceDuration == 4.0 && clips[1].timelineStart == 4.0 &&
              clips[1].sourceDuration == 4.0 && clips[2].timelineStart == 8.0, "batch speed dialog keeps the three edits adjacent");
        auto& history = AppState::instance();
        QSignalSpy undo(h.undo(), &QAction::triggered);
        QSignalSpy restored(&history, &AppState::stateRestored);
        check(history.undoStackSize() == 1 && h.undo()->isEnabled(), "batch speed change records exactly one step");
        const auto active = QGuiApplication::focusWindow();
        const bool qtActive = QApplication::activeWindow() == &h.window();
        const bool focusWindow = active == h.window().windowHandle();
        const bool modal = QApplication::activeModalWidget() != nullptr;
        press(Qt::Key_Z);
        const auto projectAfterUndo = Project::instance().toJson();
        if (projectAfterUndo != before || undo.size() != 1 || restored.size() != 1 || !focusWindow) {
            QStringList different;
            for (const auto& name : before.keys()) {
                if (before.value(name) != projectAfterUndo.value(name)) different << name;
            }
            std::printf("[UNDO] active=%d focusWindow=%d modal=%d key=%s triggers=%d restored=%d history=%d/%d changed=%s\n",
                        qtActive, focusWindow, modal, qPrintable(h.undo()->shortcut().toString()), int(undo.size()),
                        int(restored.size()), history.undoStackSize(), history.redoStackSize(), qPrintable(different.join(",")));
        }
        check(undo.size() == 1 && restored.size() == 1, "Ctrl+Z dispatches one Undo after the speed dialog");
        check(projectAfterUndo == before, "one undo reverses a batch speed change");
        h.markSaved();
    }

    int failures = 0;
private:
    EditorHarness& h;
    QString folder;
};
} // namespace

int testCutContinuity(EditorHarness& h, const QString& dir, const QString& source, const QString& flash) {
    CutSession test(h, dir);
    h.editWorkspace();
    h.window().activateWindow();
    test.check(h.waitUntil([&] { return h.window().isActiveWindow(); }, 1500), "active editor for shortcut events");
    TimelineTrack row;
    row.id = 1;
    row.name = "Video 1";
    ProjectClip c;
    c.id = c.name = c.mediaId = "picture";
    c.sourceDuration = 6.0;
    c.filePath = source.toStdString();
    c.useClipEffects = true;
    row.clips = {c};
    for (int i = 0; i < 16; ++i) test.checkRipple(row);
    test.checkSpeedSafety(row);
    test.checkFrameLimit(row);
    test.checkNavigation(row);
    test.checkReverse(row);
    test.checkShotBoundary(row, flash);
    auto& opacity = row.clips.front().transform.curves[ClipTransform::Opacity];
    opacity.insertKeyframe(0.0, 10.0, InterpolationMode::Bezier);
    opacity.insertKeyframe(6.0, 95.0);
    test.checkCuts("opacity", row);
    c.filePath.clear();
    c.generator = Generators::kCountdown;
    c.generatorSettings = Generators::defaultSettings(c.generator);
    row.clips = {c};
    test.checkCuts("countdown", row);
    test.checkLeaderHold(row);
    c.generator = Generators::kText;
    c.generatorSettings = Generators::defaultSettings(c.generator);
    c.generatorSettings["text"] = "End credits";
    for (const auto* style : {"roll", "crawl"}) {
        c.generatorSettings["animation"] = style;
        row.clips = {c};
        test.checkCuts(style, row);
    }
    h.markSaved();
    return test.failures;
}
