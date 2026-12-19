#ifndef THEMEMANAGER_H
#define THEMEMANAGER_H

#include <QByteArray>
#include <QColor>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <optional>
#include <vector>

class QApplication;

// Logical pixels. Qt scales the painted surface once for each display.
namespace UiMetrics {
inline constexpr int inset = 8;
inline constexpr int gap = 6;
inline constexpr int tight = 4;
inline constexpr int icon = 16;
inline constexpr int toolIcon = 20;
inline constexpr int smallButton = 24;
inline constexpr int control = 26;
inline constexpr int transportMin = 344;
inline constexpr int projectMin = 236;
inline constexpr int inspectorMin = 242;
inline constexpr int editorMin = projectMin + inspectorMin + transportMin + 2 * tight;
inline constexpr int stroke = 1;
inline constexpr int feedbackMs = 180;
inline constexpr int transitionMs = 110;
}

struct ThemePalette {
    QColor canvas, surface, raised, raisedHover, line, lineStrong;
    QColor ink, inkMuted, inkSubtle, inkDisabled;
    QColor accent, accentHover, accentLight, accentSelected, accentSoft, accentSoftBorder, accentSoftHover, accentInk;
    QColor audio, audioFill, audioLevel;
    bool operator==(const ThemePalette&) const = default;
};

struct Theme {
    QString name;
    bool builtIn = false;
    QColor canvas, surface, raised, line, lineStrong, ink, inkMuted, inkSubtle, accent;
    int cornerRadius = 3;
    int fontSize = 11;
    std::optional<ThemePalette> fixedPalette;

    ThemePalette resolve() const;
    bool operator==(const Theme&) const = default;
    QJsonObject toJson() const;
    static std::optional<Theme> fromJson(const QJsonObject& object);
};

class ThemeManager : public QObject {
    Q_OBJECT
public:
    static ThemeManager& instance();

    void initialize(QApplication& app, const QString& customDirectory = {});
    void setReducedMotion(bool reduced);
    bool reducedMotion() const { return reduceMotion; }

    QStringList themeNames() const;
    const Theme* find(const QString& name) const;
    const Theme& current() const { return currentTheme; }
    const ThemePalette& palette() const { return currentPalette; }

    bool setCurrent(const QString& name, bool persist = true);
    void preview(const Theme& theme);
    bool applyCustomChanges(const QMap<QString, Theme>& edits, const QSet<QString>& removals, QString* error);
    static std::optional<Theme> readTheme(const QString& path, QString* error);
    bool exportTheme(const Theme& theme, const QString& path, QString* error = nullptr) const;
    QString uniqueName(const QString& base, const QStringList& reserved = {}) const;
    QString themesDirectory() const { return directory; }

signals:
    void themeChanged();

private:
    ThemeManager() = default;

    void loadCustomThemes();
    void applyCurrent();
    QString buildStyleSheet() const;

    bool reduceMotion = false;
    QApplication* application = nullptr;
    struct ThemeSource {
        QString path;
        QByteArray contents;
    };
    QString directory;
    QMap<QString, ThemeSource> sources;
    std::vector<Theme> themes;
    Theme currentTheme;
    ThemePalette currentPalette;
};

#endif // THEMEMANAGER_H
