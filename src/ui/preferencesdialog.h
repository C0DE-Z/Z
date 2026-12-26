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
    // how long a picture runs when it is imported or placed
    static double getStillImageSeconds();
    static QString getDefaultExportResolution();
    static int getDefaultExportCrf();
    // minutes between autosave snapshots; 0 turns autosave off
    static int getAutosaveMinutes();
    // audio output device name; empty = system default
    static QString getAudioOutputDevice();

public slots:
    void reject() override;

private slots:
    void savePreferences();
    void resetToDefaults();

private:
    QTabWidget* tabWidget = nullptr;

    QComboBox* themeCombo = nullptr;
    QMap<QString, QPushButton*> colorSwatches;
    QSpinBox* radiusSpin = nullptr;
    QSpinBox* fontSizeSpin = nullptr;
    QPushButton* duplicateThemeBtn = nullptr;
    QPushButton* deleteThemeBtn = nullptr;
    QPushButton* exportThemeBtn = nullptr;
    Theme editingTheme;
    Theme originalTheme;
    QMap<QString, Theme> pendingThemes;
    QSet<QString> removedThemes;
    bool syncingAppearance = false;

    void buildAppearanceTab();
    void refreshThemeCombo(const QString& select);
    void selectTheme(const QString& name);
    void syncAppearanceControls();
    void pickColor(const QString& key);
    void previewEditingTheme();

    QComboBox* playbackQualityCombo = nullptr;
    QCheckBox* fpsOverlayCheck = nullptr;
    QComboBox* audioDeviceCombo = nullptr;
    class QLabel* audioStatusLabel = nullptr;
    void refreshAudioStatus();

    QSpinBox* autosaveSpin = nullptr;
    QCheckBox* reducedMotion = nullptr;
    QSpinBox* snapDistanceSpin = nullptr;
    QDoubleSpinBox* stillSecondsSpin = nullptr;
    QComboBox* timecodeFormatCombo = nullptr;

    QComboBox* exportResCombo = nullptr;
    QComboBox* exportQualityCombo = nullptr;

    class QTableWidget* shortcutsTable = nullptr;

    void loadPreferences();
    QLineEdit* shortcutFilter = nullptr;
    QLabel* shortcutMatches = nullptr;
    QLabel* shortcutWarning = nullptr;
    void populateShortcutsTable(bool defaults = false);
    void filterShortcuts();
    bool validateShortcuts(bool focus = true);
    void saveShortcuts();
    bool eventFilter(QObject* watched, QEvent* event) override;
};

#endif // PREFERENCESDIALOG_H
