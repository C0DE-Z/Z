#include "ui/components/generatorpanel.h"
#include "ui/editorcontrols.h"

#include "engine/generators.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace {

QDoubleSpinBox* spin(QWidget* parent, const QString& name, double low, double high, double step, int decimals, const QString& suffix) {
    auto* box = new FocusWheel<QDoubleSpinBox>(parent);
    box->setObjectName(name);
    box->setRange(low, high);
    box->setSingleStep(step);
    box->setDecimals(decimals);
    box->setSuffix(suffix);
    box->setKeyboardTracking(false);
    // rows of two or three must fit a narrow effect controls dock
    box->setMinimumWidth(46);
    return box;
}

} // namespace

GeneratorPanel::GeneratorPanel(QWidget* parent) : QWidget(parent) {
    setObjectName("generatorPanel");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 6);
    layout->setSpacing(4);
    title = new QLabel(this);
    title->setProperty("zRole", "section");
    layout->addWidget(title);

    // text (essential graphics)
    textGroup = new QGroupBox("Text", this);
    auto* textForm = new QFormLayout(textGroup);
    textForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    text = new QPlainTextEdit(textGroup);
    text->setObjectName("generatorText");
    text->setMaximumHeight(72);
    textForm->addRow(text);
    connect(text, &QPlainTextEdit::textChanged, this, [this] { change("text", text->toPlainText(), "Edit text"); });
    font = new FocusWheel<QFontComboBox>(textGroup);
    font->setObjectName("generatorFont");
    // narrow docks: the font list must not force a horizontal scroll bar
    font->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    font->setMinimumContentsLength(8);
    font->setMinimumWidth(60);
    connect(font, &QFontComboBox::currentFontChanged, this, [this](const QFont& f) { change("font", f.family(), "Font"); });
    textForm->addRow("Font", font);
    size = spin(textGroup, "generatorSize", 4, 1000, 2, 0, " px");
    size->setToolTip("Font size in pixels of a 1080-line frame.");
    connect(size, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("size", v, "Font size"); });
    const auto styleButton = [this](const QString& name, const QString& glyph, const QString& tip, void (QFont::*apply)(bool)) {
        auto* button = new QToolButton(this);
        button->setObjectName(name);
        button->setText(glyph);
        button->setToolTip(tip);
        button->setCheckable(true);
        button->setFixedSize(26, 22);
        button->setProperty("zRole", "icon");
        QFont glyphFont = button->font();
        (glyphFont.*apply)(true);
        button->setFont(glyphFont);
        return button;
    };
    bold = styleButton("generatorBold", "B", "Bold", &QFont::setBold);
    italic = styleButton("generatorItalic", "I", "Italic", &QFont::setItalic);
    underline = styleButton("generatorUnderline", "U", "Underline", &QFont::setUnderline);
    connect(bold, &QToolButton::toggled, this, [this](bool on) { change("bold", on, "Bold"); });
    connect(italic, &QToolButton::toggled, this, [this](bool on) { change("italic", on, "Italic"); });
    connect(underline, &QToolButton::toggled, this, [this](bool on) { change("underline", on, "Underline"); });
    auto* styleRow = new QHBoxLayout();
    styleRow->addWidget(bold);
    styleRow->addWidget(italic);
    styleRow->addWidget(underline);
    styleRow->addStretch();
    auto* sizeRow = new QHBoxLayout();
    sizeRow->addWidget(size, 1);
    sizeRow->addLayout(styleRow);
    textForm->addRow("Size", sizeRow);
    color = colorButton("generatorColor", "color", "Text color", "#FFFFFF");
    align = new FocusWheel<QComboBox>(textGroup);
    align->setObjectName("generatorAlign");
    align->addItem("Left", "left");
    align->addItem("Center", "center");
    align->addItem("Right", "right");
    connect(align, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
        change("align", align->itemData(i).toString(), "Alignment");
    });
    auto* colorRow = new QHBoxLayout();
    colorRow->addWidget(color);
    colorRow->addWidget(align, 1);
    textForm->addRow("Fill / Align", colorRow);
    positionX = spin(textGroup, "generatorX", -100, 200, 1, 1, " %");
    positionY = spin(textGroup, "generatorY", -100, 200, 1, 1, " %");
    connect(positionX, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("x", v / 100.0, "Text position"); });
    connect(positionY, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("y", v / 100.0, "Text position"); });
    auto* positionRow = new QHBoxLayout();
    positionRow->addWidget(positionX);
    positionRow->addWidget(positionY);
    textForm->addRow("Position", positionRow);
    tracking = spin(textGroup, "generatorTracking", -50, 200, 1, 0, " px");
    connect(tracking, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("tracking", v, "Tracking"); });
    textForm->addRow("Tracking", tracking);
    lineSpacing = spin(textGroup, "generatorLineSpacing", 0.5, 4, 0.05, 2, "x");
    connect(lineSpacing, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("lineSpacing", v, "Line spacing"); });
    textForm->addRow("Line spacing", lineSpacing);
    strokeWidth = spin(textGroup, "generatorStrokeWidth", 0, 100, 1, 0, " px");
    connect(strokeWidth, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("strokeWidth", v, "Stroke"); });
    strokeColor = colorButton("generatorStrokeColor", "strokeColor", "Stroke color", "#000000");
    auto* strokeRow = new QHBoxLayout();
    strokeRow->addWidget(strokeWidth, 1);
    strokeRow->addWidget(strokeColor);
    textForm->addRow("Stroke", strokeRow);
    shadow = new QCheckBox("Shadow", textGroup);
    shadow->setObjectName("generatorShadow");
    connect(shadow, &QCheckBox::toggled, this, [this](bool on) { change("shadow", on, "Shadow"); });
    shadowColor = colorButton("generatorShadowColor", "shadowColor", "Shadow color", "#000000");
    auto* shadowRow = new QHBoxLayout();
    shadowRow->addWidget(shadow);
    shadowRow->addWidget(shadowColor);
    textForm->addRow(shadowRow);
    shadowOpacity = spin(textGroup, "generatorShadowOpacity", 0, 100, 5, 0, " %");
    shadowDistance = spin(textGroup, "generatorShadowDistance", 0, 200, 1, 0, " px");
    shadowSoftness = spin(textGroup, "generatorShadowSoftness", 0, 100, 1, 0, " px");
    connect(shadowOpacity, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("shadowOpacity", v / 100.0, "Shadow"); });
    connect(shadowDistance, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("shadowDistance", v, "Shadow"); });
    connect(shadowSoftness, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("shadowSoftness", v, "Shadow"); });
    auto* shadowDetails = new QHBoxLayout();
    shadowDetails->addWidget(shadowOpacity);
    shadowDetails->addWidget(shadowDistance);
    shadowDetails->addWidget(shadowSoftness);
    shadowOpacity->setToolTip("Shadow opacity");
    shadowDistance->setToolTip("How far the shadow sits from the text");
    shadowSoftness->setToolTip("Shadow blur");
    textForm->addRow("Opacity / Offset / Blur", shadowDetails);
    background = new QCheckBox("Background box", textGroup);
    background->setObjectName("generatorBackground");
    connect(background, &QCheckBox::toggled, this, [this](bool on) { change("background", on, "Background"); });
    backgroundColor = colorButton("generatorBackgroundColor", "backgroundColor", "Background color", "#000000");
    auto* backgroundRow = new QHBoxLayout();
    backgroundRow->addWidget(background);
    backgroundRow->addWidget(backgroundColor);
    textForm->addRow(backgroundRow);
    backgroundOpacity = spin(textGroup, "generatorBackgroundOpacity", 0, 100, 5, 0, " %");
    padding = spin(textGroup, "generatorPadding", 0, 400, 2, 0, " px");
    connect(backgroundOpacity, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("backgroundOpacity", v / 100.0, "Background"); });
    connect(padding, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("padding", v, "Background"); });
    auto* backgroundDetails = new QHBoxLayout();
    backgroundDetails->addWidget(backgroundOpacity);
    backgroundDetails->addWidget(padding);
    textForm->addRow("Opacity / Padding", backgroundDetails);
    animation = new FocusWheel<QComboBox>(textGroup);
    animation->setObjectName("generatorAnimation");
    animation->addItem("Still", "none");
    animation->addItem("Roll (credits, bottom to top)", "roll");
    animation->addItem("Crawl (ticker, right to left)", "crawl");
    connect(animation, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
        change("animation", animation->itemData(i).toString(), "Roll / Crawl");
    });
    textForm->addRow("Motion", animation);
    layout->addWidget(textGroup);

    matteGroup = new QGroupBox("Color Matte", this);
    auto* matteForm = new QFormLayout(matteGroup);
    matteColor = colorButton("generatorMatteColor", "color", "Matte color", "#000000");
    matteForm->addRow("Color", matteColor);
    layout->addWidget(matteGroup);

    countdownGroup = new QGroupBox("Counting Leader", this);
    auto* countdownForm = new QFormLayout(countdownGroup);
    countdownStart = new FocusWheel<QSpinBox>(countdownGroup);
    countdownStart->setObjectName("generatorCountdownStart");
    countdownStart->setRange(2, 30);
    connect(countdownStart, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) { change("start", v, "Countdown"); });
    countdownForm->addRow("Count from", countdownStart);
    countdownWipe = colorButton("generatorCountdownWipe", "wipeColor", "Wipe color", "#6E6E6E");
    countdownBackground = colorButton("generatorCountdownBackground", "backgroundColor", "Background color", "#3C3C3C");
    countdownDigits = colorButton("generatorCountdownDigits", "digitColor", "Digit color", "#EBEBEB");
    auto* countdownColors = new QHBoxLayout();
    countdownColors->addWidget(countdownWipe);
    countdownColors->addWidget(countdownBackground);
    countdownColors->addWidget(countdownDigits);
    countdownForm->addRow("Wipe / Back / Digits", countdownColors);
    layout->addWidget(countdownGroup);

    // shape (essential graphics)
    shapeGroup = new QGroupBox("Shape", this);
    auto* shapeForm = new QFormLayout(shapeGroup);
    shapeForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    shapeKind = new FocusWheel<QComboBox>(shapeGroup);
    shapeKind->setObjectName("generatorShapeKind");
    shapeKind->addItem("Rectangle", "rectangle");
    shapeKind->addItem("Rounded Rectangle", "rounded");
    shapeKind->addItem("Ellipse", "ellipse");
    connect(shapeKind, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
        change("shape", shapeKind->itemData(i).toString(), "Shape");
        shapeRadius->setEnabled(shapeKind->itemData(i).toString() == "rounded");
    });
    shapeForm->addRow("Shape", shapeKind);
    shapeWidth = spin(shapeGroup, "generatorShapeWidth", 0, 400, 1, 1, " %");
    shapeHeight = spin(shapeGroup, "generatorShapeHeight", 0, 400, 1, 1, " %");
    shapeWidth->setToolTip("Width as a percentage of the frame width.");
    shapeHeight->setToolTip("Height as a percentage of the frame height.");
    connect(shapeWidth, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("width", v / 100.0, "Shape size"); });
    connect(shapeHeight, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("height", v / 100.0, "Shape size"); });
    auto* shapeSizeRow = new QHBoxLayout();
    shapeSizeRow->addWidget(shapeWidth);
    shapeSizeRow->addWidget(shapeHeight);
    shapeForm->addRow("Size W / H", shapeSizeRow);
    shapeX = spin(shapeGroup, "generatorShapeX", -100, 200, 1, 1, " %");
    shapeY = spin(shapeGroup, "generatorShapeY", -100, 200, 1, 1, " %");
    connect(shapeX, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("x", v / 100.0, "Shape position"); });
    connect(shapeY, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("y", v / 100.0, "Shape position"); });
    auto* shapePositionRow = new QHBoxLayout();
    shapePositionRow->addWidget(shapeX);
    shapePositionRow->addWidget(shapeY);
    shapeForm->addRow("Centre X / Y", shapePositionRow);
    shapeRadius = spin(shapeGroup, "generatorShapeRadius", 0, 2000, 2, 0, " px");
    shapeRadius->setToolTip("Corner radius in pixels of a 1080-line frame.");
    connect(shapeRadius, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("radius", v, "Corner radius"); });
    shapeForm->addRow("Corner radius", shapeRadius);
    shapeFill = new QCheckBox("Fill", shapeGroup);
    shapeFill->setObjectName("generatorShapeFill");
    connect(shapeFill, &QCheckBox::toggled, this, [this](bool on) { change("fill", on, "Fill"); });
    shapeFillColor = colorButton("generatorShapeFillColor", "fillColor", "Fill color", "#E04A8A");
    shapeFillOpacity = spin(shapeGroup, "generatorShapeFillOpacity", 0, 100, 5, 0, " %");
    connect(shapeFillOpacity, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("fillOpacity", v / 100.0, "Fill"); });
    auto* shapeFillRow = new QHBoxLayout();
    shapeFillRow->addWidget(shapeFill);
    shapeFillRow->addWidget(shapeFillColor);
    shapeFillRow->addWidget(shapeFillOpacity);
    shapeForm->addRow(shapeFillRow);
    shapeStroke = new QCheckBox("Stroke", shapeGroup);
    shapeStroke->setObjectName("generatorShapeStroke");
    connect(shapeStroke, &QCheckBox::toggled, this, [this](bool on) { change("stroke", on, "Stroke"); });
    shapeStrokeColor = colorButton("generatorShapeStrokeColor", "strokeColor", "Stroke color", "#FFFFFF");
    shapeStrokeWidth = spin(shapeGroup, "generatorShapeStrokeWidth", 0, 400, 1, 0, " px");
    connect(shapeStrokeWidth, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) { change("strokeWidth", v, "Stroke"); });
    auto* shapeStrokeRow = new QHBoxLayout();
    shapeStrokeRow->addWidget(shapeStroke);
    shapeStrokeRow->addWidget(shapeStrokeColor);
    shapeStrokeRow->addWidget(shapeStrokeWidth);
    shapeForm->addRow(shapeStrokeRow);
    layout->addWidget(shapeGroup);

    note = new QLabel(this);
    note->setWordWrap(true);
    note->setProperty("zRole", "hint");
    layout->addWidget(note);
    openSpatial = new QPushButton("Open in Spatial FX", this);
    openSpatial->setObjectName("openSpatial");
    openSpatial->setProperty("zRole", "secondary");
    openSpatial->setToolTip("Switches to the Spatial FX workspace, with the 3D viewport and the scene");
    layout->addWidget(openSpatial);
    connect(openSpatial, &QPushButton::clicked, this, &GeneratorPanel::spatialRequested);
    setClip(std::string(), {}, QString());
}

QToolButton* GeneratorPanel::colorButton(const QString& name, const QString& key, const QString& what, const QString& fallback) {
    auto* button = new QToolButton(this);
    button->setObjectName(name);
    button->setToolTip(what);
    button->setFixedSize(34, 22);
    button->setProperty("zRole", "icon");
    button->setProperty("colorKey", key);
    button->setProperty("colorFallback", fallback);
    connect(button, &QToolButton::clicked, this, [this, button, key, what, fallback] {
        const QColor chosen = QColorDialog::getColor(QColor(current.value(key).toString(fallback)), this, what);
        if (!chosen.isValid()) return;
        showColor(button, chosen.name());
        change(key, chosen.name(), what);
    });
    return button;
}

void GeneratorPanel::showColor(QToolButton* button, const QString& hex) {
    QPixmap swatch(26, 14);
    swatch.fill(QColor(hex));
    {
        QPainter painter(&swatch);
        painter.setPen(QColor(0, 0, 0, 160));
        painter.drawRect(swatch.rect().adjusted(0, 0, -1, -1));
    }
    button->setIcon(QIcon(swatch));
    button->setIconSize(swatch.size());
}

void GeneratorPanel::change(const QString& key, const QJsonValue& value, const QString& what) {
    if (updating || generator.empty()) return;
    if (current.value(key) == value) return;
    current[key] = value;
    emit settingsChanged(current, what);
}

void GeneratorPanel::setClip(const std::string& id, const QJsonObject& settings, const QString& clipName) {
    // refreshed on every preview frame: nothing to do when nothing changed
    if (initialized && id == generator && settings == current && clipName == shownName) return;
    initialized = true;
    updating = true;
    generator = id;
    current = settings;
    shownName = clipName;
    const bool any = Generators::isGenerator(id);
    setVisible(any);
    const QString kind = Generators::displayName(id);
    title->setText(!any ? QString() : clipName.startsWith(kind) ? clipName : QString("%1: %2").arg(kind, clipName));
    textGroup->setVisible(id == Generators::kText);
    matteGroup->setVisible(id == Generators::kColor);
    countdownGroup->setVisible(id == Generators::kCountdown);
    shapeGroup->setVisible(id == Generators::kShape);
    openSpatial->setVisible(id == Generators::kSpatial);
    note->setVisible(id == Generators::kAdjustment || id == Generators::kBars);
    note->setText(id == Generators::kAdjustment
        ? QString("Effects applied to this layer change every track below it. Its Opacity and blend mode set how much.")
        : QString("SMPTE-style 75% color bars."));
    const auto hex = [&](const char* key, const char* fallback) { return settings.value(key).toString(fallback); };
    if (id == Generators::kText) {
        if (text->toPlainText() != settings.value("text").toString()) text->setPlainText(settings.value("text").toString());
        font->setCurrentFont(QFont(settings.value("font").toString("Arial")));
        size->setValue(settings.value("size").toDouble(96));
        bold->setChecked(settings.value("bold").toBool(true));
        italic->setChecked(settings.value("italic").toBool(false));
        underline->setChecked(settings.value("underline").toBool(false));
        showColor(color, hex("color", "#FFFFFF"));
        align->setCurrentIndex(std::max(0, align->findData(settings.value("align").toString("center"))));
        positionX->setValue(settings.value("x").toDouble(0.5) * 100.0);
        positionY->setValue(settings.value("y").toDouble(0.5) * 100.0);
        tracking->setValue(settings.value("tracking").toDouble(0));
        lineSpacing->setValue(settings.value("lineSpacing").toDouble(1.0));
        strokeWidth->setValue(settings.value("strokeWidth").toDouble(0));
        showColor(strokeColor, hex("strokeColor", "#000000"));
        shadow->setChecked(settings.value("shadow").toBool(false));
        showColor(shadowColor, hex("shadowColor", "#000000"));
        shadowOpacity->setValue(settings.value("shadowOpacity").toDouble(0.75) * 100.0);
        shadowDistance->setValue(settings.value("shadowDistance").toDouble(6));
        shadowSoftness->setValue(settings.value("shadowSoftness").toDouble(6));
        background->setChecked(settings.value("background").toBool(false));
        showColor(backgroundColor, hex("backgroundColor", "#000000"));
        backgroundOpacity->setValue(settings.value("backgroundOpacity").toDouble(0.6) * 100.0);
        padding->setValue(settings.value("padding").toDouble(24));
        animation->setCurrentIndex(std::max(0, animation->findData(settings.value("animation").toString("none"))));
    } else if (id == Generators::kColor) {
        showColor(matteColor, hex("color", "#000000"));
    } else if (id == Generators::kCountdown) {
        countdownStart->setValue(settings.value("start").toInt(8));
        showColor(countdownWipe, hex("wipeColor", "#6E6E6E"));
        showColor(countdownBackground, hex("backgroundColor", "#3C3C3C"));
        showColor(countdownDigits, hex("digitColor", "#EBEBEB"));
    } else if (id == Generators::kShape) {
        const QString kind = settings.value("shape").toString("rectangle");
        shapeKind->setCurrentIndex(std::max(0, shapeKind->findData(kind)));
        shapeWidth->setValue(settings.value("width").toDouble(0.4) * 100.0);
        shapeHeight->setValue(settings.value("height").toDouble(0.2) * 100.0);
        shapeX->setValue(settings.value("x").toDouble(0.5) * 100.0);
        shapeY->setValue(settings.value("y").toDouble(0.5) * 100.0);
        shapeRadius->setValue(settings.value("radius").toDouble(40));
        shapeRadius->setEnabled(kind == "rounded");
        shapeFill->setChecked(settings.value("fill").toBool(true));
        showColor(shapeFillColor, hex("fillColor", "#E04A8A"));
        shapeFillOpacity->setValue(settings.value("fillOpacity").toDouble(1.0) * 100.0);
        shapeStroke->setChecked(settings.value("stroke").toBool(false));
        showColor(shapeStrokeColor, hex("strokeColor", "#FFFFFF"));
        shapeStrokeWidth->setValue(settings.value("strokeWidth").toDouble(8));
    }
    updating = false;
}
