#include "mainwindow.h"
#include "core/appstate.h"
#include "core/project.h"
#include "engine/audioengine.h"
#include "engine/pluginmanager.h"
#include "engine/videoengine.h"
#include "ui/preferencesdialog.h"

#include <QDockWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollArea>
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
    connect(mediaPool, &MediaPool::mediaSelected, this, &MainWindow::onClipSelected);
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
    effectScopeRow->addWidget(new QLabel("Apply to", activeContainer));
    effectScopeCombo = makeScopeCombo(activeContainer);
    effectScopeRow->addWidget(effectScopeCombo, 1);
    activeLayout->addLayout(effectScopeRow);
    activeEffectsList = new QListWidget(activeContainer);
    connect(activeEffectsList, &QListWidget::itemDoubleClicked, this, &MainWindow::onActiveEffectSelected);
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

    auto* listButtons = new QHBoxLayout();
    const auto makeSmallButton = [masksTab, listButtons](const QString& text, const QString& tip) {
        auto* button = new QPushButton(text, masksTab);
        button->setToolTip(tip);
        listButtons->addWidget(button);
        return button;
    };
    auto* duplicateMaskButton = makeSmallButton("Duplicate", "Duplicate mask");
    auto* maskUpButton = makeSmallButton("▲", "Move up (combines earlier)");
    auto* maskDownButton = makeSmallButton("▼", "Move down (combines later)");
    auto* removeMaskButton = makeSmallButton("Delete", "Delete mask");
    masksLayout->addLayout(listButtons);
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
    customMaskTargetCombo->setItemData(2, "Keep only the area inside the mask", Qt::ToolTipRole);
    customMaskTargetCombo->setItemData(3, "Remove the area inside the mask; keep the rest", Qt::ToolTipRole);
    customMaskTargetCombo->setToolTip("What the mask controls: effects, or the clip itself");
    auto* targetRow = new QHBoxLayout();
    targetRow->addWidget(new QLabel("Applies to", masksTab));
    targetRow->addWidget(customMaskTargetCombo, 1);
    masksLayout->addLayout(targetRow);

    customMaskEffectActionCombo = new QComboBox(masksTab);
    customMaskEffectActionCombo->addItem("Effects on");
    customMaskEffectActionCombo->addItem("Effects off");
    customMaskEffectActionCombo->setItemData(0, "Effects run only inside the mask", Qt::ToolTipRole);
    customMaskEffectActionCombo->setItemData(1, "Effects are blocked inside the mask and run everywhere else", Qt::ToolTipRole);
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
    auto* trackedMaskButton = new QPushButton("Mask from Detection", masksTab);
    trackedMaskButton->setToolTip("Create a mask from the object selected in Detect → Tracks (outline traced with GrabCut when available)");
    customMaskTrackButton = new QPushButton("Track Mask", masksTab);
    customMaskTrackButton->setToolTip("Key this mask's position and scale from the selected Detect track. "
        "Scan the clip in Detect first. Keys stay editable; where the object is lost the mask holds.");
    trackRow->addWidget(trackedMaskButton);
    trackRow->addWidget(customMaskTrackButton);
    masksLayout->addLayout(trackRow);
    connect(trackedMaskButton, &QPushButton::clicked, this, &MainWindow::createCustomMaskFromDetection);
    connect(customMaskTrackButton, &QPushButton::clicked, this, &MainWindow::trackSelectedCustomMaskFromDetection);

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

    auto* detectTitle = new QLabel("DETECT & TRACK", detectTab);
    detectTitle->setStyleSheet("font-weight: bold; color: #FF72AA; font-size: 11px; letter-spacing: 0.5px;");
    detectRootLayout->addWidget(detectTitle);
    auto* detectHint = new QLabel("Analyze footage, review tracks, then choose what appears in Preview or drives an effect mask.", detectTab);
    detectHint->setWordWrap(true);
    detectHint->setStyleSheet("color: #918B92; font-size: 10px;");
    detectRootLayout->addWidget(detectHint);

    auto* detectTabs = new QTabWidget(detectTab);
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
    QVBoxLayout* detectLayout = makeDetectPage("Model");
    QVBoxLayout* modelPageLayout = detectLayout;
    QVBoxLayout* reviewLayout = makeDetectPage("Tracks");
    QVBoxLayout* overlayLayout = makeDetectPage("Overlay");
    QVBoxLayout* effectMaskLayout = makeDetectPage("Effect mask");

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

    yoloModelInfoLabel = new QLabel("Looking for installed models...", detectTab);
    yoloModelInfoLabel->setWordWrap(true);
    yoloModelInfoLabel->setStyleSheet("color: #918B92; font-size: 10px;");
    detectLayout->addWidget(yoloModelInfoLabel);

    QPushButton* downloadModelButton = new QPushButton("Download Recommended YOLO26x-seg Model (240 MB)", detectTab);
    downloadModelButton->setToolTip("Downloads the YOLO26x instance-segmentation COCO ONNX model (community ONNX export, 640 px), which outlines objects instead of boxing them. Loading and inference stay on the background detection worker.");
    connect(downloadModelButton, &QPushButton::clicked, this, &MainWindow::downloadRecommendedYoloModel);
    detectLayout->addWidget(downloadModelButton);
    addSection("CLASS FILTER");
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

    addSection("INFERENCE");
    openClCheck = new QCheckBox("Prefer OpenCL acceleration", detectTab);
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
    yoloInputSizeCombo->addItem("Model-safe automatic (640 px)", 0);
    yoloInputSizeCombo->addItem("640 px — verified YOLOv5x6", 640);
    yoloInputSizeCombo->addItem("960 px — experimental / custom model", 960);
    yoloInputSizeCombo->addItem("1280 px — experimental; incompatible with YOLOv5x6", 1280);
    yoloInputSizeCombo->setToolTip("YOLOv5x6 is verified at 640 px in the bundled OpenCV DNN path. Higher resolutions are for compatible custom models; 1280 px is known to fail for YOLOv5x6 with this OpenCV build.");
    addCombo("Inference resolution", yoloInputSizeCombo);
    connect(yoloInputSizeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        detectionWorkerSettings.yoloInputSize = yoloInputSizeCombo->currentData().toInt();
        scheduleDetectionSettingsRefresh();
    });

    detectionStatusLabel = new QLabel("Motion region fallback", detectTab);
    detectionStatusLabel->setWordWrap(true);
    detectionStatusLabel->setStyleSheet("color: #918B92; font-size: 10px;");
    detectLayout->addWidget(detectionStatusLabel);

    QPushButton* runDetectBtn = new QPushButton("Detect Current Frame", detectTab);
    runDetectBtn->setStyleSheet("QPushButton { background: #32101F; color: #FFB8D2; border: 1px solid #80324F; padding: 6px; font-weight: bold; border-radius: 3px; } QPushButton:hover { background: #5C1E38; border-color: #FF4F91; }");
    connect(runDetectBtn, &QPushButton::clicked, this, &MainWindow::runDetectionOnCurrentFrame);
    detectLayout->addWidget(runDetectBtn);

    detectLayout = reviewLayout;
    addSection("CLIP SCAN");
    QLabel* scanHint = new QLabel("Pre-detect a clip on the background worker, then uncheck a stable track below to remove it from the preview and effect mask.", detectTab);
    scanHint->setWordWrap(true);
    scanHint->setStyleSheet("color: #918B92; font-size: 10px;");
    detectLayout->addWidget(scanHint);
    detectionScanIntervalSlider = addSlider("Scan sample interval", 10, 10000, 1000, " ms");
    detectEntireClipButton = new QPushButton("Detect Entire Active Clip", detectTab);
    detectEntireClipButton->setStyleSheet("QPushButton { background: #32101F; color: #FFB8D2; border: 1px solid #80324F; padding: 6px; font-weight: bold; border-radius: 3px; } QPushButton:hover { background: #5C1E38; border-color: #FF4F91; }");
    connect(detectEntireClipButton, &QPushButton::clicked, this, &MainWindow::detectEntireActiveClip);
    detectEntireClipButton->setObjectName("scanEntireClip");
    detectLayout->addWidget(detectEntireClipButton);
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
    cancelDetectionScanButton = new QPushButton("Cancel Whole-Clip Detection", detectTab);
    cancelDetectionScanButton->setObjectName("cancelScan");
    cancelDetectionScanButton->setEnabled(false);
    connect(cancelDetectionScanButton, &QPushButton::clicked, this, &MainWindow::cancelDetectionScan);
    detectLayout->addWidget(cancelDetectionScanButton);

    addSection("LIVE DETECTION & MOTION REGIONS");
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
    addSection("OVERLAY & TRACERS");
    showBoxesCheck = new QCheckBox("Show detection overlay", detectTab);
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
    replaceBoxesWithOutlineCheck = new QCheckBox("Use segmentation outline instead of box", detectTab);
    replaceBoxesWithOutlineCheck->setChecked(true);
    replaceBoxesWithOutlineCheck->setToolTip("Applies to segmentation (-seg) models, which provide an object contour.");
    connect(replaceBoxesWithOutlineCheck, &QCheckBox::toggled, this, [this](bool) { applyDetectionOverlayOptions(); });
    detectLayout->addWidget(replaceBoxesWithOutlineCheck);

    detectionOverlayStyleCombo = new QComboBox(detectTab);
    detectionOverlayStyleCombo->addItem("Corner brackets", static_cast<int>(DetectionOverlayStyle::CornerBrackets));
    detectionOverlayStyleCombo->addItem("Rectangle", static_cast<int>(DetectionOverlayStyle::Rectangle));
    detectionOverlayStyleCombo->addItem("Rounded rectangle", static_cast<int>(DetectionOverlayStyle::RoundedRectangle));
    detectionOverlayStyleCombo->addItem("Ellipse", static_cast<int>(DetectionOverlayStyle::Ellipse));
    addCombo("Box style", detectionOverlayStyleCombo);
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
    addSection("EFFECT MASK");
    detectionShapeCombo = new QComboBox(detectTab);
    detectionShapeCombo->addItem("Rectangle", static_cast<int>(DetectionShape::Rectangle));
    detectionShapeCombo->addItem("Ellipse", static_cast<int>(DetectionShape::Ellipse));
    detectionShapeCombo->addItem("Outline", static_cast<int>(DetectionShape::Outline));
    detectionShapeCombo->addItem("Segmentation outline", static_cast<int>(DetectionShape::Segmentation));
    detectionShapeCombo->addItem("ESP line", static_cast<int>(DetectionShape::EspLine));
    detectionShapeCombo->setToolTip("Choose the background-generated shape that limits active effects. Segmentation outline uses the model's object contour (-seg models); ESP line draws the box outline plus a tracer line from the frame bottom-centre.");
    addCombo("Mask shape", detectionShapeCombo);
    connect(detectionShapeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshDetectionMask();
    });

    applyMaskCheck = new QCheckBox("Enable motion-region effect mask", detectTab);
    applyMaskCheck->setStyleSheet("color: #C3BEC3;");
    connect(applyMaskCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (on && currentDetections.empty()) runDetectionOnCurrentFrame();
        refreshDetectionMask();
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
    connect(invertMaskCheck, &QCheckBox::toggled, this, [this](bool) { refreshDetectionMask(); });
    detectLayout->addWidget(invertMaskCheck);
    maskFeatherSlider = addSlider("Mask feather", 0, 80, 6, " px");
    connect(maskFeatherSlider, &QSlider::valueChanged, this, [this](int) { refreshDetectionMask(); });
    maskPaddingSlider = addSlider("Mask padding", 0, 160, 0, " px");
    connect(maskPaddingSlider, &QSlider::valueChanged, this, [this](int) { refreshDetectionMask(); });
    maskOutlineWidthSlider = addSlider("Outline mask width", 1, 80, 6, " px");
    connect(maskOutlineWidthSlider, &QSlider::valueChanged, this, [this](int) { refreshDetectionMask(); });

    detectLayout = reviewLayout;
    addSection("CURRENT OBJECTS");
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

    modelPageLayout->addStretch();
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
    connect(inspectorPanel, &Inspector::keyframeInterpolationRequested, this, [this](const QString& effId, const QString& paramName, double time, int mode) {
        auto* effects = activeEffects();
        if (!effects) return;
        for (auto& effect : *effects) {
            if (QString::fromStdString(effect.pluginId) != effId) continue;
            for (auto& parameter : effect.parameters) {
                if (QString::fromStdString(parameter.name) == paramName &&
                    parameter.curve.setInterpolationAt(time, static_cast<InterpolationMode>(mode))) {
                    if (timelinePanel) timelinePanel->update();
                    if (inspectorPanel) inspectorPanel->syncParameters(effect.parameters);
                    onTimelineScrubbed(currentPlayhead);
                    return;
                }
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
                track.layerEffects.push_back(createEffectTemplate(pluginId));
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
            targetClip->effects.push_back(createEffectTemplate(pluginId));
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
            AppState::instance().pushUndoState();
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
    connect(timelinePanel, &Timeline::trimStarted, this, [this](const QString& clipId, bool leftEdge) {
        dragBaseTracks = Project::instance().getTracks();
        const bool alone = QApplication::keyboardModifiers() & Qt::AltModifier;
        dragSelection = alone ? std::set<std::string>{clipId.toStdString()}
                              : TimelineEdit::expandLinked(dragBaseTracks, {clipId.toStdString()});
        trimLeftEdge = leftEdge;
        selectionDragActive = true;
        selectionDragUndoPending = true;
    });
    connect(timelinePanel, &Timeline::trimRequested, this, [this](double delta) {
        if (!selectionDragActive) return;
        std::vector<TimelineTrack> trimmed = dragBaseTracks;
        const auto result = TimelineEdit::trimClips(trimmed, dragSelection,
            trimLeftEdge ? TimelineEdit::TrimEdge::Left : TimelineEdit::TrimEdge::Right, delta,
            [](const ProjectClip& clip) { return VideoEngine::instance().getDuration(clip.mediaId.empty() ? clip.id : clip.mediaId); });
        if (!result.ok) {
            statusBar()->showMessage(QString::fromStdString(result.error), 1500);
            return;
        }
        if (selectionDragUndoPending && std::abs(result.appliedDelta) > 1e-9) {
            AppState::instance().pushUndoState();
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
    timelineScroll->setWidgetResizable(true);
    timelineScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    timelineScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    bottomTabs->addTab(timelineScroll, "Timeline Editor");

    bottomLayout->addWidget(bottomTabs);
    bottomDock->setWidget(bottomContainer);
    addDockWidget(Qt::BottomDockWidgetArea, bottomDock);

    sidebarDock->setMinimumWidth(220);
    inspectorDock->setMinimumWidth(260);

    QList<QDockWidget*> hDocks;
    hDocks << sidebarDock << inspectorDock;
    QList<int> hSizes;
    hSizes << 240 << 300;
    resizeDocks(hDocks, hSizes, Qt::Horizontal);

    bottomDock->setMinimumHeight(240);
}
