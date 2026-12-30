#include "mainwindow.h"
#include "ui/editorcontrols.h"
#include "ui/dialoglayout.h"
#include "ui/thememanager.h"
#include <QStandardItemModel>
#include "core/effectmasks.h"
#include "core/appstate.h"
#include "core/audiotransitions.h"
#include "core/project.h"
#include "engine/audioengine.h"
#include "engine/pluginmanager.h"
#include "engine/videoengine.h"
#include "ui/components/audiomixerpanel.h"
#include "ui/preferencesdialog.h"
#include "ui/vector_icons.h"

#include <QDockWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QScrollBar>
#include <QPushButton>
#include <QInputDialog>
#include <QLineEdit>
#include <QPainter>
#include <QTreeWidgetItemIterator>
#include <QFrame>
#include <QGridLayout>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QApplication>
#include <QFileDialog>
#include <QSettings>
#include <QTimer>
#include <QListWidget>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QDoubleSpinBox>
#include <QLabel>
#include <functional>

namespace {
// paint guidance instead of inserting a dummy row. selection and drag indices
// must still address only real effects, masks or detections
class GuidedList final : public QListWidget {
public:
    GuidedList(QWidget* parent, const QString& name, const QString& hint) : QListWidget(parent) {
        setAccessibleName(name);
        setAccessibleDescription(hint);
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        QListWidget::paintEvent(event);
        if (count() || accessibleDescription().isEmpty()) return;
        QPainter painter(viewport());
        const auto area = viewport()->rect().marginsRemoved(QMargins(8, 4, 8, 4));
        painter.setPen(ThemeManager::instance().palette().inkMuted);
        painter.drawText(area, Qt::AlignCenter | Qt::TextWordWrap, accessibleDescription());
    }
};
} // namespace

void MainWindow::createDocks() {
    setDockNestingEnabled(true);
    setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowTabbedDocks | QMainWindow::AllowNestedDocks | QMainWindow::GroupedDragging);
    setAnimated(!ThemeManager::instance().reducedMotion());
    setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);

    auto makePanel = [this](const QString& title, const QString& id, QWidget* content, Qt::DockWidgetArea area) {
        auto* dock = new QDockWidget(title, this);
        dock->setObjectName(id);
        dock->setAllowedAreas(Qt::AllDockWidgetAreas);
        dock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
        const bool needsScroll = id == "panelProject" || id == "panelEffects" || id == "panelActiveEffects";
        dock->setWidget(needsScroll ? DialogLayout::scrollPage(content, id + "Scroll") : content);
        addDockWidget(area, dock);
        panelDocks.append(dock);
        return dock;
    };
    QList<QDockWidget*> leftPanels;
    QWidget* sidebarTabs = this;

    QWidget* projectTab = new QWidget(sidebarTabs);
    QVBoxLayout* projectLayout = new QVBoxLayout(projectTab);
    projectLayout->setContentsMargins(4, 4, 4, 4);
    projectLayout->setSpacing(6);

    mediaPool = new MediaPool(projectTab);
    connect(mediaPool, &MediaPool::mediaActivated, this, &MainWindow::openInSourceMonitor);
    connect(mediaPool, &MediaPool::removeUnusedRequested, this, &MainWindow::removeUnusedMedia);
    connect(mediaPool, &MediaPool::filesDropped, this, [this](const QStringList& paths) {
        importMediaFiles(paths);
    });
    connect(mediaPool, &MediaPool::importRequested, this, &MainWindow::importVideo);
    projectLayout->addWidget(mediaPool, 1);

    trackControl = new TrackControl(projectTab);
    const auto chooseTrack = [this](int row) {
        const auto at = TimelineEdit::findClip(Project::instance().getTracks(), selectedClipId.toStdString());
        if (at && at.track != row) {
            timelinePanel->clearSelection();
            selectedClipId.clear();
        }
        selectTrackIndex(row);
    };
    connect(trackControl, &TrackControl::trackSelected, this, chooseTrack);
    auto addTrack = [this, chooseTrack](TimelineTrackType type) {
        AppState::instance().pushUndoState(type == TimelineTrackType::Video ? "Add video track" : "Add audio track");
        const int row = TrackLayout::add(Project::instance().getTracks(), type);
        refreshTrackList();
        chooseTrack(row);
        timelinePanel->revealTrack(row);
    };
    connect(trackControl, &TrackControl::newVideoTrackRequested, this, [addTrack]() { addTrack(TimelineTrackType::Video); });
    connect(trackControl, &TrackControl::newAudioTrackRequested, this, [addTrack]() { addTrack(TimelineTrackType::Audio); });
    connect(trackControl, &TrackControl::moveUpRequested, this, [this]() { moveSelectedTrack(-1); });
    connect(trackControl, &TrackControl::moveDownRequested, this, [this]() { moveSelectedTrack(1); });
    connect(trackControl, &TrackControl::deleteTrackRequested, this, [this]() { deleteSelectedTrack(); });
    connect(trackControl, &TrackControl::hideToggleRequested, this, [this]() { toggleSelectedTrackHidden(); });
    connect(trackControl, &TrackControl::lockToggleRequested, this, [this]() { toggleSelectedTrackLocked(); });
    connect(trackControl, &TrackControl::muteToggleRequested, this, [this]() { toggleSelectedTrackMuted(); });
    connect(trackControl, &TrackControl::volumeRequested, this, [this]() { setSelectedTrackVolume(); });
    connect(trackControl, &TrackControl::renameRequested, this, [this]() { renameSelectedTrack(); });
    connect(trackControl, &TrackControl::colorRequested, this, [this](const QString& hex) {
        setSelectedTrackColor(hex.toStdString());
    });
    connect(trackControl, &TrackControl::duplicateRequested, this, [this]() { duplicateSelectedTrack(); });
    projectLayout->addWidget(trackControl, 1);

    leftPanels << makePanel("Project", "panelProject", projectTab, Qt::LeftDockWidgetArea);

    effectsBrowser = new EffectsBrowser(sidebarTabs);
    effectsBrowser->getTreeWidget()->setAnimated(isAnimated());
    connect(effectsBrowser, &EffectsBrowser::effectRequested, this, &MainWindow::onEffectSelected);
    connect(effectsBrowser, &EffectsBrowser::scopeRequested, this, &MainWindow::setLayerScope);
    connect(effectsBrowser, &EffectsBrowser::activeEffectsRequested, this, [this] { revealPanel("panelActiveEffects"); });
    leftPanels << makePanel("Effects", "panelEffects", effectsBrowser, Qt::LeftDockWidgetArea);

    QWidget* activeContainer = new QWidget(sidebarTabs);
    activeContainer->setObjectName("activeContainer");
    QVBoxLayout* activeLayout = new QVBoxLayout(activeContainer);
    activeLayout->setContentsMargins(8, 8, 8, 8);
    const auto makeScopeCombo = [this](QWidget* parent) {
        auto* combo = new EffectTargetCombo(parent);
        combo->addItem("Clip");
        combo->addItem("Layer (whole track)");
        combo->setItemData(0, "Edit the selected clip's own effects and masks", Qt::ToolTipRole);
        combo->setItemData(1, "Edit effects and masks that apply to every clip on the selected clip's track", Qt::ToolTipRole);
        combo->setToolTip("Clip: only the selected clip. Layer: every clip on its track (applied after clip effects).");
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) { setLayerScope(index == 1); });
        return combo;
    };
    auto* effectScopeRow = new QHBoxLayout();
    // which stack is listed (and gets new effects); each row's own dropdown
    // says where that effect applies
    effectScopeRow->addWidget(new QLabel("Effects on", activeContainer));
    effectScopeCombo = makeScopeCombo(activeContainer);
    effectScopeRow->addWidget(effectScopeCombo, 1);
    activeLayout->addLayout(effectScopeRow);
    auto* browseEffects = new QPushButton("+ Add effect", activeContainer);
    browseEffects->setObjectName("browseEffects");
    connect(browseEffects, &QPushButton::clicked, this, &MainWindow::showEffectsLibrary);
    activeLayout->addWidget(browseEffects);
    activeEffectsList = new GuidedList(activeContainer, "Active effects", "Select a video clip, then choose Add effect.");
    activeEffectsList->setMinimumHeight(74);
    enableEffectReordering();
    const auto inspectRow = [this](QListWidgetItem* item) {
        if (!item) return;
        onActiveEffectSelected(item);
        revealPanel("panelInspector");
    };
    connect(activeEffectsList, &QListWidget::itemClicked, this, inspectRow);
    connect(activeEffectsList, &QListWidget::itemActivated, this, inspectRow);
    activeEffectsList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(activeEffectsList, &QListWidget::customContextMenuRequested, this, &MainWindow::showActiveEffectMenu);
    activeLayout->addWidget(activeEffectsList, 1);

    QPushButton* removeEffectButton = new QPushButton("Remove Selected Effect", activeContainer);
    removeEffectButton->setObjectName("removeStackEffect");
    removeEffectButton->setProperty("zRole", "secondary");
    removeEffectButton->setEnabled(false);
    connect(activeEffectsList, &QListWidget::currentRowChanged, removeEffectButton, [this, removeEffectButton](int row) {
        const auto* layer = currentLayer();
        removeEffectButton->setEnabled(row >= 0 && layer && !layer->locked);
    });
    connect(removeEffectButton, &QPushButton::clicked, this, &MainWindow::removeSelectedEffect);
    activeLayout->addWidget(removeEffectButton);

    leftPanels << makePanel("Active Effects", "panelActiveEffects", activeContainer, Qt::LeftDockWidgetArea);

    auto* maskPage = new QWidget(sidebarTabs);
    auto* maskRoot = new QVBoxLayout(maskPage);
    maskRoot->setContentsMargins(UiMetrics::gap, UiMetrics::inset, UiMetrics::gap, UiMetrics::inset);
    maskRoot->setSpacing(UiMetrics::gap);
    auto* masksTitle = new QLabel("MASKS", maskPage);
    masksTitle->setProperty("zRole", "section");
    auto* maskHeader = new QHBoxLayout();
    auto* trackedMaskButton = new QPushButton("Detect subjects…", maskPage);
    maskHeader->addWidget(masksTitle, 1);
    maskHeader->addWidget(trackedMaskButton);
    maskRoot->addLayout(maskHeader);
    maskGuidance = new QLabel("Masks combine top to bottom.", maskPage);
    maskGuidance->setWordWrap(true);
    maskGuidance->setProperty("zRole", "hint");
    maskRoot->addWidget(maskGuidance);
    auto* maskScopeRow = new QHBoxLayout();
    maskScopeRow->addWidget(new QLabel("Masks for", maskPage));
    maskScopeCombo = makeScopeCombo(maskPage);
    maskScopeRow->addWidget(maskScopeCombo, 1);
    maskRoot->addLayout(maskScopeRow);

    auto* drawRow = new QHBoxLayout();
    customMaskShapeCombo = new EffectTargetCombo(maskPage);
    customMaskShapeCombo->addItem("Rectangle", static_cast<int>(MaskShapeType::Rectangle));
    customMaskShapeCombo->addItem("Ellipse", static_cast<int>(MaskShapeType::Ellipse));
    customMaskShapeCombo->addItem("Polygon", static_cast<int>(MaskShapeType::Polygon));
    customMaskShapeCombo->addItem("Pen (Bézier)", static_cast<int>(MaskShapeType::Bezier));
    customMaskShapeCombo->addItem("Freehand", -1);
    customMaskShapeCombo->setAccessibleName("Mask shape");
    customMaskShapeCombo->setToolTip("Choose a shape, then click Draw and drag in Preview.");
    customMaskDrawButton = new QPushButton("Draw", maskPage);
    customMaskDrawButton->setToolTip("Draw a new mask in Preview (Esc cancels)");
    drawRow->addWidget(customMaskShapeCombo, 1);
    drawRow->addWidget(customMaskDrawButton);
    maskRoot->addLayout(drawRow);
    connect(customMaskDrawButton, &QPushButton::clicked, this, &MainWindow::createCustomMask);

    customMaskList = new GuidedList(maskPage, "Masks", "Select a video clip, choose a shape and click Draw.");
    customMaskList->setMinimumHeight(80);
    maskRoot->addWidget(customMaskList, 1);
    connect(customMaskList, &QListWidget::currentRowChanged, this, [this](int) { selectCustomMask(); });
    connect(customMaskList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { renameSelectedCustomMask(); });
    customMaskList->setContextMenuPolicy(Qt::CustomContextMenu);
    customMaskList->setTextElideMode(Qt::ElideMiddle);
    connect(customMaskList, &QListWidget::customContextMenuRequested, this, &MainWindow::showMaskListMenu);

    // keep creation and subject detection available without displaying the
    // previous mask's values when there is no selected mask to edit
    auto* masksTab = new QWidget(maskPage);
    maskSelectionTools = masksTab;
    masksTab->setObjectName("maskSelectionTools");
    maskRoot->addWidget(masksTab);
    auto* masksLayout = new QVBoxLayout(masksTab);
    masksLayout->setContentsMargins(0, 0, 0, 0);
    masksLayout->setSpacing(UiMetrics::gap);

    auto* listButtons = new QHBoxLayout();
    listButtons->setSpacing(UiMetrics::tight);
    const auto makeSmallButton = [masksTab, listButtons](const QString& text, const QString& tip) {
        auto* button = new QPushButton(text, masksTab);
        button->setToolTip(tip);
        button->setAccessibleName(text.isEmpty() ? tip : text);
        button->setProperty("zRole", "compact");
        listButtons->addWidget(button);
        return button;
    };
    auto* duplicateMaskButton = makeSmallButton("Duplicate", "Duplicate mask");
    auto* maskColorButton = makeSmallButton("Color", "Mask color: its outline in Preview and its chip in the panels");
    maskColorButton->setObjectName("maskColorButton");
    auto* maskUpButton = makeSmallButton({}, "Move up (combines earlier)");
    maskUpButton->setIcon(VectorIcon::create(VectorIcon::Type::MoveUp));
    auto* maskDownButton = makeSmallButton({}, "Move down (combines later)");
    maskDownButton->setIcon(VectorIcon::create(VectorIcon::Type::MoveDown));
    auto* removeMaskButton = makeSmallButton("Delete", "Delete mask");
    masksLayout->addLayout(listButtons);
    connect(maskColorButton, &QPushButton::clicked, this, [this, maskColorButton] {
        showMaskColorMenu(maskColorButton->mapToGlobal(QPoint(0, maskColorButton->height())));
    });
    connect(duplicateMaskButton, &QPushButton::clicked, this, &MainWindow::duplicateSelectedCustomMask);
    connect(maskUpButton, &QPushButton::clicked, this, [this] { moveSelectedCustomMask(-1); });
    connect(maskDownButton, &QPushButton::clicked, this, [this] { moveSelectedCustomMask(1); });
    connect(removeMaskButton, &QPushButton::clicked, this, &MainWindow::removeSelectedCustomMask);

    // "Edit in Preview" only controls the editing overlay; "Enabled" controls
    // whether the mask affects the rendered image
    customMaskEditCheck = new QCheckBox("Edit in Preview", masksTab);
    customMaskEditCheck->setToolTip("Show the outline and handles. Does not change the render.");
    customMaskEnabledCheck = new QCheckBox("Enabled", masksTab);
    customMaskEnabledCheck->setToolTip("Whether this mask affects the render and export");
    customMaskInvertCheck = new QCheckBox("Invert", masksTab);
    customMaskClosedCheck = new QCheckBox("Closed", masksTab);
    customMaskClosedCheck->setToolTip("Open paths select nothing; close the path to use it");
    auto* checkGrid = new QGridLayout();
    checkGrid->addWidget(customMaskEditCheck, 0, 0);
    checkGrid->addWidget(customMaskEnabledCheck, 0, 1);
    checkGrid->addWidget(customMaskInvertCheck, 1, 0);
    checkGrid->addWidget(customMaskClosedCheck, 1, 1);
    masksLayout->addLayout(checkGrid);

    customMaskModeCombo = new EffectTargetCombo(masksTab);
    customMaskModeCombo->addItem("Add", static_cast<int>(MaskMode::Add));
    customMaskModeCombo->addItem("Subtract", static_cast<int>(MaskMode::Subtract));
    customMaskModeCombo->addItem("Intersect", static_cast<int>(MaskMode::Intersect));
    customMaskModeCombo->addItem("Difference", static_cast<int>(MaskMode::Difference));
    customMaskModeCombo->setToolTip("How this mask combines with the masks above it");
    auto* modeRow = new QHBoxLayout();
    modeRow->addWidget(new QLabel("Mode", masksTab));
    modeRow->addWidget(customMaskModeCombo, 1);
    masksLayout->addLayout(modeRow);

    const auto addMaskSlider = [this, masksTab, masksLayout](const QString& title, int minimum, int maximum,
                                                              int index, const QString& tip) {
        auto* row = new QHBoxLayout();
        auto* label = new QLabel(title, masksTab);
        label->setMinimumWidth(64);
        label->setToolTip(tip);
        auto* slider = new FocusWheel<QSlider>(Qt::Horizontal, masksTab);
        slider->setRange(minimum, maximum);
        slider->setAccessibleName(title);
        label->setBuddy(slider);
        slider->setToolTip(tip);
        auto* value = new QLabel(masksTab);
        value->setMinimumWidth(44);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setProperty("zRole", "value");
        customMaskValueLabels[index] = value;
        row->addWidget(label);
        row->addWidget(slider, 1);
        row->addWidget(value);
        masksLayout->addLayout(row);
        return slider;
    };
    customMaskFeatherSlider = addMaskSlider("Feather", 0, 200, 0,
        "Edge softness in pixels at 1080p; scales with output size. Also draggable in Preview (◆ above the mask).");
    customMaskOpacitySlider = addMaskSlider("Opacity", 0, 100, 1, "Mask strength");
    customMaskOpacitySlider->setValue(100);
    customMaskExpansionSlider = addMaskSlider("Expansion", -200, 200, 2,
        "Grow (+) or shrink (−) the mask, in pixels at 1080p");

    customMaskTargetCombo = new EffectTargetCombo(masksTab);
    customMaskTargetCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    customMaskTargetCombo->setMinimumContentsLength(6);
    customMaskTargetCombo->addItem("All effects");
    customMaskTargetCombo->addItem("Chosen effects");
    customMaskTargetCombo->addItem("Clip (cut out)");
    customMaskTargetCombo->addItem("Clip (remove inside)");
    customMaskTargetCombo->setItemData(0, "Every effect on this clip (or layer) uses the mask, including effects added later", Qt::ToolTipRole);
    customMaskTargetCombo->setItemData(1, "Only the effects selected below use the mask", Qt::ToolTipRole);
    customMaskTargetCombo->setItemData(2, "Keep only the area inside the mask", Qt::ToolTipRole);
    customMaskTargetCombo->setItemData(3, "Remove the area inside the mask; keep the rest", Qt::ToolTipRole);
    customMaskTargetCombo->setToolTip("What the mask controls: effects, or the clip itself. "
        "Each effect's own choice is also shown in Active Effects.");
    auto* targetRow = new QHBoxLayout();
    targetRow->addWidget(new QLabel("Applies to", masksTab));
    targetRow->addWidget(customMaskTargetCombo, 1);
    masksLayout->addLayout(targetRow);

    customMaskEffectActionCombo = new EffectTargetCombo(masksTab);
    customMaskEffectActionCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    customMaskEffectActionCombo->setMinimumContentsLength(6);
    customMaskEffectActionCombo->addItem("Effects on");
    customMaskEffectActionCombo->addItem("Effects off");
    customMaskEffectActionCombo->addItem("Mixed (set per effect)");
    customMaskEffectActionCombo->setItemData(0, "Effects run only inside the mask", Qt::ToolTipRole);
    customMaskEffectActionCombo->setItemData(1, "Effects are blocked inside the mask and run everywhere else", Qt::ToolTipRole);
    customMaskEffectActionCombo->setItemData(2, "Some effects run inside, others outside; set each in Active Effects", Qt::ToolTipRole);
    if (auto* model = qobject_cast<QStandardItemModel*>(customMaskEffectActionCombo->model())) {
        if (QStandardItem* item = model->item(2)) item->setEnabled(false);
    }
    customMaskEffectActionCombo->setToolTip("Whether effects run or are blocked inside the mask");
    customMaskEffectActionRow = new QWidget(masksTab);
    auto* effectActionLayout = new QHBoxLayout(customMaskEffectActionRow);
    effectActionLayout->setContentsMargins(0, 0, 0, 0);
    effectActionLayout->addWidget(new QLabel("Inside mask", customMaskEffectActionRow));
    effectActionLayout->addWidget(customMaskEffectActionCombo, 1);
    masksLayout->addWidget(customMaskEffectActionRow);
    customMaskEffectTargets = new GuidedList(masksTab, "Effects for this mask", "Add a clip or layer effect to limit it to this mask.");
    customMaskEffectTargets->setObjectName("maskTargetEffects");
    customMaskEffectTargets->setSelectionMode(QAbstractItemView::MultiSelection);
    customMaskEffectTargets->setMaximumHeight(90);
    customMaskEffectTargets->setToolTip("Effects limited by this mask");
    masksLayout->addWidget(customMaskEffectTargets);

    auto* keyRow = new QHBoxLayout();
    keyRow->setSpacing(UiMetrics::tight);
    auto* previousKeyButton = new QPushButton(VectorIcon::create(VectorIcon::Type::KeyframePrev), {}, masksTab);
    previousKeyButton->setAccessibleName("Previous mask keyframe");
    previousKeyButton->setToolTip(previousKeyButton->accessibleName());
    auto* keyframeMaskButton = new QPushButton(VectorIcon::create(VectorIcon::Type::Keyframe), "Keyframe", masksTab);
    keyframeMaskButton->setToolTip("Key path, transform, feather, opacity and expansion at the playhead. "
        "Once a property has keys, edits at the playhead add keys automatically.");
    auto* removeKeyButton = new QPushButton("Remove Key", masksTab);
    keyframeMaskButton->setProperty("zRole", "compact");
    removeKeyButton->setProperty("zRole", "compact");
    removeKeyButton->setToolTip("Delete this mask's keyframes at the playhead");
    auto* nextKeyButton = new QPushButton(VectorIcon::create(VectorIcon::Type::KeyframeNext), {}, masksTab);
    nextKeyButton->setAccessibleName("Next mask keyframe");
    nextKeyButton->setToolTip(nextKeyButton->accessibleName());
    for (auto* button : {maskUpButton, maskDownButton, previousKeyButton, nextKeyButton}) {
        button->setProperty("zRole", "key");
        button->setFixedSize(UiMetrics::smallButton, UiMetrics::smallButton);
    }
    keyRow->addWidget(previousKeyButton);
    keyRow->addWidget(keyframeMaskButton, 1);
    keyRow->addWidget(removeKeyButton, 1);
    keyRow->addWidget(nextKeyButton);
    masksLayout->addLayout(keyRow);
    connect(keyframeMaskButton, &QPushButton::clicked, this, &MainWindow::keyframeSelectedMaskTransform);
    connect(removeKeyButton, &QPushButton::clicked, this, &MainWindow::removeMaskKeyframesAtPlayhead);
    connect(previousKeyButton, &QPushButton::clicked, this, [this] { jumpToMaskKeyframe(-1); });
    connect(nextKeyButton, &QPushButton::clicked, this, [this] { jumpToMaskKeyframe(1); });

    customMaskTrackButton = new QPushButton("Track Mask", masksTab);
    customMaskTrackButton->setToolTip("Key this mask's position and scale from the selected subject. "
        "Scan the clip in Detect first. Keys stay editable; where the object is lost the mask holds.");
    masksLayout->addWidget(customMaskTrackButton);
    connect(trackedMaskButton, &QPushButton::clicked, this, [this] {
        if (auto* dock = findChild<QDockWidget*>("panelDetect")) {
            dock->show();
            dock->raise();
            detectionPages->setCurrentIndex(displayingScan ? 1 : 0);
        }
    });
    connect(customMaskTrackButton, &QPushButton::clicked, this, &MainWindow::trackSelectedCustomMaskFromDetection);

#ifdef Z_HAS_OPENCV_DNN
    auto* pointRow = new QHBoxLayout();
    for (bool backwards : {true, false}) {
        auto* follow = new QPushButton(backwards ? "← Track Point" : "Track Point →", masksTab);
        follow->setObjectName(backwards ? "followBackward" : "followForward");
        follow->setProperty("zRole", "compact");
        follow->setToolTip("Follow a textured detail at the mask center to the clip edge or In/Out mark. Creates a copy; stops at weak matches.");
        connect(follow, &QPushButton::clicked, this, [this, backwards] { followMaskPoint(backwards); });
        pointRow->addWidget(follow);
    }
    masksLayout->addLayout(pointRow);
    featureStatus = new QLabel(pointTrackingHint, masksTab);
    featureStatus->setTextFormat(Qt::PlainText);
    featureStatus->setWordWrap(true);
    featureStatus->setObjectName("pointStatus");
    masksLayout->addWidget(featureStatus);
#endif
    trackedMaskButton->setToolTip("Open the scan and subject workflow");
    auto* shortcutsHint = new QLabel("Preview: Ctrl-click outline adds a point · Alt-click point toggles curve · "
        "Del removes point · double-click a rectangle/ellipse to edit its points", masksTab);
    shortcutsHint->setWordWrap(true);
    shortcutsHint->setProperty("zRole", "hint");
    masksLayout->addWidget(shortcutsHint);

    connect(customMaskEditCheck, &QCheckBox::toggled, this, [this](bool) { selectCustomMask(); });
    for (QCheckBox* check : { customMaskEnabledCheck, customMaskInvertCheck, customMaskClosedCheck }) {
        connect(check, &QCheckBox::toggled, this, [this](bool) {
            if (!syncingCustomMaskControls && canEditMasks()) AppState::instance().pushUndoState();
            updateSelectedCustomMask();
        });
    }
    for (QSlider* slider : { customMaskFeatherSlider, customMaskOpacitySlider, customMaskExpansionSlider }) {
        connect(slider, &QSlider::valueChanged, this, [this](int) { updateSelectedCustomMask(); });
        // one undo step per drag; keyboard/page steps get their own
        connect(slider, &QSlider::sliderPressed, this, [this] {
            if (!syncingCustomMaskControls && canEditMasks()) AppState::instance().pushUndoState();
        });
        connect(slider, &QSlider::actionTriggered, this, [this, slider](int) {
            if (!syncingCustomMaskControls && !slider->isSliderDown() && canEditMasks()) {
                AppState::instance().pushUndoState();
            }
        });
    }
    for (QComboBox* combo : { customMaskModeCombo, customMaskTargetCombo, customMaskEffectActionCombo }) {
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
            if (!syncingCustomMaskControls && canEditMasks()) AppState::instance().pushUndoState();
            updateSelectedCustomMask();
        });
    }
    connect(customMaskEffectTargets, &QListWidget::itemSelectionChanged, this, [this] {
        if (!syncingCustomMaskControls && canEditMasks()) AppState::instance().pushUndoState();
        updateSelectedCustomMask();
    });
    auto* maskScroll = new QScrollArea(sidebarTabs);
    maskScroll->setObjectName("maskScroll");
    maskScroll->setWidgetResizable(true);
    maskScroll->setFrameShape(QFrame::NoFrame);
    maskScroll->setWidget(maskPage);
    leftPanels << makePanel("Masks", "panelMasks", maskScroll, Qt::LeftDockWidgetArea);

    auto* detectTab = new QWidget(sidebarTabs);
    auto* detectRootLayout = new QVBoxLayout(detectTab);
    detectRootLayout->setContentsMargins(6, 6, 6, 6);
    detectRootLayout->setSpacing(6);

    auto* detectTabs = new QTabWidget(detectTab);
    detectionPages = detectTabs;
    detectTabs->setObjectName("analysisPages");
    detectTabs->setDocumentMode(true);
    detectRootLayout->addWidget(detectTabs, 1);
    const auto makeDetectPage = [detectTabs](const QString& title) {
        auto* scroll = new QScrollArea(detectTabs);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto* page = new QWidget(scroll);
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(8, 8, 8, 8);
        layout->setSpacing(8);
        scroll->setWidget(page);
        detectTabs->addTab(scroll, title);
        return layout;
    };
    auto* scanLayout = makeDetectPage("Scan");
    auto* reviewLayout = makeDetectPage("Subjects");
    auto* effectMaskLayout = makeDetectPage("Mask");
    auto* overlayLayout = makeDetectPage("Guides");
    QVBoxLayout* detectLayout = scanLayout;

    const auto addSection = [detectTab, &detectLayout](const QString& title) {
        auto* section = new QLabel(title, detectTab);
        section->setProperty("zRole", "section");
        detectLayout->addWidget(section);
    };
    const auto addSlider = [detectTab, &detectLayout](const QString& title, int minimum, int maximum,
                                                       int initial, const QString& suffix = QString()) {
        auto* container = new QWidget(detectTab);
        auto* row = new QHBoxLayout(container);
        row->setContentsMargins(0, 0, 0, 0);
        auto* label = new QLabel(title, container);
        label->setProperty("zRole", "hint");
        row->addWidget(label);
        auto* slider = new FocusWheel<QSlider>(Qt::Horizontal, container);
        slider->setAccessibleName(title);
        label->setBuddy(slider);
        slider->setRange(minimum, maximum);
        slider->setValue(initial);
        row->addWidget(slider, 1);
        auto* valueLabel = new QLabel(QString::number(initial) + suffix, detectTab);
        valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        valueLabel->setMinimumWidth(34);
        valueLabel->setProperty("zRole", "value");
        row->addWidget(valueLabel);
        connect(slider, &QSlider::valueChanged, detectTab, [valueLabel, suffix](int value) {
            valueLabel->setText(QString::number(value) + suffix);
        });
        detectLayout->addWidget(container);
        return slider;
    };
    const auto addCombo = [detectTab, &detectLayout](const QString& title, QComboBox* combo) {
        auto* row = new QHBoxLayout();
        row->setContentsMargins(0, 0, 0, 0);
        auto* label = new QLabel(title, detectTab);
        label->setProperty("zRole", "hint");
        row->addWidget(label);
        combo->setAccessibleName(title);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(6);
        row->addWidget(combo, 1);
        detectLayout->addLayout(row);
    };


    const auto subPage = [detectTab](QVBoxLayout* layout) {
        auto* panel = new QWidget(detectTab);
        auto* items = new QVBoxLayout(panel);
        items->setContentsMargins(0, 0, 0, 0);
        items->setSpacing(8);
        layout->addWidget(panel);
        return items;
    };
    const auto disclosure = [&](QVBoxLayout* layout, const QString& title, const QString& name) {
        auto* toggle = new QPushButton(title, detectTab);
        toggle->setObjectName(name);
        toggle->setCheckable(true);
        toggle->setText("+  " + title);
        toggle->setProperty("zRole", "disclosure");
        layout->addWidget(toggle);
        auto* items = subPage(layout);
        items->parentWidget()->hide();
        connect(toggle, &QPushButton::toggled, items->parentWidget(), &QWidget::setVisible);
        connect(toggle, &QPushButton::toggled, toggle, [toggle, title](bool open) {
            toggle->setText((open ? "−  " : "+  ") + title);
        });
        return items;
    };

    scanOptions = new QWidget(detectTab);
    scanLayout->addWidget(scanOptions);
    detectLayout = new QVBoxLayout(scanOptions);
    detectLayout->setContentsMargins(0, 0, 0, 0);
    detectLayout->setSpacing(8);
    auto* modelRow = new QHBoxLayout;
    yoloModelCombo = new FocusWheel<QComboBox>(detectTab);
    yoloModelCombo->setObjectName("yoloModelCombo");
    yoloModelCombo->setAccessibleName("Installed detection model");
    yoloModelCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    yoloModelCombo->setMinimumContentsLength(10);
    modelRow->addWidget(yoloModelCombo, 1);
    yoloLoadModelButton = new QPushButton("Load", detectTab);
    yoloLoadModelButton->hide();
    connect(yoloLoadModelButton, &QPushButton::clicked, this, &MainWindow::loadSelectedYoloModel);
    modelRow->addWidget(yoloLoadModelButton);
    modelPickerButton = new QPushButton("Models…", detectTab);
    modelPickerButton->setObjectName("openModelPicker");
    modelPickerButton->setToolTip("Get a segmentation model from Hugging Face or add your own ONNX file.");
    connect(modelPickerButton, &QPushButton::clicked, this, &MainWindow::showModelPicker);
    modelRow->addWidget(modelPickerButton);
    detectLayout->addLayout(modelRow);
    connect(yoloModelCombo, &QComboBox::currentIndexChanged, this, [this] {
        updateYoloModelInfo();
        loadSelectedYoloModel();
    });
    yoloModelInfoLabel = new QLabel("Looking for installed models…", detectTab);
    yoloModelInfoLabel->setObjectName("modelCapability");
    yoloModelInfoLabel->setTextFormat(Qt::PlainText);
    yoloModelInfoLabel->setWordWrap(true);
    yoloModelInfoLabel->setProperty("zRole", "hint");
    detectLayout->addWidget(yoloModelInfoLabel);

    clearClassFilter = new QPushButton("Class filter active · Show all", detectTab);
    clearClassFilter->setObjectName("clearClassFilter");
    clearClassFilter->hide();
    connect(clearClassFilter, &QPushButton::clicked, this, [this] {
        restoreClassFilter(QJsonValue::Undefined);
        updateClassFilterFromUi();
    });
    detectLayout->addWidget(clearClassFilter);
    scanSampling = new FocusWheel<QComboBox>(detectTab);
    scanSampling->setObjectName("scanSampling");
    scanSampling->addItem("Moving subjects · 100 ms", 100);
    scanSampling->addItem("Quick review · 1 second", 1000);
    scanSampling->addItem("Every decoded frame", 0);
    scanSampling->addItem("Custom interval…", -1);
    scanSampling->setToolTip("Use every decoded frame for fast motion. Quick review is sparse and cannot bridge gaps.");
    addCombo("Sampling", scanSampling);
    detectionScanIntervalSlider = addSlider("Interval", 10, 10000, 100, " ms");
    detectionScanIntervalSlider->setObjectName("scanIntervalMs");
    detectionScanIntervalSlider->parentWidget()->hide();
    connect(scanSampling, &QComboBox::currentIndexChanged, this, [this] {
        detectionScanIntervalSlider->parentWidget()->setVisible(scanSampling->currentData().toInt() < 0);
    });
    auto* assist = new QCheckBox("Tracking assist", detectTab);
    assist->setObjectName("trackingAssist");
    assist->setChecked(detectionWorkerSettings.trackingAssist);
    assist->setToolTip("Use motion and clothing colours to keep IDs. Scans can estimate brief gaps between confirmed sightings (up to 450 ms for people). Turn off and rescan for measured detections only.");
    connect(assist, &QCheckBox::toggled, this, [this](bool enabled) {
        detectionWorkerSettings.trackingAssist = enabled;
        scheduleDetectionSettingsRefresh();
    });
    detectLayout->addWidget(assist);
    autoMaskOnBake = new QCheckBox("Mask effects after scanning", detectTab);
    autoMaskOnBake->setObjectName("autoMaskOnBake");
    autoMaskOnBake->setChecked(true);
    detectLayout->addWidget(autoMaskOnBake);
    auto* runDetectBtn = new QPushButton("Test frame", detectTab);
    runDetectBtn->setToolTip("Detect only at the playhead. Does not replace a saved scan.");
    connect(runDetectBtn, &QPushButton::clicked, this, &MainWindow::runDetectionOnCurrentFrame);
    detectEntireClipButton = new QPushButton("Scan clip", detectTab);
    detectEntireClipButton->setObjectName("scanEntireClip");
    detectEntireClipButton->setToolTip("Scan the selected video clip. Replaces its previous scan on success.");
    detectEntireClipButton->setProperty("zRole", "primary");
    connect(detectEntireClipButton, &QPushButton::clicked, this, &MainWindow::detectEntireActiveClip);
    auto* rangeScan = new QPushButton("In–Out", detectTab);
    rangeScan->setToolTip("Replace only the marked part of an existing scan using the same model.");
    rangeScan->setObjectName("scanMarkedRange");
    connect(rangeScan, &QPushButton::clicked, this, [this] { startDetectionScan(true); });
    auto* scanActions = new QHBoxLayout;
    scanActions->addWidget(detectEntireClipButton, 1);
    scanActions->addWidget(rangeScan);
    scanActions->addWidget(runDetectBtn);
    detectLayout->addLayout(scanActions);
    scanActivity = new QWidget(detectTab);
    scanActivity->setObjectName("scanActivity");
    auto* activity = new QVBoxLayout(scanActivity);
    activity->setContentsMargins(0, 0, 0, 0);
    scanProgress = new QProgressBar(detectTab);
    scanProgress->setObjectName("scanProgress");
    scanProgress->setRange(0, 1);
    scanProgress->setValue(0);
    scanProgress->setFormat("%p%  ·  %v / %m samples");
    activity->addWidget(scanProgress);
    auto* controlRow = new QHBoxLayout;
    pauseScanButton = new QPushButton("Pause", detectTab);
    pauseScanButton->setCheckable(true);
    pauseScanButton->setObjectName("pauseScan");
    connect(pauseScanButton, &QPushButton::toggled, this, [this](bool paused) {
        if (detectionWorker) detectionWorker->pauseScan(paused);
        pauseScanButton->setText(paused ? "Resume" : "Pause");
    });
    controlRow->addWidget(pauseScanButton);
    cancelDetectionScanButton = new QPushButton("Cancel", detectTab);
    cancelDetectionScanButton->setObjectName("cancelScan");
    connect(cancelDetectionScanButton, &QPushButton::clicked, this, &MainWindow::cancelDetectionScan);
    controlRow->addWidget(cancelDetectionScanButton);
    activity->addLayout(controlRow);
    scanLayout->addWidget(scanActivity);
    scanStatus = new QLabel("Select a clip to scan, then choose who to keep in Subjects.", detectTab);
    scanStatus->setTextFormat(Qt::PlainText);
    scanStatus->setObjectName("scanStatus");
    scanStatus->setWordWrap(true);
    scanLayout->addWidget(scanStatus);
    detectionStatusLabel = new QLabel(detectTab);
    detectionStatusLabel->setTextFormat(Qt::PlainText);
    detectionStatusLabel->setWordWrap(true);
    detectionStatusLabel->setProperty("zRole", "hint");
    scanLayout->addWidget(detectionStatusLabel);
    setScanBusy(false);
    detectLayout = disclosure(scanLayout, "Advanced detection", "advancedDetection");
    peopleDetailCheck = new QCheckBox("Small people · extra passes", detectTab);
    peopleDetailCheck->setObjectName("peopleDetail");
    peopleDetailCheck->setToolTip("Look for distant people in overlapping crops as well as the full frame. Slower: 2–4 extra passes per sample. Requires a model with a named person class. Rescan to update saved results.");
    peopleDetailCheck->setEnabled(false);
    connect(peopleDetailCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        detectionWorkerSettings.peopleDetail = enabled;
        scheduleDetectionSettingsRefresh();
    });
    detectLayout->addWidget(peopleDetailCheck);
    openClCheck = new QCheckBox("Prefer GPU acceleration", detectTab);
    openClCheck->setToolTip("Use DirectML on supported Windows builds, otherwise OpenCL. Uncheck to force CPU inference.");
    openClCheck->setChecked(true);
    connect(openClCheck, &QCheckBox::toggled, this, [this](bool on) {
        detectionWorkerSettings.preferOpenCL = on;
        scheduleDetectionSettingsRefresh();
    });
    detectLayout->addWidget(openClCheck);

    yoloConfidenceSlider = addSlider("Confidence", 10, 90, 25, "%");
    yoloConfidenceSlider->setToolTip("Lower to find more people. Weak matches can also include false detections.");
    connect(yoloConfidenceSlider, &QSlider::valueChanged, this, [this](int value) {
        detectionWorkerSettings.yoloConfidence = value / 100.0f;
        scheduleDetectionSettingsRefresh();
    });

    yoloNmsSlider = addSlider("Overlap / NMS", 10, 90, 45, "%");
    yoloNmsSlider->setToolTip("Overlap threshold for models without built-in selection. Not used by end-to-end YOLO26.");
    connect(yoloNmsSlider, &QSlider::valueChanged, this, [this](int value) {
        detectionWorkerSettings.yoloNmsThreshold = value / 100.0f;
        scheduleDetectionSettingsRefresh();
    });

    yoloInputSizeCombo = new FocusWheel<QComboBox>(detectTab);
    yoloInputSizeCombo->setObjectName("yoloInputSize");
    yoloInputSizeCombo->addItem("Automatic (model input)", 0);
    yoloInputSizeCombo->addItem("640 px", 640);
    yoloInputSizeCombo->addItem("960 px", 960);
    yoloInputSizeCombo->addItem("1280 px", 1280);
    addCombo("Resolution", yoloInputSizeCombo);
    updateYoloInputSizeOptions(0, false);
    connect(yoloInputSizeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        detectionWorkerSettings.yoloInputSize = yoloInputSizeCombo->currentData().toInt();
        scheduleDetectionSettingsRefresh();
    });

    addSection("LIVE PREVIEW · OPTIONAL");
    liveDetectCheck = new QCheckBox("Live detection during playback", detectTab);
    liveDetectCheck->setObjectName("liveDetection");
    liveDetectCheck->setToolTip("Live preview uses the interval below. Export detects every frame unless the clip has a saved scan.");
    connect(liveDetectCheck, &QCheckBox::toggled, this, [this](bool on) {
        liveDetectEnabled = on;
        liveDetectionTimer.restart();
        if (on) runDetectionOnCurrentFrame();
    });
    detectLayout->addWidget(liveDetectCheck);

    liveDetectionIntervalSlider = addSlider("Live interval", 1, 2000, 200, " ms");
    liveDetectionIntervalSlider->parentWidget()->hide();
    connect(liveDetectCheck, &QCheckBox::toggled, liveDetectionIntervalSlider->parentWidget(), &QWidget::setVisible);

    QLabel* fallbackHint = new QLabel("Motion-region layer controls", detectTab);
    fallbackHint->setProperty("zRole", "hint");
    detectLayout->addWidget(fallbackHint);
    includeMotionRegionsCheck = new QCheckBox("Include motion regions with model detections", detectTab);
    includeMotionRegionsCheck->setToolTip(
        "Adds low-cost motion/contrast regions beside YOLO's named objects. "
        "They can also be used by the effect mask.");
    connect(includeMotionRegionsCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        detectionWorkerSettings.includeMotionRegions = enabled;
        scheduleDetectionSettingsRefresh();
    });
    detectLayout->addWidget(includeMotionRegionsCheck);
    detectSensitivitySlider = addSlider("Sensitivity", 5, 95, 45, "%");
    connect(detectSensitivitySlider, &QSlider::valueChanged, this, &MainWindow::onDetectionSettingsChanged);
    detectMinAreaSlider = addSlider("Minimum region area", 1, 40, 12, " ‰");
    connect(detectMinAreaSlider, &QSlider::valueChanged, this, &MainWindow::onDetectionSettingsChanged);

    detectLayout = overlayLayout;
    auto* guideHint = new QLabel("Guides draw lines and labels. Change the effect area in Mask.", detectTab);
    guideHint->setWordWrap(true);
    detectLayout->addWidget(guideHint);
    showBoxesCheck = new QCheckBox("Show detection overlay", detectTab);
    showBoxesCheck->setObjectName("showDetectionGuides");
    showBoxesCheck->setChecked(true);
    connect(showBoxesCheck, &QCheckBox::toggled, this, &MainWindow::saveGuides);
    detectLayout->addWidget(showBoxesCheck);

    showDetectionLabelsCheck = new QCheckBox("Show object names", detectTab);
    showDetectionLabelsCheck->setChecked(true);
    connect(showDetectionLabelsCheck, &QCheckBox::toggled, this, &MainWindow::saveGuides);
    detectLayout->addWidget(showDetectionLabelsCheck);
    showDetectionConfidenceCheck = new QCheckBox("Show confidence", detectTab);
    showDetectionConfidenceCheck->setChecked(true);
    connect(showDetectionConfidenceCheck, &QCheckBox::toggled, this, &MainWindow::saveGuides);
    detectLayout->addWidget(showDetectionConfidenceCheck);
    showDetectionTrackIdsCheck = new QCheckBox("Show track IDs", detectTab);
    connect(showDetectionTrackIdsCheck, &QCheckBox::toggled, this, &MainWindow::saveGuides);
    detectLayout->addWidget(showDetectionTrackIdsCheck);
    showDetectionTrailsCheck = new QCheckBox("Show motion tracers", detectTab);
    showDetectionTrailsCheck->setChecked(true);
    connect(showDetectionTrailsCheck, &QCheckBox::toggled, this, [this](bool) { applyDetectionOverlayOptions(); });
    detectLayout->addWidget(showDetectionTrailsCheck);
    showDetectionLinksCheck = new QCheckBox("Link nearby tracked objects", detectTab);
    connect(showDetectionLinksCheck, &QCheckBox::toggled, this, [this](bool) { applyDetectionOverlayOptions(); });
    detectLayout->addWidget(showDetectionLinksCheck);
    showDetectionCentersCheck = new QCheckBox("Show object centres", detectTab);
    connect(showDetectionCentersCheck, &QCheckBox::toggled, this, [this](bool) { applyDetectionOverlayOptions(); });
    detectLayout->addWidget(showDetectionCentersCheck);
    showEspLinesCheck = new QCheckBox("Show ESP lines", detectTab);
    showEspLinesCheck->setToolTip("Draws a tracer line from the bottom-centre of the frame to the bottom-centre of each detected object.");
    connect(showEspLinesCheck, &QCheckBox::toggled, this, [this](bool) { applyDetectionOverlayOptions(); });
    detectLayout->addWidget(showEspLinesCheck);
    detectionOverlayStyleCombo = new FocusWheel<QComboBox>(detectTab);
    detectionOverlayStyleCombo->setObjectName("guideStyle");
    detectionOverlayStyleCombo->addItem("Match mask", -1);
    detectionOverlayStyleCombo->addItem("Subject contour", static_cast<int>(DetectionOverlayStyle::Silhouette));
    detectionOverlayStyleCombo->addItem("Corner brackets", static_cast<int>(DetectionOverlayStyle::CornerBrackets));
    detectionOverlayStyleCombo->addItem("Box", static_cast<int>(DetectionOverlayStyle::Rectangle));
    detectionOverlayStyleCombo->addItem("Rounded rectangle", static_cast<int>(DetectionOverlayStyle::RoundedRectangle));
    detectionOverlayStyleCombo->addItem("Ellipse", static_cast<int>(DetectionOverlayStyle::Ellipse));
    addCombo("Guide shape", detectionOverlayStyleCombo);
    connect(detectionOverlayStyleCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &MainWindow::saveGuides);

    detectionColorModeCombo = new FocusWheel<QComboBox>(detectTab);
    detectionColorModeCombo->addItem("Stable track colour", static_cast<int>(DetectionColorMode::ByTrack));
    detectionColorModeCombo->addItem("Class colour", static_cast<int>(DetectionColorMode::ByClass));
    detectionColorModeCombo->addItem("Fixed magenta", static_cast<int>(DetectionColorMode::Fixed));
    addCombo("Colour mode", detectionColorModeCombo);
    connect(detectionColorModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &MainWindow::saveGuides);

    detectionTrackMotionCombo = new FocusWheel<QComboBox>(detectTab);
    detectionTrackMotionCombo->addItem("Stepped — hold each scan", static_cast<int>(DetectionTrackMotion::Stepped));
    detectionTrackMotionCombo->addItem("Smooth — interpolate scans", static_cast<int>(DetectionTrackMotion::Smooth));
    detectionTrackMotionCombo->addItem("Nearest scan sample", static_cast<int>(DetectionTrackMotion::NearestSample));
    detectionTrackMotionCombo->setToolTip(
        "Controls movement of whole-clip detection boxes between scan samples. "
        "Stepped is intentionally choppy and is the default.");
    addCombo("Track movement", detectionTrackMotionCombo);
    connect(detectionTrackMotionCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        clearStackPreviews();
        // re-resolve the timeline position to the active clip's source time
        // before choosing the cached scan geometry
        onTimelineScrubbed(currentPlayhead);
    });

    detectLayout = disclosure(overlayLayout, "Guide appearance", "guideAppearance");
    detectionLineWidthSlider = addSlider("Line width", 1, 8, 2, " px");
    connect(detectionLineWidthSlider, &QSlider::valueChanged, this, [this](int) { if (detectionLineWidthSlider->isSliderDown()) applyDetectionOverlayOptions(); else saveGuides(); });
    connect(detectionLineWidthSlider, &QSlider::sliderReleased, this, &MainWindow::saveGuides);
    detectionFillOpacitySlider = addSlider("Box fill", 0, 180, 0);
    connect(detectionFillOpacitySlider, &QSlider::valueChanged, this, [this](int) { if (detectionFillOpacitySlider->isSliderDown()) applyDetectionOverlayOptions(); else saveGuides(); });
    connect(detectionFillOpacitySlider, &QSlider::sliderReleased, this, &MainWindow::saveGuides);
    detectionLabelSizeSlider = addSlider("Name label size", 10, 36, 15, " pt");
    connect(detectionLabelSizeSlider, &QSlider::valueChanged, this, [this](int) { if (detectionLabelSizeSlider->isSliderDown()) applyDetectionOverlayOptions(); else saveGuides(); });
    connect(detectionLabelSizeSlider, &QSlider::sliderReleased, this, &MainWindow::saveGuides);
    detectionTrailLengthSlider = addSlider("Tracer history", 2, 120, 30, " points");
    connect(detectionTrailLengthSlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionTrailWidthSlider = addSlider("Tracer width", 1, 8, 2, " px");
    connect(detectionTrailWidthSlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionTrailOpacitySlider = addSlider("Tracer opacity", 0, 255, 180);
    connect(detectionTrailOpacitySlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionLinkDistanceSlider = addSlider("Link distance", 5, 100, 25, "%");
    connect(detectionLinkDistanceSlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    looseGuides = guideSettings();

    detectLayout = effectMaskLayout;
    auto* autoHelp = new QLabel("Auto follows an outline when available, otherwise the box.", detectTab);
    autoHelp->setWordWrap(true);
    detectLayout->addWidget(autoHelp);
    detectionShapeCombo = new FocusWheel<QComboBox>(detectTab);
    detectionShapeCombo->setObjectName("effectMaskShape");
    detectionShapeCombo->addItem("Auto · silhouette or box", static_cast<int>(DetectionShape::Segmentation));
    detectionShapeCombo->addItem("Box", static_cast<int>(DetectionShape::Rectangle));
    detectionShapeCombo->addItem("Ellipse", static_cast<int>(DetectionShape::Ellipse));
    detectionShapeCombo->addItem("Box border", static_cast<int>(DetectionShape::Outline));
    detectionShapeCombo->addItem("Box border + tracer", static_cast<int>(DetectionShape::EspLine));
    detectionShapeCombo->setToolTip("Auto uses available contours. Box and Ellipse always use object bounds. Border styles only affect the edges.");
    addCombo("Mask shape", detectionShapeCombo);
    connect(detectionShapeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        const auto shape = static_cast<DetectionShape>(detectionShapeCombo->currentData().toInt());
        borderWidthRow->setVisible(shape == DetectionShape::Outline || shape == DetectionShape::EspLine);
        saveAutomaticMask();
        applyDetectionOverlayOptions();
        refreshDetectionMask();
    });

    applyMaskCheck = new QCheckBox("Limit effects to tracked subjects", detectTab);
    applyMaskCheck->setObjectName("maskTrackedSubjects");
    connect(applyMaskCheck, &QCheckBox::toggled, this, [this](bool on) {
        if ((currentClip() && !canEditMasks()) || (displayingScan && detectionTrackLocked(detectionSourceClipId))) {
            const QSignalBlocker blocker(applyMaskCheck);
            applyMaskCheck->setChecked(!on);
            statusBar()->showMessage("Unlock the video track to change the subject mask.", 3500);
            return;
        }
        if (ProjectClip* clip = currentClip(); on && clip) {
            // nothing uses the subject mask yet: limit the clip's shader
            // effects, as "Apply to all" did. each is changeable in active effects
            const bool anyTracked = std::any_of(clip->effects.begin(), clip->effects.end(), [](const AppliedEffect& e) {
                return EffectMasks::findRef(e, EffectMasks::kTrackedSubjects) != nullptr;
            });
            if (!anyTracked) {
                AppState::instance().pushUndoState();
                ensureTrackedSubjectRefs(*clip);
                refreshDetectionMaskTargets();
            }
        }
        saveAutomaticMask();
        if (on && !displayingScan && currentDetections.empty()) runDetectionOnCurrentFrame();
        refreshDetectionMask();
        updateEffectMaskBadges();
    });
    detectLayout->addWidget(applyMaskCheck);
    detectionMaskAllEffectsCheck = new QCheckBox("Apply to all supported clip effects", detectTab);
    detectionMaskAllEffectsCheck->setChecked(true);
    detectLayout->addWidget(detectionMaskAllEffectsCheck);
    detectionMaskEffectTargets = new GuidedList(detectTab, "Subject effects", "Add an effect to apply it to detected subjects.");
    detectionMaskEffectTargets->setSelectionMode(QAbstractItemView::MultiSelection);
    detectionMaskEffectTargets->setMaximumHeight(110);
    detectLayout->addWidget(detectionMaskEffectTargets);
    connect(detectionMaskAllEffectsCheck, &QCheckBox::toggled, this, [this](bool) { updateDetectionMaskTargets(); });
    connect(detectionMaskEffectTargets, &QListWidget::itemSelectionChanged, this, [this] { updateDetectionMaskTargets(); });

    invertMaskCheck = new QCheckBox("Invert mask (affect background)", detectTab);
    invertMaskCheck->setObjectName("invertTrackedMask");
    connect(invertMaskCheck, &QCheckBox::toggled, this, [this](bool) {
        saveAutomaticMask();
        refreshDetectionMask();
        updateEffectMaskBadges();
    });
    detectLayout->addWidget(invertMaskCheck);
    maskFeatherSlider = addSlider("Mask feather", 0, 80, 6, " px");
    maskFeatherSlider->setObjectName("trackedMaskFeather");
    connect(maskFeatherSlider, &QSlider::valueChanged, this, [this](int) {
        if (restoringAutomaticMask) return;
        if (!maskFeatherSlider->isSliderDown()) saveAutomaticMask();
        refreshDetectionMask();
    });
    connect(maskFeatherSlider, &QSlider::sliderReleased, this, &MainWindow::saveAutomaticMask);
    maskPaddingSlider = addSlider("Mask padding", 0, 160, 0, " px");
    maskPaddingSlider->setObjectName("trackedMaskPadding");
    connect(maskPaddingSlider, &QSlider::valueChanged, this, [this](int) {
        if (restoringAutomaticMask) return;
        if (!maskPaddingSlider->isSliderDown()) saveAutomaticMask();
        applyDetectionOverlayOptions(); // "Match mask" guides follow the padding
        refreshDetectionMask();
    });
    connect(maskPaddingSlider, &QSlider::sliderReleased, this, &MainWindow::saveAutomaticMask);
    maskOutlineWidthSlider = addSlider("Border width", 1, 80, 6, " px");
    maskOutlineWidthSlider->setObjectName("trackedMaskBorderWidth");
    borderWidthRow = maskOutlineWidthSlider->parentWidget();
    borderWidthRow->hide();
    connect(maskOutlineWidthSlider, &QSlider::valueChanged, this, [this](int) {
        if (restoringAutomaticMask) return;
        if (!maskOutlineWidthSlider->isSliderDown()) saveAutomaticMask();
        refreshDetectionMask();
    });
    connect(maskOutlineWidthSlider, &QSlider::sliderReleased, this, &MainWindow::saveAutomaticMask);

    detectLayout = reviewLayout;
    subjectView = new FocusWheel<QComboBox>(detectTab);
    subjectView->setObjectName("subjectView");
    subjectView->addItems({"Visible at playhead", "Tracks in range", "Filter by class"});
    addCombo("Show", subjectView);
    auto* currentPanel = subPage(reviewLayout);
    auto* rangePanel = subPage(reviewLayout);
    auto* classPanel = subPage(reviewLayout);
    rangePanel->parentWidget()->hide();
    classPanel->parentWidget()->hide();
    connect(subjectView, &QComboBox::currentIndexChanged, this, [this, currentPanel, rangePanel, classPanel](int index) {
        currentPanel->parentWidget()->setVisible(index == 0);
        rangePanel->parentWidget()->setVisible(index == 1);
        classPanel->parentWidget()->setVisible(index == 2);
        if (index == 1) browseSubjects();
    });
    detectLayout = rangePanel;
    auto* rangeHint = new QLabel("In–Out or the whole clip. Double-click a track to jump to it.", detectTab);
    rangeHint->setWordWrap(true);
    detectLayout->addWidget(rangeHint);
    auto* browse = new QPushButton("List Subjects in Range", detectTab);
    browse->setObjectName("browseSubjects");
    connect(browse, &QPushButton::clicked, this, &MainWindow::browseSubjects);
    detectLayout->addWidget(browse);
    subjectBrowser = new GuidedList(detectTab, "Subjects", "Scan a clip or range to see its subjects.");
    subjectBrowser->setObjectName("rangeSubjects");
    subjectBrowser->setMinimumHeight(160);
    connect(subjectBrowser, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        const auto* clip = detectionClip(item->data(Qt::UserRole+2).toString());
        if (!clip || item->data(Qt::UserRole+3).toString() != clip->detectionScan.value("revision").toString()) {
            browseSubjects();
            return;
        }
        const int id = item->data(Qt::UserRole).toInt();
        subjectView->setCurrentIndex(0);
        onTimelineScrubbed(item->data(Qt::UserRole+1).toDouble());
        for (int i = 0; i < detectionList->count(); ++i) {
            if (detectionList->item(i)->data(Qt::UserRole).toInt() == id) detectionList->setCurrentRow(i);
        }
    });
    detectLayout->addWidget(subjectBrowser);
    detectLayout = currentPanel;
    auto* currentHint = new QLabel("Uncheck to hide a track. Double-click to rename it.", detectTab);
    currentHint->setWordWrap(true);
    detectLayout->addWidget(currentHint);
    detectionList = new GuidedList(detectTab, "Detected objects", "No objects on this frame. Try a test frame or scan a clip.");
    detectionList->setObjectName("scanObjects");
    detectionList->setMinimumHeight(150);
    detectionList->setToolTip("Double-click an object in a completed scan to edit its name tag.");
    connect(detectionList, &QListWidget::itemDoubleClicked, this, [this] { renameDetectionTrack(); });
    connect(detectionList, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        if (!item || detectionSourceClipId.isEmpty()) return;
        bool validTrack = false;
        const int trackId = item->data(Qt::UserRole).toInt(&validTrack);
        if (!validTrack || trackId <= 0) return;
        auto& rejected = rejectedDetectionTracks[detectionSourceClipId.toStdString()];
        if (item->checkState() == Qt::Checked) {
            rejected.erase(trackId);
        } else {
            rejected.insert(trackId);
        }
        saveTrackVisibility();
        applyCurrentDetectionFilters();
    });
    detectLayout->addWidget(detectionList, 1);
    auto* subjectActions = new QHBoxLayout;
    auto* makeSubject = new QPushButton("Create editable mask", detectTab);
    makeSubject->setObjectName("createSubjectMask");
    makeSubject->setToolTip("Add editable silhouettes to the selected clip. Box-only models use a single trace or box with tracked transforms.");
    connect(makeSubject, &QPushButton::clicked, this, &MainWindow::createCustomMaskFromDetection);
    subjectActions->addWidget(makeSubject, 1);
    auto* renameButton = new QPushButton("Rename…", detectTab);
    renameButton->setObjectName("renameDetection");
    connect(renameButton, &QPushButton::clicked, this, &MainWindow::renameDetectionTrack);
    subjectActions->addWidget(renameButton);
    detectLayout->addLayout(subjectActions);

    auto* reviewButtons = new QHBoxLayout();
    auto* keepAllButton = new QPushButton("Keep All", detectTab);
    auto* rejectAllButton = new QPushButton("Reject All", detectTab);
    reviewButtons->addWidget(keepAllButton);
    reviewButtons->addWidget(rejectAllButton);
    connect(keepAllButton, &QPushButton::clicked, this, [this] {
        if (detectionSourceClipId.isEmpty()) return;
        rejectedDetectionTracks[detectionSourceClipId.toStdString()].clear();
        saveTrackVisibility();
        applyCurrentDetectionFilters();
    });
    connect(rejectAllButton, &QPushButton::clicked, this, [this] {
        if (detectionSourceClipId.isEmpty()) return;
        auto& rejected = rejectedDetectionTracks[detectionSourceClipId.toStdString()];
        for (const auto& box : rawCurrentDetections) {
            if (box.trackId > 0) rejected.insert(box.trackId);
        }
        saveTrackVisibility();
        applyCurrentDetectionFilters();
    });
    detectLayout->addLayout(reviewButtons);

    QPushButton* clearDetectBtn = new QPushButton("Clear Clip Scan", detectTab);
    connect(clearDetectBtn, &QPushButton::clicked, this, &MainWindow::clearSelectedScan);
    rangePanel->addWidget(clearDetectBtn);

    detectLayout = classPanel;
    detectionClassSourceLabel = new QLabel("Load a model to see the classes it can detect.", detectTab);
    detectionClassSourceLabel->setWordWrap(true);
    detectionClassSourceLabel->setProperty("zRole", "hint");
    detectLayout->addWidget(detectionClassSourceLabel);
    QLabel* classHint = new QLabel("Uncheck a class to hide it from results and masks. Search only narrows the list.", detectTab);
    classHint->setWordWrap(true);
    classHint->setProperty("zRole", "hint");
    detectLayout->addWidget(classHint);
    detectionClassFilterEdit = new QLineEdit(detectTab);
    detectionClassFilterEdit->setObjectName("detectionClassFilterEdit");
    detectionClassFilterEdit->setPlaceholderText("Search classes…");
    detectLayout->addWidget(detectionClassFilterEdit);
    detectionClassList = new GuidedList(detectTab, "Detection classes", "Choose a model to see its classes.");
    detectionClassList->setObjectName("detectionClassList");
    detectionClassList->setMinimumHeight(150);
    detectionClassList->setMaximumHeight(200);
    detectionClassList->setUniformItemSizes(true);
    connect(detectionClassFilterEdit, &QLineEdit::textChanged, this, [this](const QString& filter) {
        if (!detectionClassList) return;
        for (int row = 0; row < detectionClassList->count(); ++row) {
            auto* item = detectionClassList->item(row);
            item->setHidden(!item->text().contains(filter, Qt::CaseInsensitive));
        }
    });
    connect(detectionClassList, &QListWidget::itemChanged, this, [this](QListWidgetItem*) {
        updateClassFilterFromUi();
    });
    detectLayout->addWidget(detectionClassList);
    auto* classButtons = new QHBoxLayout();
    peopleOnlyButton = new QPushButton("People only", detectTab);
    peopleOnlyButton->setObjectName("peopleOnly");
    peopleOnlyButton->setEnabled(false);
    peopleOnlyButton->setToolTip("Keep only named human classes. Filtering a saved scan does not run detection again.");
    classButtons->addWidget(peopleOnlyButton);
    connect(peopleOnlyButton, &QPushButton::clicked, this, [this] {
        const QSignalBlocker blocker(detectionClassList);
        for (int row = 0; row < detectionClassList->count(); ++row) {
            auto* item = detectionClassList->item(row);
            const bool person = SubjectTracker::isPerson(item->data(Qt::UserRole).toString().toStdString());
            item->setCheckState(person ? Qt::Checked : Qt::Unchecked);
        }
        detectionClassFilterEdit->clear();
        updateClassFilterFromUi();
    });
    auto* allClassesButton = new QPushButton("All", detectTab);
    allClassesButton->setObjectName("allClasses");
    auto* noClassesButton = new QPushButton("None", detectTab);
    classButtons->addWidget(allClassesButton);
    classButtons->addWidget(noClassesButton);
    connect(allClassesButton, &QPushButton::clicked, this, [this] {
        if (!detectionClassList) return;
        const QSignalBlocker blocker(detectionClassList);
        for (int row = 0; row < detectionClassList->count(); ++row) {
            detectionClassList->item(row)->setCheckState(Qt::Checked);
        }
        updateClassFilterFromUi();
    });
    connect(noClassesButton, &QPushButton::clicked, this, [this] {
        if (!detectionClassList) return;
        const QSignalBlocker blocker(detectionClassList);
        for (int row = 0; row < detectionClassList->count(); ++row) {
            detectionClassList->item(row)->setCheckState(Qt::Unchecked);
        }
        updateClassFilterFromUi();
    });
    detectionClassAll = allClassesButton;
    detectionClassNone = noClassesButton;
    detectLayout->addLayout(classButtons);

    scanLayout->addStretch();
    reviewLayout->addStretch();
    overlayLayout->addStretch();
    effectMaskLayout->addStretch();
    auto* detectDock = makePanel("Detect", "panelDetect", detectTab, Qt::LeftDockWidgetArea);
    leftPanels << detectDock;
    // a tabified dock can be visible behind another tab. load only when raised
    connect(detectDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        detectPanelVisible = visible;
        if (visible) autoLoadSelectedYoloModel();
    });
    QTimer::singleShot(0, this, &MainWindow::refreshYoloModels);
    applyDetectionOverlayOptions();
    refreshCustomMaskList();
    refreshDetectionMaskTargets();

    connect(glWidget, &GLWidget::maskEditStarted, this, [this] {
        if (canEditMasks()) AppState::instance().pushUndoState();
    });
    connect(glWidget, &GLWidget::maskPathEdited, this,
        [this](const std::vector<MaskPoint>& points, bool closed, bool curved) { applyMaskPathEdit(points, closed, curved); });
    connect(glWidget, &GLWidget::maskVertexInserted, this, [this](int segment, float t) { insertMaskVertex(segment, t); });
    connect(glWidget, &GLWidget::maskVertexRemoved, this, [this](int index) { removeMaskVertex(index); });
    connect(glWidget, &GLWidget::maskFeatherChanged, this, [this](double feather) { setSelectedMaskFeather(feather); });
    connect(glWidget, &GLWidget::maskConvertToPathRequested, this, &MainWindow::convertSelectedMaskToPath);
    connect(glWidget, &GLWidget::maskEditHint, this, [this](const QString& message) {
        if (statusBar()) statusBar()->showMessage(message, 3500);
    });
    connect(glWidget, &GLWidget::maskDrawn, this,
        [this](MaskShapeType shape, double posX, double posY, double scaleX, double scaleY) {
            createCustomMaskFromPreview(shape, posX, posY, scaleX, scaleY);
        });
    connect(glWidget, &GLWidget::maskPathDrawn, this,
        [this](const std::vector<MaskPoint>& points, MaskShapeType shape) { createCustomMaskFromPreviewPath(points, shape); });
    connect(glWidget, &GLWidget::maskTransformChanged, this, [this](double posX, double posY, double scaleX, double scaleY, double rotation) {
        MaskOwner owner;
        ClipMask* mask = editableMask(&owner);
        if (!mask) return;
        const double localTime = owner.localTime;
        const auto applyTransformValue = [localTime](AnimationCurve& curve, double& base, double value) {
            if (curve.getKeyframes().empty()) base = value;
            else curve.insertKeyframe(localTime, value);
        };
        // only touch the values that changed so a move does not key rotation
        const MaskGenerator::Sample current = MaskGenerator::sample(*mask, localTime);
        if (std::abs(current.posX - posX) > 1e-9) applyTransformValue(mask->posXCurve, mask->posX, posX);
        if (std::abs(current.posY - posY) > 1e-9) applyTransformValue(mask->posYCurve, mask->posY, posY);
        if (std::abs(current.scaleX - scaleX) > 1e-9) applyTransformValue(mask->scaleXCurve, mask->scaleX, scaleX);
        if (std::abs(current.scaleY - scaleY) > 1e-9) applyTransformValue(mask->scaleYCurve, mask->scaleY, scaleY);
        if (std::abs(current.rotation - rotation) > 1e-9) applyTransformValue(mask->rotationCurve, mask->rotation, rotation);
        syncMaskToPreview(owner);
    });

    for (int i = 1; i < leftPanels.size(); ++i) tabifyDockWidget(leftPanels.first(), leftPanels[i]);
    leftPanels.first()->raise();
    QDockWidget* sidebarDock = leftPanels.first();

    QDockWidget* inspectorDock = new QDockWidget("Inspector", this);
    inspectorDock->setObjectName("panelInspector");
    inspectorDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(inspectorDock);

    QWidget* controlContainer = new QWidget(inspectorDock);
    controlContainer->setObjectName("controlContainer");
    QVBoxLayout* controlLayout = new QVBoxLayout(controlContainer);
    controlLayout->setContentsMargins(8, 8, 8, 8);

    inspectorPanel = new Inspector(controlContainer);
    controlLayout->addWidget(inspectorPanel, 1);
    connect(inspectorPanel, &Inspector::parameterChanged, this, &MainWindow::onParameterChanged);
    connect(inspectorPanel, &Inspector::browseRequested, this, &MainWindow::showEffectsLibrary);
    connect(inspectorPanel, &Inspector::stackRequested, this, [this] { revealPanel("panelActiveEffects"); });
    connect(inspectorPanel, &Inspector::parameterEditStarted, this, [this](const QString&, const QString&) {
        // one undo entry per gesture, starting with its first value change
        lastParameterUndoClock.invalidate();
    });
    connect(inspectorPanel, &Inspector::scrubRequested, this, &MainWindow::onTimelineScrubbed);
    const auto editKey = [this](const QString& key, const QString& name, double time, auto change) {
        const auto* layer = currentLayer();
        if (!layer || layer->locked) return;
        auto* effect = effectForEdit(key);
        if (!effect) return;
        for (auto& parameter : effect->parameters) {
            if (QString::fromStdString(parameter.name) != name) continue;
            auto& curve = parameter.curve;
            if (!change(curve, Inspector::keyIndexAt(curve, time))) return;
            lastParameterUndoClock.invalidate();
            timelinePanel->update();
            inspectorPanel->syncParameters(effect->parameters);
            onTimelineScrubbed(currentPlayhead);
            return;
        }
    };
    connect(inspectorPanel, &Inspector::keyframeRemoveRequested, this,
            [editKey](const QString& key, const QString& name, double time) {
        editKey(key, name, time, [](AnimationCurve& curve, int index) {
            if (index < 0) return false;
            AppState::instance().pushUndoState("Remove effect keyframe");
            auto& keys = curve.getKeyframes();
            keys.erase(keys.begin() + index);
            return true;
        });
    });
    connect(inspectorPanel, &Inspector::keyframeRequested, this,
            [editKey](const QString& key, const QString& name, double time, double value) {
        editKey(key, name, time, [time, value](AnimationCurve& curve, int index) {
            if (index >= 0 && curve.getKeyframes()[index].value == value) return false;
            AppState::instance().pushUndoState("Set effect keyframe");
            if (index >= 0) curve.getKeyframes()[index].value = value;
            else curve.insertKeyframe(time, value);
            return true;
        });
    });
    connect(inspectorPanel, &Inspector::keyframeInterpolationRequested, this,
            [editKey](const QString& key, const QString& name, double time, int command) {
        if (command < 0 || command >= static_cast<int>(KeyframeInterpolation::Count)) return;
        const auto mode = static_cast<KeyframeInterpolation>(command);
        editKey(key, name, time, [mode](AnimationCurve& curve, int index) {
            if (index < 0) return false;
            AppState::instance().pushUndoState(QString("Keyframe: %1").arg(QString::fromLatin1(AnimationCurve::commandName(mode))));
            return curve.applyInterpolation(static_cast<size_t>(index), mode);
        });
    });
    connect(inspectorPanel, &Inspector::removeEffectRequested, this, &MainWindow::removeEffectByKey);
    connect(inspectorPanel, &Inspector::parameterSelected, this, [this](const QString& key, const QString& name) {
        if (const auto* effect = effectForEdit(key)) {
            timelinePanel->selectParameter(effectLabel(*effect), name, QString::fromStdString(effect->instanceId));
        }
    });

    inspectorDock->setWidget(controlContainer);
    addDockWidget(Qt::RightDockWidgetArea, inspectorDock);

    QDockWidget* bottomDock = new QDockWidget("Timeline", this);
    bottomDock->setObjectName("panelTimeline");
    bottomDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(bottomDock);
    QWidget* bottomContainer = new QWidget(bottomDock);
    QVBoxLayout* bottomLayout = new QVBoxLayout(bottomContainer);
    bottomLayout->setContentsMargins(4, 4, 4, 4);
    bottomLayout->setSpacing(4);

    bottomTabs = new QTabWidget(bottomContainer);
    bottomTabs->setTabPosition(QTabWidget::South);
    bottomTabs->setTabBarAutoHide(true);

    timelinePanel = new Timeline(this);
    timelinePanel->setSnapDistancePx(PreferencesDialog::getSnappingDistancePx());
    connect(timelinePanel, &Timeline::scrubbed, this, &MainWindow::onTimelineScrubbed);
    connect(timelinePanel, &Timeline::audioEditStarted, this, [this](const QString& description) {
        AppState::instance().pushUndoState(description);
        if (statusBar()) statusBar()->showMessage(description, 1500);
    });
    connect(timelinePanel, &Timeline::audioEditChanged, this, [this]() {
        syncAudioTimeline();
        if (audioMixerPanel) audioMixerPanel->refresh(); // track faders follow live
    });
    connect(timelinePanel, &Timeline::audioEditFinished, this, [this]() { afterTimelineEdit(); });
    connect(timelinePanel, &Timeline::trackHeaderClicked, this, chooseTrack);
    connect(timelinePanel, &Timeline::trackToggleRequested, this, [this](int index, const QString& what) {
        if (what == "target") {
            auto& tracks = Project::instance().getTracks();
            if (index < 0 || index >= int(tracks.size())) return;
            auto& track = tracks[index];
            AppState::instance().pushUndoState(track.targeted ? "Untarget track" : "Target track");
            track.targeted = !track.targeted;
            timelinePanel->update();
            statusBar()->showMessage(TimelineEdit::hasTargets(tracks)
                ? "Highlighted V/A labels target paste, source edits and navigation. Click again to untarget."
                : "No targets: edits use their original destinations.", 3200);
            return;
        }
        selectTrackIndex(index);
        if (what == "mute") toggleSelectedTrackMuted();
        else if (what == "solo") toggleSelectedTrackSolo();
        else if (what == "lock") toggleSelectedTrackLocked();
        else if (what == "hide") toggleSelectedTrackHidden();
        else if (what == "sync") toggleSelectedTrackSyncLock();
    });
    connect(timelinePanel, &Timeline::razorRequested, this, [this](int trackIndex, double time, bool allTracks, bool alone) {
        razorCut(trackIndex, time, allTracks, alone);
    });
    connect(timelinePanel, &Timeline::rippleDeleteGapRequested, this, [this](int trackIndex, double gapStart, double gapEnd) {
        rippleDeleteGap(trackIndex, gapStart, gapEnd);
    });
    connect(timelinePanel, &Timeline::speedEditStarted, this, [this](const QString& clipId) { beginSpeedEdit(clipId); });
    connect(timelinePanel, &Timeline::speedEditRequested, this, [this](const QString& clipId, const ClipSpeed& speed) {
        applySpeedEdit(clipId, speed);
    });
    connect(timelinePanel, &Timeline::speedEditFinished, this, [this]() { finishSpeedEdit(); });
    connect(timelinePanel, &Timeline::markerAddRequested, this, [this](double time) { addMarkerAt(time); });
    connect(timelinePanel, &Timeline::markerEditRequested, this, [this](const QString& id) { editMarker(id); });
    // live meters: peaks the device actually played, ~30 times a second
    auto* meterTimer = new QTimer(this);
    meterTimer->setInterval(33);
    connect(meterTimer, &QTimer::timeout, this, [this]() {
        if (!timelinePanel) return;
        const AudioEngine::Meters meters = AudioEngine::instance().takeMeters();
        timelinePanel->setMeterLevels(meters.track, meters.master[0], meters.master[1], meters.clipped);
        if (audioMixerPanel) audioMixerPanel->setMeterLevels(meters.track, meters.master[0], meters.master[1], meters.clipped);
    });
    meterTimer->start();
    connect(timelinePanel, &Timeline::transitionApplyRequested, this, [this](int trackIndex, double cutTime, const QString& transitionId) {
        if (addTransitionAtCut(trackIndex, cutTime, transitionId)) {
            refreshActiveEffectsList();
        }
    });
    connect(timelinePanel, &Timeline::clipSelected, this, &MainWindow::selectClip);
    connect(timelinePanel, &Timeline::clipDragChanged, this, [this](bool moving) {
        glWidget->setTimelineDragActive(moving);
        if (moving) {
            resumeAfterDrag = isPlaying || previewPending || editPreviewQueued;
            VideoEngine::instance().suspendPreviewWork();
            if (previewPending) setPreviewPending(false);
        } else if (resumeAfterDrag) {
            resumeAfterDrag = false;
            scheduleEditPreview();
        }
    });
    connect(timelinePanel, &Timeline::filesDropped, this, [this](int trackIndex, double dropTime, const QStringList& paths) {
        if (rejectIfTrackLocked(trackIndex)) return;
        importMediaFiles(paths, trackIndex, dropTime);
    });
    // from the project panel: the media's in to out (all of it without marks)
    connect(timelinePanel, &Timeline::mediaDropped, this, [this](int trackIndex, double dropTime, const QString& mediaId, bool insert) {
        if (rejectIfTrackLocked(trackIndex)) return;
        const MediaItem* item = Project::instance().findMedia(mediaId.toStdString());
        if (!item) return;
        const double in = item->markIn >= 0.0 ? item->markIn : 0.0;
        placeMedia(item->id, in, item->markOut >= 0.0 ? item->markOut : -1.0, trackIndex, dropTime, insert, false);
    });
    connect(timelinePanel, &Timeline::effectDropped, this, [this](int trackIndex, double dropTime, const QString& effectName) {
        if (rejectIfTrackLocked(trackIndex)) return;
        QString pluginId;
        bool isTransition = false;
        if (effectsBrowser) {
            auto* tree = effectsBrowser->getTreeWidget();
            QTreeWidgetItemIterator it(tree);
            while (*it) {
                if ((*it)->text(0) == effectName || (*it)->data(0, Qt::UserRole).toString() == effectName) {
                    pluginId = (*it)->data(0, Qt::UserRole).toString();
                    QTreeWidgetItem* p = (*it)->parent();
                    while (p) {
                        if (p->text(0) == "Transitions") {
                            isTransition = true;
                            break;
                        }
                        p = p->parent();
                    }
                    break;
                }
                ++it;
            }
        }
        if (pluginId.isEmpty()) return;

        if (isTransition || AudioTransitions::isAudio(pluginId.toStdString())) {
            if (trackIndex < 0 || trackIndex >= static_cast<int>(Project::instance().getTracks().size())) {
                statusBar()->showMessage("Drop a transition on the cut between two clips.", 3500);
                return;
            }
            if (addTransitionAtCut(trackIndex, dropTime, pluginId, 14.0 / timelinePanel->scale())) {
                refreshActiveEffectsList();
            }
        } else {
            auto& tracks = Project::instance().getTracks();
            if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return;
            auto& track = tracks[trackIndex];
            if (track.type == TimelineTrackType::Audio) {
                statusBar()->showMessage("Drop visual effects on a video track.", 3000);
                return;
            }
            ProjectClip* targetClip = clipAtTime(track, dropTime);
            if (targetClip) {
                const auto id = targetClip->id;
                applySelection(timelinePanel->linkedSelection() ? TimelineEdit::expandLinked(tracks, {id}) : std::set<std::string>{id}, id);
            } else if (layerScope) {
                applySelection({}, {});
                selectTrackIndex(trackIndex);
            }
            addLibraryEffect(pluginId, track, targetClip, true);
        }
    });

    connect(timelinePanel, &Timeline::selectionMoveRequested, this, &MainWindow::commitSelectionMove);
    // edge trims: the clip and its linked partners by one shared delta,
    // applied to the pre-trim state, limited by the media length
    connect(timelinePanel, &Timeline::trimStarted, this, [this](const QString& clipId, bool leftEdge, int mode) {
        trimDragMode = mode;
        dragBaseTracks = Project::instance().getTracks();
        const bool alone = (QApplication::keyboardModifiers() & Qt::AltModifier) || !timelinePanel->linkedSelection();
        dragSelection = alone ? std::set<std::string>{clipId.toStdString()}
                              : TimelineEdit::expandLinked(dragBaseTracks, {clipId.toStdString()});
        trimLeftEdge = leftEdge;
        selectionDragActive = true;
        selectionDragUndoPending = true;
    });
    connect(timelinePanel, &Timeline::trimRequested, this, [this](double delta) {
        if (!selectionDragActive) return;
        std::vector<TimelineTrack> trimmed = dragBaseTracks;
        const auto media = &MainWindow::trimLength;
        const auto edge = trimLeftEdge ? TimelineEdit::TrimEdge::Left : TimelineEdit::TrimEdge::Right;
        TimelineEdit::TrimResult result;
        const double frame = frameDuration();
        switch (trimDragMode) {
        case Timeline::TrimRipple: result = TimelineEdit::rippleTrim(trimmed, dragSelection, edge, delta, media, frame); break;
        case Timeline::TrimRoll: result = TimelineEdit::rollEdit(trimmed, dragSelection, edge, delta, media, frame); break;
        case Timeline::TrimSlip: result = TimelineEdit::slipClips(trimmed, dragSelection, delta, media); break;
        case Timeline::TrimSlide: result = TimelineEdit::slideClips(trimmed, dragSelection, delta, media, frame); break;
        case Timeline::TrimRateStretch: result = TimelineEdit::rateStretch(trimmed, dragSelection, edge, delta, frame); break;
        default: result = TimelineEdit::trimClips(trimmed, dragSelection, edge, delta, media, frame); break;
        }
        if (!result.ok) {
            statusBar()->showMessage(QString::fromStdString(result.error), 1500);
            return;
        }
        if (selectionDragUndoPending && std::abs(result.appliedDelta) > 1e-9) {
            static const char* const names[] = {"Trim", "Ripple Edit", "Rolling Edit", "Slip", "Slide", "Rate Stretch"};
            AppState::instance().pushUndoState(names[std::clamp(trimDragMode, 0, 5)]);
            selectionDragUndoPending = false;
        }
        Project::instance().getTracks() = std::move(trimmed);
        timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
        timelinePanel->update();
        onTimelineScrubbed(currentPlayhead);
    });
    connect(timelinePanel, &Timeline::trimFinished, this, [this]() {
        selectionDragActive = false;
        selectionDragUndoPending = false;
        dragBaseTracks.clear();
        dragSelection.clear();
        afterTimelineEdit();
    });
    connect(timelinePanel, &Timeline::selectionChanged, this, [this]() {
        const auto& selection = timelinePanel->selectedClips();
        if (selection.empty()) {
            selectedClipId.clear();
            refreshActiveEffectsList();
        } else if (selection.size() > 1) {
            statusBar()->showMessage(QString("%1 clips selected").arg(selection.size()), 1500);
        }
    });
    connect(timelinePanel, &Timeline::transitionEditRequested, this, [this](int trackIndex, int transIndex) {
        editTransition(trackIndex, transIndex);
    });
    connect(timelinePanel, &Timeline::editCommandRequested, this, [this](const QString& command) {
        if (command == "open_effects") showEffectsLibrary();
        else if (command == "properties") revealPanel("panelEffectControls");
        else if (command == "split") cutClipAtPlayhead();
        else runEditCommand(command);
    });

    connect(timelinePanel, &Timeline::renameClipRequested, this, [this](int trackIndex, int clipIndex) {
        if (rejectIfTrackLocked(trackIndex)) return;
        auto& tracks = Project::instance().getTracks();
        if (trackIndex >= 0 && trackIndex < static_cast<int>(tracks.size())) {
            if (clipIndex >= 0 && clipIndex < static_cast<int>(tracks[trackIndex].clips.size())) {
                QString currentName = QString::fromStdString(tracks[trackIndex].clips[clipIndex].name);
                bool ok;
                QString newName = QInputDialog::getText(this, "Rename Clip", "New name:", QLineEdit::Normal, currentName, &ok);
                if (ok && !newName.isEmpty()) {
                    AppState::instance().pushUndoState();
                    tracks[trackIndex].clips[clipIndex].name = newName.toStdString();
                    timelinePanel->update();
                }
            }
        }
    });

    connect(timelinePanel, &Timeline::deleteTransitionRequested, this, &MainWindow::removeTransition);

    QScrollArea* timelineScroll = new QScrollArea(this);
    timelineScroll->setWidget(timelinePanel);
    // horizontal scrolling must repaint the fixed track headers too
    connect(timelineScroll->horizontalScrollBar(), &QScrollBar::valueChanged, timelinePanel, [this](int) { timelinePanel->update(); });
    timelineScroll->setWidgetResizable(true);
    timelineScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    timelineScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    QWidget* timelineTab = new QWidget(this);
    auto* timelineTabLayout = new QVBoxLayout(timelineTab);
    timelineTabLayout->setContentsMargins(0, 0, 0, 0);
    timelineTabLayout->setSpacing(2);
    QWidget* toolRow = new QWidget(timelineTab);
    toolRow->setObjectName("timelineToolRow");
    auto* toolLayout = new QHBoxLayout(toolRow);
    toolLayout->setContentsMargins(UiMetrics::tight, 2, UiMetrics::tight, 2);
    toolLayout->setSpacing(2);
    const auto divider = [toolRow, toolLayout] {
        auto* rule = new QFrame(toolRow);
        rule->setProperty("zRole", "toolDivider");
        rule->setFixedSize(UiMetrics::stroke, UiMetrics::icon);
        toolLayout->addSpacing(2);
        toolLayout->addWidget(rule);
        toolLayout->addSpacing(2);
    };
    const auto toolButton = [toolRow](QAction* action, VectorIcon::Type icon, const char* name) {
        auto* button = new QToolButton(toolRow);
        button->setObjectName(name);
        button->setAccessibleName(action->text().remove('&'));
        button->setFocusPolicy(Qt::StrongFocus);
        action->setIcon(VectorIcon::create(icon));
        button->setDefaultAction(action);
        button->setIconSize(QSize(UiMetrics::toolIcon, UiMetrics::toolIcon));
        button->setFixedSize(UiMetrics::smallButton + UiMetrics::tight, UiMetrics::control);
        button->setAutoRaise(true);
        return button;
    };
    toolLayout->addWidget(toolButton(selectionToolAct, VectorIcon::Type::SelectTool, "selectionToolButton"));
    toolLayout->addWidget(toolButton(razorToolAct, VectorIcon::Type::RazorTool, "razorToolButton"));
    divider();
    toolLayout->addWidget(toolButton(rippleToolAct, VectorIcon::Type::RippleTool, "rippleToolButton"));
    toolLayout->addWidget(toolButton(rollingToolAct, VectorIcon::Type::RollingTool, "rollingToolButton"));
    toolLayout->addWidget(toolButton(slipToolAct, VectorIcon::Type::SlipTool, "slipToolButton"));
    toolLayout->addWidget(toolButton(slideToolAct, VectorIcon::Type::SlideTool, "slideToolButton"));
    toolLayout->addWidget(toolButton(rateStretchToolAct, VectorIcon::Type::RateStretchTool, "rateStretchToolButton"));
    divider();
    toolLayout->addWidget(toolButton(trackSelectForwardToolAct, VectorIcon::Type::TrackSelectForwardTool, "trackSelectForwardToolButton"));
    toolLayout->addWidget(toolButton(trackSelectBackwardToolAct, VectorIcon::Type::TrackSelectBackwardTool, "trackSelectBackwardToolButton"));
    divider();
    toolLayout->addWidget(toolButton(handToolAct, VectorIcon::Type::HandTool, "handToolButton"));
    toolLayout->addWidget(toolButton(zoomToolAct, VectorIcon::Type::ZoomTool, "zoomToolButton"));
    divider();
    toolLayout->addWidget(toolButton(snapAct, VectorIcon::Type::Snap, "snapButton"));
    toolLayout->addWidget(toolButton(linkedSelectionAct, VectorIcon::Type::LinkedSelection, "linkedSelectionButton"));
    toolLayout->addSpacing(10);
    toolHint = new ElidedLabel({}, toolRow);
    toolHint->setObjectName("activeToolHint");
    toolHint->setProperty("zRole", "hint");
    toolLayout->addWidget(toolHint, 1);
    auto* split = new QToolButton(toolRow);
    split->setObjectName("splitAtPlayhead");
    cutAct->setIconText("Split");
    split->setDefaultAction(cutAct);
    split->setAccessibleName("Split at playhead");
    split->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    split->setIconSize(QSize(UiMetrics::icon, UiMetrics::icon));
    split->setMinimumHeight(UiMetrics::control);
    toolLayout->addWidget(split);
    toolLayout->addWidget(toolButton(exportFrameAct, VectorIcon::Type::Camera, "exportFrameButton"));
    timelineTabLayout->addWidget(toolRow);
    timelineTabLayout->addWidget(timelineScroll, 1);
    bottomTabs->addTab(timelineTab, "Timeline Editor");

    bottomLayout->addWidget(bottomTabs);
    bottomDock->setWidget(bottomContainer);
    addDockWidget(Qt::BottomDockWidgetArea, bottomDock);

    createEffectControlsPanel(inspectorDock);
    createSourceMonitorPanel(inspectorDock);
    createScopesPanel(inspectorDock);
    createAudioMixerPanel(inspectorDock);
    createHistoryPanel(inspectorDock);
    createMarkersPanel(inspectorDock);
    createSpatialPanels(sidebarDock, inspectorDock);
    timelinePanel->setThumbnailMode(static_cast<Timeline::Thumbnails>(
        std::clamp(QSettings().value("Timeline/Thumbnails", 3).toInt(), 0, 3)));
    timelinePanel->setShowDuplicateFrames(QSettings().value("Timeline/DuplicateFrames", false).toBool());

    sidebarDock->setMinimumWidth(UiMetrics::projectMin);
    inspectorDock->setMinimumWidth(UiMetrics::inspectorMin);

    QList<QDockWidget*> hDocks;
    hDocks << sidebarDock << inspectorDock;
    QList<int> hSizes;
    hSizes << 340 << 390;
    resizeDocks(hDocks, hSizes, Qt::Horizontal);

    bottomDock->setMinimumHeight(140);
    resizeDocks({bottomDock}, {240}, Qt::Vertical);
}

void MainWindow::createAudioMixerPanel(QDockWidget* tabWith) {
    auto* dock = new QDockWidget("Audio Track Mixer", this);
    dock->setObjectName("panelAudioMixer");
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(dock);
    audioMixerPanel = new AudioMixerPanel(dock);
    dock->setWidget(DialogLayout::scrollPage(audioMixerPanel, "mixerScroll"));
    addDockWidget(Qt::RightDockWidgetArea, dock);
    if (tabWith) {
        tabifyDockWidget(tabWith, dock);
        tabWith->raise();
    }
    audioMixerDock = dock;
    // the mixer edits the tracks directly, like the timeline's track headers:
    // one undo step per gesture, heard at once while playing
    connect(audioMixerPanel, &AudioMixerPanel::editStarted, this, [this](const QString& description) {
        AppState::instance().pushUndoState(description);
        if (statusBar()) statusBar()->showMessage(description, 1500);
    });
    connect(audioMixerPanel, &AudioMixerPanel::editChanged, this, [this]() {
        syncAudioTimeline();
        if (timelinePanel) timelinePanel->update();
    });
    connect(audioMixerPanel, &AudioMixerPanel::editFinished, this, [this]() { afterTimelineEdit(); });
    connect(audioMixerPanel, &AudioMixerPanel::trackSelected, this, [this](int index) { selectTrackIndex(index); });
    connect(audioMixerPanel, &AudioMixerPanel::effectsRequested, this, [this](int index) {
        audioMixerPanel->finishGesture();
        editAudioEffects(index);
    });
    connect(audioMixerPanel, &AudioMixerPanel::loudnessRequested, this, [this]() {
        QString message;
        measureSequenceLoudness(&message);
        if (statusBar()) statusBar()->showMessage(message, 8000);
    });
    connect(audioMixerPanel, &AudioMixerPanel::trackToggleRequested, this, [this](int index, const QString& what) {
        audioMixerPanel->finishGesture();
        selectTrackIndex(index);
        if (what == "mute") toggleSelectedTrackMuted();
        else if (what == "solo") toggleSelectedTrackSolo();
        audioMixerPanel->refresh();
    });
    connect(dock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible && audioMixerPanel) audioMixerPanel->refresh();
    });
}

void MainWindow::editAudioEffects(int trackIndex) {
    auto& tracks = Project::instance().getTracks();
    if (trackIndex >= static_cast<int>(tracks.size())) return;
    const bool master = trackIndex < 0;
    if (!master && rejectIfTrackLocked(trackIndex)) return;
    const auto target = [trackIndex, master]() -> std::vector<AudioEffect>* {
        auto& all = Project::instance().getTracks();
        if (master) return &Project::instance().masterAudioEffects();
        return trackIndex < static_cast<int>(all.size()) ? &all[static_cast<size_t>(trackIndex)].audioEffects : nullptr;
    };
    const std::vector<AudioEffect> original = *target();
    const QString owner = master ? QString("Master") : QString::fromStdString(tracks[static_cast<size_t>(trackIndex)].name);

    QDialog dialog(this);
    dialog.setObjectName("audioEffectsDialog");
    dialog.setWindowTitle(QString("Audio Effects - %1").arg(owner));
    dialog.setMinimumSize(560, 360);
    auto* layout = new QHBoxLayout(&dialog);
    auto* left = new QVBoxLayout();
    auto* list = new GuidedList(&dialog, "Audio effects", "Choose an effect below and click Add.");
    list->setObjectName("fxList");
    list->setToolTip("Effects run top to bottom. Untick to bypass.");
    left->addWidget(list, 1);
    auto* addRow = new QHBoxLayout();
    auto* typeCombo = new FocusWheel<QComboBox>(&dialog);
    typeCombo->setObjectName("fxType");
    for (const auto& descriptor : AudioEffects::all()) {
        typeCombo->addItem(QString::fromUtf8(descriptor.name), QString::fromUtf8(descriptor.id));
        typeCombo->setItemData(typeCombo->count() - 1, QString::fromUtf8(descriptor.description), Qt::ToolTipRole);
    }
    auto* addButton = new QPushButton("Add", &dialog);
    addButton->setObjectName("fxAdd");
    addRow->addWidget(typeCombo, 1);
    addRow->addWidget(addButton);
    left->addLayout(addRow);
    auto* orderRow = new QHBoxLayout();
    auto* upButton = new QPushButton("Up", &dialog);
    auto* downButton = new QPushButton("Down", &dialog);
    auto* removeButton = new QPushButton("Remove", &dialog);
    upButton->setObjectName("fxUp");
    downButton->setObjectName("fxDown");
    removeButton->setObjectName("fxRemove");
    orderRow->addWidget(upButton);
    orderRow->addWidget(downButton);
    orderRow->addWidget(removeButton);
    left->addLayout(orderRow);
    layout->addLayout(left, 1);

    auto* right = new QVBoxLayout();
    auto* description = new QLabel(&dialog);
    description->setWordWrap(true);
    description->setProperty("zRole", "hint");
    right->addWidget(description);
    auto* paramsHost = new QWidget(&dialog);
    auto* paramsForm = new QFormLayout(paramsHost);
    paramsForm->setContentsMargins(0, 4, 0, 4);
    right->addWidget(paramsHost);
    right->addStretch();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    right->addWidget(buttons);
    layout->addLayout(right, 1);

    // changes are heard at once; cancel puts the original effects back
    const auto changed = [this]() {
        syncAudioTimeline();
        if (audioMixerPanel) audioMixerPanel->refresh();
    };
    std::function<void()> rebuildList;
    std::function<void()> rebuildParams;
    rebuildParams = [&]() {
        while (paramsForm->count() > 0) {
            auto* item = paramsForm->takeAt(0);
            if (QWidget* widget = item->widget()) {
                widget->hide();
                widget->deleteLater();
            }
            delete item;
        }
        auto* effects = target();
        const int row = list->currentRow();
        if (!effects || row < 0 || row >= static_cast<int>(effects->size())) {
            description->setText(effects && effects->empty() ? QString("No effects yet: choose one and press Add.") : QString());
            return;
        }
        const AudioEffect& effect = (*effects)[static_cast<size_t>(row)];
        const AudioEffects::Descriptor* descriptor = AudioEffects::find(effect.type);
        if (!descriptor) {
            description->setText("This effect is not known to this version of Z; it is kept but not processed.");
            return;
        }
        description->setText(QString::fromUtf8(descriptor->description));
        for (const auto& param : descriptor->params) {
            auto* spin = new FocusWheel<QDoubleSpinBox>(paramsHost);
            spin->setObjectName(QString("fxParam_%1").arg(param.key));
            const double span = param.maximum - param.minimum;
            spin->setDecimals(span >= 1000.0 ? 0 : 1);
            spin->setRange(param.minimum, param.maximum);
            spin->setSingleStep(span >= 1000.0 ? 10.0 : (span >= 50.0 ? 0.5 : 0.1));
            spin->setSuffix(QString(param.unit).isEmpty() ? QString() : " " + QString::fromUtf8(param.unit));
            spin->setKeyboardTracking(false);
            spin->setValue(AudioEffects::value(effect, param.key));
            const std::string key = param.key;
            connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), paramsHost, [&, row, key](double value) {
                auto* effectsNow = target();
                if (!effectsNow || row >= static_cast<int>(effectsNow->size())) return;
                (*effectsNow)[static_cast<size_t>(row)].params[key] = value;
                changed();
            });
            paramsForm->addRow(QString::fromUtf8(param.label), spin);
        }
    };
    rebuildList = [&]() {
        const QSignalBlocker blocker(list);
        const int keep = list->currentRow();
        list->clear();
        if (auto* effects = target()) {
            for (const AudioEffect& effect : *effects) {
                const auto* descriptor = AudioEffects::find(effect.type);
                auto* item = new QListWidgetItem(descriptor ? QString::fromUtf8(descriptor->name)
                                                            : QString::fromStdString(effect.type) + " (unknown)", list);
                item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                item->setCheckState(effect.enabled ? Qt::Checked : Qt::Unchecked);
            }
            list->setCurrentRow(std::clamp(keep, effects->empty() ? -1 : 0, static_cast<int>(effects->size()) - 1));
        }
        rebuildParams();
    };
    connect(list, &QListWidget::currentRowChanged, &dialog, [&](int) { rebuildParams(); });
    connect(list, &QListWidget::itemChanged, &dialog, [&](QListWidgetItem* item) {
        auto* effects = target();
        const int row = list->row(item);
        if (!effects || row < 0 || row >= static_cast<int>(effects->size())) return;
        (*effects)[static_cast<size_t>(row)].enabled = item->checkState() == Qt::Checked;
        changed();
    });
    connect(addButton, &QPushButton::clicked, &dialog, [&]() {
        auto* effects = target();
        if (!effects) return;
        effects->push_back(AudioEffects::make(typeCombo->currentData().toString().toStdString()));
        list->setCurrentRow(-1);
        rebuildList();
        list->setCurrentRow(static_cast<int>(effects->size()) - 1);
        changed();
    });
    connect(removeButton, &QPushButton::clicked, &dialog, [&]() {
        auto* effects = target();
        const int row = list->currentRow();
        if (!effects || row < 0 || row >= static_cast<int>(effects->size())) return;
        effects->erase(effects->begin() + row);
        rebuildList();
        changed();
    });
    const auto move = [&](int direction) {
        auto* effects = target();
        const int row = list->currentRow();
        const int to = row + direction;
        if (!effects || row < 0 || to < 0 || to >= static_cast<int>(effects->size())) return;
        std::swap((*effects)[static_cast<size_t>(row)], (*effects)[static_cast<size_t>(to)]);
        rebuildList();
        list->setCurrentRow(to);
        changed();
    };
    connect(upButton, &QPushButton::clicked, &dialog, [&]() { move(-1); });
    connect(downButton, &QPushButton::clicked, &dialog, [&]() { move(1); });
    rebuildList();

    const bool accepted = dialog.exec() == QDialog::Accepted;
    auto* effects = target();
    if (!effects) return;
    const std::vector<AudioEffect> edited = *effects;
    // one undo step holding the effects from before the dialog
    *effects = original;
    if (accepted && !(edited == original)) {
        AppState::instance().pushUndoState(master ? QString("Master effects") : QString("Track effects"));
        if (auto* again = target()) *again = edited;
    }
    changed();
    if (statusBar() && accepted) {
        statusBar()->showMessage(QString("%1: %2 audio effect%3.").arg(owner).arg(edited.size()).arg(edited.size() == 1 ? "" : "s"), 3000);
    }
}
