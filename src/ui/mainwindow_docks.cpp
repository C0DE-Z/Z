#include "mainwindow.h"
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

void MainWindow::createDocks() {
    setDockNestingEnabled(true);
    setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowTabbedDocks | QMainWindow::AllowNestedDocks | QMainWindow::GroupedDragging);
    setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);

    auto makePanel = [this](const QString& title, const QString& id, QWidget* content, Qt::DockWidgetArea area) {
        auto* dock = new QDockWidget(title, this);
        dock->setObjectName(id);
        dock->setAllowedAreas(Qt::AllDockWidgetAreas);
        dock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
        dock->setWidget(content);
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
    connect(mediaPool, &MediaPool::fileDropped, this, [this](const QString& filePath) {
        importMediaFile(filePath);
    });
    connect(mediaPool, &MediaPool::importRequested, this, &MainWindow::importVideo);
    projectLayout->addWidget(mediaPool, 1);

    trackControl = new TrackControl(projectTab);
    connect(trackControl, &TrackControl::trackSelected, this, [this](int row) { selectTrackIndex(row); });
    auto addTrack = [this](TimelineTrackType type) {
        TimelineTrack track;
        track.id = static_cast<int>(Project::instance().getTracks().size()) + 1;
        track.name = (type == TimelineTrackType::Audio ? "Audio " : "Video ") + std::to_string(track.id);
        track.type = type;
        AppState::instance().pushUndoState();
        Project::instance().getTracks().push_back(track);
        refreshTrackList();
        selectTrackIndex(static_cast<int>(Project::instance().getTracks().size()) - 1);
    };
    connect(trackControl, &TrackControl::newVideoTrackRequested, this, [addTrack]() { addTrack(TimelineTrackType::Video); });
    connect(trackControl, &TrackControl::newAudioTrackRequested, this, [addTrack]() { addTrack(TimelineTrackType::Audio); });
    connect(trackControl, &TrackControl::moveUpRequested, this, [this]() { moveSelectedTrack(-1); });
    connect(trackControl, &TrackControl::moveDownRequested, this, [this]() { moveSelectedTrack(1); });
    connect(trackControl, &TrackControl::deleteTrackRequested, this, [this]() { deleteSelectedTrack(); });
    connect(trackControl, &TrackControl::cutClipRequested, this, [this]() { cutClipAtPlayhead(); });
    connect(trackControl, &TrackControl::deleteClipRequested, this, [this]() { deleteSelectedClip(); });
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
    connect(effectsBrowser, &EffectsBrowser::effectDoubleClicked, this, &MainWindow::onEffectSelected);
    leftPanels << makePanel("Effects", "panelEffects", effectsBrowser, Qt::LeftDockWidgetArea);

    QWidget* activeContainer = new QWidget(sidebarTabs);
    activeContainer->setObjectName("activeContainer");
    QVBoxLayout* activeLayout = new QVBoxLayout(activeContainer);
    activeLayout->setContentsMargins(8, 8, 8, 8);
    const auto makeScopeCombo = [this](QWidget* parent) {
        auto* combo = new QComboBox(parent);
        combo->addItem("Clip");
        combo->addItem("Layer (whole track)");
        combo->setItemData(0, "Edit the selected clip's own effects and masks", Qt::ToolTipRole);
        combo->setItemData(1, "Edit effects and masks that apply to every clip on the selected clip's track", Qt::ToolTipRole);
        combo->setToolTip("Clip: only the selected clip. Layer: every clip on its track (applied after clip effects).");
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) { setLayerScope(index == 1); });
        return combo;
    };
    auto* effectScopeRow = new QHBoxLayout();
    // Which stack is listed (and gets new effects); each row's own dropdown
    // says where that effect applies.
    effectScopeRow->addWidget(new QLabel("Effects on", activeContainer));
    effectScopeCombo = makeScopeCombo(activeContainer);
    effectScopeRow->addWidget(effectScopeCombo, 1);
    activeLayout->addLayout(effectScopeRow);
    activeEffectsList = new QListWidget(activeContainer);
    connect(activeEffectsList, &QListWidget::itemDoubleClicked, this, &MainWindow::onActiveEffectSelected);
    activeEffectsList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(activeEffectsList, &QListWidget::customContextMenuRequested, this, &MainWindow::showActiveEffectMenu);
    activeLayout->addWidget(activeEffectsList, 1);

    QPushButton* removeEffectButton = new QPushButton("Remove Selected Effect", activeContainer);
    removeEffectButton->setStyleSheet("QPushButton { background: #32101F; color: #FFB8D2; border: 1px solid #80324F; padding: 6px; font-size: 11px; font-weight: bold; border-radius: 3px; } QPushButton:hover { background: #5C1E38; color: white; border-color: #FF4F91; }");
    connect(removeEffectButton, &QPushButton::clicked, this, &MainWindow::removeSelectedEffect);
    activeLayout->addWidget(removeEffectButton);

    leftPanels << makePanel("Active Effects", "panelActiveEffects", activeContainer, Qt::LeftDockWidgetArea);

    auto* masksTab = new QWidget(sidebarTabs);
    auto* masksLayout = new QVBoxLayout(masksTab);
    masksLayout->setContentsMargins(8, 8, 8, 8);
    masksLayout->setSpacing(7);
    auto* masksTitle = new QLabel("MASKS", masksTab);
    masksTitle->setStyleSheet("font-weight: bold; color: #FF72AA; font-size: 11px; letter-spacing: 0.5px;");
    masksLayout->addWidget(masksTitle);
    auto* masksHint = new QLabel("Masks combine top to bottom.", masksTab);
    masksHint->setWordWrap(true);
    masksHint->setStyleSheet("color: #918B92; font-size: 10px;");
    masksLayout->addWidget(masksHint);
    auto* maskScopeRow = new QHBoxLayout();
    maskScopeRow->addWidget(new QLabel("Masks for", masksTab));
    maskScopeCombo = makeScopeCombo(masksTab);
    maskScopeRow->addWidget(maskScopeCombo, 1);
    masksLayout->addLayout(maskScopeRow);

    auto* drawRow = new QHBoxLayout();
    customMaskShapeCombo = new QComboBox(masksTab);
    customMaskShapeCombo->addItem("Rectangle", static_cast<int>(MaskShapeType::Rectangle));
    customMaskShapeCombo->addItem("Ellipse", static_cast<int>(MaskShapeType::Ellipse));
    customMaskShapeCombo->addItem("Polygon", static_cast<int>(MaskShapeType::Polygon));
    customMaskShapeCombo->addItem("Pen (Bézier)", static_cast<int>(MaskShapeType::Bezier));
    customMaskShapeCombo->addItem("Freehand", -1);
    customMaskShapeCombo->setToolTip("Mask tool");
    auto* addMaskButton = new QPushButton("Draw", masksTab);
    addMaskButton->setToolTip("Draw a new mask in Preview (Esc cancels)");
    drawRow->addWidget(customMaskShapeCombo, 1);
    drawRow->addWidget(addMaskButton);
    masksLayout->addLayout(drawRow);
    connect(addMaskButton, &QPushButton::clicked, this, &MainWindow::createCustomMask);

    customMaskList = new QListWidget(masksTab);
    customMaskList->setMinimumHeight(80);
    customMaskList->setStyleSheet("QListWidget { background: #08080A; border: 1px solid #303036; } QListWidget::item { padding: 4px; }");
    masksLayout->addWidget(customMaskList, 1);
    connect(customMaskList, &QListWidget::currentRowChanged, this, [this](int) { selectCustomMask(); });
    connect(customMaskList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { renameSelectedCustomMask(); });
    customMaskList->setContextMenuPolicy(Qt::CustomContextMenu);
    customMaskList->setToolTip("Double-click to rename. Right-click for color, enable, duplicate and delete.");
    connect(customMaskList, &QListWidget::customContextMenuRequested, this, &MainWindow::showMaskListMenu);

    auto* listButtons = new QHBoxLayout();
    const auto makeSmallButton = [masksTab, listButtons](const QString& text, const QString& tip) {
        auto* button = new QPushButton(text, masksTab);
        button->setToolTip(tip);
        listButtons->addWidget(button);
        return button;
    };
    auto* duplicateMaskButton = makeSmallButton("Duplicate", "Duplicate mask");
    auto* maskColorButton = makeSmallButton("Color", "Mask color: its outline in Preview and its chip in the panels");
    maskColorButton->setObjectName("maskColorButton");
    auto* maskUpButton = makeSmallButton("▲", "Move up (combines earlier)");
    auto* maskDownButton = makeSmallButton("▼", "Move down (combines later)");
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
    // whether the mask affects the rendered image.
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

    customMaskModeCombo = new QComboBox(masksTab);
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
        auto* slider = new QSlider(Qt::Horizontal, masksTab);
        slider->setRange(minimum, maximum);
        slider->setToolTip(tip);
        auto* value = new QLabel(masksTab);
        value->setMinimumWidth(44);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setStyleSheet("color: #FFB8D2; font-family: 'JetBrains Mono', monospace; font-size: 10px;");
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

    customMaskTargetCombo = new QComboBox(masksTab);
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

    customMaskEffectActionCombo = new QComboBox(masksTab);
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
    customMaskEffectTargets = new QListWidget(masksTab);
    customMaskEffectTargets->setSelectionMode(QAbstractItemView::MultiSelection);
    customMaskEffectTargets->setMaximumHeight(90);
    customMaskEffectTargets->setToolTip("Effects limited by this mask");
    customMaskEffectTargets->setStyleSheet("QListWidget { background: #08080A; border: 1px solid #303036; } QListWidget::item { padding: 3px; }");
    masksLayout->addWidget(customMaskEffectTargets);

    auto* keyRow = new QHBoxLayout();
    auto* previousKeyButton = new QPushButton("◀", masksTab);
    previousKeyButton->setToolTip("Previous mask keyframe");
    auto* keyframeMaskButton = new QPushButton("◆ Keyframe", masksTab);
    keyframeMaskButton->setToolTip("Key path, transform, feather, opacity and expansion at the playhead. "
        "Once a property has keys, edits at the playhead add keys automatically.");
    auto* removeKeyButton = new QPushButton("Remove Key", masksTab);
    removeKeyButton->setToolTip("Delete this mask's keyframes at the playhead");
    auto* nextKeyButton = new QPushButton("▶", masksTab);
    nextKeyButton->setToolTip("Next mask keyframe");
    keyRow->addWidget(previousKeyButton);
    keyRow->addWidget(keyframeMaskButton, 1);
    keyRow->addWidget(removeKeyButton, 1);
    keyRow->addWidget(nextKeyButton);
    masksLayout->addLayout(keyRow);
    connect(keyframeMaskButton, &QPushButton::clicked, this, &MainWindow::keyframeSelectedMaskTransform);
    connect(removeKeyButton, &QPushButton::clicked, this, &MainWindow::removeMaskKeyframesAtPlayhead);
    connect(previousKeyButton, &QPushButton::clicked, this, [this] { jumpToMaskKeyframe(-1); });
    connect(nextKeyButton, &QPushButton::clicked, this, [this] { jumpToMaskKeyframe(1); });

    auto* trackRow = new QHBoxLayout();
    auto* trackedMaskButton = new QPushButton("ML masks…", masksTab);
    customMaskTrackButton = new QPushButton("Track Mask", masksTab);
    customMaskTrackButton->setToolTip("Key this mask's position and scale from the selected subject. "
        "Scan the clip in Detect first. Keys stay editable; where the object is lost the mask holds.");
    trackRow->addWidget(trackedMaskButton);
    trackRow->addWidget(customMaskTrackButton);
    masksLayout->addLayout(trackRow);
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
        follow->setToolTip("Follow a textured detail at the mask center to the clip edge or In/Out mark. Creates a copy; stops at weak matches.");
        connect(follow, &QPushButton::clicked, this, [this, backwards] { followMaskPoint(backwards); });
        pointRow->addWidget(follow);
    }
    masksLayout->addLayout(pointRow);
    featureStatus = new QLabel("Place the mask center over a distinctive detail. Pause or cancel in Detect → Scan.", masksTab);
    featureStatus->setWordWrap(true);
    featureStatus->setObjectName("pointStatus");
    masksLayout->addWidget(featureStatus);
#endif
    trackedMaskButton->setToolTip("Open the scan and subject workflow");
    auto* shortcutsHint = new QLabel("Preview: Ctrl-click outline adds a point · Alt-click point toggles curve · "
        "Del removes point · double-click a rectangle/ellipse to edit its points", masksTab);
    shortcutsHint->setWordWrap(true);
    shortcutsHint->setStyleSheet("color: #6E6870; font-size: 9px;");
    masksLayout->addWidget(shortcutsHint);

    connect(customMaskEditCheck, &QCheckBox::toggled, this, [this](bool) { selectCustomMask(); });
    for (QCheckBox* check : { customMaskEnabledCheck, customMaskInvertCheck, customMaskClosedCheck }) {
        connect(check, &QCheckBox::toggled, this, [this](bool) {
            if (!syncingCustomMaskControls) AppState::instance().pushUndoState();
            updateSelectedCustomMask();
        });
    }
    for (QSlider* slider : { customMaskFeatherSlider, customMaskOpacitySlider, customMaskExpansionSlider }) {
        connect(slider, &QSlider::valueChanged, this, [this](int) { updateSelectedCustomMask(); });
        // One undo step per drag; keyboard/page steps get their own.
        connect(slider, &QSlider::sliderPressed, this, [this] {
            if (!syncingCustomMaskControls) AppState::instance().pushUndoState();
        });
        connect(slider, &QSlider::actionTriggered, this, [this, slider](int) {
            if (!syncingCustomMaskControls && !slider->isSliderDown()) {
                AppState::instance().pushUndoState();
            }
        });
    }
    for (QComboBox* combo : { customMaskModeCombo, customMaskTargetCombo, customMaskEffectActionCombo }) {
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
            if (!syncingCustomMaskControls) AppState::instance().pushUndoState();
            updateSelectedCustomMask();
        });
    }
    connect(customMaskEffectTargets, &QListWidget::itemSelectionChanged, this, [this] {
        if (!syncingCustomMaskControls) AppState::instance().pushUndoState();
        updateSelectedCustomMask();
    });
    leftPanels << makePanel("Masks", "panelMasks", masksTab, Qt::LeftDockWidgetArea);

    auto* detectTab = new QWidget(sidebarTabs);
    auto* detectRootLayout = new QVBoxLayout(detectTab);
    detectRootLayout->setContentsMargins(6, 6, 6, 6);
    detectRootLayout->setSpacing(6);

    auto* detectTitle = new QLabel("ML MASKS", detectTab);
    detectTitle->setStyleSheet("font-weight: bold; color: #FF72AA; font-size: 11px; letter-spacing: 0.5px;");
    detectRootLayout->addWidget(detectTitle);
    auto* detectHint = new QLabel("Scan a clip, choose subjects, then refine the mask.", detectTab);
    detectHint->setWordWrap(true);
    detectHint->setStyleSheet("color: #918B92; font-size: 10px;");
    detectRootLayout->addWidget(detectHint);

    auto* detectTabs = new QTabWidget(detectTab);
    detectionPages = detectTabs;
    detectTabs->setObjectName("analysisPages");
    detectTabs->setStyleSheet("QTabBar::tab { padding: 6px 7px; }");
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
        section->setStyleSheet("font-weight: bold; color: #FF72AA; font-size: 10px; letter-spacing: 0.6px; padding-top: 6px; border-bottom: 1px solid #383039; padding-bottom: 4px;");
        detectLayout->addWidget(section);
    };
    const auto addSlider = [detectTab, &detectLayout](const QString& title, int minimum, int maximum,
                                                       int initial, const QString& suffix = QString()) {
        auto* row = new QHBoxLayout();
        row->setContentsMargins(0, 0, 0, 0);
        auto* label = new QLabel(title, detectTab);
        label->setStyleSheet("color: #C3BEC3; font-size: 10px;");
        row->addWidget(label);
        auto* slider = new QSlider(Qt::Horizontal, detectTab);
        slider->setRange(minimum, maximum);
        slider->setValue(initial);
        row->addWidget(slider, 1);
        auto* valueLabel = new QLabel(QString::number(initial) + suffix, detectTab);
        valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        valueLabel->setMinimumWidth(34);
        valueLabel->setStyleSheet("color: #FFB8D2; font-family: 'JetBrains Mono', monospace; font-size: 10px;");
        row->addWidget(valueLabel);
        connect(slider, &QSlider::valueChanged, detectTab, [valueLabel, suffix](int value) {
            valueLabel->setText(QString::number(value) + suffix);
        });
        detectLayout->addLayout(row);
        return slider;
    };
    const auto addCombo = [detectTab, &detectLayout](const QString& title, QComboBox* combo) {
        auto* row = new QHBoxLayout();
        row->setContentsMargins(0, 0, 0, 0);
        auto* label = new QLabel(title, detectTab);
        label->setStyleSheet("color: #C3BEC3; font-size: 10px;");
        row->addWidget(label);
        row->addWidget(combo, 1);
        detectLayout->addLayout(row);
    };


    addSection("MODEL");
    QHBoxLayout* modelLayout = new QHBoxLayout();
    yoloModelCombo = new QComboBox(detectTab);
    yoloModelCombo->setToolTip("YOLO ONNX models found in Z's model folders and folders you added.");
    yoloModelCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    yoloModelCombo->setMinimumContentsLength(16);
    modelLayout->addWidget(yoloModelCombo, 1);
    yoloLoadModelButton = new QPushButton("Load", detectTab);
    yoloLoadModelButton->setToolTip("Load the selected model on the background detection worker");
    connect(yoloLoadModelButton, &QPushButton::clicked, this, &MainWindow::loadSelectedYoloModel);
    modelLayout->addWidget(yoloLoadModelButton);
    detectLayout->addLayout(modelLayout);
    yoloModelCombo->setObjectName("yoloModelCombo");
    connect(yoloModelCombo, &QComboBox::currentIndexChanged, this, [this] {
        updateYoloModelInfo();
        loadSelectedYoloModel();
    });

    yoloModelInfoLabel = new QLabel("Looking for installed models...", detectTab);
    yoloModelInfoLabel->setWordWrap(true);
    yoloModelInfoLabel->setStyleSheet("color: #918B92; font-size: 10px;");
    detectLayout->addWidget(yoloModelInfoLabel);

    detectionStatusLabel = new QLabel("Motion region fallback", detectTab);
    detectionStatusLabel->setWordWrap(true);
    detectionStatusLabel->setStyleSheet("color: #918B92; font-size: 10px;");
    detectLayout->addWidget(detectionStatusLabel);

    QPushButton* runDetectBtn = new QPushButton("Detect Current Frame", detectTab);
    runDetectBtn->setStyleSheet("QPushButton { background: #32101F; color: #FFB8D2; border: 1px solid #80324F; padding: 6px; font-weight: bold; border-radius: 3px; } QPushButton:hover { background: #5C1E38; border-color: #FF4F91; }");
    connect(runDetectBtn, &QPushButton::clicked, this, &MainWindow::runDetectionOnCurrentFrame);
    detectLayout->addWidget(runDetectBtn);

    detectLayout = scanLayout;
    addSection("CLIP SCAN");
    QLabel* scanHint = new QLabel("Use every frame for precise masks. Interval scans hold or interpolate between samples.", detectTab);
    scanHint->setWordWrap(true);
    scanHint->setStyleSheet("color: #918B92; font-size: 10px;");
    detectLayout->addWidget(scanHint);
    detectionScanIntervalSlider = addSlider("Scan sample interval", 10, 10000, 1000, " ms");
    detectionScanIntervalSlider->setObjectName("scanIntervalMs");
    detectEntireClipButton = new QPushButton("Scan selected clip", detectTab);
    detectEntireClipButton->setStyleSheet("QPushButton { background: #32101F; color: #FFB8D2; border: 1px solid #80324F; padding: 6px; font-weight: bold; border-radius: 3px; } QPushButton:hover { background: #5C1E38; border-color: #FF4F91; }");
    connect(detectEntireClipButton, &QPushButton::clicked, this, &MainWindow::detectEntireActiveClip);
    detectEntireClipButton->setObjectName("scanEntireClip");
    everySourceFrame = new QCheckBox("Every decoded frame (source PTS)", detectTab);
    everySourceFrame->setObjectName("scanEveryFrame");
    connect(everySourceFrame, &QCheckBox::toggled, detectionScanIntervalSlider, &QSlider::setDisabled);
    detectLayout->addWidget(everySourceFrame);
    autoMaskOnBake = new QCheckBox("Automatically mask effects after scan", detectTab);
    autoMaskOnBake->setObjectName("autoMaskOnBake");
    autoMaskOnBake->setChecked(true);
    detectLayout->addWidget(autoMaskOnBake);
    detectLayout->addWidget(detectEntireClipButton);
    auto* rangeScan = new QPushButton("Rescan In–Out", detectTab);
    rangeScan->setObjectName("scanMarkedRange");
    connect(rangeScan, &QPushButton::clicked, this, [this] { startDetectionScan(true); });
    detectLayout->addWidget(rangeScan);
    scanProgress = new QProgressBar(detectTab);
    scanProgress->setObjectName("scanProgress");
    scanProgress->setRange(0, 1);
    scanProgress->setValue(0);
    scanProgress->setFormat("%p%  ·  %v / %m samples");
    detectLayout->addWidget(scanProgress);
    scanStatus = new QLabel("Completed scans and track names are included when you save the project.", detectTab);
    scanStatus->setTextFormat(Qt::PlainText);
    scanStatus->setObjectName("scanStatus");
    scanStatus->setWordWrap(true);
    detectLayout->addWidget(scanStatus);
    pauseScanButton = new QPushButton("Pause", detectTab);
    pauseScanButton->setCheckable(true);
    pauseScanButton->setEnabled(false);
    pauseScanButton->setObjectName("pauseScan");
    connect(pauseScanButton, &QPushButton::toggled, this, [this](bool paused) {
        if (detectionWorker) detectionWorker->pauseScan(paused);
        pauseScanButton->setText(paused ? "Resume" : "Pause");
    });
    detectLayout->addWidget(pauseScanButton);
    cancelDetectionScanButton = new QPushButton("Cancel Analysis", detectTab);
    cancelDetectionScanButton->setObjectName("cancelScan");
    cancelDetectionScanButton->setEnabled(false);
    connect(cancelDetectionScanButton, &QPushButton::clicked, this, &MainWindow::cancelDetectionScan);
    detectLayout->addWidget(cancelDetectionScanButton);

    addSection("MANAGE MODELS");
    QHBoxLayout* modelActions = new QHBoxLayout();
    QPushButton* browseModelButton = new QPushButton("Browse...", detectTab);
    browseModelButton->setToolTip("Load an ONNX model from anywhere; Z remembers it");
    connect(browseModelButton, &QPushButton::clicked, this, &MainWindow::chooseYoloModel);
    QPushButton* addModelFolderButton = new QPushButton("Add Folder...", detectTab);
    addModelFolderButton->setToolTip("Also look for .onnx models in a folder of your choice");
    connect(addModelFolderButton, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, "Add YOLO model folder");
        if (folder.isEmpty()) return;
        QSettings settings;
        QStringList folders = settings.value("Detection/ModelFolders").toStringList();
        if (!folders.contains(folder)) folders << folder;
        settings.setValue("Detection/ModelFolders", folders);
        refreshYoloModels();
    });
    QPushButton* rescanModelsButton = new QPushButton("Rescan", detectTab);
    rescanModelsButton->setToolTip("Look for newly installed or removed models");
    connect(rescanModelsButton, &QPushButton::clicked, this, &MainWindow::refreshYoloModels);
    modelActions->addWidget(browseModelButton);
    modelActions->addWidget(addModelFolderButton);
    modelActions->addWidget(rescanModelsButton);
    detectLayout->addLayout(modelActions);

    QPushButton* downloadModelButton = new QPushButton("Download YOLO26x-seg (240 MB)", detectTab);
    downloadModelButton->setToolTip("Downloads the YOLO26x instance-segmentation COCO ONNX model (community ONNX export, 640 px), which outlines objects instead of boxing them. Loading and inference stay on the background detection worker.");
    connect(downloadModelButton, &QPushButton::clicked, this, &MainWindow::downloadRecommendedYoloModel);
    detectLayout->addWidget(downloadModelButton);
    detectLayout = scanLayout;
    addSection("INFERENCE");
    openClCheck = new QCheckBox("Prefer GPU acceleration", detectTab);
    openClCheck->setToolTip("Use DirectML on supported Windows builds, otherwise OpenCL. Uncheck to force CPU inference.");
    openClCheck->setChecked(true);
    connect(openClCheck, &QCheckBox::toggled, this, [this](bool on) {
        detectionWorkerSettings.preferOpenCL = on;
        scheduleDetectionSettingsRefresh();
    });
    detectLayout->addWidget(openClCheck);

    yoloConfidenceSlider = addSlider("YOLO confidence", 10, 90, 25, "%");
    connect(yoloConfidenceSlider, &QSlider::valueChanged, this, [this](int value) {
        detectionWorkerSettings.yoloConfidence = value / 100.0f;
        scheduleDetectionSettingsRefresh();
    });

    yoloNmsSlider = addSlider("YOLO overlap / NMS", 10, 90, 45, "%");
    connect(yoloNmsSlider, &QSlider::valueChanged, this, [this](int value) {
        detectionWorkerSettings.yoloNmsThreshold = value / 100.0f;
        scheduleDetectionSettingsRefresh();
    });

    yoloInputSizeCombo = new QComboBox(detectTab);
    yoloInputSizeCombo->setObjectName("yoloInputSize");
    yoloInputSizeCombo->addItem("Automatic (model input)", 0);
    yoloInputSizeCombo->addItem("640 px", 640);
    yoloInputSizeCombo->addItem("960 px", 960);
    yoloInputSizeCombo->addItem("1280 px", 1280);
    addCombo("Inference resolution", yoloInputSizeCombo);
    updateYoloInputSizeOptions(0, false);
    connect(yoloInputSizeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        detectionWorkerSettings.yoloInputSize = yoloInputSizeCombo->currentData().toInt();
        scheduleDetectionSettingsRefresh();
    });

    addSection("LIVE PREVIEW · OPTIONAL");
    liveDetectCheck = new QCheckBox("Live detection during playback", detectTab);
    liveDetectCheck->setStyleSheet("color: #C3BEC3;");
    connect(liveDetectCheck, &QCheckBox::toggled, this, [this](bool on) {
        liveDetectEnabled = on;
        liveDetectionTimer.restart();
        if (on) runDetectionOnCurrentFrame();
    });
    detectLayout->addWidget(liveDetectCheck);

    liveDetectionIntervalSlider = addSlider("Detection interval", 1, 2000, 750, " ms");

    QLabel* fallbackHint = new QLabel("Motion-region layer controls", detectTab);
    fallbackHint->setStyleSheet("color: #918B92; font-size: 10px; padding-top: 3px;");
    detectLayout->addWidget(fallbackHint);
    includeMotionRegionsCheck = new QCheckBox("Include motion regions with model detections", detectTab);
    includeMotionRegionsCheck->setToolTip(
        "Adds low-cost motion/contrast regions beside YOLO's named objects. "
        "They can also be used by the effect mask.");
    includeMotionRegionsCheck->setStyleSheet("color: #C3BEC3;");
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
    addSection("VISUAL GUIDES · NOT THE EFFECT MASK");
    showBoxesCheck = new QCheckBox("Show detection overlay", detectTab);
    showBoxesCheck->setObjectName("showDetectionGuides");
    showBoxesCheck->setChecked(true);
    showBoxesCheck->setStyleSheet("color: #C3BEC3;");
    connect(showBoxesCheck, &QCheckBox::toggled, this, [this](bool) {
        applyDetectionOverlayOptions();
    });
    detectLayout->addWidget(showBoxesCheck);

    showDetectionLabelsCheck = new QCheckBox("Show object names", detectTab);
    showDetectionLabelsCheck->setChecked(true);
    connect(showDetectionLabelsCheck, &QCheckBox::toggled, this, [this](bool) { applyDetectionOverlayOptions(); });
    detectLayout->addWidget(showDetectionLabelsCheck);
    showDetectionConfidenceCheck = new QCheckBox("Show confidence", detectTab);
    showDetectionConfidenceCheck->setChecked(true);
    connect(showDetectionConfidenceCheck, &QCheckBox::toggled, this, [this](bool) { applyDetectionOverlayOptions(); });
    detectLayout->addWidget(showDetectionConfidenceCheck);
    showDetectionTrackIdsCheck = new QCheckBox("Show stable track IDs", detectTab);
    connect(showDetectionTrackIdsCheck, &QCheckBox::toggled, this, [this](bool) { applyDetectionOverlayOptions(); });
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
    detectionOverlayStyleCombo = new QComboBox(detectTab);
    detectionOverlayStyleCombo->setObjectName("guideStyle");
    detectionOverlayStyleCombo->addItem("Match mask", -1);
    detectionOverlayStyleCombo->addItem("Subject contour", static_cast<int>(DetectionOverlayStyle::Silhouette));
    detectionOverlayStyleCombo->addItem("Corner brackets", static_cast<int>(DetectionOverlayStyle::CornerBrackets));
    detectionOverlayStyleCombo->addItem("Box", static_cast<int>(DetectionOverlayStyle::Rectangle));
    detectionOverlayStyleCombo->addItem("Rounded rectangle", static_cast<int>(DetectionOverlayStyle::RoundedRectangle));
    detectionOverlayStyleCombo->addItem("Ellipse", static_cast<int>(DetectionOverlayStyle::Ellipse));
    addCombo("Guide shape", detectionOverlayStyleCombo);
    connect(detectionOverlayStyleCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) { applyDetectionOverlayOptions(); });

    detectionColorModeCombo = new QComboBox(detectTab);
    detectionColorModeCombo->addItem("Stable track colour", static_cast<int>(DetectionColorMode::ByTrack));
    detectionColorModeCombo->addItem("Class colour", static_cast<int>(DetectionColorMode::ByClass));
    detectionColorModeCombo->addItem("Fixed magenta", static_cast<int>(DetectionColorMode::Fixed));
    addCombo("Colour mode", detectionColorModeCombo);
    connect(detectionColorModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) { applyDetectionOverlayOptions(); });

    detectionTrackMotionCombo = new QComboBox(detectTab);
    detectionTrackMotionCombo->addItem("Stepped — hold each scan", static_cast<int>(DetectionTrackMotion::Stepped));
    detectionTrackMotionCombo->addItem("Smooth — interpolate scans", static_cast<int>(DetectionTrackMotion::Smooth));
    detectionTrackMotionCombo->addItem("Nearest scan sample", static_cast<int>(DetectionTrackMotion::NearestSample));
    detectionTrackMotionCombo->setToolTip(
        "Controls movement of whole-clip detection boxes between scan samples. "
        "Stepped is intentionally choppy and is the default.");
    addCombo("Track movement", detectionTrackMotionCombo);
    connect(detectionTrackMotionCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        // Re-resolve the timeline position to the active clip's source time
        // before choosing the cached scan geometry.
        onTimelineScrubbed(currentPlayhead);
    });

    detectionLineWidthSlider = addSlider("Box line width", 1, 8, 2, " px");
    connect(detectionLineWidthSlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionFillOpacitySlider = addSlider("Box fill", 0, 180, 0);
    connect(detectionFillOpacitySlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionLabelSizeSlider = addSlider("Name label size", 10, 36, 15, " pt");
    connect(detectionLabelSizeSlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionTrailLengthSlider = addSlider("Tracer history", 2, 120, 30, " points");
    connect(detectionTrailLengthSlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionTrailWidthSlider = addSlider("Tracer width", 1, 8, 2, " px");
    connect(detectionTrailWidthSlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionTrailOpacitySlider = addSlider("Tracer opacity", 0, 255, 180);
    connect(detectionTrailOpacitySlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });
    detectionLinkDistanceSlider = addSlider("Link distance", 5, 100, 25, "%");
    connect(detectionLinkDistanceSlider, &QSlider::valueChanged, this, [this](int) { applyDetectionOverlayOptions(); });

    detectLayout = effectMaskLayout;
    addSection("TRACKED EFFECT MASK");
    auto* autoHelp = new QLabel("Auto follows detected silhouettes and uses boxes for models without contours. Guides control drawn lines and labels separately.", detectTab);
    autoHelp->setWordWrap(true);
    detectLayout->addWidget(autoHelp);
    detectionShapeCombo = new QComboBox(detectTab);
    detectionShapeCombo->setObjectName("effectMaskShape");
    detectionShapeCombo->addItem("Auto · silhouette or box", static_cast<int>(DetectionShape::Segmentation));
    detectionShapeCombo->addItem("Box", static_cast<int>(DetectionShape::Rectangle));
    detectionShapeCombo->addItem("Ellipse", static_cast<int>(DetectionShape::Ellipse));
    detectionShapeCombo->addItem("Box border", static_cast<int>(DetectionShape::Outline));
    detectionShapeCombo->addItem("Box border + tracer", static_cast<int>(DetectionShape::EspLine));
    detectionShapeCombo->setToolTip("Auto uses available contours. Box and Ellipse always use object bounds. Border styles only affect the edges.");
    addCombo("Mask shape", detectionShapeCombo);
    connect(detectionShapeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        saveAutomaticMask();
        applyDetectionOverlayOptions();
        refreshDetectionMask();
    });

    applyMaskCheck = new QCheckBox("Limit effects to tracked subjects", detectTab);
    applyMaskCheck->setObjectName("maskTrackedSubjects");
    applyMaskCheck->setStyleSheet("color: #C3BEC3;");
    connect(applyMaskCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (ProjectClip* clip = currentClip(); on && clip) {
            // Nothing uses the subject mask yet: limit the clip's shader
            // effects, as "Apply to all" did. Each is changeable in Active Effects.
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
    detectionMaskAllEffectsCheck = new QCheckBox("Apply to all GLSL effects", detectTab);
    detectionMaskAllEffectsCheck->setChecked(true);
    detectLayout->addWidget(detectionMaskAllEffectsCheck);
    QLabel* detectionMaskTargetHint = new QLabel("Or choose one or more effects:", detectTab);
    detectionMaskTargetHint->setStyleSheet("color: #918B92; font-size: 10px;");
    detectLayout->addWidget(detectionMaskTargetHint);
    detectionMaskEffectTargets = new QListWidget(detectTab);
    detectionMaskEffectTargets->setSelectionMode(QAbstractItemView::MultiSelection);
    detectionMaskEffectTargets->setMaximumHeight(110);
    detectionMaskEffectTargets->setStyleSheet("QListWidget { background: #08080A; border: 1px solid #303036; } QListWidget::item { padding: 3px; }");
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
        if (!maskFeatherSlider->isSliderDown()) saveAutomaticMask();
        refreshDetectionMask();
    });
    connect(maskFeatherSlider, &QSlider::sliderReleased, this, &MainWindow::saveAutomaticMask);
    maskPaddingSlider = addSlider("Mask padding", 0, 160, 0, " px");
    maskPaddingSlider->setObjectName("trackedMaskPadding");
    connect(maskPaddingSlider, &QSlider::valueChanged, this, [this](int) {
        if (!maskPaddingSlider->isSliderDown()) saveAutomaticMask();
        applyDetectionOverlayOptions(); // "Match mask" guides follow the padding
        refreshDetectionMask();
    });
    connect(maskPaddingSlider, &QSlider::sliderReleased, this, &MainWindow::saveAutomaticMask);
    maskOutlineWidthSlider = addSlider("Border width", 1, 80, 6, " px");
    maskOutlineWidthSlider->setObjectName("trackedMaskBorderWidth");
    connect(maskOutlineWidthSlider, &QSlider::valueChanged, this, [this](int) {
        if (!maskOutlineWidthSlider->isSliderDown()) saveAutomaticMask();
        refreshDetectionMask();
    });
    connect(maskOutlineWidthSlider, &QSlider::sliderReleased, this, &MainWindow::saveAutomaticMask);

    detectLayout = reviewLayout;
    addSection("SUBJECTS · IN–OUT OR WHOLE CLIP");
    auto* browse = new QPushButton("List Subjects in Range", detectTab);
    browse->setObjectName("browseSubjects");
    connect(browse, &QPushButton::clicked, this, &MainWindow::browseSubjects);
    detectLayout->addWidget(browse);
    subjectBrowser = new QListWidget(detectTab);
    subjectBrowser->setObjectName("rangeSubjects");
    subjectBrowser->setFixedHeight(120);
    connect(subjectBrowser, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        const auto* clip = detectionClip(item->data(Qt::UserRole+2).toString());
        if (!clip || item->data(Qt::UserRole+3).toString() != clip->detectionScan.value("revision").toString()) {
            browseSubjects();
            return;
        }
        const int id = item->data(Qt::UserRole).toInt();
        onTimelineScrubbed(item->data(Qt::UserRole+1).toDouble());
        for (int i = 0; i < detectionList->count(); ++i) {
            if (detectionList->item(i)->data(Qt::UserRole).toInt() == id) detectionList->setCurrentRow(i);
        }
    });
    detectLayout->addWidget(subjectBrowser);
    addSection("VISIBLE AT PLAYHEAD");
    detectionList = new QListWidget(detectTab);
    detectionList->setObjectName("scanObjects");
    detectionList->setMinimumHeight(150);
    detectionList->setToolTip("Double-click an object in a completed scan to edit its name tag.");
    connect(detectionList, &QListWidget::itemDoubleClicked, this, [this] { renameDetectionTrack(); });
    detectionList->setStyleSheet("QListWidget { background: #08080A; border: 1px solid #303036; }");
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
    auto* makeSubject = new QPushButton("Convert selection to editable mask", detectTab);
    makeSubject->setObjectName("createSubjectMask");
    makeSubject->setToolTip("Add editable silhouettes to the selected clip. Box-only models use a single trace or box with tracked transforms.");
    connect(makeSubject, &QPushButton::clicked, this, &MainWindow::createCustomMaskFromDetection);
    detectLayout->addWidget(makeSubject);
    auto* renameButton = new QPushButton("Rename Track…", detectTab);
    renameButton->setObjectName("renameDetection");
    connect(renameButton, &QPushButton::clicked, this, &MainWindow::renameDetectionTrack);
    detectLayout->addWidget(renameButton);
    auto* saveScan = new QPushButton("Save Project with Scans", detectTab);
    connect(saveScan, &QPushButton::clicked, this, &MainWindow::saveProject);
    detectLayout->addWidget(saveScan);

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
    detectLayout->addWidget(clearDetectBtn);

    detectLayout = reviewLayout;
    addSection("FILTER BY CLASS");
    detectionClassSourceLabel = new QLabel("Load a model to see the classes it can detect.", detectTab);
    detectionClassSourceLabel->setWordWrap(true);
    detectionClassSourceLabel->setStyleSheet("color: #C3BEC3; font-size: 10px;");
    detectLayout->addWidget(detectionClassSourceLabel);
    QLabel* classHint = new QLabel("Uncheck a class to hide it from results and masks. Search only narrows the list.", detectTab);
    classHint->setWordWrap(true);
    classHint->setStyleSheet("color: #918B92; font-size: 10px;");
    detectLayout->addWidget(classHint);
    detectionClassFilterEdit = new QLineEdit(detectTab);
    detectionClassFilterEdit->setObjectName("detectionClassFilterEdit");
    detectionClassFilterEdit->setPlaceholderText("Search classes…");
    detectLayout->addWidget(detectionClassFilterEdit);
    detectionClassList = new QListWidget(detectTab);
    detectionClassList->setObjectName("detectionClassList");
    detectionClassList->setMinimumHeight(150);
    detectionClassList->setMaximumHeight(200);
    detectionClassList->setUniformItemSizes(true);
    detectionClassList->setStyleSheet("QListWidget { background: #08080A; border: 1px solid #303036; } QListWidget::item { padding: 2px 4px; }");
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
    auto* allClassesButton = new QPushButton("Select All", detectTab);
    auto* noClassesButton = new QPushButton("Select None", detectTab);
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
    // A tabified dock can be shown but behind another tab. Only load weights
    // once Detect is actually raised, regardless of when discovery finishes.
    connect(detectDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        detectPanelVisible = visible;
        if (visible) autoLoadSelectedYoloModel();
    });
    QTimer::singleShot(0, this, &MainWindow::refreshYoloModels);
    applyDetectionOverlayOptions();
    refreshCustomMaskList();
    refreshDetectionMaskTargets();

    connect(glWidget, &GLWidget::maskEditStarted, this, [] {
        AppState::instance().pushUndoState();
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
        ClipMask* mask = selectedCustomMask(&owner);
        if (!mask) return;
        const double localTime = owner.localTime;
        const auto applyTransformValue = [localTime](AnimationCurve& curve, double& base, double value) {
            if (curve.getKeyframes().empty()) base = value;
            else curve.insertKeyframe(localTime, value);
        };
        // Only touch the values that changed so a move does not key rotation.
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
    inspectorPanel->setStyleSheet("background: transparent; border: none;");
    controlLayout->addWidget(inspectorPanel, 1);
    connect(inspectorPanel, &Inspector::parameterChanged, this, &MainWindow::onParameterChanged);
    connect(inspectorPanel, &Inspector::parameterEditStarted, this, [this](const QString&, const QString&) {
        AppState::instance().pushUndoState();
    });
    connect(inspectorPanel, &Inspector::scrubRequested, this, &MainWindow::onTimelineScrubbed);
    connect(inspectorPanel, &Inspector::keyframeRemoveRequested, this, [this](const QString& effId, const QString& paramName, double time) {
        auto* effects = activeEffects();
        if (!effects) return;
        for (auto& eff : *effects) {
            if (QString::fromStdString(eff.pluginId) == effId) {
                for (auto& param : eff.parameters) {
                    if (QString::fromStdString(param.name) == paramName) {
                        param.curve.removeKeyframeAt(time, 0.05);
                        if (timelinePanel) timelinePanel->update();
                        if (inspectorPanel) inspectorPanel->syncParameters(eff.parameters);
                        onTimelineScrubbed(currentPlayhead);
                        return;
                    }
                }
            }
        }
    });
    connect(inspectorPanel, &Inspector::keyframeRequested, this, [this](const QString& effId, const QString& paramName, double time, double value) {
        auto* effects = activeEffects();
        if (!effects) return;
        for (auto& eff : *effects) {
            if (QString::fromStdString(eff.pluginId) == effId) {
                for (auto& param : eff.parameters) {
                    if (QString::fromStdString(param.name) == paramName) {
                        param.curve.insertKeyframe(time, value);
                        if (timelinePanel) timelinePanel->update();
                        if (inspectorPanel) inspectorPanel->syncParameters(eff.parameters);
                        onTimelineScrubbed(currentPlayhead);
                        return;
                    }
                }
            }
        }
    });
    connect(inspectorPanel, &Inspector::keyframeInterpolationRequested, this, [this](const QString& effId, const QString& paramName, double time, int command) {
        auto* effects = activeEffects();
        if (!effects || command < 0 || command >= static_cast<int>(KeyframeInterpolation::Count)) return;
        const auto interpolation = static_cast<KeyframeInterpolation>(command);
        for (auto& effect : *effects) {
            if (QString::fromStdString(effect.pluginId) != effId) continue;
            for (auto& parameter : effect.parameters) {
                if (QString::fromStdString(parameter.name) != paramName || parameter.curve.indexAt(time, 0.01) < 0) continue;
                AppState::instance().pushUndoState(QString("Keyframe: %1").arg(QString::fromLatin1(AnimationCurve::commandName(interpolation))));
                // The project state was copied for undo: find the parameter again.
                for (auto& effectNow : *activeEffects()) {
                    if (QString::fromStdString(effectNow.pluginId) != effId) continue;
                    for (auto& parameterNow : effectNow.parameters) {
                        if (QString::fromStdString(parameterNow.name) != paramName) continue;
                        parameterNow.curve.applyInterpolationAt(time, interpolation, 0.01);
                        if (timelinePanel) timelinePanel->update();
                        if (inspectorPanel) inspectorPanel->syncParameters(effectNow.parameters);
                        onTimelineScrubbed(currentPlayhead);
                        return;
                    }
                }
                return;
            }
        }
    });

    connect(inspectorPanel, &Inspector::removeEffectRequested, this, [this](const QString& effectId) {
        auto* effects = activeEffects();
        if (!effects) return;
        auto it = std::remove_if(effects->begin(), effects->end(), [&](const AppliedEffect& eff) {
            return QString::fromStdString(eff.pluginId) == effectId;
        });
        if (it != effects->end()) {
            AppState::instance().pushUndoState();
            effects->erase(it, effects->end());
            inspectorPanel->clearInspector();
            refreshActiveEffectsList();
            syncEffectStackToRenderer();
            timelinePanel->update();
            onTimelineScrubbed(currentPlayhead);
        }
    });

    connect(inspectorPanel, &Inspector::parameterSelected, this, [this](const QString& effId, const QString& paramName) {
        timelinePanel->selectParameter(effId, paramName);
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

    timelinePanel = new Timeline(this);
    timelinePanel->setSnapDistancePx(PreferencesDialog::getSnappingDistancePx());
    connect(timelinePanel, &Timeline::scrubbed, this, &MainWindow::onTimelineScrubbed);
    // Audio edits made on the timeline itself (volume line, keyframes, fade
    // handles, track faders and heights, master fader): one undo step per
    // gesture, heard immediately while playing.
    connect(timelinePanel, &Timeline::audioEditStarted, this, [this](const QString& description) {
        AppState::instance().pushUndoState(description);
        if (statusBar()) statusBar()->showMessage(description, 1500);
    });
    connect(timelinePanel, &Timeline::audioEditChanged, this, [this]() {
        syncAudioTimeline();
        if (audioMixerPanel) audioMixerPanel->refresh(); // track faders follow live
    });
    connect(timelinePanel, &Timeline::audioEditFinished, this, [this]() { afterTimelineEdit(); });
    connect(timelinePanel, &Timeline::trackHeaderClicked, this, [this](int index) { selectTrackIndex(index); });
    connect(timelinePanel, &Timeline::trackToggleRequested, this, [this](int index, const QString& what) {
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
    // Live meters: peaks the device actually played, ~30 times a second.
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
            syncEffectStackToRenderer();
        }
    });
    connect(timelinePanel, &Timeline::clipSelected, this, [this](int trackIndex, int clipIndex) {
        selectTrackIndex(trackIndex);
        selectClip(trackIndex, clipIndex);
    });
    connect(timelinePanel, &Timeline::fileDropped, this, [this](int trackIndex, double dropTime, const QString& filePath) {
        if (rejectIfTrackLocked(trackIndex)) return;
        importMediaFile(filePath, trackIndex, dropTime);
    });
    // From the Project panel: the media's In to Out (all of it without marks).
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

        if (AudioTransitions::isAudio(pluginId.toStdString())) {
            const auto& tracks = Project::instance().getTracks();
            if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) ||
                tracks[trackIndex].type != TimelineTrackType::Audio) {
                statusBar()->showMessage("Audio transitions go on an edit between two audio clips.", 3000);
                return;
            }
            if (addTransitionAtCut(trackIndex, dropTime, pluginId)) {
                if (const auto* info = AudioTransitions::find(pluginId.toStdString())) {
                    AppState::instance().nameLastStep(QString("Apply %1").arg(info->name));
                }
            } else {
                statusBar()->showMessage("Drop the crossfade on an edit where two audio clips touch.", 3000);
            }
            return;
        }

        if (isTransition) {
            const auto& tracks = Project::instance().getTracks();
            if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[trackIndex].type == TimelineTrackType::Audio) return;
            if (addTransitionAtCut(trackIndex, dropTime, pluginId)) {
                refreshActiveEffectsList();
                syncEffectStackToRenderer();
            }
        } else {
            auto& tracks = Project::instance().getTracks();
            if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())) return;
            auto& track = tracks[trackIndex];
            if (track.type == TimelineTrackType::Audio) return;
            ProjectClip* targetClip = nullptr;
            for (auto& c : track.clips) {
                if (dropTime >= c.timelineStart && dropTime < c.timelineStart + c.sourceDuration) {
                    targetClip = &c;
                    break;
                }
            }
            if (layerScope) {
                AppState::instance().pushUndoState();
                AppliedEffect effect = createEffectTemplate(pluginId);
                inheritEffectMasks(effect, track.layerEffects, track.layerMasks, nullptr);
                track.layerEffects.push_back(std::move(effect));
                timelinePanel->update();
                refreshActiveEffectsList();
                syncEffectStackToRenderer();
                onTimelineScrubbed(currentPlayhead);
                return;
            }
            if (!targetClip) return;

            AppState::instance().pushUndoState();
            if (!targetClip->useClipEffects) {
                targetClip->effects = track.effects;
                targetClip->useClipEffects = true;
            }
            AppliedEffect effect = createEffectTemplate(pluginId);
            inheritEffectMasks(effect, targetClip->effects, targetClip->masks, targetClip);
            targetClip->effects.push_back(std::move(effect));
            selectedClipId = QString::fromStdString(targetClip->id);
            timelinePanel->update();
            refreshActiveEffectsList();
            syncEffectStackToRenderer();
        }
    });

    connect(timelinePanel, &Timeline::selectionMoveStarted, this, [this]() {
        dragBaseTracks = Project::instance().getTracks();
        dragSelection = timelinePanel->selectedClips();
        selectionDragActive = true;
        selectionDragUndoPending = true;
    });
    connect(timelinePanel, &Timeline::selectionMoveRequested, this, [this](double deltaTime, int trackSteps) {
        if (!selectionDragActive) return;
        auto& tracks = Project::instance().getTracks();
        std::vector<TimelineTrack> moved = dragBaseTracks;
        bool changed = std::abs(deltaTime) > 1e-9 || trackSteps != 0;
        if (changed) {
            const auto result = TimelineEdit::moveClips(moved, dragSelection, deltaTime, trackSteps);
            if (!result.ok) {
                statusBar()->showMessage(QString::fromStdString(result.error), 1500);
                moved = dragBaseTracks;
            }
        }
        if (selectionDragUndoPending && changed) {
            // The project still holds the pre-drag state here.
            AppState::instance().pushUndoState(dragSelection.size() == 1 ? "Move clip" : QString("Move %1 clips").arg(dragSelection.size()));
            selectionDragUndoPending = false;
        }
        const bool trackCountChanged = moved.size() != tracks.size();
        tracks = std::move(moved);
        if (trackCountChanged) refreshTrackList();
        timelinePanel->setDuration(std::max(10.0, Project::instance().getDuration() + 5.0));
        timelinePanel->update();
        onTimelineScrubbed(currentPlayhead);
    });
    connect(timelinePanel, &Timeline::selectionMoveFinished, this, [this]() {
        selectionDragActive = false;
        selectionDragUndoPending = false;
        dragBaseTracks.clear();
        dragSelection.clear();
        afterTimelineEdit();
    });
    // Edge trims: the clip and its linked partners by one shared delta,
    // applied to the pre-trim state, limited by the media length.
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
        const auto media = [](const ProjectClip& clip) {
            return VideoEngine::instance().getDuration(clip.mediaId.empty() ? clip.id : clip.mediaId);
        };
        const auto edge = trimLeftEdge ? TimelineEdit::TrimEdge::Left : TimelineEdit::TrimEdge::Right;
        TimelineEdit::TrimResult result;
        switch (trimDragMode) {
        case Timeline::TrimRipple: result = TimelineEdit::rippleTrim(trimmed, dragSelection, edge, delta, media); break;
        case Timeline::TrimRoll: result = TimelineEdit::rollEdit(trimmed, dragSelection, edge, delta, media); break;
        case Timeline::TrimSlip: result = TimelineEdit::slipClips(trimmed, dragSelection, delta, media); break;
        case Timeline::TrimSlide: result = TimelineEdit::slideClips(trimmed, dragSelection, delta, media); break;
        case Timeline::TrimRateStretch: result = TimelineEdit::rateStretch(trimmed, dragSelection, edge, delta); break;
        default: result = TimelineEdit::trimClips(trimmed, dragSelection, edge, delta, media); break;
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
        } else if (selection.size() > 1) {
            statusBar()->showMessage(QString("%1 clips selected").arg(selection.size()), 1500);
        }
    });
    connect(timelinePanel, &Timeline::transitionEditRequested, this, [this](int trackIndex, int transIndex) {
        editTransition(trackIndex, transIndex);
    });
    connect(timelinePanel, &Timeline::editCommandRequested, this, [this](const QString& command) {
        runEditCommand(command);
    });

    connect(timelinePanel, &Timeline::renameClipRequested, this, [this](int trackIndex, int clipIndex) {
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

    connect(timelinePanel, &Timeline::deleteTransitionRequested, this, [this](int trackIndex, int transIndex) {
        AppState::instance().pushUndoState();
        auto& tracks = Project::instance().getTracks();
        if (trackIndex >= 0 && trackIndex < (int)tracks.size()) {
            auto& transitions = tracks[trackIndex].transitions;
            if (transIndex >= 0 && transIndex < (int)transitions.size()) {
                transitions.erase(transitions.begin() + transIndex);
                timelinePanel->update();
            }
        }
    });

    QScrollArea* timelineScroll = new QScrollArea(this);
    timelineScroll->setWidget(timelinePanel);
    // The track header column stays at the left of the view: repaint the
    // whole visible area when scrolling sideways (scrolled pixels would
    // otherwise carry an old copy of the header along).
    connect(timelineScroll->horizontalScrollBar(), &QScrollBar::valueChanged, timelinePanel, [this](int) { timelinePanel->update(); });
    timelineScroll->setWidgetResizable(true);
    timelineScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    timelineScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    // Timeline tools (Premiere's tool panel, in a slim row over the tracks):
    // Selection / Razor, Snap, Linked Selection, Export Frame.
    QWidget* timelineTab = new QWidget(this);
    auto* timelineTabLayout = new QVBoxLayout(timelineTab);
    timelineTabLayout->setContentsMargins(0, 0, 0, 0);
    timelineTabLayout->setSpacing(2);
    QWidget* toolRow = new QWidget(timelineTab);
    toolRow->setObjectName("timelineToolRow");
    auto* toolLayout = new QHBoxLayout(toolRow);
    toolLayout->setContentsMargins(4, 2, 4, 0);
    toolLayout->setSpacing(3);
    const auto toolButton = [toolRow](QAction* action, VectorIcon::Type icon, const char* name) {
        auto* button = new QToolButton(toolRow);
        button->setObjectName(name);
        action->setIcon(VectorIcon::create(icon, QColor(220, 215, 235), QSize(16, 16)));
        button->setDefaultAction(action);
        button->setIconSize(QSize(16, 16));
        button->setFixedSize(26, 22);
        button->setAutoRaise(true);
        button->setStyleSheet("QToolButton { padding: 0px; border: 1px solid transparent; border-radius: 3px; background: transparent; }"
                              "QToolButton:hover { border-color: #4E4E58; background: #24242C; }"
                              "QToolButton:checked { border-color: #FF4F91; background: #3A1426; }");
        return button;
    };
    toolLayout->addWidget(toolButton(selectionToolAct, VectorIcon::Type::SelectTool, "selectionToolButton"));
    toolLayout->addWidget(toolButton(razorToolAct, VectorIcon::Type::RazorTool, "razorToolButton"));
    toolLayout->addWidget(toolButton(rippleToolAct, VectorIcon::Type::RippleTool, "rippleToolButton"));
    toolLayout->addWidget(toolButton(rollingToolAct, VectorIcon::Type::RollingTool, "rollingToolButton"));
    toolLayout->addWidget(toolButton(slipToolAct, VectorIcon::Type::SlipTool, "slipToolButton"));
    toolLayout->addWidget(toolButton(slideToolAct, VectorIcon::Type::SlideTool, "slideToolButton"));
    toolLayout->addWidget(toolButton(rateStretchToolAct, VectorIcon::Type::RateStretchTool, "rateStretchToolButton"));
    toolLayout->addWidget(toolButton(trackSelectForwardToolAct, VectorIcon::Type::TrackSelectForwardTool, "trackSelectForwardToolButton"));
    toolLayout->addWidget(toolButton(trackSelectBackwardToolAct, VectorIcon::Type::TrackSelectBackwardTool, "trackSelectBackwardToolButton"));
    toolLayout->addWidget(toolButton(handToolAct, VectorIcon::Type::HandTool, "handToolButton"));
    toolLayout->addWidget(toolButton(zoomToolAct, VectorIcon::Type::ZoomTool, "zoomToolButton"));
    auto* separator = new QFrame(toolRow);
    separator->setFrameShape(QFrame::VLine);
    separator->setStyleSheet("color: #303036;");
    toolLayout->addWidget(separator);
    toolLayout->addWidget(toolButton(snapAct, VectorIcon::Type::Snap, "snapButton"));
    toolLayout->addWidget(toolButton(linkedSelectionAct, VectorIcon::Type::LinkedSelection, "linkedSelectionButton"));
    toolLayout->addStretch();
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
    timelinePanel->setThumbnailMode(static_cast<Timeline::Thumbnails>(
        std::clamp(QSettings().value("Timeline/Thumbnails", 3).toInt(), 0, 3)));
    timelinePanel->setShowDuplicateFrames(QSettings().value("Timeline/DuplicateFrames", false).toBool());

    sidebarDock->setMinimumWidth(220);
    inspectorDock->setMinimumWidth(260);

    QList<QDockWidget*> hDocks;
    hDocks << sidebarDock << inspectorDock;
    QList<int> hSizes;
    hSizes << 240 << 300;
    resizeDocks(hDocks, hSizes, Qt::Horizontal);

    bottomDock->setMinimumHeight(240);
}

// ------------------------------------------------------------ Audio Track Mixer

void MainWindow::createAudioMixerPanel(QDockWidget* tabWith) {
    auto* dock = new QDockWidget("Audio Track Mixer", this);
    dock->setObjectName("panelAudioMixer");
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    panelDocks.append(dock);
    audioMixerPanel = new AudioMixerPanel(dock);
    dock->setWidget(audioMixerPanel);
    addDockWidget(Qt::RightDockWidgetArea, dock);
    if (tabWith) {
        tabifyDockWidget(tabWith, dock);
        tabWith->raise();
    }
    audioMixerDock = dock;
    // The mixer edits the tracks directly, like the timeline's track headers:
    // one undo step per gesture, heard at once while playing.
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
    auto* list = new QListWidget(&dialog);
    list->setObjectName("fxList");
    list->setToolTip("Effects run top to bottom. Untick to bypass.");
    left->addWidget(list, 1);
    auto* addRow = new QHBoxLayout();
    auto* typeCombo = new QComboBox(&dialog);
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
    description->setStyleSheet("color: #918B92;");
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

    // Changes are heard at once; Cancel puts the original effects back.
    const auto changed = [this]() {
        syncAudioTimeline();
        if (audioMixerPanel) audioMixerPanel->refresh();
    };
    std::function<void()> rebuildList;
    std::function<void()> rebuildParams;
    rebuildParams = [&]() {
        while (QLayoutItem* item = paramsForm->takeAt(0)) {
            if (QWidget* widget = item->widget()) widget->deleteLater();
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
            auto* spin = new QDoubleSpinBox(paramsHost);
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
    // One undo step holding the effects from before the dialog.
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
