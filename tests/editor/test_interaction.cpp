#include "editor_harness.h"
#include "core/appstate.h"
#include "core/shortcutmanager.h"
#include "ui/preferencesdialog.h"
#include "ui/thememanager.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QInputDialog>
#include <QUuid>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QToolButton>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QMenu>
#include <QMessageBox>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QMimeData>
#include <QSettings>
#include <QStatusBar>
#include <QTableWidget>
#include <QTreeWidget>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
class EditorTasks {
public:
    EditorTasks(EditorHarness& h, const QString& first, const QString& second, const QString& bad)
        : h(h), window(h.window()), timeline(h.timeline()), first(first), second(second), bad(bad) {}

    int failures = 0;
    void check(bool condition, const char* description) {
        if (condition) return;
        ++failures;
        std::printf("[FAIL] Interaction: %s\n", description);
    }

    bool drop(QWidget* target, const QStringList& paths, QPoint pos = {}) {
        if (pos.isNull()) pos = target->rect().center();
        QMimeData data;
        QList<QUrl> urls;
        for (const QString& path : paths) urls.append(QUrl::fromLocalFile(path));
        data.setUrls(urls);
        QDragEnterEvent enter(pos, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &enter);
        if (!enter.isAccepted()) return false;
        QDropEvent release(QPointF(pos), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &release);
        return release.isAccepted();
    }

    void settle() {
        check(h.waitUntil([&] { return !h.importBusy() && !h.pendingPreview(); }, 20000), "media and preview settle");
        h.pump(60);
    }

    void pastedSource(const QString& dir) {
        auto* blank = h.action("&New Project");
        const QString subdir = dir + "/same-name";
        const QString other = subdir + "/" + QFileInfo(first).fileName();
        if (!blank || !QDir().mkpath(subdir) || !QFile::copy(second, other)) {
            check(false, "make a second source with the same filename");
            return;
        }
        h.importMedia(first);
        settle();
        h.selectClip(0, 0);
        h.editCommand("copy");
        h.markSaved();
        blank->trigger();
        settle();
        h.importMedia(other);
        settle();
        h.scrub(6.0);
        settle();
        const auto before = project.toJson();
        const auto steps = AppState::instance().undoStackSize();
        h.editCommand("paste");
        check(h.importBusy(), "foreign paste prepares missing sources off the UI thread");
        auto* cancel = window.findChild<QToolButton*>("importProgress");
        if (cancel) cancel->click();
        settle();
        check(project.toJson() == before && AppState::instance().undoStackSize() == steps, "cancelled paste is not an edit");
        h.editCommand("paste");
        settle();
        const auto& selected = timeline->selectedClips();
        const bool ok = project.media().size() == 2 && tracks.size() == 2 && tracks[0].clips.size() == 2 &&
                        tracks[1].clips.size() == 2 && TimelineEdit::isLinkedPair(tracks, selected);
        check(ok && AppState::instance().undoStackSize() == steps + 1, "paste registers media and linked clips in one edit");
        if (ok) {
            const auto& destination = tracks[0].clips.front();
            const auto& pasted = tracks[0].clips.back();
            const auto* item = project.findMedia(pasted.mediaId);
            check(item && item->filePath == first.toStdString() && destination.filePath == other.toStdString() &&
                  destination.mediaId != pasted.mediaId && pasted.mediaId == tracks[1].clips.back().mediaId &&
                  pasted.timelineStart == 6.0, "same filename never reuses the wrong source");
            DecodedVideoFrame a, b;
            auto& engine = VideoEngine::instance();
            check(engine.getFrame(destination.mediaId, 0.5, a) && engine.getFrame(pasted.mediaId, 0.5, b) &&
                  !a.rgbData.empty() && !b.rgbData.empty() && a.rgbData != b.rgbData,
                  "the copied clip plays its own picture");
            const auto pastedState = project.toJson();
            h.undo()->trigger();
            settle();
            check(project.toJson() == before, "undo removes only pasted media");
            h.redoAction()->trigger();
            settle();
            check(project.toJson() == pastedState, "redo restores the foreign clip and its ID remap");
        }
        h.markSaved();
        blank->trigger();
        settle();
    }

    void batchImport() {
        auto* surface = window.findChild<QWidget*>("startSurface");
        auto* bin = window.findChild<MediaPool*>();
        check(surface && bin && tracks.empty(), "begin with the empty editor");
        if (!surface || !bin) return;
        const auto empty = project.toJson();
        h.clearDialogLog();
        const auto before = h.nowNs();
        check(drop(surface, {first, second, first}), "drop three videos at once on monitor");
        const auto returned = h.nowNs();
        check(h.importBusy() && !QApplication::activeModalWidget(), "file preparation does not lock the window");
        settle();
        std::printf("[UX] Three-file monitor drop: 1 gesture, %lld dialog(s), dispatch %.2f ms, settled + 60 ms %.2f ms\n",
                    static_cast<long long>(h.dialogLog().size()), (returned - before) * 1e-6, (h.nowNs() - before) * 1e-6);
        check(h.dialogLog().isEmpty() && tracks.size() == 2 && bin->count() == 2, "one linked pair of rows, two distinct sources");
        if (tracks.size() != 2 || tracks[0].clips.size() != 3 || tracks[1].clips.size() != 3) {
            check(false, "every clip was placed");
            return;
        }
        const auto& clips = tracks[0].clips;
        check(clips[0].mediaId == clips[2].mediaId && clips[1].mediaId != clips[0].mediaId &&
              clips[0].id != clips[2].id && clips[0].linkId != clips[2].linkId, "source reuse, independent clip and link IDs");
        double time = 0;
        for (int i = 0; i < 3; ++i) {
            const auto& a = tracks[1].clips[i];
            const auto& v = clips[i];
            check(!a.linkId.empty() && a.linkId == v.linkId && v.timelineStart == time && a.timelineStart == time,
                  "links and sequential timing");
            time += v.sourceDuration;
        }
        const auto imported = project.toJson();
        h.undo()->trigger();
        settle();
        check(project.toJson() == empty && surface->isVisible(), "one undo restores the blank editor");
        h.redoAction()->trigger();
        settle();
        check(project.toJson() == imported, "one redo restores the batch");
        if (tracks.size() != 2 || tracks[0].clips.empty()) return;
        const auto undoCount = AppState::instance().undoStackSize();
        check(drop(bin, {first, bad, second}), "start mixed corrupt batch in Project");
        settle();
        check(h.dialogLog().join(' ').contains("Import Failed") && project.toJson() == imported &&
              AppState::instance().undoStackSize() == undoCount, "bad middle file leaves no partial import or undo step");
        h.clearDialogLog();
        check(drop(bin, {second, first}), "Project accepts a second batch");
        auto* progress = window.findChild<QToolButton*>("importProgress");
        check(progress && progress->isEnabled(), "import has cancellation feedback");
        if (progress) progress->click();
        settle();
        check(project.toJson() == imported && h.dialogLog().isEmpty(), "cancelled batch is silent and leaves no edit");
        const auto onRow = h.clipPoint(0, 0, 0.8);
        check(drop(timeline, {second}, onRow), "start single-file drop on occupied media");
        settle();
        check(project.toJson() == imported && window.statusBar()->currentMessage().contains("room"),
              "a single external drop does not silently cover existing media");
        check(drop(timeline, {first, second}, onRow), "timeline receives the batch");
        settle();
        check(project.toJson() == imported && window.statusBar()->currentMessage().contains("room"),
              "overlap warning instead of a partially hidden group");
        timeline->zoomFit(900, time + 18);
        const QPoint gap(h.timeX(time + 1), onRow.y());
        check(drop(timeline, {second, first}, gap), "timeline accepts two videos in free space");
        settle();
        check(tracks.size() == 2 && tracks[0].clips.size() == 5 && tracks[1].clips.size() == 5 &&
              std::abs(tracks[0].clips[3].timelineStart - (time + 1)) <= 1.0 / timeline->scale(),
              "timeline drop follows cursor and reuses the free audio row");
        h.undo()->trigger();
        settle();
        check(project.toJson() == imported, "batch drop undo restores exact sequence");
    }

    void capture(QWidget* widget, const QString& name) {
        const QString path = qEnvironmentVariable("Z_UX_SHOTS");
        if (path.isEmpty() || !widget) return;
        h.pump(40);
        check(QDir().mkpath(path) && widget->grab().save(path + "/" + name + ".png"), "save editor screenshot");
    }

    bool command(const QString& term, const QString& expected, bool run) {
        auto* button = window.findChild<QToolButton*>("quickFind");
        if (!button) return false;
        button->click();
        auto* popup = QApplication::activePopupWidget();
        if (!popup) return false;
        auto* input = popup->findChild<QLineEdit*>("commandQuery");
        auto* results = popup->findChild<QTreeWidget*>("commandResults");
        if (!input || !results) {
            popup->close();
            return false;
        }
        const auto start = h.nowNs();
        for (const auto ch : term) input->insert(ch);
        const auto elapsed = h.nowNs() - start;
        const QString name = results->currentItem() ? results->currentItem()->text(0) : "";
        const bool matched = name.contains(expected, Qt::CaseInsensitive);
        if (!matched) std::printf("[UX] %s returned %s\n", qPrintable(term), qPrintable(name));
        if (term == "apply blur") {
            std::printf("[UX] Filter %lld edits, %d matches, %.2f ms total (synchronous filtering only)\n",
                        static_cast<long long>(term.size()), results->topLevelItemCount(), elapsed * 1e-6);
            capture(popup, "commands");
        }
        h.keyPress(input, matched && run ? Qt::Key_Return : Qt::Key_Escape);
        h.pump(45);
        return matched && !QApplication::activePopupWidget();
    }

    void commands() {
        if (tracks.empty() || tracks.front().clips.empty()) return;
        h.selectClip(0, 0);
        h.setMarks(-1, -1);
        h.click(timeline, h.rulerPoint(1.0));
        settle();
        h.clearDialogLog();
        h.setPopupHandler([](QWidget* p) { return p->objectName() == "commandSearch"; });
        const auto before = project.toJson();
        check(command("toggle snapping", "Snap in Timeline", false), "snapping alias");
        check(command("export sequence", "Export Video", false), "sequence export alias");
        check(command("create adjustment layer", "Adjustment Layer", false), "new adjustment alias");
        check(command("add audio track", "Add Audio Track", false), "audio track command");
        check(command("open effect controls", "Effect Controls", true), "reveal controls by name");
        check(command("hotkeys", "Keyboard Shortcuts", false), "shortcut reference by alias");
        check(command("workspace timeline focus", "Timeline Focus", false), "workspace command");
        check(command("apply blur", "Apply", false), "inline effect result");
        check(command("cross dissolve", "Dissolve", false), "transition result");
        check(project.toJson() == before, "search, cancel and focus do not change the edit");
        check(command("apply gaussian blur", "Blur", true), "search dispatches live effect");
        settle();
        const auto& effects = tracks[0].clips[0].effects;
        check(effects.size() == 1 && effects[0].pluginId == "gaussian_blur" && tracks[0].clips[1].effects.empty(),
              "effect applied once, to selected clip");
        check(command("apply gaussian blur", "Blur", true) && effects.size() == 1, "same search edits rather than doubles");
        auto* value = window.findChild<QDoubleSpinBox*>("parameter_blurriness");
        auto* diamond = window.findChild<QPushButton*>("keyToggle_blurriness");
        auto* curve = window.findChild<QWidget*>("keyCurve_blurriness");
        auto* mode = window.findChild<QComboBox*>("keyInterpolation_blurriness");
        check(value && diamond && curve && mode && !value->accessibleName().isEmpty(), "keyboard accessible effect parameter");
        if (value && diamond && curve && mode && !effects.empty() && !effects[0].parameters.empty()) {
            const auto applied = project.toJson();
            check(curve->isHidden() && mode->isHidden() && !diamond->isHidden(), "only relevant keyframe controls on a static effect");
            auto* field = value->findChild<QLineEdit*>();
            if (field) {
                h.doubleClick(field, field->rect().center());
                field->setText("15");
                h.keyPress(value, Qt::Key_Return);
                settle();
            }
            check(field && std::abs(effects[0].parameters.front().currentVal - 15.0) < 1e-6 && h.dialogLog().isEmpty(),
                  "double-click and type a value inline");
            diamond->click();
            settle();
            check(!curve->isHidden() && !mode->isHidden() && mode->isEnabled() && diamond->isChecked(),
                  "animation controls appear after adding first key");
            diamond->click();
            settle();
            check(curve->isHidden() && mode->isHidden() && !diamond->isChecked(), "curve closes after removing final key");
            for (int step = 0; step < 3; ++step) h.undo()->trigger();
            settle();
            check(applied == project.toJson(), "undo inline effect edits restores keyframes and value");
        }
        check(h.dialogLog().isEmpty(), "focus and apply use no dialogs");
        h.undo()->trigger();
        settle();
        check(project.toJson() == before, "one undo restores the original clip");
        check(command("add video track", "Add Video Track", true) && tracks.size() == 3, "add track by name");
        h.undo()->trigger();
        settle();
        check(project.toJson() == before, "add track undo");
        h.setPopupHandler({});
    }

    void context() {
        if (tracks.size() != 2 || tracks[0].clips.size() != 3 || tracks[1].clips.size() != 3) return;
        const auto original = project.toJson();
        h.clearDialogLog();
        auto* motion = h.motionPanel();
        auto* audio = window.findChild<QWidget*>("clipAudioControls");
        auto* summary = window.findChild<QLabel*>("selectionSummary");
        auto* volume = window.findChild<QDoubleSpinBox*>("clipGainDb");
        auto* pan = window.findChild<QDoubleSpinBox*>("clipPan");
        auto* fadeIn = window.findChild<QDoubleSpinBox*>("clipFadeIn");
        auto* fadeOut = window.findChild<QDoubleSpinBox*>("clipFadeOut");
        auto* disclosure = window.findChild<QToolButton*>("trackDisclosure");
        auto* more = window.findChild<QPushButton*>("trackActions");
        auto* group = window.findChild<QPushButton*>("groupClips");
        const bool available = motion && audio && summary && volume && pan && fadeIn && fadeOut && disclosure && more && group;
        check(available, "contextual controls present");
        if (!available) return;
        auto* projectDock = window.findChild<QDockWidget*>("panelProject");
        auto* inspector = window.findChild<QDockWidget*>("panelInspector");
        if (projectDock) projectDock->raise();
        if (inspector) inspector->raise();
        timeline->fitSequence();
        h.click(timeline, h.rulerPoint(2.0));
        settle();
        h.click(timeline, h.clipPoint(0, 0, 1.0));
        h.pump(60);
        check(!motion->isHidden() && audio->isHidden() && !h.effectControlsDock()->visibleRegion().isEmpty(),
              "linked selection opens video properties instead of the empty inspector");
        const bool expanded = disclosure->isChecked();
        if (expanded) disclosure->click();
        h.pump(30);
        check(!more->isVisible() && !QSettings().value("Interface/TrackList", true).toBool(), "tracks collapse without edits");
        disclosure->click();
        h.pump(40);
        check(more->isVisible() && more->isEnabled(), "track controls expand");
        bool videoMenu = false, audioMenu = false, splitMenu = false;
        h.setPopupHandler([&](QWidget* widget) {
            auto* menu = qobject_cast<QMenu*>(widget);
            if (!menu) return false;
            QStringList names;
            for (auto* action : menu->actions()) names << action->text().section('\t', 0, 0);
            if (menu->objectName() == "trackMenu") {
                if (names.contains("Hide Video")) videoMenu = names.contains("Delete Track");
                else audioMenu = names.contains("Track Volume…") && names.contains("Mute Audio");
            }
            if (menu->objectName() == "clipContextMenu") {
                splitMenu = names.contains("Split at Playhead") && names.contains("Browse Effects…") &&
                            names.contains("Add Transition") && names.contains("Audio");
            }
            menu->close();
            return true;
        });
        more->click();
        h.rightClick(timeline, h.clipPoint(0, 0, 1.0));
        const auto audioPoint = h.clipPoint(1, 0, 1.5);
        h.click(timeline, audioPoint);
        h.pump(60);
        more->click();
        h.setPopupHandler({});
        check(videoMenu && audioMenu && splitMenu, "type-specific menus for tracks and a linked clip");
        if (!expanded) disclosure->click();
        check(motion->isHidden() && !audio->isHidden() && volume->isEnabled(), "audio click replaces motion with clip controls");
        const auto count = AppState::instance().undoStackSize();
        volume->setValue(-6.0);
        pan->setValue(-20.0);
        fadeIn->setValue(.3);
        fadeOut->setValue(.5);
        h.pump(30);
        const auto& edited = tracks[1].clips[0];
        check(std::abs(edited.volume - ClipGain::dbToLinear(-6)) < 1e-7 && edited.pan == -.2 && edited.fadeIn == .3 &&
              edited.fadeOut == .5 && tracks[0].clips[0].volume == 1 && tracks[1].clips[1].pan == 0,
              "inline controls change only audio, not its picture or other clips");
        check(AppState::instance().undoStackSize() == count + 4 && h.dialogLog().isEmpty(), "four field commits, no dialogs");
        if (!audio->isHidden()) capture(&window, "editing");
        if (AppState::instance().undoStackSize() != count + 4) return;
        for (int i = 0; i < 4; ++i) h.undo()->trigger();
        settle();
        check(project.toJson() == original, "audio edit undo exact");
        h.click(timeline, h.clipPoint(0, 0, 1.0));
        h.clickWith(timeline, h.clipPoint(0, 1, 1.0), Qt::ControlModifier);
        h.pump(60);
        check(motion->isHidden() && audio->isHidden() && !group->isHidden() && summary->text().contains("4 clips"),
              "two linked pairs show only group operations");
        h.applyEffect("gaussian_blur");
        check(project.toJson() == original && h.effectsList()->count() == 0, "multiple selection never effects only the primary clip");
        h.editCommand("deselect");
        check(motion->isHidden() && audio->isHidden() && group->isHidden(), "empty selection hides editing controls");
        h.selectClip(1, 0);
        h.click(timeline, h.headerButtonPoint(1, "lock"));
        h.pump(50);
        check(tracks[1].locked && !volume->isEnabled(), "locked audio cannot be edited in the dock");
        const auto locked = project.toJson();
        volume->setValue(-15);
        h.editCommand("volume");
        check(project.toJson() == locked && h.dialogLog().isEmpty(), "locked clip rejects shortcuts and value changes");
        if (tracks[1].locked) h.undo()->trigger();
        settle();
        check(project.toJson() == original, "undo lock");
    }

    void shortcuts() {
        auto& shortcuts = ShortcutManager::instance();
        check(shortcuts.conflicts().empty(), "no ambiguous defaults");
        const auto original = shortcuts.getShortcut("edit.cut_clip");
        const QKeySequence custom("Shift+B");
        shortcuts.setShortcut("edit.cut_clip", custom);
        shortcuts.saveToSettings();
        const QString setting = "Shortcuts/edit.cut_clip";
        const bool motion = QSettings().value("Interface/ReducedMotion", false).toBool();
        h.setDialogHandler([](QWidget* widget) { return qobject_cast<PreferencesDialog*>(widget) != nullptr; });
        {
            PreferencesDialog prefs(&window);
            prefs.showTab("Shortcuts");
            prefs.show();
            h.pump(45);
            auto* input = prefs.findChild<QLineEdit*>("shortcutFilter");
            auto* table = prefs.findChild<QTableWidget*>("shortcutTable");
            auto* reset = prefs.findChild<QPushButton*>("resetShortcuts");
            auto* split = prefs.findChild<QKeySequenceEdit*>("edit.cut_clip");
            auto* reduce = prefs.findChild<QCheckBox*>("reduceDockMotion");
            auto* warning = prefs.findChild<QLabel*>("shortcutConflict");
            auto* buttons = prefs.findChild<QDialogButtonBox*>();
            check(input && table && reset && split && reduce && warning && buttons, "shortcut widgets exist");
            if (input && table && reset && split && reduce && warning && buttons) {
                input->setText("C");
                QStringList singleKeyResults;
                for (int i = 0; i < table->rowCount(); ++i) {
                    if (!table->isRowHidden(i)) singleKeyResults << table->cellWidget(i, 2)->objectName();
                }
                check(singleKeyResults == QStringList{"tool.razor"}, "search C finds its owner, not every Ctrl key");
                input->setText("Ctrl+A");
                int exact = 0;
                for (int i = 0; i < table->rowCount(); ++i) {
                    if (!table->isRowHidden(i)) ++exact;
                }
                const auto* selectAll = prefs.findChild<QKeySequenceEdit*>("edit.select_all");
                check(exact == 1 && selectAll && selectAll->isVisible(),
                      "a complete binding does not match longer shortcuts");
                input->setText("shift+b");
                check(split->isVisible() && split->keySequence() == custom, "find live binding by key");
                input->setText("no key like this");
                h.keyPress(input, Qt::Key_Return);
                h.pump(25);
                check(!split->isVisible() && prefs.isVisible(), "no-match Enter cannot accept preferences");
                if (split->isVisible() || !prefs.isVisible()) {
                    std::printf("[UX] search filter=%s, split=%d, dialog=%d, result=%d\n", qPrintable(input->text()),
                                split->isVisible(), prefs.isVisible(), prefs.result());
                }
                input->setText("split");
                h.pump(20);
                h.keyPress(input, Qt::Key_Return);
                check(split->isVisible() && (split->hasFocus() || split->isAncestorOf(QApplication::focusWidget())),
                      "Enter focuses first binding");
                h.keyPress(split, Qt::Key_Backspace);
                check(split->keySequence().isEmpty(), "Backspace clears a binding");
                reset->click();
                check(split->keySequence() == original && shortcuts.getShortcut("edit.cut_clip") == custom &&
                      QSettings().value(setting).toString() == custom.toString(), "reset only changes dialog draft");
                reduce->setChecked(!motion);
                split->setKeySequence(shortcuts.getShortcut("file.import"));
                buttons->button(QDialogButtonBox::Ok)->click();
                h.pump(25);
                if (!warning->isVisible() || !warning->text().contains("Split")) {
                    std::printf("[UX] conflict visible=%d dialog=%d message=%s\n", warning->isVisible(), prefs.isVisible(),
                                qPrintable(warning->text()));
                }
                check(prefs.isVisible() && warning->isVisible() && warning->text().contains("Split") &&
                      QSettings().value("Interface/ReducedMotion", false).toBool() == motion,
                      "conflicts explained inline before saving any changes");
                reset->click();
                input->setText("view");
                int viewRows = 0;
                for (int i = 0; i < table->rowCount(); ++i) {
                    if (table->isRowHidden(i)) continue;
                    ++viewRows;
                    check(table->item(i, 1)->text() == "View", "category search ignores internal IDs");
                }
                check(viewRows > 0, "category search finds visible actions");
                capture(&prefs, "shortcuts");
                buttons->button(QDialogButtonBox::Cancel)->click();
                check(shortcuts.getShortcut("edit.cut_clip") == custom && QSettings().value(setting).toString() == custom.toString(),
                      "cancel preserves customization");
            }
        }
        h.setDialogHandler({});
        shortcuts.setShortcut("edit.cut_clip", original);
        shortcuts.saveToSettings();
    }

    void mixedAudio() {
        if (tracks.size() != 2 || tracks[1].clips.size() < 2) {
            check(false, "mixed audio fixtures");
            return;
        }
        auto& history = AppState::instance();
        h.click(timeline, h.clipPoint(1, 0, 1));
        h.pump(55);
        auto* gain = window.findChild<QDoubleSpinBox*>("clipGainDb");
        auto* fade = window.findChild<QDoubleSpinBox*>("clipFadeIn");
        auto* pan = window.findChild<QDoubleSpinBox*>("clipPan");
        if (!gain || !fade || !pan) {
            check(false, "fields for audio fixture");
            return;
        }
        const auto original = project.toJson();
        const auto baseline = history.undoStackSize();
        gain->setValue(-8);
        fade->setValue(0.765);
        pan->setValue(25);
        h.clickWith(timeline, h.clipPoint(1, 1, 1), Qt::ControlModifier);
        h.pump(60);
        auto* audioBtn = window.findChild<QPushButton*>("editAudioDetails");
        if (!audioBtn || audioBtn->isHidden() || !audioBtn->isEnabled()) {
            check(false, "multiple selection offers audio controls");
            return;
        }
        const auto mixed = project.toJson();
        check(history.undoStackSize() == baseline + 3 && timeline->selectedClips().size() == 4, "mixed clips selected");
        int views = 0;
        h.setDialogHandler([&](QWidget* widget) {
            auto* dialog = qobject_cast<QDialog*>(widget);
            if (!dialog) return false;
            if (dialog->objectName() == "clipVolumeDialog") {
                auto* db = dialog->findChild<QDoubleSpinBox*>("audioLevel");
                auto* left = dialog->findChild<QDoubleSpinBox*>("audioFadeIn");
                auto* right = dialog->findChild<QDoubleSpinBox*>("audioFadeOut");
                check(db && left && right && db->text().startsWith("Mixed") && left->text().startsWith("Mixed"),
                      "different volume and fade values are explicit");
                if (views == 1 && right) right->setValue(0.4);
            } else if (dialog->objectName() == "audioChannelsDialog") {
                auto* balance = dialog->findChild<QDoubleSpinBox*>("audioChannelsPan");
                auto* mode = dialog->findChild<QComboBox*>("audioChannelsMode");
                check(balance && balance->text().startsWith("Mixed") && mode, "different pan values are explicit");
                if (mode) mode->setCurrentIndex(mode->findData(static_cast<int>(AudioChannelMode::Mono)));
            } else return false;
            ++views;
            dialog->accept();
            return true;
        });
        audioBtn->click();
        check(views == 1 && mixed == project.toJson() && history.undoStackSize() == baseline + 3,
              "accept without changing values does not normalize or add history");
        audioBtn->click();
        h.editCommand("audio_channels");
        h.setDialogHandler({});
        const auto& a = tracks[1].clips[0];
        const auto& b = tracks[1].clips[1];
        check(views == 3 && a.pan == 0.25 && b.pan == 0 && a.fadeIn == 0.765 && b.fadeIn == 0 &&
              a.fadeOut == 0.4 && b.fadeOut == 0.4 && a.audioChannels == AudioChannelMode::Mono &&
              b.audioChannels == AudioChannelMode::Mono && std::abs(a.volume - ClipGain::dbToLinear(-8)) < 1e-7 &&
              b.volume == 1 && history.undoStackSize() == baseline + 5, "only specified fields are changed on all audio clips");
        for (int i = 0; i < 5; ++i) h.undo()->trigger();
        settle();
        check(project.toJson() == original, "mixed sound edits undo exactly");
    }

    void workspace() {
        const auto initial = window.saveState();
        const auto original = project.toJson();
        const auto history = AppState::instance().undoStackSize();
        auto* dock = window.findChild<QDockWidget*>("panelProject");
        check(dock != nullptr, "project panel exists");
        if (!dock) return;
        const QString name = "LayoutTest-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        dock->show();
        dock->raise();
        h.pump(40);
        h.setPopupHandler([](QWidget* widget) { return widget->objectName() == "commandSearch"; });
        h.setDialogHandler([&](QWidget* widget) {
            auto* dialog = qobject_cast<QInputDialog*>(widget);
            if (!dialog) return false;
            dialog->setTextValue(name);
            dialog->accept();
            return true;
        });
        check(command("save current layout", "Save Current Layout", true), "save workspace via search");
        h.setDialogHandler({});
        check(QSettings().contains("Workspaces/" + name + "/State"), "workspace persisted");
        check(command("workspace timeline focus", "Timeline Focus", true) && dock->isHidden(), "apply minimal workspace");
        check(command(name, name, true) && !dock->isHidden(), "custom workspace restores hidden docks");
        h.setPopupHandler({});
        QSettings().remove("Workspaces/" + name);
        window.restoreState(initial);
        h.pump(60);
        check(project.toJson() == original && AppState::instance().undoStackSize() == history, "layouts don't edit the project");
    }

    void accessibility() {
        auto* prefs = h.action("Preferences...");
        auto* focus = h.action("Focus Timeline");
        auto* go = h.action("Go to Timecode");
        auto* at = h.action("Select Clip at Playhead");
        auto* field = window.findChild<QLineEdit*>("timecodeField");
        if (!prefs || !focus || !go || !at || !field || tracks.empty() || tracks[0].clips.size() != 3) {
            check(false, "keyboard commands and clips present");
            return;
        }
        const auto original = project.toJson();
        const auto quality = h.qualityCombo()->currentData();
        const bool animated = window.isAnimated();
        auto& themes = ThemeManager::instance();
        const QString theme = themes.current().name;
        auto apply = [&](bool reduced, const QString& choice) {
            int opened = 0;
            h.setDialogHandler([&](QWidget* widget) {
                auto* dialog = qobject_cast<PreferencesDialog*>(widget);
                if (!dialog) return false;
                auto* motion = dialog->findChild<QCheckBox*>("reduceDockMotion");
                auto* colors = dialog->findChild<QComboBox*>("themeChoice");
                auto* buttons = dialog->findChild<QDialogButtonBox*>();
                if (++opened != 1 || !motion || !colors || !buttons) {
                    dialog->reject();
                    return true;
                }
                motion->setChecked(reduced);
                colors->setCurrentText(choice);
                buttons->button(QDialogButtonBox::Ok)->click();
                return true;
            });
            prefs->trigger();
            h.setDialogHandler({});
            h.pump(45);
            check(opened == 1 && themes.current().name == choice && window.isAnimated() != reduced &&
                  QSettings().value("Interface/ReducedMotion").toBool() == reduced, "theme and dock motion applied");
        };
        apply(animated, "High Contrast");
        check(themes.palette().canvas == QColor("#000000") && themes.palette().ink == QColor("#FFFFFF"),
              "high contrast foreground and background");
        apply(!animated, theme);
        check(h.qualityCombo()->currentData() == quality, "changing appearance preserves preview quality");
        h.selectClip(0, 0);
        h.scrub(7.0);
        settle();
        focus->trigger();
        h.pump(30);
        check(timeline->hasFocus() && !timeline->accessibleName().isEmpty() && focus->shortcut() == QKeySequence("F6"),
              "focus named timeline");
        at->trigger();
        check(at->shortcut() == QKeySequence("D") && timeline->primaryClip() == tracks[0].clips[1].id &&
              timeline->selectedClips().size() == 2, "select linked clip under playhead without a mouse");
        go->trigger();
        check(go->shortcut() == QKeySequence("Ctrl+J") && field->hasFocus() && !field->accessibleName().isEmpty() &&
              !field->text().isEmpty() && field->selectedText() == field->text(), "focus and select timecode for entry");
        focus->trigger();
        check(project.toJson() == original, "appearance and navigation preserve project data");
    }

    void help() {
        auto* start = h.action("Quick Start");
        check(start && start->shortcut() == QKeySequence("F1") && !window.findChild<QDialog*>("quickStart"), "help is opt-in");
        if (!start) return;
        start->trigger();
        start->trigger();
        h.pump(40);
        auto* guide = window.findChild<QDialog*>("quickStart");
        check(guide && guide->isVisible() && !guide->isModal() && window.findChildren<QDialog*>("quickStart").size() == 1,
              "one guide, no modal interruption");
        if (!guide) return;
        auto* split = guide->findChild<QLabel*>("guide_edit.cut_clip");
        auto& keys = ShortcutManager::instance();
        check(split && split->text() == keys.displayText("edit.cut_clip"), "guide shows current keys");
        const auto originalKey = keys.getShortcut("edit.cut_clip");
        keys.setShortcut("edit.cut_clip", QKeySequence("Shift+B"));
        keys.saveToSettings();
        check(split && split->text() == keys.displayText("edit.cut_clip") && h.cutAction()->shortcut() == QKeySequence("Shift+B"),
              "open guide reflects custom shortcuts");
        keys.setShortcut("edit.cut_clip", originalKey);
        keys.saveToSettings();
        guide->close();
        h.pump(40);
    }

    void transitions() {
        auto* dissolve = window.findChild<QAction*>("defaultTransitionAction");
        if (!dissolve || tracks.size() != 2 || tracks[0].clips.size() != 3) {
            check(false, "three linked clips for transition checks");
            return;
        }
        const auto before = project.toJson();
        h.selectTrack(0);
        h.scrub(11.9);
        settle();
        dissolve->trigger();
        const auto& transitions = tracks[0].transitions;
        check(transitions.size() == 1 && transitions.front().cutTime == 12.0 &&
              transitions.front().leftClipId == tracks[0].clips[1].id && transitions.front().rightClipId == tracks[0].clips[2].id,
              "keyboard dissolve picks the last cut, not the first");
        check(window.statusBar()->currentMessage().contains("source media"), "insufficient handles are explained");
        const auto one = project.toJson();
        const auto steps = AppState::instance().undoStackSize();
        dissolve->trigger();
        timeline->effectDropped(0, 3.0, "cross_dissolve");
        check(project.toJson() == one && steps == AppState::instance().undoStackSize(),
              "repeated apply and a drop far from a cut leave the edit intact");
        timeline->effectDropped(0, 6.0, "cross_dissolve");
        check(transitions.size() == 2, "drop on the earlier cut keeps the other transition");
        h.click(timeline, h.headerButtonPoint(0, "lock"));
        h.selectTrack(0);
        const auto locked = project.toJson();
        const auto lockedSteps = AppState::instance().undoStackSize();
        dissolve->trigger();
        check(window.statusBar()->currentMessage().contains("locked"), "locked keyboard transition explains how to unlock");
        timeline->deleteTransitionRequested(0, 0);
        check(tracks[0].locked && project.toJson() == locked && lockedSteps == AppState::instance().undoStackSize(),
              "locked track refuses transition changes without history");
        if (tracks[0].locked) h.undo()->trigger();
        settle();
        timeline->deleteTransitionRequested(0, 1);
        settle();
        check(project.toJson() == one, "removing the second transition only affects its cut");
        for (int i = 0; i < 3; ++i) h.undo()->trigger();
        settle();
        check(project.toJson() == before, "transition creation and removal undo exactly");
    }

    void roundTrip(const QString& dir) {
        auto* blank = h.action("&New Project");
        auto* save = h.action("Save Project &As...");
        auto* reopen = h.action("&Open Project...");
        auto* addLayer = window.findChild<QAction*>("newAdjustmentAction");
        auto* dissolve = window.findChild<QAction*>("defaultTransitionAction");
        const auto ready = blank && save && reopen && addLayer && dissolve;
        check(ready && blank->shortcut() == QKeySequence("Ctrl+N") && save->shortcut() == QKeySequence("Ctrl+Shift+S"),
              "new/open/save and edit actions available");
        if (!ready) return;
        h.setDialogPolicy(EditorHarness::DialogPolicy::Reject);
        const auto dirty = project.toJson();
        h.clearDialogLog();
        blank->trigger();
        check(h.dialogLog().join(' ').contains("Unsaved Changes") && project.toJson() == dirty && h.projectModified(),
              "Cancel New keeps current unsaved sequence");
        if (tracks.size() != 2 || tracks[0].clips.size() != 3) return;
        h.clearDialogLog();
        const auto id = tracks[0].clips.back().id;
        const auto sound = tracks[1].clips.back().id;
        timeline->fitSequence();
        h.pump(50);
        h.click(timeline, h.clipPoint(0, 0, 1));
        h.click(timeline, h.rulerPoint(2.5));
        h.cutAction()->trigger();
        settle();
        check(tracks[0].clips.size() == 4 && tracks[1].clips.size() == 4, "split linked media");
        if (tracks[0].clips.size() != 4) return;
        const auto cut = tracks[0].clips[1].timelineStart;
        dissolve->trigger();
        settle();
        check(tracks[0].transitions.size() == 1 && tracks[0].transitions.front().cutTime == cut,
              "dissolve is at the cut under the playhead, not an earlier cut");
        const auto edge = h.clipEdgePoint(0, 3, true);
        h.drag(timeline, edge, edge - QPoint(qRound(timeline->scale()), 0));
        settle();
        const auto len = tracks[0].clips[3].sourceDuration;
        check(std::abs(len - 5) < 0.05 && len == tracks[1].clips[3].sourceDuration, "trimmed the last linked pair");
        const auto from = h.clipPoint(0, 3, 1.0);
        h.drag(timeline, from, QPoint(from.x(), timeline->trackTop(1) + 20));
        settle();
        const auto moved = TimelineEdit::findClip(tracks, id);
        const auto linked = TimelineEdit::findClip(tracks, sound);
        check(moved && linked && moved.track == 1 && linked.track == 3 && tracks.size() == 4 &&
              tracks[1].clips[moved.clip].sourceDuration == len && tracks[1].clips[moved.clip].timelineStart == 12.0,
              "move vertically creates linked rows without slipping");
        if (!moved || !linked || tracks.size() != 4) return;
        h.click(timeline, h.rulerPoint(0.9));
        addLayer->trigger();
        settle();
        const auto adjustment = TimelineEdit::findClip(tracks, timeline->primaryClip());
        check(adjustment && tracks[adjustment.track].clips[adjustment.clip].generator == "adjustment",
              "adjustment added and selected");
        h.setPopupHandler([](QWidget* popup) { return popup->objectName() == "commandSearch"; });
        check(command("apply gaussian blur", "Gaussian Blur", true), "apply effect to adjustment");
        h.setPopupHandler({});
        settle();
        auto* amount = window.findChild<QDoubleSpinBox*>("parameter_blurriness");
        check(amount && amount->isEnabled(), "adjustment layer value exposed");
        if (amount) amount->setValue(4.0);
        settle();
        if (adjustment) {
            const auto& effects = tracks[adjustment.track].clips[adjustment.clip].effects;
            check(!effects.empty() && !effects.front().parameters.empty() && effects.front().pluginId == "gaussian_blur" &&
                  effects.front().parameters.front().currentVal == 4.0, "adjustment stores the edited parameter");
        }
        const auto at = TimelineEdit::findClip(tracks, sound);
        if (!at) return;
        h.click(timeline, h.clipPoint(at.track, at.clip, 1));
        h.pump(50);
        auto* volume = window.findChild<QDoubleSpinBox*>("clipGainDb");
        if (volume) volume->setValue(-5);
        check(volume && std::abs(tracks[at.track].clips[at.clip].volume - ClipGain::dbToLinear(-5)) < 1e-7,
              "audio still targets moved clip");
        check(h.dialogLog().isEmpty(), "no blocking prompts from split, transition, trim, drag, layer, effect or audio");
        const auto expected = project.toJson();
        const auto path = dir + "/ux-edit.json";
        int fileDialogs = 0;
        const auto pick = [&](QWidget* widget) {
            auto* picker = qobject_cast<QFileDialog*>(widget);
            if (!picker) return false;
            ++fileDialogs;
            if (fileDialogs > 2) {
                picker->reject();
                return true;
            }
            picker->setDirectory(dir);
            if (auto* edit = picker->findChild<QLineEdit*>("fileNameEdit")) edit->setText(QFileInfo(path).fileName());
            else picker->selectFile(path);
            QMetaObject::invokeMethod(picker, "accept", Qt::QueuedConnection);
            return true;
        };
        h.setDialogHandler(pick);
        save->trigger();
        const bool saved = !h.projectModified() && h.currentProjectPath() == path && QFileInfo::exists(path);
        check(saved && fileDialogs == 1, "Save As uses one picker and succeeds");
        if (saved) {
            h.setMarks(1, 4);
            timeline->setInOutPoints(1, 4);
            timeline->setSelectedMarker("old-marker");
            blank->trigger();
            settle();
            auto* start = window.findChild<QWidget*>("startSurface");
            check(tracks.empty() && project.media().empty() && timeline->primaryClip().empty() &&
                  h.currentProjectPath().isEmpty() && !h.projectModified() && start && start->isVisible() &&
                  timeline->selectedMarker().empty() && h.markInPoint() < 0 && h.markOutPoint() < 0 && h.playhead() == 0 &&
                  AppState::instance().undoStackSize() == 0 && h.dialogLog().isEmpty(), "New after save clears ranges, selection and history");
            reopen->trigger();
            settle();
            check(h.currentProjectPath() == path && !h.projectModified() && fileDialogs == 2 && project.toJson() == expected,
                  "reopen restores edited model exactly");
            h.saveAction()->trigger();
            check(fileDialogs == 2 && h.dialogLog().isEmpty() && QFileInfo::exists(path + ".bak"), "normal Save is prompt-free with backup");
        }
        h.setDialogHandler({});
        std::printf("[UX] Edit to reopen: %d file pickers, %lld other prompts, %.3f s timeline\n", fileDialogs,
                    static_cast<long long>(h.dialogLog().size()), project.getDuration());
        QFile unrelated(dir + "/unrelated.json");
        if (saved && unrelated.open(QIODevice::NewOnly | QIODevice::WriteOnly)) {
            unrelated.write(R"({"theme":"white"})");
            unrelated.close();
            check(!h.openProject(unrelated.fileName()) && h.currentProjectPath() == path && project.toJson() == expected &&
                  h.dialogLog().join(' ').contains("Open Failed"), "unrelated JSON cannot replace the open project");
        }
        h.setDialogPolicy(EditorHarness::DialogPolicy::Discard);
    }

private:
    EditorHarness& h;
    MainWindow& window;
    Timeline* timeline;
    QString first, second, bad;
    Project& project = Project::instance();
    std::vector<TimelineTrack>& tracks = project.getTracks();
};
} // namespace

int testInteractionFlows(EditorHarness& h, const QString& dir, const QString& first, const QString& second, const QString& bad) {
    EditorTasks tasks(h, first, second, bad);
    tasks.pastedSource(dir);
    tasks.batchImport();
    tasks.commands();
    tasks.shortcuts();
    tasks.context();
    tasks.mixedAudio();
    tasks.workspace();
    tasks.accessibility();
    tasks.help();
    tasks.transitions();
    tasks.roundTrip(dir);
    h.markSaved();
    return tasks.failures;
}
