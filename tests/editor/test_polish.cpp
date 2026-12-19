#include "editor_harness.h"
#include "core/appstate.h"
#include "engine/glwidget.h"
#include "ui/preferencesdialog.h"
#include "ui/dialoglayout.h"
#include "ui/launchscreen.h"
#include "ui/thememanager.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QSlider>
#include <QSpinBox>
#include <cmath>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QWheelEvent>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPointer>
#include <QSet>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QStatusBar>
#include <QTabWidget>
#include <QTabBar>
#include <QToolBar>
#include <QUuid>
#include <cstdio>

namespace {
QByteArray bytes(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

class PolishChecks {
public:
    explicit PolishChecks(EditorHarness& harness) : h(harness), window(h.window()) {}
    int issues = 0;
    int visibleButtons = 0;
    int disabledButtons = 0;
    int dropdowns = 0;

    void check(bool ok, const QString& name) {
        if (ok) return;
        ++issues;
        std::printf("[FAIL] Polish: %s\n", qPrintable(name));
    }

    void reloadShaders() {
        auto* reload = h.action("Reload Plugins");
        auto* preview = h.gl();
        if (!reload || !preview) {
            check(false, "plug-in reload available");
            return;
        }
        const auto original = Project::instance().toJson();
        const auto programs = [&] { return preview->findChildren<QOpenGLShaderProgram*>().size(); };
        const auto start = programs();
        const auto librarySize = PluginManager::instance().getPlugins().size();
        for (int i = 0; i < 4; ++i) {
            reload->trigger();
            h.scrub(1.2);
            h.pump(100);
            auto* blur = PluginManager::instance().findPlugin("gaussian_blur");
            check(blur && blur->isCompiled && PluginManager::instance().getPlugins().size() == librarySize,
                  "reload retains the library and renders the applied shader");
            h.scrub(1.0);
            h.pump(60);
        }
        std::printf("[SHADER] Before and after four reloads: %d -> %d program objects\n", int(start), int(programs()));
        check(programs() <= start && original == Project::instance().toJson(),
              "reloading effects retires old GL programs and keeps the project unchanged");
    }

    void capture(const QString& name, QWidget* widget = nullptr) {
        const auto dir = qEnvironmentVariable("Z_POLISH_SHOTS");
        if (dir.isEmpty()) return;
        h.pump(80);
        check(QDir().mkpath(dir) && (widget ? widget : &window)->grab().save(dir + "/" + name + ".png"),
              "capture " + name);
    }

    void archive(const QString& dir, const QString& source) {
        const auto path = dir + "/pre-bands.json";
        const QJsonObject video{{"id", "master"}, {"name", "Original"}, {"sourceDuration", 6.0}, {"filePath", source}};
        const QJsonObject audio{{"id", 4}, {"type", "audio"}, {"clips", QJsonArray{}}};
        const QJsonObject lower{{"id", 6}, {"clips", QJsonArray{video}}};
        const QJsonObject upper{{"id", 8}, {"clips", QJsonArray{}}};
        const QJsonObject old{{"tracks", QJsonArray{lower, audio, upper}}};
        const QByteArray json = QJsonDocument(old).toJson();
        QFile file(path);
        check(file.open(QIODevice::NewOnly) && file.write(json) == json.size(), "legacy fixture");
        file.close();
        check(h.openProject(path), "legacy edit opens");
        const auto& rows = Project::instance().getTracks();
        check(rows.size() == 3 && rows[0].id == 6 && rows[1].id == 8 && rows[2].id == 4 &&
              rows[0].clips.size() == 1 && rows[0].clips.front().mediaId == "master" && bytes(path) == json,
              "old interleaved project retains picture IDs and file contents");
        if (rows.empty() || rows[0].clips.empty()) return;
        h.selectClip(0, 0);
        h.scrub(2.0);
        h.cutAtPlayhead();
        const auto split = Project::instance().toJson();
        check(rows[0].clips.size() == 2 && h.projectModified(), "edited old format");
        const auto backup = path + ".bak";
        check(QDir().mkdir(backup), "simulate an unavailable backup path");
        h.clearDialogLog();
        const bool saved = h.saveProjectTo(path);
        check(!saved && h.projectModified() && Project::instance().toJson() == split && bytes(path) == json &&
              h.dialogLog().join(' ').contains("backup", Qt::CaseInsensitive), "unavailable backup blocks replacement");
        check(QDir().rmdir(backup), "release test backup path");
        QFile unrelatedBackup(backup);
        check(unrelatedBackup.open(QIODevice::NewOnly) && unrelatedBackup.write("notes") == 5, "unrelated backup fixture");
        unrelatedBackup.close();
        check(!h.saveProjectTo(path) && bytes(backup) == "notes" && bytes(path) == json && h.projectModified(),
              "non-project backup collision preserves both files and the edit");
        check(unrelatedBackup.remove(), "release unrelated fixture");
        check(h.saveProjectTo(path) && bytes(backup) == json, "backup contains prior bytes");
        check(h.openProject(path) && Project::instance().toJson() == split, "legacy edit round trip");
        const auto valid = bytes(path);
        const QString unrelated = dir + "/settings.json";
        QFile settings(unrelated);
        check(settings.open(QIODevice::NewOnly) && settings.write("{}") == 2, "unrelated file fixture");
        settings.close();
        check(!h.saveProjectTo(unrelated) && bytes(unrelated) == "{}" && !QFileInfo::exists(unrelated + ".bak"),
              "do not replace non-project data");
        h.clearDialogLog();
        check(!h.saveProjectTo(dir + "/pre-bands.json.bak") && bytes(backup) == json && bytes(path) == valid,
              "no accidental direct save to the recovery backup");
        h.markSaved();
    }

    void sequence(const QString& dir) {
        auto* action = h.action("Sequence Settings...");
        check(action != nullptr, "sequence settings reachable");
        if (!action) return;
        const auto original = Project::instance().toJson();
        const double rate = 30000.0 / 1001;
        int visits = 0;
        h.setDialogHandler([&](QWidget* modal) {
            if (modal->objectName() != "sequenceSettingsDialog") return false;
            ++visits;
            auto* automatic = modal->findChild<QCheckBox*>("sequenceAutomatic");
            auto* preset = modal->findChild<QComboBox*>("sequencePreset");
            auto* width = modal->findChild<QSpinBox*>("sequenceWidth");
            auto* height = modal->findChild<QSpinBox*>("sequenceHeight");
            auto* fps = modal->findChild<QComboBox*>("sequenceFps");
            auto* buttons = modal->findChild<QDialogButtonBox*>();
            if (!buttons || !automatic || !preset || !width || !height || !fps) {
                check(false, "sequence fields and buttons present");
                modal->close();
                return true;
            }
            auto* ok = buttons->button(QDialogButtonBox::Ok);
            if (visits == 1) {
                check(automatic->isChecked() && !preset->isEnabled() && !fps->isEnabled(), "automatic disables manual fields");
                automatic->click();
                check(fps->findText(fps->currentText()) == fps->currentIndex(),
                      "initial frame-rate highlight matches the displayed rate");
                controls(modal);
                check(fps->isEnabled(), "manual frame rate enabled");
                preset->setCurrentIndex(preset->findData(QSize(1280, 720)));
                check(width->value() == 1280 && height->value() == 720, "preset fills dimensions");
                width->setValue(1278);
                check(preset->currentIndex() == 0, "custom size clears stale preset");
                width->setValue(1280);
                check(preset->currentData().toSize() == QSize(1280, 720), "size finds preset");
                for (const auto* invalid : {"", "0", "-1", "not a rate", "NaN", "1001", "1e999"}) {
                    fps->setEditText(invalid);
                    check(!ok->isEnabled(), QString("invalid rate blocked: ") + invalid);
                }
                automatic->click();
                check(ok->isEnabled(), "automatic bypasses invalid manual entries");
                automatic->click();
                fps->setEditText(QString::number(rate, 'g', 17));
                check(ok->isEnabled(), "fractional rate accepted");
            } else {
                check(preset->currentData().toSize() == QSize(1280, 720), "reopened preset is correct");
                check(fps->currentIndex() == -1 && fps->currentText().toDouble() == rate,
                      "custom rate is not mislabeled as a preset");
                controls(modal);
            }
            ok->click();
            if (modal->isVisible()) modal->close();
            return true;
        });
        action->trigger();
        const auto& sequence = Project::instance().sequence();
        check(sequence.fps == rate && sequence.width == 1280 && sequence.height == 720, "sequence applied exactly");
        h.undoAction()->trigger();
        check(original == Project::instance().toJson(), "sequence undo restores automatic frame");
        h.redoAction()->trigger();
        check(Project::instance().sequence().fps == rate, "redo preserves fractional rate");
        const auto path = dir + "/sequence-settings.json";
        check(h.saveProjectTo(path) && h.openProject(path), "save and reopen sequence");
        action->trigger();
        h.setDialogHandler({});
        check(visits == 2 && !h.projectModified() && Project::instance().sequence().fps == rate,
              "accept without changes does not round the frame rate or dirty the project");
    }

    void searchMedia() {
        auto* filter = window.findChild<QLineEdit*>("mediaSearch");
        auto* list = window.findChild<QListWidget*>("mediaList");
        auto* empty = window.findChild<QLabel*>("mediaEmpty");
        if (!filter || !list || !empty || list->count() == 0) {
            check(false, "media search loaded");
            return;
        }
        const auto original = Project::instance().toJson();
        filter->setFocus();
        filter->setText("does-not-match-any-videos");
        h.keyPress(filter, Qt::Key_Return);
        check(!empty->isHidden() && empty->text().contains("No matching") && list->isHidden(), "explain no results");
        h.keyPress(filter, Qt::Key_Escape);
        check(empty->isHidden() && !list->isHidden() && filter->text().isEmpty(), "escape restores results");
        check(Project::instance().toJson() == original, "filtering isn't an edit");
    }

    void fit(QWidget* panel, const QString& description) {
        if (!panel) {
            check(false, description + " missing");
            return;
        }
        for (auto* button : panel->findChildren<QAbstractButton*>()) {
            if (!button->isVisibleTo(panel) || button->parentWidget() == nullptr || button->inherits("QScrollBar")) continue;
            const auto name = button->objectName().isEmpty() ? button->text() : button->objectName();
            const QRect box(button->mapTo(panel, QPoint()), button->size());
            check(panel->rect().contains(box) && button->width() > 0 && button->height() > 0,
                  description + " reachable: " + name);
        }
    }

    void canvas(int width, int height) {
        const auto available = DialogLayout::workArea(&window).size();
        const auto target = QSize(width, height).boundedTo(available);
        window.resize(target);
        h.pump(110);
        auto* transport = window.findChild<QWidget*>("transportBar");
        auto* project = window.findChild<QDockWidget*>("panelProject");
        auto* inspector = window.findChild<QDockWidget*>("panelInspector");
        auto* timeline = window.findChild<QDockWidget*>("panelTimeline");
        auto* start = window.findChild<QWidget*>("startSurface");
        if (!transport || !project || !timeline || !inspector || !start) {
            check(false, "editor surfaces exist");
            return;
        }
        std::printf("[POLISH] target=%dx%d actual=%dx%d min=%dx%d controls=%dx%d timeline=%d dpr=%.2f\n",
                    target.width(), target.height(), window.width(), window.height(), window.minimumWidth(),
                    window.minimumHeight(), transport->width(), transport->height(), timeline->height(), window.devicePixelRatioF());
        check(window.size() == target, QString("requested window size within work area %1 × %2")
                                       .arg(target.width()).arg(target.height()));
        check(window.rect().contains(QRect(transport->mapTo(&window, QPoint()), transport->size())), "transport inside editor");
        fit(transport, "transport");
        if (!start->isHidden()) fit(start, "welcome");
        if (auto* scroll = qobject_cast<QScrollArea*>(project->widget())) {
            fit(scroll->widget(), "project");
            if (!project->visibleRegion().isEmpty()) {
                std::printf("[POLISH] project viewport=%d content=%d overflow=%dx%d\n",
                            scroll->viewport()->width(), scroll->widget()->width(),
                            scroll->horizontalScrollBar()->maximum(), scroll->verticalScrollBar()->maximum());
            }
        } else {
            fit(project, "project");
        }
        auto* tools = window.findChild<QWidget*>("timelineToolRow");
        fit(tools, "tools");
        for (auto* bar : window.findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (bar->isHidden() || bar->currentIndex() < 0) continue;
            const int active = bar->currentIndex();
            const QString text = bar->tabText(active);
            check(bar->tabRect(active).width() >= bar->fontMetrics().horizontalAdvance(text) &&
                  bar->tabToolTip(active) == text, "active panel title: " + text);
        }
        for (const auto* id : {"quickExport", "quickImport", "quickFind"}) {
            auto* button = window.findChild<QToolButton*>(id);
            check(button && button->isVisibleTo(&window), QString("toolbar: ") + id);
        }
    }

    void menuTour() {
        const auto before = Project::instance().toJson();
        QList<QPointer<QMenu>> pending;
        for (auto* action : window.menuBar()->actions()) {
            if (action->isVisible() && action->menu()) pending.append(action->menu());
        }
        const auto top = pending.size();
        check(top >= 10, "editor menu categories");
        QSet<QMenu*> seen;
        int commands = 0;
        int disabled = 0;
        h.setPopupHandler([](QWidget*) { return true; });
        while (!pending.isEmpty()) {
            auto menu = pending.takeFirst();
            if (!menu || seen.contains(menu.data())) continue;
            seen.insert(menu.data());
            menu->popup(window.mapToGlobal(QPoint(45, 45)));
            bool navigable = false;
            for (auto* entry : menu->actions()) {
                if (!entry->isVisible() || entry->isSeparator()) continue;
                check(!entry->text().trimmed().isEmpty(), "named item in " + menu->title());
                if (entry->menu()) pending.append(entry->menu());
                else if (entry->isEnabled()) ++commands;
                else ++disabled;
                navigable |= entry->isEnabled();
            }
            if (navigable) {
                check(menu->isVisible(), "open menu: " + menu->title());
                h.keyPress(menu, Qt::Key_Down);
                check(menu->activeAction() != nullptr, "navigate menu: " + menu->title());
            }
            menu->close();
        }
        h.setPopupHandler({});
        std::printf("[MENU] top=%d total=%d enabled=%d disabled=%d\n",
                    int(top), int(seen.size()), commands, disabled);
        for (const auto* label : {"Snap in Timeline", "Linked Selection", "Show FPS Overlay"}) {
            auto* action = h.action(label);
            if (!action || !action->isCheckable()) {
                check(false, QString("toggle available: ") + label);
                continue;
            }
            const bool initial = action->isChecked();
            action->trigger();
            check(action->isChecked() != initial, QString("toggle: ") + label);
            action->trigger();
            check(action->isChecked() == initial, QString("restore: ") + label);
        }
        const auto version = StartupProgress::displayVersion();
        LaunchScreen splash(version, false);
        splash.setStatus("Preparing the workspace", 75);
        check(!version.isEmpty() && !splash.grab().isNull() && splash.windowTitle() == "Z Video Editor",
              "the text-only launch screen still shows the application name and progress");
        check(window.windowIcon().cacheKey() == QApplication::windowIcon().cacheKey(), "editor inherits the platform icon");
        capture("startup", &splash);
        bool shown = false;
        h.setDialogHandler([&](QWidget* modal) {
            auto* box = qobject_cast<QMessageBox*>(modal);
            if (!box) return false;
            shown = box->text().contains("Z Video Editor") && box->text().contains(version);
            box->accept();
            return true;
        });
        if (auto* about = h.action("&About Z...")) about->trigger();
        h.setDialogHandler({});
        check(shown, "About matches the launch version");
        check(before == Project::instance().toJson(), "preview options and menu navigation leave project intact");
    }

    void controls(QWidget* root) {
        for (auto* button : root->findChildren<QAbstractButton*>()) {
            if (!button->isVisible()) continue;
            ++visibleButtons;
            if (!button->isEnabled()) ++disabledButtons;
            if (!button->text().isEmpty() || !button->accessibleName().isEmpty() || !button->toolTip().isEmpty()) continue;
            check(false, "unnamed visible button in " + root->objectName());
            const auto* parent = button->parentWidget();
            std::printf("[CONTROL] Unnamed button in %s: %s / %s (%s)\n", qPrintable(root->objectName()),
                        qPrintable(button->objectName()), parent->metaObject()->className(), qPrintable(parent->objectName()));
        }
        h.setPopupHandler([](QWidget*) { return true; });
        for (auto* box : root->findChildren<QComboBox*>()) {
            if (!box->isVisible() || !box->isEnabled() || !box->count()) continue;
            const int index = box->currentIndex();
            const auto text = box->currentText();
            box->setFocus(Qt::TabFocusReason);
            box->showPopup();
            check(h.waitUntil([box] { return box->view()->isVisible(); }, 750),
                  "show options: " + box->objectName());
            box->hidePopup();
            check(index == box->currentIndex() && text == box->currentText(),
                  QString("dismiss %1 without changes (%2: %3 -> %4: %5)")
                      .arg(box->objectName()).arg(index).arg(text).arg(box->currentIndex()).arg(box->currentText()));
            ++dropdowns;
        }
        h.setPopupHandler({});
    }

    void panelTour() {
        const auto before = Project::instance().toJson();
        for (const auto* id : {"panelProject", "panelEffects", "panelActiveEffects", "panelMasks", "panelDetect",
                               "panelInspector", "panelEffectControls", "panelSourceMonitor", "panelScopes",
                               "panelHistory", "panelMarkers", "panelAudioMixer", "panelTimeline"}) {
            auto* dock = window.findChild<QDockWidget*>(id);
            if (!dock || !dock->widget()) {
                check(false, QString("missing panel: ") + id);
                continue;
            }
            dock->show();
            dock->raise();
            h.pump(45);
            controls(dock);
            const auto* panel = dock->widget();
            const auto* scroll = qobject_cast<const QScrollArea*>(panel);
            const auto bounds = QRect(panel->mapTo(&window, QPoint()), panel->size());
            check(dock->isVisible() && window.rect().contains(bounds) && bounds.height() >= 45,
                  QString("raise panel in editor: ") + id);
            if (scroll) {
                const auto* view = scroll->viewport();
                check(view->width() >= 100 && view->height() >= 45 &&
                      view->width() + scroll->horizontalScrollBar()->maximum() >= scroll->widget()->width() &&
                      view->height() + scroll->verticalScrollBar()->maximum() >= scroll->widget()->height(),
                      QString("all contents reachable: ") + id);
                if (id == QStringLiteral("panelEffectControls") || id == QStringLiteral("panelScopes") ||
                    id == QStringLiteral("panelMasks") || id == QStringLiteral("panelProject")) {
                    check(scroll->horizontalScrollBar()->maximum() == 0, QString("no horizontal overflow: ") + id);
                }
                if (id == QStringLiteral("panelEffectControls")) {
                    auto* spin = dock->findChild<QDoubleSpinBox*>("motion_positionX");
                    const auto* lane = dock->findChild<QWidget*>("motionLane_positionX");
                    const auto* ruler = dock->findChild<QWidget*>("motionKeyRuler");
                    check(spin && lane && ruler && lane->width() >= 60 && lane->x() == ruler->x() &&
                          !spin->geometry().intersects(lane->geometry()), "motion fields and lane remain usable");
                    if (spin) {
                        spin->clearFocus();
                        const auto here = spin->rect().center();
                        QWheelEvent wheel(here, spin->mapToGlobal(here), {}, QPoint(0, 120), Qt::NoButton,
                                          Qt::NoModifier, Qt::NoScrollPhase, false);
                        const double previous = spin->value();
                        QApplication::sendEvent(spin, &wheel);
                        check(spin->value() == previous, "scroll does not edit an unfocused motion field");
                    }
                }
                std::printf("[POLISH] %s viewport=%dx%d overflow=%dx%d\n", id, view->width(), view->height(),
                            scroll->horizontalScrollBar()->maximum(), scroll->verticalScrollBar()->maximum());
            }
        }
        check(Project::instance().toJson() == before, "switching panels is not an edit");
    }

    void inspectorFit(const QString& description) {
        auto* scroll = window.findChild<QScrollArea*>("inspectorScroll");
        check(scroll && scroll->isVisible() && scroll->horizontalScrollBar()->maximum() == 0,
              description + " inspector does not scroll sideways");
        if (!scroll) return;
        if (scroll->horizontalScrollBar()->maximum()) {
            std::printf("[POLISH] %s inspector: viewport %d, overflow %d\n", qPrintable(description),
                        scroll->viewport()->width(), scroll->horizontalScrollBar()->maximum());
        }
        for (const auto* name : {"slider_blurriness", "parameter_blurriness", "keyToggle_blurriness",
                                 "choice_dimensions", "parameter_dimensions", "removeInspectedEffect"}) {
            auto* field = scroll->findChild<QWidget*>(name);
            if (!field || !field->isVisible()) {
                check(false, description + " visible " + name);
                continue;
            }
            const auto* viewport = scroll->viewport();
            const int left = field->mapTo(viewport, QPoint()).x();
            check(left >= 0 && field->width() > 0 && left + field->width() <= viewport->width(),
                  description + " reachable " + name);
        }
    }

    void maskControls() {
        h.selectClip(0, 0);
        auto* dock = window.findChild<QDockWidget*>("panelMasks");
        auto* area = window.findChild<QScrollArea*>("maskScroll");
        if (!dock || !area) {
            check(false, "mask panel accessible");
            return;
        }
        dock->raise();
        h.createMask();
        h.pump(95);
        auto* editor = area->findChild<QWidget*>("maskSelectionTools");
        if (!editor || !editor->isVisible() || !editor->isEnabled() || !h.maskList()->currentItem()) {
            check(false, "clip mask has editable controls");
            return;
        }
        controls(editor);
        capture("mask-controls", area->widget());
        const auto overflow = area->horizontalScrollBar()->maximum();
        std::printf("[AUDIT] Mask controls: width %d, horizontal overflow %d\n", area->viewport()->width(), overflow);
        check(overflow == 0, "selected mask fits the compact dock");
        const auto sliders = editor->findChildren<QSlider*>();
        check(sliders.size() == 3, "feather, opacity and expansion sliders");
        for (auto* slider : sliders) {
            area->ensureWidgetVisible(slider);
            slider->setFocus(Qt::TabFocusReason);
            const auto before = Project::instance().toJson();
            const int previous = slider->value();
            h.keyPress(slider, previous < slider->maximum() ? Qt::Key_Right : Qt::Key_Left);
            check(slider->value() != previous && Project::instance().toJson() != before, "key adjusts mask property");
            h.undo()->trigger();
            h.pump(60);
            h.selectClip(0, 0);
            check(slider->value() == previous && Project::instance().toJson() == before, "undo restores mask property");
        }
        h.timeline()->trackToggleRequested(0, "lock");
        h.selectClip(0, 0);
        h.pump(60);
        check(!editor->isEnabled() && h.maskList()->currentItem(), "locked mask remains inspectable, not editable");
        const auto locked = Project::instance().toJson();
        const auto history = AppState::instance().undoStepNames();
        h.duplicateSelectedMask();
        h.setMaskColor("#2196F3");
        h.keyframeMask();
        h.removeSelectedMask();
        h.createMask();
        check(locked == Project::instance().toJson(), "context commands and drawing cannot edit locked masks");
        check(history == AppState::instance().undoStepNames(), "rejected mask edits create no undo steps");
        h.timeline()->trackToggleRequested(0, "lock");
        h.selectClip(0, 0);
        check(editor->isEnabled(), "mask editing restored by unlock");
    }

    void adjacentEffectKeys() {
        auto* toggle = window.findChild<QPushButton*>("keyToggle_blurriness");
        auto* graph = window.findChild<QWidget*>("keyCurve_blurriness");
        auto* mode = window.findChild<QComboBox*>("keyInterpolation_blurriness");
        if (!toggle || !graph || !mode) {
            check(false, "inspector keyframe controls present");
            return;
        }
        const auto& tracks = Project::instance().getTracks();
        const auto sample = [&]() -> AnimationCurve {
            for (const auto& track : tracks) {
                for (const auto& clip : track.clips) {
                    for (const auto& effect : clip.effects) {
                        for (const auto& parameter : effect.parameters) {
                            if (parameter.name == "blurriness") return parameter.curve;
                        }
                    }
                }
            }
            return {};
        };
        const double first = h.playhead();
        const auto before = Project::instance().toJson();
        toggle->click();
        const auto firstOnly = Project::instance().toJson();
        h.scrub(first + 1.0 / 30.0);
        toggle->click();
        h.pump(60);
        check(sample().getKeyframes().size() == 2 && toggle->isChecked() && mode->isEnabled() && graph->isVisible(),
              "two adjacent Inspector keys expose the animation controls");
        inspectorFit("animated");
        auto* back = window.findChild<QPushButton*>("keyPrevious_blurriness");
        auto* next = window.findChild<QPushButton*>("keyNext_blurriness");
        check(back && back->isEnabled() && next && !next->isEnabled(), "navigation at second key");
        if (back && next) {
            back->click();
            check(std::abs(h.playhead() - first) < 1e-6 && !back->isEnabled() && next->isEnabled(),
                  "navigate to first key");
            next->click();
            check(std::abs(h.playhead() - first - 1.0 / 30.0) < 1e-6, "navigate to next key");
        }
        const auto both = Project::instance().toJson();
        toggle->click();
        const auto left = sample();
        std::printf("[AUDIT] Keys retained after removing the second of two adjacent keys: %zu\n",
                    left.getKeyframes().size());
        check(left.getKeyframes().size() == 1 && left.hasKeyframeAt(first, 1e-6) &&
              Project::instance().toJson() == firstOnly, "removing a key preserves its neighbor");
        h.undo()->trigger();
        h.pump(80);
        check(Project::instance().toJson() == both, "undo key removal restores both keys");
        h.scrub(first + 0.12);
        auto* restored = window.findChild<QWidget*>("keyCurve_blurriness");
        const auto history = AppState::instance().undoStepNames();
        check(restored && restored->isVisible(), "curve available after undo");
        if (restored) h.rightClick(restored, restored->rect().center());
        check(AppState::instance().undoStepNames() == history && Project::instance().toJson() == both,
              "removing at an empty time does not create history");
        h.undo()->trigger();
        h.pump(50);
        h.undo()->trigger();
        h.pump(50);
        h.scrub(first);
        check(before == Project::instance().toJson(), "two undos remove only the new keys");
    }

    void lockEffects() {
        auto* stack = h.effectsList();
        auto* remove = window.findChild<QPushButton*>("removeStackEffect");
        if (!stack || !remove || stack->count() != 1) {
            check(false, "effect stack populated");
            return;
        }
        const auto before = Project::instance().toJson();
        stack->setCurrentRow(0);
        check(remove->isEnabled(), "unlocked effect can be removed");
        h.timeline()->trackToggleRequested(0, "lock");
        h.pump(40);
        h.selectClip(0, 0);
        stack->setCurrentRow(0);
        const auto* row = stack->itemWidget(stack->currentItem());
        const auto* toggle = row ? row->findChild<QCheckBox*>("effectEnabled") : nullptr;
        const auto* target = row ? row->findChild<QComboBox*>("effectAppliesTo") : nullptr;
        check(toggle && target && !toggle->isEnabled() && !target->isEnabled() &&
              !remove->isEnabled() && !stack->dragEnabled(), "locked effect stack is read-only");
        const auto locked = Project::instance().toJson();
        remove->click();
        check(locked == Project::instance().toJson(), "locked remove cannot mutate effects");
        h.timeline()->trackToggleRequested(0, "lock");
        h.pump(40);
        h.selectClip(0, 0);
        stack->setCurrentRow(0);
        if (stack->currentItem()) h.activeEffectSelected(stack->currentItem());
        check(Project::instance().toJson() == before && remove->isEnabled(), "unlock restores editing without data changes");
    }

    void editCustomMode() {
        const auto before = Project::instance().toJson();
        auto* direction = window.findChild<QComboBox*>("choice_dimensions");
        auto* dimension = window.findChild<QDoubleSpinBox*>("parameter_dimensions");
        if (!direction || !dimension) {
            check(false, "effect mode controls present");
            return;
        }
        check(direction->count() == 3 && direction->itemText(1) == "Horizontal", "named effect options");
        check(dimension->text() == "#0" && dimension->toolTip().contains("mode", Qt::CaseInsensitive),
              "numeric mode is labeled, not shown as an unexplained decimal");
        dimension->setFocus();
        dimension->selectAll();
        auto* editor = dimension->findChild<QLineEdit*>();
        if (editor) {
            editor->insert(dimension->locale().toString(0.5, 'f', 1));
            h.keyPress(dimension, Qt::Key_Return);
        }
        check(dimension->value() == 0.5 && direction->currentIndex() == -1 && direction->placeholderText() == "Custom",
              "typing a fractional mode preserves the exact custom value");
        direction->setFocus();
        h.undo()->trigger();
        h.pump(60);
        check(before == Project::instance().toJson(), "undo typed custom mode");
    }

    void editEffect() {
        const auto before = Project::instance().toJson();
        auto* slider = window.findChild<QSlider*>("slider_blurriness");
        auto* value = window.findChild<QDoubleSpinBox*>("parameter_blurriness");
        auto* direction = window.findChild<QComboBox*>("choice_dimensions");
        auto* dimension = window.findChild<QDoubleSpinBox*>("parameter_dimensions");
        if (!slider || !value || !direction || !dimension) {
            check(false, "inspector present after undo");
            return;
        }
        slider->setSliderDown(true);
        slider->setValue(350);
        slider->setValue(450);
        slider->setSliderDown(false);
        check(value->value() == 90.0 && before != Project::instance().toJson(), "slider and typed value agree");
        direction->setFocus();
        h.keyPress(direction, Qt::Key_Down);
        h.pump(40);
        check(dimension->value() == 1 && direction->currentText() == "Horizontal", "keyboard changes effect mode");
        h.undo()->trigger();
        h.pump(60);
        check(before != Project::instance().toJson(), "undo one mode change, not slider");
        h.undo()->trigger();
        h.pump(60);
        check(before == Project::instance().toJson(), "one slider gesture, one undo");
    }

    void themes() {
        auto& manager = ThemeManager::instance();
        const auto original = manager.current();
        const auto before = Project::instance().toJson();
        const auto saved = QSettings().value("Appearance/Theme");
        QWidget isolated;
        isolated.setStyleSheet("color: #FF4F91;");
        isolated.ensurePolished();
        isolated.setStyleSheet({});
        const auto light = [](QColor c) {
            const auto linear = [](double v) {
                return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
            };
            return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF()) + 0.05;
        };
        auto contrast = [light](QColor a, QColor b) {
            return std::max(light(a), light(b)) / std::min(light(a), light(b));
        };
        int count = 0;
        for (const auto& name : manager.themeNames()) {
            if (!manager.find(name)->builtIn) continue;
            ++count;
            check(manager.setCurrent(name, false), "apply " + name);
            h.pump(60);
            const auto& p = manager.palette();
            check(contrast(p.ink, p.surface) >= 4.5 && contrast(p.inkMuted, p.canvas) >= 4.5 &&
                  contrast(p.ink, p.accentSelected) >= 4.5 && contrast(p.accentInk, p.accent) >= 4.5,
                  "text, selected row and action contrast: " + name);
            inspectorFit(name);
            if (name == "Z Light") capture("light");
            check(isolated.styleSheet().isEmpty(), "cleared local style stays cleared");
        }
        Theme large = original;
        large.fontSize = 16;
        large.name = "Large type test";
        manager.preview(large);
        h.pump(75);
        canvas(1100, 700);
        inspectorFit("large type");
        canvas(960, 600);
        inspectorFit("large type compact");
        capture("large-inspector", window.findChild<QScrollArea*>("inspectorScroll"));
        manager.preview(original);
        h.pump(80);
        check(count >= 7 && before == Project::instance().toJson() && saved == QSettings().value("Appearance/Theme"),
              "preview themes leave project and saved preference alone");
    }

    void themeFiles(const QString& dir) {
        auto& manager = ThemeManager::instance();
        const auto prior = manager.current();
        const auto saved = QSettings().value("Appearance/Theme");
        const auto before = Project::instance().toJson();
        const QDir folder(manager.themesDirectory());
        if (folder.absolutePath() != QDir(dir + "/themes").absolutePath()) {
            check(false, "theme tests require the test instance's temporary store");
            return;
        }
        const auto custom = manager.uniqueName("Z Pink Copy");
        const auto path = folder.filePath("Z_Pink_Copy.json");
        const auto accent = QColor("#56b8ce");
        h.setDialogHandler([&](QWidget* modal) {
            if (auto* picker = qobject_cast<QColorDialog*>(modal)) {
                picker->setCurrentColor(accent);
                picker->accept();
                return true;
            }
            if (auto* question = qobject_cast<QMessageBox*>(modal)) {
                if (question->windowTitle() != "Delete Theme") return false;
                question->button(QMessageBox::Yes)->click();
                return true;
            }
            return qobject_cast<PreferencesDialog*>(modal) != nullptr;
        });
        for (bool commit : {false, true}) {
            PreferencesDialog prefs(&window);
            prefs.showTab("Appearance");
            prefs.show();
            auto* list = prefs.findChild<QComboBox*>("themeChoice");
            auto* copy = prefs.findChild<QPushButton*>("duplicateTheme");
            auto* swatch = prefs.findChild<QPushButton*>("theme_accent");
            auto* radius = prefs.findChild<QSpinBox*>("themeRadius");
            auto* buttons = prefs.findChild<QDialogButtonBox*>();
            if (!list || !copy || !swatch || !radius || !buttons) {
                check(false, "theme controls available");
                prefs.reject();
                break;
            }
            list->setCurrentText("Z Pink");
            check(!swatch->isEnabled() && !radius->isEnabled(), "built-in theme remains read-only");
            copy->click();
            check(list->currentText() == custom && radius->isEnabled() && swatch->isEnabled(), "editable theme copy");
            swatch->click();
            radius->setValue(9);
            list->setCurrentText("Z Light");
            list->setCurrentText(custom);
            check(manager.current().accent == accent && radius->value() == 9, "custom color and radius survive browsing");
            check(!manager.find(custom) && !QFile::exists(path), "no copy published before OK");
            buttons->button(commit ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel)->click();
            check(!prefs.isVisible(), "preferences action closes dialog");
            if (!commit) {
                check(manager.current() == prior && !QFile::exists(path) && !manager.find(custom), "cancel discards copy");
            }
        }
        QString error;
        const auto stored = ThemeManager::readTheme(path, &error);
        check(stored && stored->accent == accent && stored->cornerRadius == 9 && manager.current().name == custom,
              "OK stores exact edited theme");
        if (stored) {
            const auto originalBytes = bytes(path);
            for (bool commit : {false, true}) {
                PreferencesDialog prefs(&window);
                prefs.showTab("Appearance");
                prefs.show();
                auto* remove = prefs.findChild<QPushButton*>("deleteTheme");
                auto* buttons = prefs.findChild<QDialogButtonBox*>();
                if (!remove || !buttons) {
                    check(false, "delete theme action available");
                    prefs.reject();
                    break;
                }
                remove->click();
                check(bytes(path) == originalBytes && manager.current().builtIn, "delete is a preview until OK");
                buttons->button(commit ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel)->click();
                if (!commit) check(bytes(path) == originalBytes && manager.current().name == custom, "cancel restores theme");
                else check(!QFile::exists(path) && !manager.find(custom), "OK removes only the selected custom theme");
            }
            check(manager.applyCustomChanges({{custom, *stored}}, {}, &error), "create external conflict fixture");
            QFile edited(path);
            check(edited.open(QIODevice::Append) && edited.write("\n") == 1, "external file edit");
            edited.close();
            const auto external = bytes(path);
            check(!manager.applyCustomChanges({}, {custom}, &error) && !error.isEmpty() && bytes(path) == external,
                  "external theme edit prevents deletion");
            Theme another = *stored;
            another.name = "A second theme";
            check(!manager.applyCustomChanges({{another.name, another}, {custom, *stored}}, {}, &error) &&
                  !manager.find(another.name) && !QFile::exists(folder.filePath("A_second_theme.json")) && bytes(path) == external,
                  "external conflict rejects whole change set before writing");
            check(edited.open(QIODevice::WriteOnly | QIODevice::Truncate) && edited.write(originalBytes) == originalBytes.size(),
                  "restore conflict fixture");
            edited.close();
            check(manager.applyCustomChanges({}, {custom}, &error), "remove temporary custom theme");
        }
        manager.preview(prior);
        if (saved.isValid()) QSettings().setValue("Appearance/Theme", saved);
        else QSettings().remove("Appearance/Theme");
        h.setDialogHandler({});
        check(before == Project::instance().toJson(), "theme customization does not change project");
    }

    void dialogs() {
        const auto project = Project::instance().toJson();
        auto& theme = ThemeManager::instance();
        const auto original = theme.current();
        const auto saved = QSettings().value("Appearance/Theme");
        h.setDialogHandler([](QWidget* widget) { return qobject_cast<PreferencesDialog*>(widget) != nullptr; });
        {
            PreferencesDialog prefs(&window);
            prefs.showTab("Appearance");
            prefs.show();
            h.pump(60);
            auto* tabs = prefs.findChild<QTabWidget*>("preferencePages");
            check(tabs && tabs->count() >= 6, "settings categories");
            if (tabs) {
                for (int index = 0; index < tabs->count(); ++index) {
                    tabs->setCurrentIndex(index);
                    h.pump(30);
                    auto* page = tabs->currentWidget();
                    check(page->isVisible(), "settings page: " + tabs->tabText(index));
                    controls(page);
                    for (auto* option : page->findChildren<QCheckBox*>()) {
                        if (!option->isVisible() || !option->isEnabled()) continue;
                        const bool initial = option->isChecked();
                        option->click();
                        check(option->isChecked() != initial, "change " + option->text());
                        option->click();
                        check(option->isChecked() == initial, "restore " + option->text());
                    }
                }
                prefs.showTab("Appearance");
            }
            capture("preferences", &prefs);
            auto* themeBox = prefs.findChild<QComboBox*>("themeChoice");
            auto* device = prefs.findChild<QComboBox*>("audioDeviceChoice");
            auto* reset = prefs.findChild<QPushButton*>("resetPreferences");
            auto* buttons = prefs.findChild<QDialogButtonBox*>();
            auto* page = prefs.findChild<QScrollArea*>("appearancePage");
            check(themeBox && device && reset && buttons && page, "preference editing controls");
            if (themeBox && device && reset && buttons && page) {
                themeBox->setCurrentText("Z Light");
                h.pump(60);
                check(theme.current().name == "Z Light", "live theme preview");
                prefs.resize(510, 340);
                h.pump(50);
                check(page->verticalScrollBar()->maximum() > 0 && page->horizontalScrollBar()->maximum() == 0,
                      "compact appearance page scrolls vertically");
                check(prefs.rect().contains(buttons->geometry()), "preferences commands remain visible");
                device->addItem("Disconnected device", "test-disconnected");
                device->setCurrentIndex(device->count() - 1);
                reset->click();
                check(device->currentIndex() == 0, "defaults restore system audio");
                prefs.showTab("Shortcuts");
                auto* filter = prefs.findChild<QLineEdit*>("shortcutFilter");
                if (filter) {
                    filter->setText("view");
                    h.keyPress(filter, Qt::Key_Escape);
                    check(filter->text().isEmpty() && prefs.isVisible(), "Escape clears a filter before dismissing");
                }
                themeBox->setCurrentText("Z Light");
                buttons->button(QDialogButtonBox::Cancel)->click();
            }
        }
        h.setDialogHandler({});
        check(theme.current() == original && saved == QSettings().value("Appearance/Theme"), "cancel restores theme");
        int opened = 0;
        h.markRange(0.5, 2.5);
        h.setDialogHandler([&](QWidget* widget) {
            auto* dialog = qobject_cast<QDialog*>(widget);
            if (!dialog || dialog->objectName() != "exportOptions") return false;
            if (++opened != 1) {
                dialog->reject();
                return true;
            }
            auto* expand = dialog->findChild<QPushButton*>("exportAdvanced");
            auto* scroll = dialog->findChild<QScrollArea*>("exportFields");
            auto* choose = dialog->findChild<QPushButton*>("chooseExportDestination");
            auto* summary = dialog->findChild<QLabel*>("exportSummary");
            auto* range = dialog->findChild<QComboBox*>("exportRange");
            auto* audio = dialog->findChild<QCheckBox*>("exportAudio");
            auto* normalize = dialog->findChild<QCheckBox*>("exportNormalizeLoudness");
            check(expand && choose && summary && scroll && range && audio && normalize, "export form");
            if (expand && choose && summary && scroll && range && audio && normalize) {
                check(summary->text().contains("In/Out") && summary->text().contains("2.00 s"), "marked range summarized");
                range->setCurrentIndex(0);
                check(summary->text().contains("Entire timeline"), "export range summary changes");
                expand->click();
                controls(dialog);
                audio->click();
                check(!normalize->isEnabled() && summary->text().contains("No audio"), "dependent audio controls");
                dialog->resize(448, 340);
                dialog->layout()->activate();
                check(dialog->rect().contains(choose->geometry()) && choose->isVisible(), "destination pinned below export settings");
                check(dialog->rect().contains(summary->geometry()) && summary->geometry().bottom() < choose->geometry().top(),
                      "export summary does not cover destination");
            }
            dialog->reject();
            return true;
        });
        h.exportVideo();
        h.setDialogHandler({});
        h.markRange(-1, -1);
        check(opened == 1 && project == Project::instance().toJson(), "canceling application dialogs preserves timeline");
    }

    void windowStates() {
        const auto original = window.saveGeometry();
        const auto before = Project::instance().toJson();
        const auto state = window.saveState(2);
        auto* dock = window.findChild<QDockWidget*>("panelInspector");
        if (!dock) {
            check(false, "inspector panel for layout check");
            return;
        }
        const auto screen = window.screen()->availableGeometry();
        const auto constrained = DialogLayout::contained(QRect(screen.right() + 3000, -5000, 440, 465), screen);
        check(screen.contains(constrained), "off-screen dialog clamped");
        check(!h.restorePanels("invalid") && !dock->isFloating(), "corrupt state rejected");
        dock->setFloating(true);
        dock->move(screen.right() + 10000, screen.top() - 10000);
        h.pump(35);
        const auto absentDisplay = window.saveState(2);
        check(h.restorePanels(state) && h.restorePanels(absentDisplay), "restore saved floating dock");
        h.pump(60);
        check(dock->isFloating() && dock->screen()->availableGeometry().intersects(dock->frameGeometry()),
              "restored window title is reachable after losing a monitor");
        h.editWorkspace();
        h.pump(80);
        check(!dock->isFloating() && !dock->isHidden(), "default workspace restores dock");
        window.showMaximized();
        h.pump(80);
        check(window.isMaximized(), "maximize editor");
        window.showFullScreen();
        h.pump(80);
        check(window.isFullScreen(), "full screen editor");
        window.showNormal();
        window.restoreGeometry(original);
        check(h.restorePanels(state), "restore dock state");
        h.pump(80);
        check(before == Project::instance().toJson(), "layout operations are not edits");
    }

    void layout(const QString& source) {
        const auto original = window.saveState();
        const auto size = window.size();
        const auto bar = window.menuBar();
        check(bar != nullptr, "editor menu");
        h.markSaved();
        if (auto* fresh = h.action("&New Project")) fresh->trigger();
        auto* project = window.findChild<QDockWidget*>("panelProject");
        auto* effectControls = h.effectControlsDock();
        if (project) project->raise();
        if (effectControls) effectControls->raise();
        canvas(834, 462);
        canvas(1100, 700);
        canvas(960, 600);
        check(h.effectsList()->count() == 0 && !h.effectsList()->accessibleDescription().isEmpty() &&
              h.maskList()->count() == 0 && !h.maskList()->accessibleDescription().isEmpty(),
              "empty panels describe next steps without fake values");
        if (window.height() < 580) {
            h.editWorkspace();
            h.pump(80);
            auto* timeline = window.findChild<QDockWidget*>("panelTimeline");
            check(timeline && timeline->height() <= 230 && window.centralWidget()->height() >= 185,
                  "default compact layout leaves space for the monitor");
        }
        capture("compact");
        menuTour();
        for (auto* toolbar : window.findChildren<QToolBar*>()) controls(toolbar);
        const auto before = h.nowNs();
        h.importMedia(source);
        check(h.waitUntil([&] { return !h.importBusy() && !h.pendingPreview(); }, 30000), "media ready");
        h.pump(80);
        std::printf("[POLISH] media and preview + 80ms %.2f ms\n", (h.nowNs() - before) * 1e-6);
        if (Project::instance().getTracks().empty()) {
            check(false, "picture ready");
            return;
        }
        searchMedia();
        if (project) capture("project-tracks", project);
        panelTour();
        if (project) project->raise();
        if (effectControls) effectControls->raise();
        h.selectClip(0, 0);
        h.scrub(1.0);
        canvas(960, 600);
        canvas(1400, 850);
        h.timeline()->fitSequence();
        h.applyEffect("gaussian_blur");
        auto* library = window.findChild<QDockWidget*>("panelEffects");
        if (library) library->raise();
        auto* input = window.findChild<QLineEdit*>("effectSearch");
        if (input) input->setText("gaussian blur");
        h.pump(100);
        inspectorFit("editing");
        capture("editing");
        reloadShaders();
        if (auto* scroll = window.findChild<QScrollArea*>("inspectorScroll")) controls(scroll);
        themes();
        canvas(960, 600);
        inspectorFit("compact");
        editCustomMode();
        editEffect();
        adjacentEffectKeys();
        lockEffects();
        dialogs();
        windowStates();
        canvas(834, 462);
        maskControls();
        if (input) input->clear();
        if (project) project->raise();
        window.resize(size);
        window.restoreState(original);
        h.markSaved();
    }

private:
    EditorHarness& h;
    MainWindow& window;
};
} // namespace

int testProductPolish(EditorHarness& h, const QString& dir, const QString& first, const QString& second) {
    PolishChecks test(h);
    test.layout(first);
    test.archive(dir, second);
    test.sequence(dir);
    test.themeFiles(dir);
    std::printf("[AUDIT] visible button observations=%d disabled=%d opened dropdowns=%d\n",
                test.visibleButtons, test.disabledButtons, test.dropdowns);
    return test.issues;
}
