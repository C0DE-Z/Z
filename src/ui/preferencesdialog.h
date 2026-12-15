#ifndef PREFERENCESDIALOG_H
#define PREFERENCESDIALOG_H

#include <QDialog>
#include <QTabWidget>
#include <QComboBox>
#include <QCheckBox>
#include <QSpinBox>
#include <QLineEdit>
#include <QPushButton>
#include <QMap>
#include "ui/thememanager.h"

class PreferencesDialog : public QDialog {
    Q_OBJECT
public:
    explicit PreferencesDialog(QWidget* parent = nullptr);

    void showTab(const QString& title);

    static int getDefaultPlaybackQuality();
    static bool getDefaultFpsOverlay();
    static int getSnappingDistancePx();
    static int getTimecodeFormat();
    static QString getDefaultExportResolution();
    static int getDefaultExportCrf();
    // Minutes between autosave snapshots; 0 turns autosave off.
    static int getAutosaveMinutes();
    // Audio output device name; empty = system default.
    static QString getAudioOutputDevice();

public slots:
    void reject() override;

private slots:
    void savePreferences();
    void resetToDefaults();

private:
    QTabWidget* tabWidget = nullptr;

    // Appearance
    QComboBox* themeCombo = nullptr;
    QMap<QString, QPushButton*> colorSwatches;
    QSpinBox* radiusSpin = nullptr;
    QSpinBox* fontSizeSpin = nullptr;
    QPushButton* duplicateThemeBtn = nullptr;
    QPushButton* deleteThemeBtn = nullptr;
    QPushButton* exportThemeBtn = nullptr;
    Theme editingTheme;
    QString originalThemeName;
    bool syncingAppearance = false;

    void buildAppearanceTab();
    void refreshThemeCombo(const QString& select);
    void selectTheme(const QString& name);
    void syncAppearanceControls();
    void pickColor(const QString& key);
    void previewEditingTheme();

    // Playback
    QComboBox* playbackQualityCombo = nullptr;
    QCheckBox* fpsOverlayCheck = nullptr;
    QComboBox* audioDeviceCombo = nullptr;
    class QLabel* audioStatusLabel = nullptr;
    void refreshAudioStatus();

    // Timeline
    QSpinBox* autosaveSpin = nullptr;
    QSpinBox* snapDistanceSpin = nullptr;
    QComboBox* timecodeFormatCombo = nullptr;

    // Export
    QComboBox* exportResCombo = nullptr;
    QComboBox* exportQualityCombo = nullptr;

    // Shortcuts
    class QTableWidget* shortcutsTable = nullptr;

    void loadPreferences();
    void populateShortcutsTable();
    bool saveShortcuts();
};

#endif // PREFERENCESDIALOG_H
