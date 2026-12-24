#include "preferencesdialog.h"
#include "ui/editorcontrols.h"
#include "ui/dialoglayout.h"
#include "core/shortcutmanager.h"
#include "engine/audioengine.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QLabel>
#include <QSettings>
#include <algorithm>
#include <cmath>
#include <QDialogButtonBox>
#include <QTableWidget>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QKeyEvent>
#include <QColorDialog>
#include <QFileDialog>
#include <QGridLayout>
#include <QMessageBox>
#include <QPixmap>
#include <QDir>

namespace {
struct ColorField {
    const char* key;
    const char* label;
    QColor Theme::*member;
};
const ColorField kColorFields[] = {
    {"canvas", "Background", &Theme::canvas},
    {"surface", "Panels", &Theme::surface},
    {"raised", "Controls", &Theme::raised},
    {"line", "Dividers", &Theme::line},
    {"lineStrong", "Control borders", &Theme::lineStrong},
    {"ink", "Text", &Theme::ink},
    {"inkMuted", "Secondary text", &Theme::inkMuted},
    {"inkSubtle", "Hints", &Theme::inkSubtle},
    {"accent", "Accent", &Theme::accent},
};
}

PreferencesDialog::PreferencesDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle("Preferences");
    setModal(true);
    originalTheme = ThemeManager::instance().current();
    editingTheme = originalTheme;

    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(12, 12, 12, 12);
    mainLayout->setSpacing(10);

    tabWidget = new QTabWidget(this);
    tabWidget->setObjectName("preferencePages");
    tabWidget->setUsesScrollButtons(true);
    tabWidget->setAccessibleName("Preference categories");

    QWidget* generalTab = new QWidget(tabWidget);
    QFormLayout* generalLayout = new QFormLayout(generalTab);
    generalLayout->setContentsMargins(12, 12, 12, 12);
    generalLayout->setSpacing(10);

    QLabel* projectSafetyHint = new QLabel(
        "Save keeps your project on disk. Autosave keeps a separate recovery copy for unexpected shutdowns.",
        generalTab);
    projectSafetyHint->setWordWrap(true);
    generalLayout->addRow(projectSafetyHint);

    autosaveSpin = new FocusWheel<QSpinBox>(generalTab);
    autosaveSpin->setRange(0, 60);
    autosaveSpin->setSuffix(" min");
    autosaveSpin->setSpecialValueText("Off");
    autosaveSpin->setToolTip("How often unsaved changes are copied to the recovery folder. 0 turns autosave off.");
    generalLayout->addRow("Autosave every:", autosaveSpin);
    reducedMotion = new QCheckBox("Reduce motion in panels, menus and effects", generalTab);
    reducedMotion->setObjectName("reduceDockMotion");
    generalLayout->addRow(reducedMotion);
    tabWidget->addTab(DialogLayout::scrollPage(generalTab, "generalPage"), "General");
    buildAppearanceTab();

    QWidget* playbackTab = new QWidget(tabWidget);
    QFormLayout* playbackLayout = new QFormLayout(playbackTab);
    playbackLayout->setContentsMargins(12, 12, 12, 12);
    playbackLayout->setSpacing(10);

    playbackQualityCombo = new FocusWheel<QComboBox>(playbackTab);
    playbackQualityCombo->addItem("100% (Full Quality)", 1);
    playbackQualityCombo->addItem("50% (Half Quality - Fast)", 2);
    playbackQualityCombo->addItem("25% (Quarter Quality - Fastest)", 4);
    playbackQualityCombo->addItem("Adaptive", 0);
    playbackLayout->addRow("Default Playback Quality:", playbackQualityCombo);

    fpsOverlayCheck = new QCheckBox("Show frame rate and render time by default", playbackTab);
    playbackLayout->addRow("", fpsOverlayCheck);

    audioDeviceCombo = new FocusWheel<QComboBox>(playbackTab);
    audioDeviceCombo->setObjectName("audioDeviceChoice");
    audioDeviceCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    audioDeviceCombo->setMinimumContentsLength(16);
    audioDeviceCombo->addItem("System default", QString());
    for (const auto& device : AudioEngine::instance().outputDevices()) {
        const QString name = QString::fromStdString(device.name);
        QString label = QString("%1  (%2 ch, %3 Hz)").arg(name).arg(device.maxOutputChannels).arg(device.defaultSampleRate, 0, 'f', 0);
        if (device.isDefault) label += "  · default";
        audioDeviceCombo->addItem(label, name);
    }
    audioDeviceCombo->setToolTip("Device used for timeline playback. Z plays at the device's own sample rate.");
    playbackLayout->addRow("Audio Output:", audioDeviceCombo);
    audioStatusLabel = new QLabel(playbackTab);
    audioStatusLabel->setWordWrap(true);
    audioStatusLabel->setProperty("zRole", "hint");
    playbackLayout->addRow("", audioStatusLabel);
    refreshAudioStatus();

    tabWidget->addTab(DialogLayout::scrollPage(playbackTab, "playbackPage"), "Playback");

    QWidget* timelineTab = new QWidget(tabWidget);
    QFormLayout* timelineLayout = new QFormLayout(timelineTab);
    timelineLayout->setContentsMargins(12, 12, 12, 12);
    timelineLayout->setSpacing(10);

    snapDistanceSpin = new FocusWheel<QSpinBox>(timelineTab);
    snapDistanceSpin->setRange(5, 50);
    snapDistanceSpin->setSuffix(" px");
    timelineLayout->addRow("Snap distance:", snapDistanceSpin);

    timecodeFormatCombo = new FocusWheel<QComboBox>(timelineTab);
    timecodeFormatCombo->addItem("Standard Timecode (MM:SS:FF)");
    timecodeFormatCombo->addItem("Milliseconds (MM:SS.mmm)");
    timecodeFormatCombo->addItem("Total Seconds");
    timelineLayout->addRow("Timecode Display Format:", timecodeFormatCombo);

    stillSecondsSpin = new FocusWheel<QDoubleSpinBox>(timelineTab);
    stillSecondsSpin->setObjectName("stillImageSeconds");
    stillSecondsSpin->setRange(0.1, 600.0);
    stillSecondsSpin->setDecimals(1);
    stillSecondsSpin->setSingleStep(0.5);
    stillSecondsSpin->setSuffix(" s");
    stillSecondsSpin->setToolTip("How long a picture runs when it is imported or placed. Trim it to any length afterwards.");
    timelineLayout->addRow("Still image duration:", stillSecondsSpin);

    tabWidget->addTab(DialogLayout::scrollPage(timelineTab, "timelinePage"), "Timeline");

    QWidget* exportTab = new QWidget(tabWidget);
    QFormLayout* exportLayout = new QFormLayout(exportTab);
    exportLayout->setContentsMargins(12, 12, 12, 12);
    exportLayout->setSpacing(10);

    exportResCombo = new FocusWheel<QComboBox>(exportTab);
    exportResCombo->addItem("Match Project Source");
    exportResCombo->addItem("1080p Full HD (1920x1080)");
    exportResCombo->addItem("4K UHD (3840x2160)");
    exportResCombo->addItem("720p HD (1280x720)");
    exportLayout->addRow("Default Export Resolution:", exportResCombo);

    exportQualityCombo = new FocusWheel<QComboBox>(exportTab);
    exportQualityCombo->addItem("High Quality (CRF 18 - Archival)", 18);
    exportQualityCombo->addItem("Balanced (CRF 22 - Recommended)", 22);
    exportQualityCombo->addItem("Fast Web (CRF 26 - Smallest)", 26);
    exportLayout->addRow("Default Video Quality:", exportQualityCombo);

    tabWidget->addTab(DialogLayout::scrollPage(exportTab, "exportPage"), "Export");

    QWidget* shortcutsTab = new QWidget(tabWidget);
    QVBoxLayout* shortcutsLayout = new QVBoxLayout(shortcutsTab);
    shortcutsLayout->setContentsMargins(8, 8, 8, 8);
    shortcutsLayout->setSpacing(6);

    auto* searchRow = new QHBoxLayout();
    shortcutFilter = new QLineEdit(shortcutsTab);
    shortcutFilter->setObjectName("shortcutFilter");
    shortcutFilter->setPlaceholderText("Search actions, categories or keys…");
    shortcutFilter->setAccessibleName("Find a keyboard shortcut");
    enableClearButton(shortcutFilter, "Clear shortcut search");
    shortcutFilter->installEventFilter(this);
    searchRow->addWidget(shortcutFilter, 1);
    shortcutMatches = new QLabel(shortcutsTab);
    searchRow->addWidget(shortcutMatches);
    shortcutsLayout->addLayout(searchRow);
    shortcutWarning = new QLabel(shortcutsTab);
    shortcutWarning->setObjectName("shortcutConflict");
    shortcutWarning->setWordWrap(true);
    shortcutWarning->setProperty("zRole", "warning");
    shortcutWarning->setAccessibleName("Shortcut conflict");
    shortcutWarning->setTextFormat(Qt::PlainText);
    shortcutWarning->hide();
    shortcutsLayout->addWidget(shortcutWarning);

    shortcutsTable = new QTableWidget(shortcutsTab);
    shortcutsTable->setObjectName("shortcutTable");
    shortcutsTable->setAccessibleName("Actions and shortcuts");
    shortcutsTable->setColumnCount(3);
    shortcutsTable->setHorizontalHeaderLabels({"Action", "Category", "Shortcut"});
    shortcutsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    shortcutsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    shortcutsTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    shortcutsTable->verticalHeader()->setVisible(false);
    shortcutsTable->verticalHeader()->setDefaultSectionSize(std::max(34, fontMetrics().height() + 18));
    shortcutsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    shortcutsLayout->addWidget(shortcutsTable, 1);
    auto* bottom = new QHBoxLayout();
    auto* hint = new QLabel("Enter to edit the first match. Backspace to clear a binding.", shortcutsTab);
    hint->setWordWrap(true);
    bottom->addWidget(hint, 1);
    auto* reset = new QPushButton("Reset shortcuts", shortcutsTab);
    reset->setObjectName("resetShortcuts");
    bottom->addWidget(reset);
    shortcutsLayout->addLayout(bottom);
    connect(reset, &QPushButton::clicked, this, [this] { populateShortcutsTable(true); });
    connect(shortcutFilter, &QLineEdit::textChanged, this, &PreferencesDialog::filterShortcuts);
    tabWidget->addTab(shortcutsTab, "Shortcuts");
    connect(tabWidget, &QTabWidget::currentChanged, this, [this, shortcutsTab] {
        if (tabWidget->currentWidget() == shortcutsTab) shortcutFilter->setFocus();
    });

    mainLayout->addWidget(tabWidget);

    QHBoxLayout* btnLayout = new QHBoxLayout();
    QPushButton* resetBtn = new QPushButton("Restore All Defaults", this);
    resetBtn->setObjectName("resetPreferences");
    resetBtn->setToolTip("Preview defaults for all pages. Choose OK to keep them, or Cancel to leave your settings unchanged.");
    resetBtn->setAutoDefault(false);
    connect(resetBtn, &QPushButton::clicked, this, &PreferencesDialog::resetToDefaults);
    btnLayout->addWidget(resetBtn);
    btnLayout->addStretch();

    QDialogButtonBox* bbox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(bbox, &QDialogButtonBox::accepted, this, &PreferencesDialog::savePreferences);
    connect(bbox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    btnLayout->addWidget(bbox);

    mainLayout->addLayout(btnLayout);

    bbox->button(QDialogButtonBox::Ok)->setProperty("zRole", "primary");
    loadPreferences();
    populateShortcutsTable();
    DialogLayout::fit(this, QSize(640, 520));
}

void PreferencesDialog::populateShortcutsTable(bool defaults) {
    const auto& defs = ShortcutManager::instance().getDefinitions();
    shortcutsTable->setRowCount(static_cast<int>(defs.size()));
    for (int row = 0; row < shortcutsTable->rowCount(); ++row) {
        const auto& def = defs[row];
        auto* editor = qobject_cast<QKeySequenceEdit*>(shortcutsTable->cellWidget(row, 2));
        if (!editor) {
            auto* action = new QTableWidgetItem(def.name);
            action->setFlags(action->flags() & ~Qt::ItemIsEditable);
            action->setToolTip(def.name);
            shortcutsTable->setItem(row, 0, action);
            auto* category = new QTableWidgetItem(def.category);
            category->setFlags(category->flags() & ~Qt::ItemIsEditable);
            shortcutsTable->setItem(row, 1, category);
            editor = new QKeySequenceEdit(shortcutsTable);
            editor->setObjectName(def.id);
            editor->setAccessibleName(def.name + " shortcut");
            editor->setToolTip(def.name + "  ·  Default: " + (def.defaultKey.isEmpty() ? "Unassigned" : def.defaultKey));
            enableClearButton(editor, "Clear shortcut for " + def.name);
            editor->installEventFilter(this);
            shortcutsTable->setCellWidget(row, 2, editor);
            connect(editor, &QKeySequenceEdit::keySequenceChanged, this, [this] {
                if (!shortcutWarning->isHidden()) validateShortcuts(false);
            });
        }
        const QKeySequence sequence(defaults ? def.defaultKey : def.currentKey, QKeySequence::PortableText);
        editor->setMaximumSequenceLength(std::max(1, int(sequence.count())));
        editor->setKeySequence(sequence);
    }
    shortcutWarning->hide();
    filterShortcuts();
}

void PreferencesDialog::filterShortcuts() {
    const auto query = shortcutFilter->text().simplified().toLower();
    const auto words = query.split(' ', Qt::SkipEmptyParts);
    const auto& defs = ShortcutManager::instance().getDefinitions();
    const bool category = std::any_of(defs.begin(), defs.end(), [&](const auto& def) {
        return def.category.compare(query, Qt::CaseInsensitive) == 0;
    });
    auto keyAt = [&](int row) {
        return static_cast<QKeySequenceEdit*>(shortcutsTable->cellWidget(row, 2))->keySequence();
    };
    auto matchesKey = [&](const QKeySequence& key) {
        return key.toString().compare(query, Qt::CaseInsensitive) == 0 ||
               key.toString(QKeySequence::NativeText).compare(query, Qt::CaseInsensitive) == 0;
    };
    bool exactKey = false;
    if (!category && !query.isEmpty()) {
        for (int row = 0; row < shortcutsTable->rowCount() && !exactKey; ++row) {
            exactKey = matchesKey(keyAt(row));
        }
    }
    int count = 0;
    for (int row = 0; row < shortcutsTable->rowCount(); ++row) {
        const auto& def = defs[row];
        const auto key = keyAt(row);
        QString terms = def.name + " " + def.category + " " + key.toString() + " " + key.toString(QKeySequence::NativeText);
        if (key.isEmpty()) terms += " unassigned unbound";
        if (def.id == "edit.cut_clip") terms += " cut slice";
        if (def.id == "tool.razor") terms += " blade cut";
        if (def.id == "view.snap") terms += " snapping";
        bool show = false;
        if (category) show = def.category.compare(query, Qt::CaseInsensitive) == 0;
        else if (exactKey) show = matchesKey(key);
        else show = std::all_of(words.begin(), words.end(), [&](const auto& word) {
            return terms.contains(word, Qt::CaseInsensitive);
        });
        shortcutsTable->setRowHidden(row, !show);
        if (show) ++count;
    }
    shortcutMatches->setText(count ? QString("%1 of %2").arg(count).arg(defs.size()) : QStringLiteral("No matches"));
    shortcutsTable->scrollToTop();
}

bool PreferencesDialog::eventFilter(QObject* watched, QEvent* event) {
    if (auto* editor = qobject_cast<QKeySequenceEdit*>(watched); editor && event->type() == QEvent::KeyPress) {
        const auto* press = static_cast<QKeyEvent*>(event);
        if (press->key() == Qt::Key_Backspace && press->modifiers() == Qt::NoModifier) {
            editor->clear();
            return true;
        }
    }
    if (watched == shortcutFilter && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Escape && !shortcutFilter->text().isEmpty()) {
            shortcutFilter->clear();
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Down) {
            event->accept();
            for (int row = 0; row < shortcutsTable->rowCount(); ++row) {
                if (shortcutsTable->isRowHidden(row)) continue;
                shortcutsTable->setCurrentCell(row, 2);
                shortcutsTable->cellWidget(row, 2)->setFocus(Qt::TabFocusReason);
                break;
            }
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

bool PreferencesDialog::validateShortcuts(bool focus) {
    const auto& defs = ShortcutManager::instance().getDefinitions();
    QMap<QString, int> owners;
    for (int row = 0; row < shortcutsTable->rowCount(); ++row) {
        const auto sequence = static_cast<QKeySequenceEdit*>(shortcutsTable->cellWidget(row, 2))->keySequence();
        if (sequence.isEmpty()) continue;
        const auto key = sequence.toString(QKeySequence::NativeText);
        if (owners.contains(key)) {
            shortcutWarning->setText(QString("%1 is assigned to both %2 and %3. Change or clear one before saving.")
                                         .arg(key, defs[owners.value(key)].name, defs[row].name));
            shortcutWarning->show();
            if (focus) {
                showTab("Shortcuts");
                shortcutFilter->setText(sequence.toString());
                shortcutsTable->setCurrentCell(row, 2);
                shortcutsTable->cellWidget(row, 2)->setFocus();
            }
            return false;
        }
        owners.insert(key, row);
    }
    shortcutWarning->hide();
    return true;
}

void PreferencesDialog::saveShortcuts() {
    auto& manager = ShortcutManager::instance();
    const auto& defs = manager.getDefinitions();
    for (int row = 0; row < shortcutsTable->rowCount(); ++row) {
        auto* editor = static_cast<QKeySequenceEdit*>(shortcutsTable->cellWidget(row, 2));
        manager.setShortcut(defs[row].id, editor->keySequence());
    }
    manager.saveToSettings();
}

void PreferencesDialog::loadPreferences() {
    QSettings settings;
    reducedMotion->setChecked(settings.value("Interface/ReducedMotion", false).toBool());
    int qual = settings.value("Playback/QualityScale", 1).toInt();
    int qualIdx = playbackQualityCombo->findData(qual);
    if (qualIdx >= 0) playbackQualityCombo->setCurrentIndex(qualIdx);

    fpsOverlayCheck->setChecked(settings.value("Playback/ShowFpsOverlay", false).toBool());
    const QString audioDevice = settings.value("Audio/OutputDevice").toString();
    const int audioIndex = audioDeviceCombo->findData(audioDevice);
    if (audioIndex >= 0) {
        audioDeviceCombo->setCurrentIndex(audioIndex);
    } else if (!audioDevice.isEmpty()) {
        // remembered device is not connected right now: keep it selectable
        audioDeviceCombo->addItem(audioDevice + "  · not connected", audioDevice);
        audioDeviceCombo->setCurrentIndex(audioDeviceCombo->count() - 1);
    }
    autosaveSpin->setValue(settings.value("General/AutoSaveMinutes", 2).toInt());

    snapDistanceSpin->setValue(settings.value("Timeline/SnapDistancePx", 15).toInt());
    stillSecondsSpin->setValue(getStillImageSeconds());
    timecodeFormatCombo->setCurrentIndex(settings.value("Timeline/TimecodeFormat", 0).toInt());

    exportResCombo->setCurrentText(settings.value("Export/Resolution", "Match Project Source").toString());
    int crf = settings.value("Export/Crf", 22).toInt();
    int crfIdx = exportQualityCombo->findData(crf);
    if (crfIdx >= 0) exportQualityCombo->setCurrentIndex(crfIdx);
}

void PreferencesDialog::savePreferences() {
    if (!validateShortcuts()) return;
    QString error;
    if (!ThemeManager::instance().applyCustomChanges(pendingThemes, removedThemes, &error)) {
        QMessageBox::warning(this, "Theme", error);
        return;
    }
    pendingThemes.clear();
    removedThemes.clear();
    QSettings settings;
    settings.setValue("Interface/ReducedMotion", reducedMotion->isChecked());
    settings.setValue("General/AutoSaveMinutes", autosaveSpin->value());
    settings.remove("General/PromptOnExit");

    settings.setValue("Playback/QualityScale", playbackQualityCombo->currentData().toInt());
    settings.setValue("Playback/ShowFpsOverlay", fpsOverlayCheck->isChecked());
    settings.remove("Playback/AudioBuffer");
    const QString audioDevice = audioDeviceCombo->currentData().toString();
    if (audioDevice != settings.value("Audio/OutputDevice").toString()) {
        settings.setValue("Audio/OutputDevice", audioDevice);
        if (!AudioEngine::instance().setOutputDevice(audioDevice.toStdString())) {
            const auto status = AudioEngine::instance().status();
            QMessageBox box(QMessageBox::Warning, "Audio Output", "The selected audio device could not be opened.",
                            QMessageBox::Ok, this);
            box.setTextFormat(Qt::PlainText);
            box.setInformativeText(status.streamOpen
                ? QString("Using %1 for now. Reconnect the device or choose another output in Playback.")
                      .arg(QString::fromStdString(status.deviceName))
                : "Check the connection or choose another output in Playback.");
            if (!status.error.empty()) box.setDetailedText(QString::fromStdString(status.error));
            box.exec();
        }
    }

    settings.setValue("Timeline/SnapDistancePx", snapDistanceSpin->value());
    settings.setValue("Timeline/StillImageSeconds", stillSecondsSpin->value());
    settings.setValue("Timeline/TimecodeFormat", timecodeFormatCombo->currentIndex());

    settings.setValue("Export/Resolution", exportResCombo->currentText());
    settings.setValue("Export/Crf", exportQualityCombo->currentData().toInt());

    saveShortcuts();
    ThemeManager::instance().setCurrent(editingTheme.name, true);
    accept();
}

void PreferencesDialog::reject() {
    ThemeManager::instance().preview(originalTheme);
    QDialog::reject();
}

void PreferencesDialog::showTab(const QString& title) {
    for (int i = 0; i < tabWidget->count(); ++i) {
        if (tabWidget->tabText(i) == title) {
            tabWidget->setCurrentIndex(i);
            return;
        }
    }
}

void PreferencesDialog::buildAppearanceTab() {
    QWidget* tab = new QWidget(tabWidget);
    QVBoxLayout* layout = new QVBoxLayout(tab);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(10);

    QHBoxLayout* themeRow = new QHBoxLayout();
    themeRow->addWidget(new QLabel("Theme:", tab));
    themeCombo = new FocusWheel<QComboBox>(tab);
    themeCombo->setObjectName("themeChoice");
    themeCombo->setAccessibleName("Color theme");
    themeCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    themeCombo->setMinimumContentsLength(12);
    themeRow->addWidget(themeCombo, 1);
    layout->addLayout(themeRow);

    QHBoxLayout* actionRow = new QHBoxLayout();
    duplicateThemeBtn = new QPushButton("Duplicate", tab);
    duplicateThemeBtn->setObjectName("duplicateTheme");
    deleteThemeBtn = new QPushButton("Delete", tab);
    deleteThemeBtn->setObjectName("deleteTheme");
    QPushButton* importThemeBtn = new QPushButton("Import…", tab);
    exportThemeBtn = new QPushButton("Export…", tab);
    for (QPushButton* button : {duplicateThemeBtn, deleteThemeBtn, importThemeBtn, exportThemeBtn}) actionRow->addWidget(button);
    actionRow->addStretch();
    layout->addLayout(actionRow);

    QLabel* hint = new QLabel("Duplicate a built-in theme to edit it. Changes, imports and deletions are saved when you click OK.", tab);
    hint->setWordWrap(true);
    hint->setProperty("zRole", "hint");
    layout->addWidget(hint);

    QGridLayout* grid = new QGridLayout();
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(8);
    int index = 0;
    for (const ColorField& field : kColorFields) {
        const QString key = field.key;
        QPushButton* swatch = new QPushButton(tab);
        swatch->setMinimumWidth(110);
        swatch->setProperty("zRole", "swatch");
        swatch->setObjectName("theme_" + key);
        swatch->setAccessibleName(field.label);
        connect(swatch, &QPushButton::clicked, this, [this, key] { pickColor(key); });
        colorSwatches.insert(key, swatch);
        const int row = index / 2;
        const int column = (index % 2) * 2;
        grid->addWidget(new QLabel(field.label, tab), row, column);
        grid->addWidget(swatch, row, column + 1);
        ++index;
    }
    layout->addLayout(grid);

    QFormLayout* metrics = new QFormLayout();
    radiusSpin = new FocusWheel<QSpinBox>(tab);
    radiusSpin->setRange(0, 12);
    radiusSpin->setSuffix(" px");
    metrics->addRow("Corner radius:", radiusSpin);
    fontSizeSpin = new FocusWheel<QSpinBox>(tab);
    fontSizeSpin->setRange(9, 16);
    fontSizeSpin->setSuffix(" px");
    metrics->addRow("Interface text size:", fontSizeSpin);
    radiusSpin->setObjectName("themeRadius");
    fontSizeSpin->setObjectName("themeTextSize");
    for (auto* spin : {radiusSpin, fontSizeSpin}) spin->setProperty("zRole", "themeMetric");
    layout->addLayout(metrics);
    layout->addStretch();

    connect(themeCombo, &QComboBox::currentTextChanged, this, [this](const QString& name) {
        if (!syncingAppearance && !name.isEmpty()) selectTheme(name);
    });
    connect(radiusSpin, &QSpinBox::valueChanged, this, [this](int value) {
        if (syncingAppearance) return;
        editingTheme.cornerRadius = value;
        previewEditingTheme();
    });
    connect(fontSizeSpin, &QSpinBox::valueChanged, this, [this](int value) {
        if (syncingAppearance) return;
        editingTheme.fontSize = value;
        previewEditingTheme();
    });
    connect(duplicateThemeBtn, &QPushButton::clicked, this, [this] {
        Theme copy = editingTheme;
        copy.name = ThemeManager::instance().uniqueName(editingTheme.name + " Copy", pendingThemes.keys());
        copy.builtIn = false;
        copy.fixedPalette.reset();
        pendingThemes.insert(copy.name, copy);
        refreshThemeCombo(copy.name);
    });
    connect(deleteThemeBtn, &QPushButton::clicked, this, [this] {
        const QString name = editingTheme.name;
        if (QMessageBox::question(this, "Delete Theme", QString("Delete the theme \"%1\"?").arg(name)) != QMessageBox::Yes) return;
        pendingThemes.remove(name);
        if (ThemeManager::instance().find(name)) removedThemes.insert(name);
        refreshThemeCombo("Z Pink");
    });
    connect(importThemeBtn, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, "Import Theme", QDir::homePath(), "Z themes (*.json)");
        if (path.isEmpty()) return;
        QString error;
        auto imported = ThemeManager::readTheme(path, &error);
        if (!imported) {
            QMessageBox::warning(this, "Import Theme", error);
            return;
        }
        imported->name = ThemeManager::instance().uniqueName(imported->name, pendingThemes.keys());
        pendingThemes.insert(imported->name, *imported);
        refreshThemeCombo(imported->name);
    });
    connect(exportThemeBtn, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, "Export Theme", QDir::homePath() + "/" + editingTheme.name + ".json", "Z themes (*.json)");
        if (path.isEmpty()) return;
        QString error;
        if (!ThemeManager::instance().exportTheme(editingTheme, path, &error)) QMessageBox::warning(this, "Export Theme", error);
    });

    tabWidget->addTab(DialogLayout::scrollPage(tab, "appearancePage"), "Appearance");
    refreshThemeCombo(editingTheme.name);
}

void PreferencesDialog::refreshThemeCombo(const QString& select) {
    syncingAppearance = true;
    themeCombo->clear();
    auto names = ThemeManager::instance().themeNames();
    for (const auto& name : removedThemes) names.removeAll(name);
    for (const auto& name : pendingThemes.keys()) {
        if (!names.contains(name)) names.append(name);
    }
    themeCombo->addItems(names);
    themeCombo->setCurrentText(select);
    syncingAppearance = false;
    selectTheme(themeCombo->currentText());
}

void PreferencesDialog::selectTheme(const QString& name) {
    auto& manager = ThemeManager::instance();
    const auto draft = pendingThemes.constFind(name);
    const auto* theme = draft == pendingThemes.cend() ? manager.find(name) : &draft.value();
    if (!theme) return;
    editingTheme = *theme;
    manager.preview(editingTheme);
    syncAppearanceControls();
}

void PreferencesDialog::syncAppearanceControls() {
    syncingAppearance = true;
    const bool editable = !editingTheme.builtIn;
    for (const ColorField& field : kColorFields) {
        QPushButton* swatch = colorSwatches.value(field.key);
        const QColor color = editingTheme.*(field.member);
        QPixmap chip(QSize(28, 14) * devicePixelRatioF());
        chip.setDevicePixelRatio(devicePixelRatioF());
        chip.fill(color);
        QIcon icon(chip);
        icon.addPixmap(chip, QIcon::Disabled);
        swatch->setIconSize(QSize(28, 14));
        swatch->setIcon(icon);
        const auto hex = color.name().toUpper();
        swatch->setText(hex);
        swatch->setAccessibleDescription(hex);
        swatch->setToolTip(editable ? QString("Change %1 color").arg(field.label) : "Duplicate the theme to change this color.");
        swatch->setEnabled(editable);
    }
    radiusSpin->setValue(editingTheme.cornerRadius);
    fontSizeSpin->setValue(editingTheme.fontSize);
    for (auto* spin : {radiusSpin, fontSizeSpin}) {
        spin->setButtonSymbols(editable ? QAbstractSpinBox::UpDownArrows : QAbstractSpinBox::NoButtons);
        spin->setEnabled(editable);
    }
    deleteThemeBtn->setEnabled(editable);
    syncingAppearance = false;
}

void PreferencesDialog::pickColor(const QString& key) {
    for (const ColorField& field : kColorFields) {
        if (key != field.key) continue;
        const QColor chosen = QColorDialog::getColor(editingTheme.*(field.member), this, QString("Choose %1 color").arg(field.label));
        if (!chosen.isValid()) return;
        editingTheme.*(field.member) = chosen;
        previewEditingTheme();
        syncAppearanceControls();
        return;
    }
}

void PreferencesDialog::previewEditingTheme() {
    auto& manager = ThemeManager::instance();
    const auto* saved = manager.find(editingTheme.name);
    if (saved && *saved == editingTheme) pendingThemes.remove(editingTheme.name);
    else if (!editingTheme.builtIn) pendingThemes.insert(editingTheme.name, editingTheme);
    manager.preview(editingTheme);
}

void PreferencesDialog::resetToDefaults() {
    reducedMotion->setChecked(false);
    audioDeviceCombo->setCurrentIndex(0);
    playbackQualityCombo->setCurrentIndex(0);
    fpsOverlayCheck->setChecked(false);
    autosaveSpin->setValue(2);
    snapDistanceSpin->setValue(15);
    stillSecondsSpin->setValue(5.0);
    timecodeFormatCombo->setCurrentIndex(0);
    exportResCombo->setCurrentIndex(0);
    exportQualityCombo->setCurrentIndex(1);
    refreshThemeCombo("Z Pink");
    populateShortcutsTable(true);
}

int PreferencesDialog::getDefaultPlaybackQuality() {
    return QSettings().value("Playback/QualityScale", 1).toInt();
}

bool PreferencesDialog::getDefaultFpsOverlay() {
    return QSettings().value("Playback/ShowFpsOverlay", false).toBool();
}

int PreferencesDialog::getSnappingDistancePx() {
    return QSettings().value("Timeline/SnapDistancePx", 15).toInt();
}

int PreferencesDialog::getTimecodeFormat() {
    return QSettings().value("Timeline/TimecodeFormat", 0).toInt();
}

double PreferencesDialog::getStillImageSeconds() {
    const double seconds = QSettings().value("Timeline/StillImageSeconds", 5.0).toDouble();
    return std::isfinite(seconds) ? std::clamp(seconds, 0.1, 600.0) : 5.0;
}

QString PreferencesDialog::getDefaultExportResolution() {
    return QSettings().value("Export/Resolution", "Match Project Source").toString();
}

int PreferencesDialog::getAutosaveMinutes() {
    return std::clamp(QSettings().value("General/AutoSaveMinutes", 2).toInt(), 0, 60);
}

void PreferencesDialog::refreshAudioStatus() {
    if (!audioStatusLabel) return;
    const auto status = AudioEngine::instance().status();
    if (!status.streamOpen) {
        audioStatusLabel->setText("No audio output. Connect speakers or headphones and select an available device.");
        audioStatusLabel->setToolTip(QString::fromStdString(status.error));
        return;
    }
    audioStatusLabel->setText(QString("Playing through %1 (%2), %3 Hz, %4 ch, %5 ms output latency.")
        .arg(QString::fromStdString(status.deviceName), QString::fromStdString(status.hostApi))
        .arg(status.sampleRate, 0, 'f', 0).arg(status.channels).arg(status.outputLatency * 1000.0, 0, 'f', 0));
}

QString PreferencesDialog::getAudioOutputDevice() {
    return QSettings().value("Audio/OutputDevice").toString();
}

int PreferencesDialog::getDefaultExportCrf() {
    return QSettings().value("Export/Crf", 22).toInt();
}
