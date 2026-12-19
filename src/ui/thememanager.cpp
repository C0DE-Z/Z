#include "ui/thememanager.h"

#include <algorithm>
#include <cmath>

#include <QProxyStyle>
#include <QPainter>
#include <QStyleOption>
#include <QComboBox>

#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QPalette>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QWidget>

namespace {

constexpr auto kDefaultThemeName = "Z Pink";

QColor mix(const QColor& from, const QColor& to, double amount) {
    return QColor::fromRgbF(
        from.redF() + (to.redF() - from.redF()) * amount,
        from.greenF() + (to.greenF() - from.greenF()) * amount,
        from.blueF() + (to.blueF() - from.blueF()) * amount);
}

double luminance(const QColor& color) {
    const auto linear = [](double channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

QColor contrastingInk(const QColor& background) {
    const double light = luminance(background) + 0.05;
    return light / 0.05 > 1.05 / light ? Qt::black : Qt::white;
}

class EditorStyle final : public QProxyStyle {
public:
    EditorStyle() : QProxyStyle(QStyleFactory::create("Fusion")) {}

    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                  QStyleHintReturn* result) const override {
        if (hint == SH_Widget_Animation_Duration) {
            if (ThemeManager::instance().reducedMotion()) return 0;
            return std::min(UiMetrics::transitionMs, QProxyStyle::styleHint(hint, option, widget, result));
        }
        return QProxyStyle::styleHint(hint, option, widget, result);
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                       const QWidget* widget) const override {
        if (element == PE_IndicatorCheckBox) {
            const auto& p = ThemeManager::instance().palette();
            const bool enabled = option->state.testFlag(State_Enabled);
            const bool on = option->state.testFlag(State_On);
            const bool partial = option->state.testFlag(State_NoChange);
            const bool focus = option->state.testFlag(State_HasFocus);
            const bool hover = option->state.testFlag(State_MouseOver);
            const auto fill = !enabled ? p.inkDisabled : (hover ? p.accentHover : p.accent);
            const auto outline = !enabled ? p.line : focus ? p.ink : (hover || on || partial) ? fill : p.inkSubtle;
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->translate(QRectF(option->rect).center());
            const auto scale = std::min(option->rect.width(), option->rect.height()) / 16.0;
            painter->scale(scale, scale);
            painter->setBrush(on || partial ? fill : (enabled ? p.canvas : p.surface));
            painter->setPen(QPen(outline, focus ? 2.0 : 1.0));
            painter->drawRoundedRect(QRectF(-7, -7, 14, 14), 3, 3);
            painter->setPen(QPen(contrastingInk(fill), 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (partial) {
                painter->drawLine(QPointF(-3.5, 0), QPointF(3.5, 0));
            } else if (on) {
                const QPointF tick[] = {{-3.5, 0}, {-1, 2.5}, {4, -3}};
                painter->drawPolyline(tick, 3);
            }
            painter->restore();
            return;
        }
        if (element != PE_IndicatorArrowDown || !qobject_cast<const QComboBox*>(widget)) {
            QProxyStyle::drawPrimitive(element, option, painter, widget);
            return;
        }
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(option->palette.color(QPalette::ButtonText), 1.5,
                             Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->translate(QRectF(option->rect).center());
        const QPointF arrow[] = {{-3, -1.5}, {0, 1.5}, {3, -1.5}};
        painter->drawPolyline(arrow, 3);
        painter->restore();
    }
};

ThemePalette zPinkPalette() {
    ThemePalette p;
    p.canvas = "#08080A"; p.surface = "#111116"; p.raised = "#19191F"; p.raisedHover = "#24242C";
    p.line = "#303036"; p.lineStrong = "#4E4E58";
    p.ink = "#F7F4F6"; p.inkMuted = "#C3BEC3"; p.inkSubtle = "#918B92"; p.inkDisabled = "#706B72";
    p.accent = "#FF4F91"; p.accentHover = "#FF72AA"; p.accentLight = "#FFB8D2";
    p.accentSelected = "#3D1226"; p.accentSoft = "#32101F"; p.accentSoftBorder = "#80324F";
    p.accentSoftHover = "#5C1E38"; p.accentInk = "#2A0715";
    p.audio = "#2DBEBF";
    p.audioFill = "#10333A";
    p.audioLevel = "#FFDE84";
    return p;
}

Theme makeTheme(const char* name, const char* canvas, const char* surface, const char* raised, const char* line,
                const char* lineStrong, const char* ink, const char* inkMuted, const char* inkSubtle,
                const char* accent, int radius) {
    Theme t;
    t.name = name;
    t.builtIn = true;
    t.canvas = canvas; t.surface = surface; t.raised = raised; t.line = line; t.lineStrong = lineStrong;
    t.ink = ink; t.inkMuted = inkMuted; t.inkSubtle = inkSubtle; t.accent = accent;
    t.cornerRadius = radius;
    return t;
}

std::vector<Theme> builtInThemes() {
    std::vector<Theme> list;
    Theme pink = makeTheme(kDefaultThemeName, "#08080A", "#111116", "#19191F", "#303036", "#4E4E58",
                           "#F7F4F6", "#C3BEC3", "#918B92", "#FF4F91", 4);
    pink.fixedPalette = zPinkPalette();
    list.push_back(pink);
    list.push_back(makeTheme("Z Light", "#F9FAFC", "#F0F1F5", "#FFFFFF", "#D2D5DE", "#A1A6B3",
                             "#191C27", "#394052", "#586173", "#AD1559", 4));
    list.push_back(makeTheme("Adobe Dark", "#1B1B1B", "#232323", "#323232", "#121212", "#4D4D4D",
                             "#F0F0F0", "#C4C4C4", "#8C8C8C", "#2D8CEB", 2));
    list.push_back(makeTheme("Adobe Darkest", "#0E0E0E", "#181818", "#262626", "#050505", "#404040",
                             "#E8E8E8", "#B5B5B5", "#7E7E7E", "#2D8CEB", 2));
    list.push_back(makeTheme("High Contrast", "#000000", "#0D1012", "#181D21", "#66737D", "#B5C1CA",
                             "#FFFFFF", "#E4EDF3", "#C7D4DF", "#68DCFF", 3));
    list.push_back(makeTheme("Graphite", "#1F1F23", "#2A2A2E", "#38383E", "#151518", "#55555C",
                             "#EDEDED", "#BEBEC2", "#8A8A90", "#E8A33D", 2));
    list.push_back(makeTheme("Final Cut", "#1A1A1C", "#262628", "#3A3A3D", "#0C0C0D", "#5A5A5E",
                             "#F2F2F2", "#C8C8CC", "#8E8E93", "#5E8BFF", 6));
    return list;
}

QString fileStem(const QString& name) {
    QString stem = name;
    stem.replace(QRegularExpression("[^A-Za-z0-9_-]+"), "_");
    return stem.isEmpty() ? QString("theme") : stem;
}

const QStringList& baseKeys() {
    static const QStringList keys = {"canvas", "surface", "raised", "line", "lineStrong", "ink", "inkMuted", "inkSubtle", "accent"};
    return keys;
}

QColor* baseColor(Theme& theme, const QString& key) {
    if (key == "canvas") return &theme.canvas;
    if (key == "surface") return &theme.surface;
    if (key == "raised") return &theme.raised;
    if (key == "line") return &theme.line;
    if (key == "lineStrong") return &theme.lineStrong;
    if (key == "ink") return &theme.ink;
    if (key == "inkMuted") return &theme.inkMuted;
    if (key == "inkSubtle") return &theme.inkSubtle;
    if (key == "accent") return &theme.accent;
    return nullptr;
}

const char* kStyleSheetTemplate = R"(
QWidget { background: @canvas@; color: @inkMuted@; font-family: 'Segoe UI', 'Inter', sans-serif; font-size: @fs@px; }
QLabel, QCheckBox, QRadioButton { background: transparent; }
QLabel[zRole="heading"], QLabel[zRole="section"] { font-size: @heading@px; color: @ink@; font-weight: 600; }
QLabel[zRole="section"] { color: @accentHover@; font-size: @small@px; letter-spacing: 0.6px; }
QLabel[zRole="warning"] { color: @error@; font-weight: 600; }
QLabel[zRole="hint"] { color: @inkMuted@; font-size: @small@px; }
QLabel[zRole="meta"], QLabel[zRole="value"], QLineEdit#timecodeField, QAbstractSpinBox { font-family: Consolas, 'JetBrains Mono', monospace; }
QLabel[zRole="meta"] { color: @inkMuted@; font-size: @small@px; }
QLabel[zRole="value"], QLineEdit#timecodeField { color: @accentLight@; font-size: @heading@px; font-weight: 600; }
QLineEdit#timecodeField { padding: 3px @tight@px; }
QLineEdit#timecodeField:focus { color: @ink@; }
QMainWindow::separator { background: @line@; width: @tight@px; height: @tight@px; }
QMainWindow::separator:hover { background: @accent@; }
QDockWidget { border: @stroke@px solid @line@; background: @surface@; color: @inkMuted@; }
QDockWidget::title { padding: @tight@px @inset@px; background: @surface@; border-bottom: 1px solid @line@; color: @inkMuted@; font-weight: 600; text-align: left; }
QMenuBar { background: @surface@; border-bottom: 1px solid @line@; padding: 2px @tight@px; }
QMenuBar::item { padding: @tight@px @inset@px; margin: 1px; border-radius: @r@px; }
QMenuBar::item:selected { background: @raisedHover@; color: @ink@; }
QMenu { background: @surface@; border: 1px solid @lineStrong@; padding: @tight@px; }
QMenu::item { padding: 5px 24px 5px 12px; border-radius: @r@px; }
QMenu::item:selected { background: @accent@; color: @accentInk@; }
QMenu::item:disabled { color: @inkDisabled@; }
QMenu::separator { height: 1px; margin: @tight@px @gap@px; background: @line@; }
QToolBar { background: @surface@; border: 0; border-bottom: 1px solid @line@; padding: 3px; spacing: @tight@px; }
QToolButton, QPushButton { padding: @tight@px @inset@px; border: @stroke@px solid @lineStrong@; border-radius: @r@px; background: @raised@; color: @ink@; font-weight: 600; }
QToolButton:hover, QPushButton:hover { border-color: @accent@; background: @raisedHover@; }
QToolButton:checked, QPushButton:checked { border-color: @accent@; background: @accentSelected@; color: @ink@; }
QToolButton:pressed, QPushButton:pressed { border-color: @accent@; background: @accentSoftHover@; color: @ink@; }
QToolButton#quickFind { color: @inkMuted@; background: @canvas@; }
QToolButton#quickExport { padding: @tight@px 12px; }
QToolButton#quickExport:enabled, QPushButton[zRole="primary"]:enabled { border-color: @accent@; background: @accent@; color: @accentInk@; }
QToolButton#quickExport:enabled:hover, QPushButton[zRole="primary"]:enabled:hover { background: @accentHover@; color: @hoverInk@; }
QPushButton[zRole="secondary"]:enabled { background: @accentSoft@; border-color: @accentSoftBorder@; color: @accentLight@; }
QPushButton[zRole="secondary"]:enabled:hover, QPushButton#removeInspectedEffect:enabled:hover { background: @accentSelected@; border-color: @accent@; color: @ink@; }
QPushButton[zRole="parameter"] { text-align: left; padding: 2px; color: @ink@; background: transparent; border: 1px solid transparent; }
QPushButton[zRole="parameter"]:hover { background: @raisedHover@; color: @accentLight@; }
QPushButton[zRole="disclosure"] { text-align: left; padding: @gap@px; }
QToolButton[zRole="icon"], QTabBar QToolButton, QPushButton[zRole="key"], #transportBar QPushButton { padding: 0; }
QPushButton[zRole="key"] { min-height: 22px; }
QPushButton[zRole="compact"] { padding: @tight@px; }
#timelineToolRow QToolButton { padding: 0; background: transparent; border: @stroke@px solid transparent; }
#timelineToolRow QToolButton:enabled:hover { background: @raisedHover@; border-color: @lineStrong@; }
#timelineToolRow QFrame[zRole="toolDivider"] { background: @lineStrong@; border: none; }
#timelineToolRow QToolButton:checked { background: @accentSelected@; border-color: @accent@; }
#timelineToolRow QToolButton:enabled:pressed { background: @accentSoftHover@; border-color: @accent@; }
#timelineToolRow QToolButton#splitAtPlayhead { padding: 0 @gap@px; }
#tracksContainer QPushButton, QToolButton#trackDisclosure { padding: @tight@px; }
#tracksContainer QPushButton[zRole="key"] { padding: 0; }
QToolButton:disabled, QPushButton:disabled { border-color: @line@; background: @surface@; color: @inkDisabled@; }
QLineEdit, QComboBox, QAbstractSpinBox, QTextEdit, QPlainTextEdit { padding: @tight@px @gap@px; border: @stroke@px solid @lineStrong@; border-radius: @r@px; background: @canvas@; color: @ink@; selection-background-color: @accent@; selection-color: @accentInk@; }
QLineEdit:hover, QComboBox:hover, QAbstractSpinBox:hover { border-color: @inkSubtle@; }
QLineEdit:focus, QComboBox:focus, QAbstractSpinBox:focus, QTextEdit:focus, QPlainTextEdit:focus { border-color: @accent@; }
QLineEdit:disabled, QComboBox:disabled, QAbstractSpinBox:disabled { color: @inkDisabled@; background: @surface@; border-color: @line@; }
QPushButton[zRole="swatch"] { font-family: Consolas, 'JetBrains Mono', monospace; }
QPushButton[zRole="swatch"]:disabled, QSpinBox[zRole="themeMetric"]:disabled { color: @inkMuted@; background: @canvas@; border-color: transparent; }
QLineEdit[zError=true] { border-color: @error@; }
QComboBox { padding-right: 19px; }
QComboBox QAbstractItemView { background: @surface@; border: 1px solid @lineStrong@; selection-background-color: @accent@; selection-color: @accentInk@; }
QTabWidget::pane { border: 1px solid @line@; background: @surface@; }
QTabBar::tab { padding: @gap@px @inset@px; margin-right: 1px; border: 0; border-top: 2px solid transparent; background: @surface@; color: @inkMuted@; font-weight: 600; }
QTabBar::tab:selected { border-color: @accent@; background: @raised@; color: @ink@; }
QTabBar::tab:hover:!selected { color: @ink@; background: @raisedHover@; }
QTabBar::tab:disabled { color: @inkDisabled@; }
QListWidget, QTreeWidget, QTableWidget { padding: 2px; border: 1px solid @line@; border-radius: @r@px; background: @canvas@; color: @ink@; gridline-color: @line@; selection-background-color: @accentSelected@; selection-color: @ink@; }
QListWidget::item, QTreeWidget::item { padding: @tight@px @gap@px; }
QListWidget::item:hover, QTreeWidget::item:hover, QTableWidget::item:hover { background: @raisedHover@; }
QListWidget::item:selected, QTreeWidget::item:selected, QTableWidget::item:selected { background: @accentSelected@; color: @ink@; }
QListWidget::item:disabled, QTreeWidget::item:disabled { color: @inkDisabled@; }
QHeaderView::section { padding: @tight@px; border: 0; border-bottom: 1px solid @line@; background: @raised@; color: @inkMuted@; font-weight: 600; }
QCheckBox, QRadioButton { spacing: @gap@px; color: @ink@; }
QCheckBox:disabled, QRadioButton:disabled, QLabel:disabled { color: @inkDisabled@; }
QCheckBox::indicator { width: @icon@px; height: @icon@px; }
QCheckBox:focus, QRadioButton:focus { color: @ink@; }
QToolButton:focus, QPushButton:focus, QPushButton[zRole]:focus, #timelineToolRow QToolButton:focus, QToolButton#quickExport:focus, QListWidget:focus, QTreeWidget:focus, QTableWidget:focus { border-color: @ink@; }
QSlider::groove:horizontal { height: 4px; background: @lineStrong@; border-radius: 2px; }
QSlider::sub-page:horizontal { background: @accent@; border-radius: 2px; }
QSlider::handle:horizontal { width: 10px; margin: -4px 0; border: 1px solid @accent@; border-radius: 6px; background: @accent@; }
QSlider::handle:horizontal:hover { background: @accentHover@; border-color: @accentHover@; }
QSlider::handle:horizontal:focus { border-color: @ink@; }
QSlider::handle:horizontal:disabled, QSlider::sub-page:horizontal:disabled { background: @inkDisabled@; border-color: @inkDisabled@; }
QScrollBar:vertical { width: 11px; background: @canvas@; }
QScrollBar:horizontal { height: 11px; background: @canvas@; }
QScrollBar::handle { min-height: 20px; min-width: 20px; border-radius: @r@px; background: @lineStrong@; }
QScrollBar::handle:hover { background: @inkSubtle@; }
QScrollBar::handle:pressed { background: @accent@; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QToolTip { padding: 5px @inset@px; border: 1px solid @lineStrong@; background: @raised@; color: @ink@; font-size: @small@px; }
QStatusBar { border-top: 1px solid @line@; background: @surface@; color: @inkMuted@; font-size: @small@px; }
QStatusBar QLabel { padding: 0 @gap@px; font-size: @small@px; }
QStatusBar::item { border: 0; padding: 2px @tight@px; }
QProgressBar { background: @raised@; border: 1px solid @lineStrong@; border-radius: @r@px; color: @ink@; text-align: center; }
QProgressBar::chunk { background: @accentSelected@; border-right: 2px solid @accent@; }
QWidget#mediaContainer, QWidget#effectsContainer, QWidget#activeContainer, QWidget#tracksContainer, QWidget#controlContainer, QFrame#commandSearch { border: @stroke@px solid @line@; border-radius: @r@px; background: @surface@; }
QLabel#mixerAccent { background: @accent@; border-radius: 2px; }
QFrame#inspectedEffectHeader, QFrame#mixerMasterStrip, QFrame#mixerStrip { background: @raised@; border: 1px solid @line@; border-radius: @r@px; }
QToolButton#mixerMute, QToolButton#mixerSolo { min-width: 22px; max-width: 22px; min-height: 18px; padding: 0; }
QToolButton#mixerMute:checked { background: @mute@; color: @flagInk@; border-color: @mute@; }
QToolButton#mixerSolo:checked { background: @solo@; color: @flagInk@; border-color: @solo@; }
QToolButton#mixerEffects { padding: 0 @tight@px; }
QToolButton#mixerEffects[active=true] { background: @accentSelected@; color: @ink@; border-color: @accent@; }
QToolButton#mixerTrackName { padding: 0 2px; border-color: transparent; }
QToolButton#mixerTrackName:hover, QToolButton#mixerTrackName:focus { border-color: @accent@; }
QWidget#transportBar { background: @surface@; border-top: 1px solid @line@; border-bottom: 1px solid @line@; }
QWidget#timelineToolRow { background: @surface@; }
QLabel#exportSummary { background: @raised@; border: 1px solid @line@; border-radius: @r@px; padding: @inset@px; color: @ink@; }
QFrame#startCard { background: @surface@; border: 1px dashed @lineStrong@; border-radius: @card@px; }
QFrame#startCard[dragging=true] { border-color: @accent@; background: @accentSoft@; }
QFrame#startCard QPushButton { padding: 7px 12px; }
QLabel[zRole="welcome"] { font-size: @title@px; color: @ink@; font-weight: 600; }
QLabel[zRole="lead"] { font-size: @heading@px; }
QLineEdit#commandQuery { font-size: @search@px; padding: @inset@px; }
QTreeWidget#commandResults::item { padding: @gap@px; }
)";

} // namespace

ThemePalette Theme::resolve() const {
    if (fixedPalette) return *fixedPalette;
    ThemePalette p;
    p.canvas = canvas; p.surface = surface; p.raised = raised;
    p.line = line; p.lineStrong = lineStrong;
    p.ink = ink; p.inkMuted = inkMuted; p.inkSubtle = inkSubtle;
    p.accent = accent;
    p.raisedHover = mix(raised, ink, 0.07);
    p.inkDisabled = mix(inkSubtle, canvas, 0.45);
    const bool light = luminance(canvas) > luminance(ink);
    p.accentHover = mix(accent, ink, 0.20);
    p.accentLight = mix(accent, ink, 0.55);
    p.accentSelected = mix(canvas, accent, 0.28);
    p.accentSoft = mix(canvas, accent, 0.16);
    p.accentSoftBorder = mix(canvas, accent, 0.50);
    p.accentSoftHover = mix(canvas, accent, 0.30);
    p.accentInk = contrastingInk(accent);
    p.audio = light ? QColor("#007472") : QColor("#2DBEBF");
    p.audioFill = mix(canvas, p.audio, 0.22);
    p.audioLevel = light ? QColor("#6E4214") : QColor("#FFDE84");
    return p;
}

QJsonObject Theme::toJson() const {
    QJsonObject colors;
    Theme copy = *this;
    for (const QString& key : baseKeys()) colors.insert(key, baseColor(copy, key)->name(QColor::HexRgb));
    QJsonObject object;
    object.insert("name", name);
    object.insert("cornerRadius", cornerRadius);
    object.insert("fontSize", fontSize);
    object.insert("colors", colors);
    return object;
}

std::optional<Theme> Theme::fromJson(const QJsonObject& object) {
    const QString themeName = object.value("name").toString().trimmed();
    const QJsonObject colors = object.value("colors").toObject();
    if (themeName.isEmpty() || colors.isEmpty()) return std::nullopt;

    Theme theme;
    theme.name = themeName;
    for (const QString& key : baseKeys()) {
        const QColor color(colors.value(key).toString());
        if (!color.isValid()) return std::nullopt;
        *baseColor(theme, key) = color;
    }
    theme.cornerRadius = qBound(0, object.value("cornerRadius").toInt(3), 12);
    theme.fontSize = qBound(9, object.value("fontSize").toInt(11), 16);
    return theme;
}

ThemeManager& ThemeManager::instance() {
    static ThemeManager manager;
    return manager;
}

void ThemeManager::initialize(QApplication& app, const QString& customDirectory) {
    application = &app;
    directory = customDirectory.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/themes"
        : customDirectory;
    sources.clear();
    setReducedMotion(QSettings().value("Interface/ReducedMotion", false).toBool());
    app.setStyle(new EditorStyle);
    themes = builtInThemes();
    loadCustomThemes();

    const QString saved = QSettings().value("Appearance/Theme", kDefaultThemeName).toString();
    const Theme* theme = find(saved);
    currentTheme = theme ? *theme : themes.front();
    currentPalette = currentTheme.resolve();
    applyCurrent();
}

void ThemeManager::setReducedMotion(bool reduced) {
    reduceMotion = reduced;
    if (!application) return;
    // Popup effects are controlled by the platform rather than QStyle on Windows.
    for (auto effect : {Qt::UI_AnimateMenu, Qt::UI_FadeMenu, Qt::UI_AnimateCombo,
                        Qt::UI_AnimateTooltip, Qt::UI_FadeTooltip}) {
        const auto key = QByteArray("zPlatformEffect") + QByteArray::number(int(effect));
        if (!application->property(key).isValid()) application->setProperty(key, QApplication::isEffectEnabled(effect));
        QApplication::setEffectEnabled(effect, !reduced && application->property(key).toBool());
    }
}

void ThemeManager::loadCustomThemes() {
    const QDir dir(themesDirectory());
    for (const QFileInfo& info : dir.entryInfoList({"*.json"}, QDir::Files, QDir::Name)) {
        QFile file(info.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning() << "Cannot read theme" << info.fileName() << file.errorString();
            continue;
        }
        const auto bytes = file.readAll();
        const auto theme = Theme::fromJson(QJsonDocument::fromJson(bytes).object());
        if (file.error() != QFileDevice::NoError || !theme || find(theme->name)) {
            qWarning() << "Skipping unreadable, invalid or duplicate theme" << info.fileName();
            continue;
        }
        sources.insert(theme->name, {file.fileName(), bytes});
        themes.push_back(*theme);
    }
}

QStringList ThemeManager::themeNames() const {
    QStringList names;
    for (const Theme& theme : themes) names << theme.name;
    return names;
}

const Theme* ThemeManager::find(const QString& name) const {
    for (const Theme& theme : themes) {
        if (theme.name == name) return &theme;
    }
    return nullptr;
}

bool ThemeManager::setCurrent(const QString& name, bool persist) {
    const Theme* theme = find(name);
    if (!theme) return false;
    if (persist) QSettings().setValue("Appearance/Theme", name);
    if (*theme == currentTheme) return true;
    currentTheme = *theme;
    currentPalette = currentTheme.resolve();
    applyCurrent();
    return true;
}

void ThemeManager::preview(const Theme& theme) {
    if (theme == currentTheme) return;
    currentTheme = theme;
    currentPalette = currentTheme.resolve();
    applyCurrent();
}

QString ThemeManager::uniqueName(const QString& base, const QStringList& reserved) const {
    QSet<QString> stems;
    for (const auto& theme : themes) stems.insert(fileStem(theme.name).toCaseFolded());
    for (const auto& name : reserved) stems.insert(fileStem(name).toCaseFolded());
    auto taken = [&](const QString& candidate) {
        const QString stem = fileStem(candidate);
        return stems.contains(stem.toCaseFolded()) || QFileInfo::exists(directory + "/" + stem + ".json");
    };
    QString candidate = base;
    for (int i = 2; taken(candidate); ++i) candidate = QString("%1 %2").arg(base).arg(i);
    return candidate;
}

std::optional<Theme> ThemeManager::readTheme(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = "Could not open the theme file. Check the path and read permissions.";
        return std::nullopt;
    }
    auto theme = Theme::fromJson(QJsonDocument::fromJson(file.readAll()).object());
    if (!theme || file.error() != QFileDevice::NoError) {
        if (error) *error = "This is not a readable Z theme file. Check its contents or choose another file.";
        return std::nullopt;
    }
    return theme;
}

namespace {
QByteArray themeBytes(const Theme& theme) {
    return QJsonDocument(theme.toJson()).toJson(QJsonDocument::Indented);
}

bool createTheme(const QByteArray& json, const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::NewOnly | QIODevice::WriteOnly)) return false;
    if (file.write(json) == json.size() && file.flush()) return true;
    if (!file.remove()) qWarning() << "Cannot remove incomplete theme" << file.errorString();
    return false;
}

bool writeTheme(const QByteArray& json, const QString& path, QString* error) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        if (error) *error = "Could not save the theme. Check disk space or choose a writable folder.";
        return false;
    }
    return true;
}
} // namespace

bool ThemeManager::exportTheme(const Theme& theme, const QString& path, QString* error) const {
    return writeTheme(themeBytes(theme), path, error);
}

bool ThemeManager::applyCustomChanges(const QMap<QString, Theme>& edits, const QSet<QString>& removals, QString* error) {
    if (edits.isEmpty() && removals.isEmpty()) return true;
    auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    if (!QDir().mkpath(directory)) return fail("Cannot create the themes folder. Check write permissions.");

    // Loaded themes can be renamed on disk. Check the original path and bytes before replacing or deleting anything.
    auto unchanged = [](const ThemeSource& source) {
        QFile file(source.path);
        return file.open(QIODevice::ReadOnly) && file.readAll() == source.contents && file.error() == QFileDevice::NoError;
    };
    QMap<QString, QString> paths;
    QSet<QString> occupied;
    for (const auto& theme : themes) occupied.insert(fileStem(theme.name).toCaseFolded());
    for (const auto& name : removals) {
        const auto source = sources.constFind(name);
        if (source == sources.cend() || !unchanged(*source)) {
            return fail(QString("%1 changed or is unavailable. Reload Z to review it before deleting.").arg(name));
        }
    }
    for (auto it = edits.cbegin(); it != edits.cend(); ++it) {
        const auto& name = it.key();
        if (it->builtIn || name.trimmed().isEmpty() || it->name != name || removals.contains(name)) {
            return fail("Only named custom themes can be edited.");
        }
        const auto source = sources.constFind(name);
        if (source != sources.cend()) {
            if (!unchanged(*source)) return fail(QString("%1 changed outside Z. Export your edits before reloading.").arg(name));
            paths.insert(name, source->path);
        } else {
            const auto stem = fileStem(name);
            const auto path = directory + "/" + stem + ".json";
            if (occupied.contains(stem.toCaseFolded()) || QFileInfo::exists(path)) {
                return fail(QString("Another theme or file already uses the name %1.").arg(name));
            }
            occupied.insert(stem.toCaseFolded());
            paths.insert(name, path);
        }
    }

    // Commit files before publishing the new palette list. Preserve original bytes for rollback.
    QMap<QString, ThemeSource> written;
    QSet<QString> deleted;
    const auto rollback = [&](QString reason) {
        bool restored = true;
        for (auto it = written.cbegin(); it != written.cend(); ++it) {
            const auto original = sources.constFind(it.key());
            if (!unchanged(it.value())) restored = false;
            else if (original == sources.cend()) restored &= QFile::remove(it->path);
            else restored &= writeTheme(original->contents, original->path, nullptr);
        }
        for (const auto& name : deleted) {
            const auto& original = sources.value(name);
            restored &= createTheme(original.contents, original.path);
        }
        if (!restored) reason += " Some files could not be restored. Check the themes folder before trying again.";
        return fail(reason);
    };
    for (const auto& theme : edits) {
        const auto path = paths.value(theme.name);
        const auto bytes = themeBytes(theme);
        const auto original = sources.constFind(theme.name);
        const bool saved = original == sources.cend() ? createTheme(bytes, path)
                          : unchanged(*original) && writeTheme(bytes, path, nullptr);
        if (!saved) return rollback(QString("Could not save %1. Check for file changes, free space and write access.").arg(theme.name));
        written.insert(theme.name, {path, bytes});
    }
    for (const auto& name : removals) {
        const auto original = sources.value(name);
        if (!unchanged(original) || !QFile::remove(original.path)) {
            return rollback(QString("Could not delete %1. Check file permissions and try again.").arg(name));
        }
        deleted.insert(name);
    }
    sources.insert(written);
    for (const auto& name : removals) sources.remove(name);
    std::erase_if(themes, [&](const Theme& theme) { return removals.contains(theme.name); });
    for (const auto& theme : edits) {
        const auto match = std::find_if(themes.begin(), themes.end(), [&](const Theme& t) { return t.name == theme.name; });
        if (match == themes.end()) themes.push_back(theme);
        else *match = theme;
    }
    return true;
}

QString ThemeManager::buildStyleSheet() const {
    const ThemePalette& p = currentPalette;
    QString sheet = kStyleSheetTemplate;
    const std::vector<std::pair<QString, QString>> tokens = {
        {"@canvas@", p.canvas.name()}, {"@surface@", p.surface.name()}, {"@raisedHover@", p.raisedHover.name()},
        {"@raised@", p.raised.name()}, {"@lineStrong@", p.lineStrong.name()}, {"@line@", p.line.name()},
        {"@inkMuted@", p.inkMuted.name()}, {"@inkSubtle@", p.inkSubtle.name()}, {"@inkDisabled@", p.inkDisabled.name()},
        {"@ink@", p.ink.name()}, {"@accentHover@", p.accentHover.name()}, {"@accentLight@", p.accentLight.name()},
        {"@accentSelected@", p.accentSelected.name()}, {"@accentInk@", p.accentInk.name()}, {"@accent@", p.accent.name()},
        {"@accentSoft@", p.accentSoft.name()}, {"@accentSoftBorder@", p.accentSoftBorder.name()},
        {"@accentSoftHover@", p.accentSoftHover.name()}, {"@hoverInk@", contrastingInk(p.accentHover).name()},
        {"@error@", luminance(p.canvas) < 0.4 ? "#FF939A" : "#A31925"},
        {"@mute@", "#E8B43C"}, {"@solo@", "#51B858"}, {"@flagInk@", "#141414"},
        {"@r@", QString::number(currentTheme.cornerRadius)}, {"@card@", QString::number(currentTheme.cornerRadius * 2)},
        {"@stroke@", QString::number(UiMetrics::stroke)}, {"@tight@", QString::number(UiMetrics::tight)},
        {"@gap@", QString::number(UiMetrics::gap)}, {"@inset@", QString::number(UiMetrics::inset)},
        {"@icon@", QString::number(UiMetrics::icon)},
        {"@fs@", QString::number(currentTheme.fontSize)}, {"@small@", QString::number(std::max(11, currentTheme.fontSize - 1))},
        {"@heading@", QString::number(currentTheme.fontSize + 1)}, {"@title@", QString::number(currentTheme.fontSize + 7)},
        {"@search@", QString::number(currentTheme.fontSize + 3)},
    };
    for (const auto& [token, value] : tokens) sheet.replace(token, value);
    return sheet;
}

void ThemeManager::applyCurrent() {
    if (!application) return;
    const ThemePalette& p = currentPalette;

    QPalette palette;
    palette.setColor(QPalette::Window, p.canvas);
    palette.setColor(QPalette::WindowText, p.ink);
    palette.setColor(QPalette::Base, p.canvas);
    palette.setColor(QPalette::AlternateBase, p.raised);
    palette.setColor(QPalette::ToolTipBase, p.raised);
    palette.setColor(QPalette::ToolTipText, p.ink);
    palette.setColor(QPalette::Text, p.ink);
    palette.setColor(QPalette::PlaceholderText, p.inkSubtle);
    palette.setColor(QPalette::Mid, p.lineStrong);
    palette.setColor(QPalette::Dark, p.line);
    palette.setColor(QPalette::Button, p.raised);
    palette.setColor(QPalette::ButtonText, p.ink);
    palette.setColor(QPalette::BrightText, p.accentHover);
    palette.setColor(QPalette::Link, p.accent);
    palette.setColor(QPalette::Highlight, p.accent);
    palette.setColor(QPalette::HighlightedText, p.accentInk);
    palette.setColor(QPalette::Disabled, QPalette::Text, p.inkDisabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, p.inkDisabled);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, p.inkDisabled);
    application->setPalette(palette);
    application->setStyleSheet(buildStyleSheet());

    emit themeChanged();
}
