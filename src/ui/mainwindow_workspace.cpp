#include "mainwindow.h"
#include "ui/editorcontrols.h"
#include "core/premiere.h"
#include "core/shortcutmanager.h"
#include "ui/preferencesdialog.h"
#include "ui/thememanager.h"

#include "ui/dialoglayout.h"
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QGridLayout>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QStyle>
#include <QTabBar>
#include <QTimer>
#include <algorithm>
#include <functional>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMap>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QSet>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QStatusBar>

namespace {
constexpr int kLayoutVersion = 2;
const QStringList kPresetWorkspaces = {"Editing", "Effects", "Spatial FX", "Timeline Focus"};

int defaultTimelineHeight(int windowHeight) {
    return std::clamp(windowHeight - 350, 180, 240);
}

QString sanitizeWorkspaceName(QString name) {
    name.replace('/', '-').replace('\\', '-');
    return name.trimmed();
}

// the application's own settings (Z-Creative / Z in the app; the tests use
// their own application name, so they never touch the real layout)
QSettings appSettings() { return QSettings(); }

// place docks missing from older layouts at their defaults
const QStringList kPanelsAddedLater = {"panelEffectControls", "panelHistory", "panelMarkers", "panelSourceMonitor", "panelScopes",
                                       "panelAudioMixer", "panelSpatialView", "panelSpatialScene"};
// these only come out in their own workspace, or from the window menu
const QStringList kSpatialPanels = {"panelSpatialView", "panelSpatialScene"};
}

namespace {
// accept file drops only on the empty monitor to preserve editing gestures
class StartSurface final : public QFrame {
public:
    explicit StartSurface(QWidget* parent) : QFrame(parent) {
        setObjectName("startSurface");
        setAcceptDrops(true);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        auto* surface = new QVBoxLayout(this);
        surface->setContentsMargins(12, 8, 12, 8);
        card = new QFrame(this);
        card->setObjectName("startCard");
        auto* layout = new QVBoxLayout(card);
        layout->setContentsMargins(18, 20, 18, 20);
        layout->setSpacing(6);
        title = new QLabel("Drop media here", card);
        title->setProperty("zRole", "welcome");
        layout->addWidget(title, 0, Qt::AlignHCenter);
        detail = new QLabel("Clips are added in order on the timeline.", card);
        detail->setProperty("zRole", "lead");
        detail->setWordWrap(true);
        detail->setAlignment(Qt::AlignCenter);
        layout->addWidget(detail);
        auto* buttons = new QHBoxLayout();
        buttons->setSpacing(8);
        buttons->addStretch();
        importVideo = new QPushButton("Import media", card);
        importVideo->setObjectName("startImport");
        importVideo->setProperty("zRole", "primary");
        buttons->addWidget(importVideo);
        openProject = new QPushButton("Open project", card);
        openProject->setObjectName("startOpen");
        buttons->addWidget(openProject);
        buttons->addStretch();
        layout->addLayout(buttons);
        surface->addWidget(card, 0, Qt::AlignCenter);
    }

    QPushButton* importVideo;
    QPushButton* openProject;
    std::function<void(const QStringList&)> importFiles;
    std::function<void(const QString&)> placeItem;
    std::function<void(const QString&)> importProject;

protected:
    void resizeEvent(QResizeEvent* event) override {
        QFrame::resizeEvent(event);
        const int primaryHeight = std::max(importVideo->sizeHint().height(), openProject->sizeHint().height());
        const int withTitle = primaryHeight + title->sizeHint().height() + 44;
        const bool roomy = height() >= withTitle + detail->fontMetrics().height() * 2 + 36;
        const int inset = roomy ? 18 : UiMetrics::inset;
        card->layout()->setContentsMargins(inset, inset, inset, inset);
        detail->setVisible(roomy);
        title->setVisible(height() >= withTitle);
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        const QMimeData* data = event->mimeData();
        const bool project = !droppedProject(data).isEmpty();
        if (!project && !data->hasFormat(MediaPool::kMediaMime) && MediaPool::droppedMedia(data).isEmpty()) return;
        highlight(true, project);
        event->acceptProposedAction();
    }

    void dragLeaveEvent(QDragLeaveEvent* event) override {
        highlight(false);
        event->accept();
    }

    void dropEvent(QDropEvent* event) override {
        highlight(false);
        const QMimeData* data = event->mimeData();
        const QString project = droppedProject(data);
        if (!project.isEmpty()) {
            event->acceptProposedAction();
            // after the drop finishes, the import may open dialogs
            QTimer::singleShot(0, this, [this, project] { importProject(project); });
            return;
        }
        const QString id = QString::fromUtf8(data->data(MediaPool::kMediaMime));
        if (!id.isEmpty()) {
            event->acceptProposedAction();
            placeItem(id);
        } else {
            const auto paths = MediaPool::droppedMedia(data);
            if (paths.isEmpty()) return;
            event->acceptProposedAction();
            importFiles(paths);
        }
    }

private:
    QFrame* card;
    QLabel* title;
    QLabel* detail;

    // a single premiere project dropped on its own
    static QString droppedProject(const QMimeData* data) {
        if (!data || !data->hasUrls() || data->urls().size() != 1 || !data->urls().front().isLocalFile()) return {};
        const QString path = data->urls().front().toLocalFile();
        return Premiere::isProjectPath(path) ? path : QString();
    }

    void highlight(bool on, bool project = false) {
        title->setText(!on ? "Drop media here" : project ? "Release to import the Premiere Pro project" : "Release to add to timeline");
        card->setProperty("dragging", on);
        card->style()->unpolish(card);
        card->style()->polish(card);
        card->update();
    }
};
} // namespace

QWidget* MainWindow::createStartSurface() {
    auto* surface = new StartSurface(centralWidget());
    bindShortcutTooltip(surface->importVideo, "Import videos, pictures, GIFs or audio in order on the timeline", "file.import");
    bindShortcutTooltip(surface->openProject, "Open a saved Z project", "file.open_project");
    connect(surface->importVideo, &QPushButton::clicked, importAct, &QAction::trigger);
    connect(surface->openProject, &QPushButton::clicked, openAct, &QAction::trigger);
    surface->importFiles = [this](const QStringList& paths) { importMediaFiles(paths); };
    surface->placeItem = [this](const QString& id) { timelinePanel->mediaDropped(-1, 0.0, id, false); };
    surface->importProject = [this](const QString& path) { importPremiereProject(path); };
    return surface;
}

void MainWindow::updateEditingContext() {
    const auto& tracks = Project::instance().getTracks();
    const bool hasClips = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& t) { return !t.clips.empty(); });
    if (startSurface) startSurface->setVisible(!hasClips);
    if (exportAct) {
        const bool picture = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& t) {
            return t.type == TimelineTrackType::Video && !t.clips.empty();
        });
        exportAct->setEnabled(picture);
    }
    if (cutAct) cutAct->setEnabled(hasClips);
    if (projectInfoStatusLabel) projectInfoStatusLabel->setVisible(hasClips || !tracks.empty());
}

void MainWindow::revealPanel(const QString& objectName) {
    if (auto* dock = panelByName(objectName)) {
        dock->show();
        dock->raise();
        if (dock->isFloating()) dock->activateWindow();
    }
}

void MainWindow::updateDockTabs() {
    // limit tab sizing changes to dock groups, not nested tabs
    for (QTabBar* tabs : findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly)) {
        tabs->setUsesScrollButtons(true);
        tabs->setElideMode(Qt::ElideNone);
        tabs->setAccessibleName("Workspace panels");
        for (int i = 0; i < tabs->count(); ++i) tabs->setTabToolTip(i, tabs->tabText(i));
    }
}

QStringList MainWindow::panelNames() const {
    QStringList names;
    for (QDockWidget* dock : panelDocks) names << dock->objectName();
    return names;
}

void MainWindow::placePanelsMissingFrom(const QStringList& known) {
    QDockWidget* inspector = panelByName("panelInspector");
    if (!inspector || dockWidgetArea(inspector) == Qt::NoDockWidgetArea) return;
    bool placed = false;
    for (QDockWidget* dock : panelDocks) {
        if (dock == inspector || known.contains(dock->objectName())) continue;
        dock->setFloating(false);
        tabifyDockWidget(inspector, dock);
        dock->setVisible(!kSpatialPanels.contains(dock->objectName()));
        placed = true;
    }
    if (placed) inspector->raise();
}

bool MainWindow::restoreLayout(const QByteArray& state, const QVariant& docks) {
    if (state.isEmpty()) return false;
    const auto previous = saveState(kLayoutVersion);
    if (!restoreState(state, kLayoutVersion)) {
        restoreState(previous, kLayoutVersion);
        return false;
    }
    QStringList known = docks.toStringList();
    if (!docks.isValid()) {
        known = panelNames();
        for (const QString& later : kPanelsAddedLater) known.removeAll(later);
    }
    placePanelsMissingFrom(known);
    for (auto* panel : panelDocks) {
        if (!panel->isFloating()) continue;
        const auto frame = panel->frameGeometry();
        const auto screens = QApplication::screens();
        // preserve layouts spanning displays as long as the title is reachable
        const QRect title(frame.topLeft(), QSize(frame.width(), 24));
        if (std::any_of(screens.begin(), screens.end(), [&title](const QScreen* screen) {
                const auto overlap = screen->availableGeometry().intersected(title);
                return overlap.width() >= 64 && overlap.height() >= 12;
            })) continue;
        const auto available = DialogLayout::workArea(this);
        const auto visible = DialogLayout::contained(frame, available);
        panel->resize(panel->size().boundedTo(available.size()));
        panel->move(visible.topLeft());
    }
    updateDockTabs();
    return true;
}

QDockWidget* MainWindow::panelByName(const QString& objectName) const {
    for (QDockWidget* dock : panelDocks) {
        if (dock->objectName() == objectName) return dock;
    }
    return nullptr;
}

namespace {
QString actionLabel(QString text) {
    // strip menu mnemonics without removing literal ampersands (&&)
    return text.replace("&&", "\x01").remove('&').replace("\x01", "&").section('\t', 0, 0);
}

class CommandSearch final : public QFrame {
public:
    explicit CommandSearch(QWidget* parent) : QFrame(parent, Qt::Popup) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("commandSearch");
        setAccessibleName("Find commands and panels");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(10, 10, 10, 10);
        input = new QLineEdit(this);
        input->setObjectName("commandQuery");
        input->setAccessibleName("Find a command, effect, panel or workspace");
        input->setPlaceholderText("Search actions, effects or shortcuts…");
        enableClearButton(input, "Clear command search");
        input->installEventFilter(this);
        layout->addWidget(input);
        results = new QTreeWidget(this);
        results->setObjectName("commandResults");
        results->setAccessibleName("Matching commands");
        results->setColumnCount(3);
        results->setHeaderHidden(true);
        results->setRootIsDecorated(false);
        results->setUniformRowHeights(true);
        results->setFocusPolicy(Qt::NoFocus);
        results->header()->setStretchLastSection(false);
        results->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        results->header()->setSectionResizeMode(1, QHeaderView::Fixed);
        results->header()->setSectionResizeMode(2, QHeaderView::Fixed);
        layout->addWidget(results, 1);
        footer = new QLabel(this);
        layout->addWidget(footer);
        connect(input, &QLineEdit::textChanged, this, &CommandSearch::filter);
        connect(input, &QLineEdit::returnPressed, this, [this] { choose(results->currentItem()); });
        connect(results, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) { choose(item); });
    }

    void add(const QString& label, const QString& category, const QString& keys, const QString& aliases,
             std::function<void()> run) {
        entries.push_back({label, category, keys, (label + " " + category + " " + keys + " " + aliases).toLower(), std::move(run)});
    }

    void present() {
        filter({});
        const auto screen = parentWidget()->screen()->availableGeometry().adjusted(8, 8, -8, -8);
        const auto size = QSize(640, 398).boundedTo(parentWidget()->size() - QSize(32, 80));
        const auto pos = parentWidget()->mapToGlobal(QPoint((parentWidget()->width() - size.width()) / 2, 62));
        setGeometry(DialogLayout::contained(QRect(pos, size), screen));
        show();
        input->setFocus(Qt::PopupFocusReason);
    }

protected:
    bool eventFilter(QObject* obj, QEvent* event) override {
        if (obj == input && event->type() == QEvent::ShortcutOverride) {
            // typing a tool letter or stepping through results must not edit the timeline
            event->accept();
            return true;
        }
        if (obj != input || event->type() != QEvent::KeyPress) return false;
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Escape) {
            close();
            return true;
        }
        if (key != Qt::Key_Down && key != Qt::Key_Up && key != Qt::Key_PageDown && key != Qt::Key_PageUp) return false;
        int row = results->indexOfTopLevelItem(results->currentItem());
        const int count = results->topLevelItemCount();
        if (count) {
            if (key == Qt::Key_Down || key == Qt::Key_Up) row = (row + (key == Qt::Key_Down ? 1 : -1) + count) % count;
            else row = std::clamp(row + (key == Qt::Key_PageDown ? 8 : -8), 0, count - 1);
            results->setCurrentItem(results->topLevelItem(row));
        }
        return true;
    }

private:
    struct Entry {
        QString label, category, keys, terms;
        std::function<void()> run;
    };
    std::vector<Entry> entries;
    QLineEdit* input;
    QTreeWidget* results;
    QLabel* footer;

    void filter(const QString& query) {
        const QString search = query.simplified().toLower();
        const auto words = search.split(' ', Qt::SkipEmptyParts);
        std::vector<int> matches;
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            if (std::all_of(words.begin(), words.end(), [&](const QString& word) { return entries[i].terms.contains(word); })) {
                matches.push_back(i);
            }
        }
        if (!search.isEmpty()) {
            const auto score = [&](int index) {
                const QString& label = entries[index].label;
                if (label.compare(search, Qt::CaseInsensitive) == 0 ||
                    entries[index].keys.compare(search, Qt::CaseInsensitive) == 0) return 0;
                if (label.startsWith(search, Qt::CaseInsensitive)) return 1;
                return label.contains(search, Qt::CaseInsensitive) ? 2 : 3;
            };
            std::stable_sort(matches.begin(), matches.end(), [&](int a, int b) { return score(a) < score(b); });
        }
        results->setUpdatesEnabled(false);
        results->clear();
        const auto metrics = results->fontMetrics();
        int categoryWidth = 0;
        int keyWidth = 0;
        for (const int index : matches) {
            const auto& entry = entries[index];
            auto* item = new QTreeWidgetItem(results, {entry.label, entry.category, entry.keys});
            item->setData(0, Qt::UserRole, index);
            item->setForeground(1, ThemeManager::instance().palette().inkMuted);
            item->setForeground(2, ThemeManager::instance().palette().accentLight);
            item->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
            item->setToolTip(0, entry.label);
            item->setToolTip(1, entry.category);
            item->setToolTip(2, entry.keys);
            categoryWidth = std::max(categoryWidth, metrics.horizontalAdvance(entry.category));
            keyWidth = std::max(keyWidth, metrics.horizontalAdvance(entry.keys));
        }
        results->setColumnWidth(1, std::clamp(categoryWidth + 28, 100, 205));
        results->setColumnWidth(2, std::clamp(keyWidth + 28, 96, 185));
        if (!matches.empty()) results->setCurrentItem(results->topLevelItem(0));
        results->setUpdatesEnabled(true);
        footer->setText(matches.empty() ? "No match. Try a shorter name or a shortcut."
                                        : "↑ ↓   Choose     ·     Enter   Run     ·     Esc   Close");
    }

    void choose(QTreeWidgetItem* item) {
        if (!item || !isVisible()) return;
        const auto run = entries[item->data(0, Qt::UserRole).toInt()].run;
        // release the popup's keyboard grab before a command opens a dialog
        QTimer::singleShot(0, parentWidget(), run);
        close();
    }
};
} // namespace

void MainWindow::showQuickStart() {
    if (auto* open = findChild<QDialog*>("quickStart")) {
        open->show();
        open->raise();
        open->activateWindow();
        return;
    }
    auto* guide = new QDialog(this);
    guide->setObjectName("quickStart");
    guide->setWindowTitle("Quick Start");
    guide->setAttribute(Qt::WA_DeleteOnClose);
    auto* panel = new QWidget(guide);
    auto* root = new QVBoxLayout(guide);
    auto* layout = new QGridLayout(panel);
    layout->setContentsMargins(18, 16, 18, 12);
    layout->setHorizontalSpacing(18);
    layout->setVerticalSpacing(12);
    layout->setColumnStretch(1, 1);
    int row = 0;
    auto& shortcuts = ShortcutManager::instance();
    const auto step = [&](const QString& title, const QString& tip, const QString& id) {
        auto* label = new QLabel(title, panel);
        label->setProperty("zRole", "heading");
        auto* explanation = new QLabel(tip, panel);
        explanation->setWordWrap(true);
        auto* key = new QLabel(panel);
        key->setProperty("zRole", "meta");
        key->setObjectName("guide_" + id);
        key->setTextFormat(Qt::PlainText);
        const auto refresh = [key, id] { key->setText(ShortcutManager::instance().displayText(id)); };
        connect(&shortcuts, &ShortcutManager::shortcutsChanged, key, refresh);
        refresh();
        layout->addWidget(label, row, 0, Qt::AlignTop);
        layout->addWidget(explanation, row, 1);
        layout->addWidget(key, row, 2, Qt::AlignTop | Qt::AlignRight);
        ++row;
    };
    step("Import", "Drop videos, pictures, GIFs or audio on the empty monitor or timeline. Select several to add them in order.", "file.import");
    step("Play / pause", "Click the ruler to choose a frame. Drag along it to scrub.", "playback.toggle");
    step("Select", "Drag a clip to move it, an edge to trim, or Alt-drag to copy. Higher video tracks appear in front.", "tool.selection");
    step("Split", "Split the selected clip at the playhead. Linked sound follows the picture.", "edit.cut_clip");
    step("Razor", "Switch tools, then click where you want to cut. Shift-click cuts across tracks.", "tool.razor");
    step("Clip controls", "Click the picture for motion or the audio for volume, pan and fades.", "view.effect_controls");
    step("Effects", "Double-click an effect for the selected clip. Drop a transition on a cut.", "view.effects");
    step("Undo", "Undo an edit without changing the original footage.", "edit.undo");
    step("Save", "Save the project to keep editing. Keep the source files with it.", "file.save_project");
    step("Export", "Choose a preset and a destination to make a video you can share.", "file.export_video");
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, guide);
    auto* search = buttons->addButton("Find commands", QDialogButtonBox::ActionRole);
    auto* keys = buttons->addButton("Keyboard shortcuts", QDialogButtonBox::ActionRole);
    connect(buttons, &QDialogButtonBox::rejected, guide, &QDialog::close);
    connect(search, &QPushButton::clicked, guide, [this, guide] {
        guide->close();
        showCommandSearch();
    });
    connect(keys, &QPushButton::clicked, guide, [this, guide] {
        guide->close();
        openPreferences("Shortcuts");
    });
    root->addWidget(DialogLayout::scrollPage(panel, "guideContent"), 1);
    root->addWidget(buttons);
    DialogLayout::fit(guide, QSize(560, std::max(380, layout->heightForWidth(510) + 78)));
    guide->show();
}

void MainWindow::showCommandSearch() {
    auto* search = new CommandSearch(this);
    const QMap<QString, QString> panelTerms = {
        {"panelProject", "media bin files tracks"}, {"panelEffects", "transitions filters library browse"},
        {"panelEffectControls", "motion opacity scale position rotation transform keyframes properties"},
        {"panelInspector", "effect parameters settings"}, {"panelActiveEffects", "stack applied effects"},
        {"panelMasks", "mask shape draw feather"}, {"panelDetect", "yolo detection tracking subjects people"},
        {"panelAudioMixer", "volume sound levels"}, {"panelScopes", "color colour histogram waveform"},
    };
    QMap<QString, QAction*> panelActions;
    for (QAction* action : findChildren<QAction*>()) {
        const auto target = action->property("panelTarget").toString();
        if (!target.isEmpty()) panelActions.insert(target, action);
    }
    for (QDockWidget* dock : panelDocks) {
        const QString id = dock->objectName();
        auto* action = panelActions.value(id);
        const auto key = action ? action->shortcut().toString(QKeySequence::NativeText) : QString();
        search->add(dock->windowTitle(), "Panel", key, "show open focus " + panelTerms.value(id), [this, id, action] {
            if (action) action->trigger();
            else revealPanel(id);
        });
    }
    const QMap<QAction*, QString> aliases = {
        {cutAct, "cut clip split slice"}, {razorToolAct, "split cut"}, {speedAct, "retime slow fast reverse"},
        {clipAudioAct, "adjust sound volume fade in out"}, {importAct, "add load media footage files"},
        {zoomFitAct, "fit timeline sequence"}, {prefAct, "settings options"}, {newTextAct, "add create title layer"},
        {exportAct, "render sequence movie mp4"}, {snapAct, "toggle snapping magnet"},
        {defaultTransitionAct, "add create dissolve"}, {defaultAudioTransitionAct, "add create crossfade"},
    };
    QSet<QAction*> seen;
    std::function<void(QMenu*, const QString&)> addMenu = [&](QMenu* menu, const QString& path) {
        for (QAction* action : menu->actions()) {
            if (action == commandSearchAct || !action->isEnabled() || !action->isVisible() || action->isSeparator() ||
                action->property("panelTarget").isValid() || seen.contains(action)) continue;
            seen.insert(action);
            const QString label = actionLabel(action->text());
            if (label.isEmpty() || label == "Exit") continue;
            if (action->menu()) {
                if (action->menu() != workspaceMenu && action->menu() != themeMenu && path != "Window") {
                    addMenu(action->menu(), path + " / " + label);
                }
                continue;
            }
            QString terms = aliases.value(action);
            if (action->isCheckable()) terms += " toggle";
            if (path.startsWith("File / New")) terms += " create add";
            if (action->property("shortcutId") == "file.new_project") terms += "start create blank empty sequence";
            if (action->property("shortcutId") == "help.quick_start") terms += "beginner start guide getting started tutorial";
            if (action->property("shortcutId") == "view.shortcuts") terms += " hotkeys keybindings reference change settings";
            const QString state = action->isChecked() ? "  ·  Active" : "";
            search->add(label + state, path, action->shortcut().toString(QKeySequence::NativeText), terms,
                        [guard = QPointer<QAction>(action)] { if (guard && guard->isEnabled()) guard->trigger(); });
        }
    };
    for (QAction* top : menuBar()->actions()) {
        if (top->menu()) addMenu(top->menu(), actionLabel(top->text()));
    }
    for (const auto& name : kPresetWorkspaces) {
        search->add(name, "Workspace", {}, "open switch layout preset", [this, name] { applyWorkspacePreset(name); });
    }
    QSettings settings = appSettings();
    settings.beginGroup("Workspaces");
    const QStringList saved = settings.childGroups();
    for (const auto& name : saved) {
        search->add(name, "Saved workspace", {}, "open switch layout", [this, name] { applyWorkspace(name); });
    }
    search->add("Save Current Layout As…", "Workspace", {}, "save workspace", [this] { saveCurrentLayout(); });

    if (effectsBrowser) {
        for (QTreeWidgetItemIterator it(effectsBrowser->getTreeWidget()); *it; ++it) {
            auto* item = *it;
            const QString id = item->data(0, Qt::UserRole).toString();
            if (id.isEmpty()) continue;
            auto* root = item;
            while (root->parent()) root = root->parent();
            const bool transition = root->text(0).endsWith("Transitions");
            const QString scope = transition ? root->text(0) : (layerScope ? "Layer effect" : "Clip effect");
            QString terms = "add fx " + QString(id).replace('_', ' ');
            if (transition) terms += " create cut";
            search->add("Apply " + item->text(0), scope, {}, terms, [this, id] { onEffectSelected(id); });
        }
    }
    search->present();
}

void MainWindow::createWindowMenu() {
    QMenu* windowMenu = menuBar()->addMenu("&Window");

    workspaceMenu = windowMenu->addMenu("Workspaces");
    connect(workspaceMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildWorkspaceMenu);

    QMenu* panelsMenu = windowMenu->addMenu("Panels");
    connect(panelsMenu, &QMenu::aboutToShow, this, [this, panelsMenu] {
        panelsMenu->clear();
        for (QDockWidget* dock : panelDocks) panelsMenu->addAction(dock->toggleViewAction());
    });

    windowMenu->addSeparator();
    themeMenu = windowMenu->addMenu("Theme");
    connect(themeMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildThemeMenu);
    windowMenu->addAction("Customize Theme…", this, [this] { openPreferences("Appearance"); });

    QTimer::singleShot(0, this, &MainWindow::initializeWorkspaces);
}

void MainWindow::rebuildThemeMenu() {
    themeMenu->clear();
    auto& themes = ThemeManager::instance();
    for (const QString& name : themes.themeNames()) {
        QAction* action = themeMenu->addAction(name);
        action->setCheckable(true);
        action->setChecked(name == themes.current().name);
        connect(action, &QAction::triggered, this, [name] { ThemeManager::instance().setCurrent(name); });
    }
}

void MainWindow::initializeWorkspaces() {
    for (QDockWidget* dock : panelDocks) {
        connect(dock, &QDockWidget::dockLocationChanged, this, [this] {
            QTimer::singleShot(0, this, &MainWindow::updateDockTabs);
        });
    }
    // once the window has its actual size, leave room for the keyframe
    // lanes on wider screens. a saved workspace below always wins
    if (auto* inspector = panelByName("panelInspector")) {
        resizeDocks({inspector}, {std::clamp(width() - 1010, 300, 420)}, Qt::Horizontal);
    }
    if (auto* timeline = panelByName("panelTimeline")) {
        resizeDocks({timeline}, {defaultTimelineHeight(height())}, Qt::Vertical);
    }
    defaultWorkspaceState = saveState(kLayoutVersion);
    QTimer::singleShot(0, this, &MainWindow::updateDockTabs);

    QSettings settings = appSettings();
    if (settings.contains("Layout/Geometry")) restoreGeometry(settings.value("Layout/Geometry").toByteArray());
    if (settings.contains("Layout/State") &&
        !restoreLayout(settings.value("Layout/State").toByteArray(), settings.value("Layout/Docks"))) {
        QTimer::singleShot(0, this, [this] {
            statusBar()->showMessage("Saved panel layout could not be read. Using the editing layout instead.", 7000);
        });
    }
}

void MainWindow::rebuildWorkspaceMenu() {
    workspaceMenu->clear();
    for (const QString& preset : kPresetWorkspaces) {
        workspaceMenu->addAction(preset, this, [this, preset] { applyWorkspacePreset(preset); });
    }

    QSettings settings = appSettings();
    settings.beginGroup("Workspaces");
    const QStringList saved = settings.childGroups();
    settings.endGroup();

    if (!saved.isEmpty()) {
        workspaceMenu->addSeparator();
        for (const QString& name : saved) {
            workspaceMenu->addAction(name, this, [this, name] { applyWorkspace(name); });
        }
    }

    workspaceMenu->addSeparator();
    workspaceMenu->addAction("Save Current Layout As…", this, &MainWindow::saveCurrentLayout);
    if (!saved.isEmpty()) {
        QMenu* deleteMenu = workspaceMenu->addMenu("Delete Saved Layout");
        for (const QString& name : saved) {
            deleteMenu->addAction(name, this, [this, name] {
                if (QMessageBox::question(this, "Delete Layout", QString("Delete the saved layout \"%1\"?").arg(name)) != QMessageBox::Yes) return;
                QSettings s = appSettings();
                s.remove("Workspaces/" + name);
            });
        }
    }
    workspaceMenu->addAction("Reset to Default Layout", this, [this] { applyWorkspacePreset("Editing"); });
}

void MainWindow::saveCurrentLayout() {
    bool accepted = false;
    const QString name = sanitizeWorkspaceName(QInputDialog::getText(this, "Save Layout", "Layout name:", QLineEdit::Normal, QString(), &accepted));
    if (!accepted || name.isEmpty()) return;
    if (kPresetWorkspaces.contains(name, Qt::CaseInsensitive)) {
        QMessageBox::warning(this, "Save Layout", "That name is used by a built-in workspace. Choose another name.");
        return;
    }
    QSettings settings = appSettings();
    if (settings.contains("Workspaces/" + name + "/State") &&
        QMessageBox::question(this, "Save Layout", QString("Replace the saved layout \"%1\"?").arg(name)) != QMessageBox::Yes) {
        return;
    }
    settings.setValue("Workspaces/" + name + "/State", saveState(kLayoutVersion));
    settings.setValue("Workspaces/" + name + "/Docks", panelNames());
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        statusBar()->showMessage("Layout not saved. Check settings permissions and free disk space.", 7000);
        return;
    }
    statusBar()->showMessage(QString("Saved layout \"%1\".").arg(name), 3000);
}

bool MainWindow::applyWorkspace(const QString& name) {
    QSettings settings = appSettings();
    const QByteArray state = settings.value("Workspaces/" + name + "/State").toByteArray();
    if (!restoreLayout(state, settings.value("Workspaces/" + name + "/Docks"))) {
        statusBar()->showMessage(QString("Could not load layout \"%1\".").arg(name), 3000);
        return false;
    }
    statusBar()->showMessage(QString("Layout \"%1\" loaded.").arg(name), 2000);
    return true;
}

void MainWindow::applyWorkspacePreset(const QString& preset) {
    if (!defaultWorkspaceState.isEmpty()) restoreState(defaultWorkspaceState, kLayoutVersion);
    for (QDockWidget* dock : panelDocks) {
        dock->setFloating(false);
        dock->setVisible(!kSpatialPanels.contains(dock->objectName()));
    }

    QDockWidget* inspector = panelByName("panelInspector");
    QDockWidget* project = panelByName("panelProject");
    QDockWidget* timeline = panelByName("panelTimeline");

    if (preset == "Editing") {
        if (project && inspector && width() < 960) {
            const int sideSpace = width() - UiMetrics::transportMin - 2 * UiMetrics::tight;
            resizeDocks({project, inspector}, {sideSpace / 2, sideSpace - sideSpace / 2}, Qt::Horizontal);
        }
        if (timeline) resizeDocks({timeline}, {defaultTimelineHeight(height())}, Qt::Vertical);
        if (project) project->raise();
        if (auto* controls = panelByName("panelEffectControls")) controls->raise();
    } else if (preset == "Effects" && inspector && project) {
        inspector->raise();
        if (QDockWidget* effects = panelByName("panelEffects")) effects->raise();
        resizeDocks({project, inspector}, {320, 420}, Qt::Horizontal);
    } else if (preset == "Spatial FX" && inspector && project) {
        auto* view = panelByName("panelSpatialView");
        auto* scene = panelByName("panelSpatialScene");
        // the viewport takes the project's side, the monitor stays next to it
        for (QDockWidget* dock : panelDocks) {
            if (dockWidgetArea(dock) == Qt::LeftDockWidgetArea && dock != view) dock->hide();
        }
        view->show();
        scene->show();
        scene->raise();
        const int side = std::clamp(width() / 5, UiMetrics::inspectorMin, 360);
        resizeDocks({view, scene}, {std::max(320, (width() - side) * 3 / 5), side}, Qt::Horizontal);
        if (timeline) resizeDocks({timeline}, {defaultTimelineHeight(height())}, Qt::Vertical);
        refreshSpatialEditor();
    } else if (preset == "Timeline Focus" && timeline) {
        for (QDockWidget* dock : panelDocks) {
            if (dock != timeline) dock->hide();
        }
        resizeDocks({timeline}, {height() / 2}, Qt::Vertical);
    }
    updateDockTabs();
    statusBar()->showMessage(QString("Workspace \"%1\" applied.").arg(preset), 2000);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (importInProgress) {
        statusBar()->showMessage("Wait for the current media import to finish before closing Z.", 5000);
        event->ignore();
        return;
    }
    if (!maybeSaveProject()) {
        event->ignore();
        return;
    }
    QSettings settings = appSettings();
    settings.setValue("Layout/Geometry", saveGeometry());
    settings.setValue("Layout/State", saveState(kLayoutVersion));
    settings.setValue("Layout/Docks", panelNames());
    // clean exit: the user saved or chose to discard; no recovery offer
    cancelDatamoshProxy();
    endRecoverySession();
    QMainWindow::closeEvent(event);
}
