#include "editor_harness.h"

#include "core/shortcutmanager.h"
#include "ui/components/timeline.h"

#include <QAction>
#include <QApplication>
#include <QFile>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QToolButton>
#include <QtTest/QTest>
#include <cmath>
#include <cstdio>

int testCutShortcuts(EditorHarness& h, const QString& dir) {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        if (!ok) {
            ++failures;
            std::printf("[FAIL] Keyboard: %s\n", what);
        }
    };
    auto& keys = ShortcutManager::instance();
    auto& window = h.window();
    auto* timeline = h.timeline();
    auto* razor = window.findChild<QToolButton*>("razorToolButton");
    auto* split = window.findChild<QToolButton*>("splitAtPlayhead");
    if (!razor || !split) {
        std::printf("[FAIL] Missing timeline actions\n");
        return 1;
    }
    h.editWorkspace();
    h.pump(100);
    window.activateWindow();
    timeline->setFocus();
    check(h.waitUntil([&] { return window.isActiveWindow(); }, 1500), "Qt activates the editor for window shortcuts");
    auto press = [&](Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        QTest::keyClick(timeline, key, modifiers);
        h.pump(25);
    };
    QSettings settings;
    settings.beginGroup("Shortcuts");
    QVariantMap original;
    for (const auto& id : settings.childKeys()) original[id] = settings.value(id);
    auto load = [&](const QVariantMap& entries) {
        settings.remove("");
        for (auto it = entries.cbegin(); it != entries.cend(); ++it) settings.setValue(it.key(), it.value());
        settings.sync();
        keys.loadFromSettings();
    };
    load({});
    struct ToolKey {
        const char* name;
        Timeline::Tool tool;
        Qt::Key key;
        Qt::KeyboardModifiers modifiers = Qt::NoModifier;
    };
    const ToolKey tools[] = {
        {"razor", Timeline::Tool::Razor, Qt::Key_C},
        {"ripple", Timeline::Tool::Ripple, Qt::Key_B},
        {"rolling", Timeline::Tool::Rolling, Qt::Key_N},
        {"slip", Timeline::Tool::Slip, Qt::Key_Y},
        {"slide", Timeline::Tool::Slide, Qt::Key_U},
        {"rateStretch", Timeline::Tool::RateStretch, Qt::Key_R},
        {"trackSelectForward", Timeline::Tool::TrackSelectForward, Qt::Key_A},
        {"trackSelectBackward", Timeline::Tool::TrackSelectBackward, Qt::Key_A, Qt::ShiftModifier},
        {"hand", Timeline::Tool::Hand, Qt::Key_H},
        {"zoom", Timeline::Tool::Zoom, Qt::Key_Z},
        {"selection", Timeline::Tool::Selection, Qt::Key_V},
    };
    for (const auto& item : tools) {
        auto* button = window.findChild<QToolButton*>(QString::fromLatin1(item.name) + "ToolButton");
        press(item.key, item.modifiers);
        check(button && button->isChecked() && timeline->tool() == item.tool, item.name);
        if (!button) continue;
        press(item.tool == Timeline::Tool::Selection ? Qt::Key_C : Qt::Key_V);
        check(!button->isChecked(), "previous tool deselects");
        h.click(button, button->rect().center());
        check(button->isChecked() && timeline->tool() == item.tool && !button->icon().isNull() &&
              !button->accessibleName().isEmpty() && !button->toolTip().isEmpty(), item.name);
    }
    timeline->setFocus();
    const auto& tracks = Project::instance().getTracks();
    const auto paired = [&](int count) {
        return tracks.size() == 2 && int(tracks.front().clips.size()) == count && int(tracks.back().clips.size()) == count;
    };
    h.selectClip(0, 0);
    h.scrub(2.0);
    press(Qt::Key_C);
    check(razor->isChecked() && timeline->tool() == Timeline::Tool::Razor && paired(1),
          "default C selects Razor, not a destructive edit");
    press(Qt::Key_V);
    check(timeline->tool() == Timeline::Tool::Selection, "V returns to Selection");
    press(Qt::Key_K, Qt::ControlModifier);
    check(paired(2), "Ctrl+K dispatches Split on linked footage");
    if (paired(2)) press(Qt::Key_Z, Qt::ControlModifier);
    check(paired(1), "Ctrl+Z undoes both cuts");
    press(Qt::Key_C);
    h.click(timeline, h.clipPoint(0, 0, 3.0));
    check(paired(2), "C then click with Razor splits both linked clips");
    if (paired(2)) press(Qt::Key_Z, Qt::ControlModifier);
    press(Qt::Key_V);
    if (auto* links = window.findChild<QToolButton*>("linkedSelectionButton")) {
        if (timeline->linkedSelection()) links->click();
        timeline->clearSelection();
        h.click(timeline, h.clipPoint(0, 0, 1.0));
        h.scrub(2.0);
        check(!timeline->linkedSelection() && timeline->selectedClips().size() == 1, "solo video selected");
        press(Qt::Key_K, Qt::ControlModifier);
        check(tracks.front().clips.size() == 2 && tracks.back().clips.size() == 1,
              "keyboard Split respects Linked Selection off");
        if (tracks.front().clips.size() == 2) press(Qt::Key_Z, Qt::ControlModifier);
        if (!timeline->linkedSelection()) links->click();
    } else {
        check(false, "linked selection control exists");
    }
    load({{"edit.cut_clip", "C"}});
    std::printf("[KEYS] Legacy profile: Split=%s Razor=%s conflicts=%d active=%d\n",
                qPrintable(keys.displayText("edit.cut_clip")), qPrintable(keys.displayText("tool.razor")),
                int(keys.conflicts().size()), window.isActiveWindow());
    check(keys.conflicts().isEmpty(), "an older Split=C setting must not collide with Razor");
    check(split->toolTip().contains("(C)") && razor->defaultAction()->shortcut() == QKeySequence("Ctrl+K"),
          "a displaced Razor uses the free Split default and the buttons reflect the swap");
    check(!settings.contains("tool.razor"), "loading preferences does not write to them");
    h.selectClip(0, 0);
    h.scrub(2.0);
    if (auto* search = window.findChild<QLineEdit*>("mediaSearch")) {
        search->clear();
        search->setFocus();
        QTest::keyClick(search, Qt::Key_C);
        check(search->text().compare("c", Qt::CaseInsensitive) == 0 && paired(1), "typing C filters media without cutting");
        search->clear();
        timeline->setFocus();
    } else {
        check(false, "media search exists");
    }
    press(Qt::Key_C);
    check(paired(2), "saved C splits video and audio at the playhead");
    if (paired(2)) {
        press(Qt::Key_C);
        check(paired(2), "a second press at the cut is a no-op");
        press(Qt::Key_Z, Qt::ControlModifier);
        check(paired(1), "only one undo step for a valid split");
        press(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        check(paired(2), "redo restores both clips");
    }
    if (paired(2)) {
        const auto& video = tracks.front().clips.back();
        const auto& audio = tracks.back().clips.back();
        check(std::abs(video.timelineStart - 2.0) < 1e-6 && video.timelineStart == audio.timelineStart &&
              !video.linkId.empty() && video.linkId == audio.linkId, "frame and link alignment across the cut");
        check(h.saveProjectTo(dir + "/split.json") && h.openProject(dir + "/split.json") && paired(2),
              "reopen a keyboard edit");
    }
    load({{"edit.cut_clip", "C"}, {"tool.razor", "C"}, {"view.snap", "Ctrl+K"}});
    check(keys.conflicts().isEmpty() && keys.getShortcut("tool.razor").isEmpty() &&
          keys.getShortcut("view.snap") == QKeySequence("Ctrl+K"), "never steal an occupied fallback");
    load({{"edit.cut_clip", "C"}, {"tool.razor", ""}});
    check(keys.getShortcut("tool.razor").isEmpty(), "preserve a deliberately unbound Razor");
    load({{"edit.cut_clip", "C"}, {"tool.razor", "Shift+B"}});
    check(keys.getShortcut("tool.razor") == QKeySequence("Shift+B"), "preserve a custom Razor");
    auto* loop = window.findChild<QPushButton*>("loopPlayback");
    if (loop) {
        const bool wasLooping = loop->isChecked();
        const auto end = Project::instance().getDuration();
        check(std::abs(end - 6.0) < 1e-6, "six-second preview fixture");
        h.setMarks(-1.0, -1.0);
        loop->setChecked(false);
        h.scrub(end - 0.12);
        press(Qt::Key_Space);
        const bool stopped = h.waitUntil([&] { return !h.isPlaying(); }, 1700);
        std::printf("[KEYS] Short sequence: end=%.3f stopped=%d position=%.3f\n", end, stopped, h.playhead());
        check(stopped && std::abs(h.playhead() - end) < 1e-6, "Space stops at the last edit, not the display minimum");
        if (h.isPlaying()) h.togglePlayback();
        h.scrub(end);
        press(Qt::Key_Space);
        check(h.isPlaying() && h.playhead() < 1.0, "Play from the end restarts at the first frame");
        if (h.isPlaying()) h.togglePlayback();
        loop->click();
        h.scrub(end - 0.12);
        press(Qt::Key_Space);
        check(h.waitUntil([&] { return h.isPlaying() && h.playhead() < 1.0; }, 1700),
              "looping a short sequence skips the empty ruler tail");
        if (h.isPlaying()) h.togglePlayback();
        h.setMarks(1.0, 1.5);
        h.scrub(1.4);
        press(Qt::Key_Space);
        check(h.waitUntil([&] { return h.isPlaying() && h.playhead() >= 1.0 && h.playhead() < 1.3; }, 1700),
              "marked range still loops at Out");
        if (h.isPlaying()) h.togglePlayback();
        loop->setChecked(false);
        h.scrub(1.5);
        press(Qt::Key_Space);
        check(h.isPlaying() && h.playhead() >= 1.0 && h.playhead() < 1.5, "Play at Out restarts at In");
        if (h.isPlaying()) h.togglePlayback();
        loop->setChecked(wasLooping);
        h.setMarks(-1.0, -1.0);
    } else {
        check(false, "Loop Playback control exists");
    }
    load(original);
    h.markSaved();
    return failures;
}

QString editDemoByKeyboard(EditorHarness& h, const QString& source, const QString& saveAs) {
    auto& window = h.window();
    auto* timeline = h.timeline();
    const auto& tracks = Project::instance().getTracks();
    const auto pairCount = [&](int n) {
        return tracks.size() == 2 && int(tracks[0].clips.size()) == n && int(tracks[1].clips.size()) == n;
    };
    h.editWorkspace();
    window.activateWindow();
    h.importMedia(source);
    if (!h.waitUntil([&] { return !h.importBusy() && !h.pendingPreview(); }, 20000) || !pairCount(1)) {
        return "import demo video with linked sound: " + h.dialogLog().join(" ");
    }
    if (!h.waitUntil([&] { return window.isActiveWindow(); }, 1500)) return "activate the editor";
    timeline->setFocus();
    timeline->fitSequence();
    QTest::keyClick(timeline, Qt::Key_V);
    h.selectClip(0, 0);
    for (const double time : {2.0, 6.0}) {
        h.scrub(time);
        QTest::keyClick(timeline, Qt::Key_K, Qt::ControlModifier);
        h.pump(50);
    }
    if (!pairCount(3)) return "two consecutive splits using the automatic right-hand selection";
    h.click(timeline, h.clipPoint(0, 1, 1.0));
    QTest::keyClick(timeline, Qt::Key_Delete, Qt::ShiftModifier);
    h.pump(100);
    if (!pairCount(2)) return "ripple-delete the middle of both tracks";
    for (const auto& track : tracks) {
        const auto& tail = track.clips.back();
        if (std::abs(tail.sourceStart - 6.0) > 1e-6 || std::abs(tail.timelineStart - 2.0) > 1e-6) {
            return "align picture and sound after the removed section";
        }
    }
    h.selectClip(0, 1);
    h.scrub(3.0);
    h.applyEffect("invert");
    h.pump(100);
    const auto before = Project::instance().toJson();
    if (!h.saveProjectTo(saveAs) || !h.openProject(saveAs) || Project::instance().toJson() != before) {
        // both sides stay next to the project for a diff
        QFile a(saveAs + ".before.json");
        QFile b(saveAs + ".after.json");
        if (a.open(QIODevice::WriteOnly)) a.write(QJsonDocument(before).toJson());
        if (b.open(QIODevice::WriteOnly)) b.write(QJsonDocument(Project::instance().toJson()).toJson());
        return "save and reopen the cut with its effect";
    }
    h.scrub(0.0);
    timeline->setFocus();
    QTest::keyClick(timeline, Qt::Key_I);
    h.scrub(4.0);
    QTest::keyClick(timeline, Qt::Key_O);
    if (std::abs(h.markInPoint()) > 1e-6 || std::abs(h.markOutPoint() - 4.0) > 1e-6) return "mark 4 s for export";
    return {};
}
