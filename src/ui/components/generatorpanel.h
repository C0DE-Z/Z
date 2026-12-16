#ifndef GENERATORPANEL_H
#define GENERATORPANEL_H

#include <QJsonObject>
#include <QWidget>

#include <string>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFontComboBox;
class QGroupBox;
class QLabel;
class QPlainTextEdit;
class QSpinBox;
class QToolButton;

// Settings of a generated clip in Effect Controls (Premiere's Essential
// Graphics for text; the color of a color matte; the counting leader). Hidden
// for media clips. Emits the whole settings object on every change.
class GeneratorPanel : public QWidget {
    Q_OBJECT
public:
    explicit GeneratorPanel(QWidget* parent = nullptr);
    void setClip(const std::string& generator, const QJsonObject& settings, const QString& clipName);

signals:
    void settingsChanged(const QJsonObject& settings, const QString& what);

private:
    std::string generator;
    QJsonObject current;
    QString shownName;
    bool initialized = false;
    bool updating = false;

    QLabel* title = nullptr;
    QGroupBox* textGroup = nullptr;
    QPlainTextEdit* text = nullptr;
    QFontComboBox* font = nullptr;
    QDoubleSpinBox* size = nullptr;
    QToolButton* bold = nullptr;
    QToolButton* italic = nullptr;
    QToolButton* underline = nullptr;
    QToolButton* color = nullptr;
    QComboBox* align = nullptr;
    QDoubleSpinBox* positionX = nullptr;
    QDoubleSpinBox* positionY = nullptr;
    QDoubleSpinBox* tracking = nullptr;
    QDoubleSpinBox* lineSpacing = nullptr;
    QDoubleSpinBox* strokeWidth = nullptr;
    QToolButton* strokeColor = nullptr;
    QCheckBox* shadow = nullptr;
    QToolButton* shadowColor = nullptr;
    QDoubleSpinBox* shadowOpacity = nullptr;
    QDoubleSpinBox* shadowDistance = nullptr;
    QDoubleSpinBox* shadowSoftness = nullptr;
    QCheckBox* background = nullptr;
    QToolButton* backgroundColor = nullptr;
    QDoubleSpinBox* backgroundOpacity = nullptr;
    QDoubleSpinBox* padding = nullptr;
    QComboBox* animation = nullptr;

    QGroupBox* matteGroup = nullptr;
    QToolButton* matteColor = nullptr;

    QGroupBox* countdownGroup = nullptr;
    QSpinBox* countdownStart = nullptr;
    QToolButton* countdownWipe = nullptr;
    QToolButton* countdownBackground = nullptr;
    QToolButton* countdownDigits = nullptr;

    QGroupBox* shapeGroup = nullptr;
    QComboBox* shapeKind = nullptr;
    QDoubleSpinBox* shapeWidth = nullptr;
    QDoubleSpinBox* shapeHeight = nullptr;
    QDoubleSpinBox* shapeX = nullptr;
    QDoubleSpinBox* shapeY = nullptr;
    QDoubleSpinBox* shapeRadius = nullptr;
    QCheckBox* shapeFill = nullptr;
    QToolButton* shapeFillColor = nullptr;
    QDoubleSpinBox* shapeFillOpacity = nullptr;
    QCheckBox* shapeStroke = nullptr;
    QToolButton* shapeStrokeColor = nullptr;
    QDoubleSpinBox* shapeStrokeWidth = nullptr;

    QLabel* note = nullptr;

    void change(const QString& key, const QJsonValue& value, const QString& what);
    QToolButton* colorButton(const QString& name, const QString& key, const QString& what, const QString& fallback);
    void showColor(QToolButton* button, const QString& hex);
};

#endif // GENERATORPANEL_H
