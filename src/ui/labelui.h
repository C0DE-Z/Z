#ifndef LABELUI_H
#define LABELUI_H

#include "core/labels.h"

#include <QAction>
#include <QColor>
#include <QColorDialog>
#include <QIcon>
#include <QMap>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QString>

#include <optional>
#include <string>

namespace LabelUi {

// `hex` as a colour, or `fallback` when it is empty or invalid.
inline QColor color(const std::string& hex, const char* fallback) {
    const std::string normal = Labels::normalized(hex);
    return QColor(QString::fromStdString(normal.empty() ? std::string(fallback) : normal));
}

// A colour that stays legible as text on the dark panels.
inline QColor readable(const QColor& color) {
    return color.lightness() < 120 ? color.lighter(170) : color;
}

inline QIcon swatch(const QColor& fill, bool dimmed = false, int size = 12) {
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QColor body = fill;
    if (dimmed) body.setAlpha(80);
    painter.setPen(QPen(QColor(0, 0, 0, 160), 1.0));
    painter.setBrush(body);
    painter.drawRoundedRect(QRectF(0.5, 0.5, size - 1.0, size - 1.0), 2.5, 2.5);
    return QIcon(pixmap);
}

// An empty colour means default; "custom" opens the picker.
inline QMap<QAction*, QString> addColorActions(QMenu* menu, const std::string& current,
    const QString& defaultText = QString(), const QColor& defaultColor = QColor()) {
    QMap<QAction*, QString> actions;
    const std::string currentHex = Labels::normalized(current);
    if (!defaultText.isEmpty()) {
        QAction* reset = menu->addAction(swatch(defaultColor), defaultText);
        reset->setCheckable(true);
        reset->setChecked(currentHex.empty());
        actions.insert(reset, QString());
        menu->addSeparator();
    }
    bool palette = currentHex.empty();
    for (const Labels::Label& label : Labels::kPalette) {
        QAction* action = menu->addAction(swatch(QColor(label.hex)), label.name);
        action->setCheckable(true);
        action->setChecked(currentHex == label.hex);
        palette = palette || currentHex == label.hex;
        actions.insert(action, QString::fromLatin1(label.hex));
    }
    menu->addSeparator();
    QAction* custom = palette ? menu->addAction("Custom…")
                              : menu->addAction(swatch(QColor(QString::fromStdString(currentHex))), "Custom…");
    custom->setCheckable(!palette);
    custom->setChecked(!palette);
    actions.insert(custom, QStringLiteral("custom"));
    return actions;
}

// Empty means default. Cancellation returns nullopt.
inline std::optional<std::string> resolve(QWidget* parent, QAction* chosen, const QMap<QAction*, QString>& actions,
    const std::string& current, const QString& title) {
    if (!chosen || !actions.contains(chosen)) return std::nullopt;
    const QString value = actions.value(chosen);
    if (value != QStringLiteral("custom")) return value.toStdString();
    const std::string currentHex = Labels::normalized(current);
    const QColor initial = currentHex.empty() ? QColor(Qt::white) : QColor(QString::fromStdString(currentHex));
    const QColor picked = QColorDialog::getColor(initial, parent, title);
    if (!picked.isValid()) return std::nullopt;
    return Labels::normalized(picked.name().toStdString());
}

} // namespace LabelUi

#endif // LABELUI_H
