#include "inspector.h"
#include "ui/editorcontrols.h"
#include "ui/vector_icons.h"
#include <QLabel>
#include <QSlider>
#include <QCheckBox>
#include <QPushButton>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QStyle>
#include <QPainter>
#include <QMouseEvent>
#include <QColor>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QComboBox>
#include <QStandardItemModel>
#include <QRegularExpression>
#include <QScrollBar>
#include <QStylePainter>
#include <algorithm>
#include <cmath>
#include "ui/thememanager.h"

namespace {
class ParameterName final : public QPushButton {
public:
    explicit ParameterName(const QString& name, QWidget* parent) : QPushButton(name, parent) {
        setProperty("zRole", "parameter");
        setAccessibleName("Edit " + name + " in timeline");
        setToolTip(name + "\nSelect this parameter for timeline keyframe editing");
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setFlat(true);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text = fontMetrics().elidedText(text(), Qt::ElideRight, width() - 8);
        option.text.replace('&', "&&");
        QStylePainter painter(this);
        painter.drawControl(QStyle::CE_PushButton, option);
    }
};

// Some plug-ins describe enumerations in their labels. Only offer named
// choices for an exhaustive sequence; keep the numeric control for legacy
// values, fractional animation and plug-ins with free-form labels.
QStringList namedValues(const ShaderParameter& param, QString& label) {
    if (param.isBool || param.minVal != 0 || param.maxVal < 1 || param.maxVal > 64 || !label.endsWith(')')) return {};
    const auto start = label.lastIndexOf(" (0");
    if (start <= 0) return {};
    static const QRegularExpression entry(R"((\d+)(?:=|\s+)([^()]+?)(?=\s+\d+(?:=|\s+)|$))");
    const auto options = label.mid(start + 2, label.size() - start - 3);
    QStringList names;
    qsizetype next = 0;
    auto matches = entry.globalMatch(options);
    while (matches.hasNext()) {
        const auto match = matches.next();
        if (match.capturedStart() != next || match.captured(1).toInt() != names.size()) return {};
        names << match.captured(2).trimmed();
        next = match.capturedEnd() + 1;
    }
    if (next != options.size() + 1 || names.size() != param.maxVal + 1) return {};
    label.truncate(start);
    return names;
}

class CurvePreviewWidget : public QWidget {
public:
    CurvePreviewWidget(ShaderParameter param,
                       double playheadTime,
                       QWidget* parent = nullptr)
        : QWidget(parent), m_param(std::move(param)), m_playheadTime(playheadTime) {
        setMinimumHeight(44);
        setCursor(Qt::PointingHandCursor);
        setToolTip("Click to add keyframe at playhead | Right-click to remove keyframe");
    }

    void setParam(const ShaderParameter& param) {
        m_param = param;
        update();
    }

    void setPlayheadTime(double time) {
        m_playheadTime = time;
        update();
    }

    std::function<void()> onAddKeyframe;
    std::function<void()> onRemoveKeyframe;

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && onAddKeyframe) {
            onAddKeyframe();
            return;
        }
        if (event->button() == Qt::RightButton && onRemoveKeyframe) {
            onRemoveKeyframe();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void paintEvent(QPaintEvent* event) override {
        Q_UNUSED(event);

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const auto& colors = ThemeManager::instance().palette();
        p.fillRect(rect(), colors.canvas);
        p.setPen(colors.line);
        p.drawRect(rect().adjusted(0, 0, -1, -1));

        const auto& keyframes = m_param.curve.getKeyframes();
        if (!keyframes.empty()) {
            double minTime = keyframes.front().time;
            double maxTime = keyframes.back().time;
            double timeSpan = std::max(1.0, maxTime - minTime);
            double valueSpan = std::max(0.0001, m_param.maxVal - m_param.minVal);

            auto toPoint = [&](double time, double value) {
                double tn = (time - minTime) / timeSpan;
                double vn = (value - m_param.minVal) / valueSpan;
                int x = 8 + static_cast<int>(tn * (width() - 16));
                int y = height() - 8 - static_cast<int>(vn * (height() - 16));
                return QPoint(x, y);
            };

            p.setPen(QPen(colors.accent, 1.5));
            QPoint prev;
            bool havePrev = false;
            for (const auto& kf : keyframes) {
                QPoint pt = toPoint(kf.time, kf.value);
                if (havePrev) p.drawLine(prev, pt);
                prev = pt;
                havePrev = true;
            }

            p.setBrush(colors.accentLight);
            p.setPen(Qt::NoPen);
            for (const auto& kf : keyframes) {
                QPoint pt = toPoint(kf.time, kf.value);
                p.drawEllipse(pt, 4, 4);
            }

            int x = 8 + static_cast<int>(((m_playheadTime - minTime) / timeSpan) * (width() - 16));
            p.setPen(QPen(colors.accentSelected, 1.5, Qt::DashLine));
            p.drawLine(x, 2, x, height() - 2);
        }
    }

private:
    ShaderParameter m_param;
    double m_playheadTime = 0.0;
};

class ParameterEditor final : public FocusWheel<QDoubleSpinBox> {
public:
    ParameterEditor(double minimum, double maximum, double defaultValue, double initial, QWidget* parent)
        : FocusWheel<QDoubleSpinBox>(parent), resetValue(defaultValue) {
        setDecimals(5);
        setRange(minimum, maximum);
        setButtonSymbols(QAbstractSpinBox::NoButtons);
        setValue(initial);
        setMinimumWidth(74);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFocusPolicy(Qt::StrongFocus);
        setAlignment(Qt::AlignRight);
        setKeyboardTracking(false);
        setSingleStep(std::max(0.00001, (maximum - minimum) * 0.005));
        setToolTip("Drag to adjust · Shift for precision · Double-click to type · Right-click to reset");
        lineEdit()->setCursor(Qt::SizeHorCursor);
        lineEdit()->installEventFilter(this);
    }

    std::function<void()> onEditingStarted;

protected:
    QString textFromValue(double value) const override {
        if (!prefix().isEmpty() && value == std::round(value)) return locale().toString(value, 'f', 0);
        QString text = QDoubleSpinBox::textFromValue(value);
        const auto decimal = text.indexOf(locale().decimalPoint());
        while (decimal >= 0 && text.size() > decimal + 3 && text.endsWith(locale().zeroDigit())) text.chop(1);
        return text;
    }

    bool eventFilter(QObject* object, QEvent* event) override {
        if (object != lineEdit()) return QDoubleSpinBox::eventFilter(object, event);
        switch (event->type()) {
        case QEvent::MouseButtonPress: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::RightButton) {
                if (onEditingStarted) onEditingStarted();
                setValue(resetValue);
                return true;
            }
            if (mouse->button() != Qt::LeftButton) break;
            setFocus(Qt::MouseFocusReason);
            startX = mouse->globalPosition().x();
            startValue = value();
            dragging = true;
            adjusted = false;
            return true;
        }
        case QEvent::MouseMove: {
            if (!dragging) break;
            const auto* mouse = static_cast<QMouseEvent*>(event);
            const double dx = mouse->globalPosition().x() - startX;
            if (std::abs(dx) < 2 && !adjusted) return true;
            if (!adjusted && onEditingStarted) onEditingStarted();
            adjusted = true;
            setValue(startValue + dx * singleStep() * (mouse->modifiers() & Qt::ShiftModifier ? 0.1 : 1.0));
            return true;
        }
        case QEvent::MouseButtonRelease:
            if (!dragging) break;
            dragging = false;
            if (!adjusted) selectAll();
            return true;
        case QEvent::MouseButtonDblClick:
            dragging = false;
            setFocus(Qt::MouseFocusReason);
            selectAll();
            return true;
        case QEvent::ContextMenu:
            return true;
        default:
            break;
        }
        return QDoubleSpinBox::eventFilter(object, event);
    }

    void focusInEvent(QFocusEvent* event) override {
        if (onEditingStarted) onEditingStarted();
        QDoubleSpinBox::focusInEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Escape) {
            lineEdit()->setText(prefix() + textFromValue(value()));
            selectAll();
            event->accept();
            return;
        }
        QDoubleSpinBox::keyPressEvent(event);
    }

private:
    double resetValue;
    bool dragging = false;
    bool adjusted = false;
    double startX = 0;
    double startValue = 0;
};
}

Inspector::Inspector(QWidget* parent) : QWidget(parent) {
    mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);

    scrollArea = new QScrollArea(this);
    scrollArea->setObjectName("inspectorScroll");
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollWidget = new QWidget(scrollArea);
    scrollLayout = new QVBoxLayout(scrollWidget);
    scrollLayout->setAlignment(Qt::AlignTop);
    scrollLayout->setContentsMargins(0, 0, 0, 0);
    scrollLayout->setSpacing(UiMetrics::gap);
    scrollArea->setWidget(scrollWidget);
    mainLayout->addWidget(scrollArea);

    clearInspector();
}

void Inspector::resetContents() {
    activeEffectId.clear();
    effectTitle.clear();
    currentParameters.clear();
    timeUpdateCallbacks.clear();
    while (auto* item = scrollLayout->takeAt(0)) {
        if (auto* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    scrollArea->verticalScrollBar()->setValue(0);
}

void Inspector::clearInspector() {
    if (activeEffectId.isEmpty() && scrollLayout->count()) return;
    resetContents();
    QWidget* emptyWidget = new QWidget(this);
    QVBoxLayout* emptyLayout = new QVBoxLayout(emptyWidget);
    emptyLayout->setContentsMargins(12, 20, 12, 12);
    emptyLayout->setSpacing(8);
    emptyLayout->setAlignment(Qt::AlignCenter);

    QLabel* noSelLabel = new QLabel("No effect selected", emptyWidget);
    noSelLabel->setAlignment(Qt::AlignCenter);
    noSelLabel->setProperty("zRole", "heading");
    emptyLayout->addWidget(noSelLabel);

    QLabel* hintLabel = new QLabel("Select a video clip, then add an effect or choose one you've already applied.", emptyWidget);
    hintLabel->setAlignment(Qt::AlignCenter);
    hintLabel->setWordWrap(true);
    hintLabel->setProperty("zRole", "hint");
    emptyLayout->addWidget(hintLabel);
    auto* add = new QPushButton("Browse effects", emptyWidget);
    connect(add, &QPushButton::clicked, this, &Inspector::browseRequested);
    emptyLayout->addWidget(add);
    auto* active = new QPushButton("Active effects", emptyWidget);
    connect(active, &QPushButton::clicked, this, &Inspector::stackRequested);
    emptyLayout->addWidget(active);

    scrollLayout->addWidget(emptyWidget);
}

int Inspector::keyIndexAt(const AnimationCurve& curve, double time) {
    const auto& keys = curve.getKeyframes();
    if (keys.empty() || !std::isfinite(time)) return -1;
    auto nearest = std::lower_bound(keys.begin(), keys.end(), time,
        [](const Keyframe& key, double t) { return key.time < t; });
    if (nearest == keys.end() || (nearest != keys.begin() && time - (nearest - 1)->time < nearest->time - time)) {
        --nearest;
    }
    return std::abs(nearest->time - time) < 0.001 ? static_cast<int>(nearest - keys.begin()) : -1;
}

void Inspector::setCurrentTime(double currentTime) {
    currentPlayheadTime = currentTime;
    for (auto& update : timeUpdateCallbacks) update(currentTime, false);
}

void Inspector::updateParameterValue(const QString& paramName, double value) {
    for (auto& p : currentParameters) {
        if (QString::fromStdString(p.name) == paramName) {
            p.currentVal = value;
            p.curve.setDefaultValue(value);
            break;
        }
    }
    for (auto& update : timeUpdateCallbacks) update(currentPlayheadTime, true);
}

void Inspector::syncParameters(const std::vector<ShaderParameter>& parameters) {
    if (!hasEffect()) return;
    const bool sameLayout = parameters.size() == currentParameters.size() &&
        std::equal(parameters.begin(), parameters.end(), currentParameters.begin(), [](const auto& a, const auto& b) {
            return a.name == b.name && a.label == b.label && a.isBool == b.isBool &&
                   a.minVal == b.minVal && a.maxVal == b.maxVal && a.defaultVal == b.defaultVal;
        });
    if (!sameLayout) {
        const QString key = activeEffectId;
        const QString title = effectTitle;
        loadEffect(key, parameters, currentPlayheadTime, title);
        return;
    }
    currentParameters = parameters;
    for (auto& update : timeUpdateCallbacks) update(currentPlayheadTime, true);
}

void Inspector::loadEffect(const QString& effectId, const std::vector<ShaderParameter>& parameters, double currentTime,
                           const QString& displayName) {
    resetContents();
    activeEffectId = effectId;
    effectTitle = displayName.isEmpty() ? effectId : displayName;
    currentParameters = parameters;
    currentPlayheadTime = currentTime;

    auto* header = new QFrame(scrollWidget);
    header->setObjectName("inspectedEffectHeader");
    auto* headerLayout = new QVBoxLayout(header);
    headerLayout->setContentsMargins(UiMetrics::gap, UiMetrics::gap, UiMetrics::gap, UiMetrics::inset);
    headerLayout->setSpacing(UiMetrics::gap);
    auto* title = new ElidedLabel(effectTitle, header);
    title->setObjectName("inspectedEffectTitle");
    title->setProperty("zRole", "heading");
    headerLayout->addWidget(title);

    auto* actions = new QHBoxLayout;
    actions->setSpacing(UiMetrics::tight);
    auto* stackButton = new QPushButton("Active effects", header);
    stackButton->setProperty("zRole", "compact");
    stackButton->setToolTip("Show the effect stack and choose masks");
    connect(stackButton, &QPushButton::clicked, this, &Inspector::stackRequested);
    actions->addWidget(stackButton, 1);
    auto* removeButton = new QPushButton("Remove", header);
    removeButton->setObjectName("removeInspectedEffect");
    removeButton->setProperty("zRole", "compact");
    removeButton->setToolTip("Remove " + effectTitle + " from this stack");
    connect(removeButton, &QPushButton::clicked, this, [this, effectId] { emit removeEffectRequested(effectId); });
    actions->addWidget(removeButton);
    headerLayout->addLayout(actions);
    scrollLayout->addWidget(header);

    for (size_t pIdx = 0; pIdx < currentParameters.size(); ++pIdx) {
        const auto& param = currentParameters[pIdx];
        auto* rowWidget = new QWidget(scrollWidget);
        auto* column = new QVBoxLayout(rowWidget);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(2);
        auto* rowLayout = new QHBoxLayout;
        rowLayout->setSpacing(UiMetrics::gap);
        const auto paramName = QString::fromStdString(param.name);
        auto display = param.label.empty() ? paramName : QString::fromStdString(param.label);
        const auto choices = namedValues(param, display);
        auto* labelButton = new ParameterName(display, rowWidget);
        connect(labelButton, &QPushButton::clicked, this, [this, effectId, paramName] {
            emit parameterSelected(effectId, paramName);
        });
        column->addWidget(labelButton);
        column->addLayout(rowLayout);

        double currentVal = param.curve.evaluate(currentTime);

        QWidget* inputWidget = nullptr;
        QLabel* valLabel = nullptr;
        std::function<void(double)> syncCompanion;

        if (param.isBool) {
            QCheckBox* checkBox = new QCheckBox(this);
            checkBox->setChecked(currentVal > 0.5);
            inputWidget = checkBox;
            rowLayout->addWidget(checkBox, 3);
            valLabel = new QLabel(checkBox->isChecked() ? "ON" : "OFF", this);
            valLabel->setMinimumWidth(35);
            valLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            valLabel->setProperty("zRole", "meta");
            rowLayout->addWidget(valLabel);
            connect(checkBox, &QCheckBox::toggled, this, [this, effectId, paramName, valLabel, pIdx](bool checked) {
                emit parameterEditStarted(effectId, paramName);
                valLabel->setText(checked ? "ON" : "OFF");
                if (pIdx < currentParameters.size()) {
                    currentParameters[pIdx].currentVal = checked ? 1.0 : 0.0;
                    currentParameters[pIdx].curve.setDefaultValue(checked ? 1.0 : 0.0);
                }
                emit parameterChanged(effectId, paramName, checked ? 1.0 : 0.0);
            });
        } else {
            auto* scrub = new ParameterEditor(param.minVal, param.maxVal, param.defaultVal, currentVal, this);
            scrub->onEditingStarted = [this, effectId, paramName] {
                emit parameterEditStarted(effectId, paramName);
            };
            inputWidget = scrub;
            if (!choices.isEmpty()) {
                auto* choice = new FocusWheel<QComboBox>(rowWidget);
                choice->setObjectName("choice_" + paramName);
                choice->setFocusPolicy(Qt::StrongFocus);
                choice->setAccessibleName(display + " mode");
                choice->setPlaceholderText("Custom");
                choice->setToolTip("Choose a mode for " + display + ". Fractional values appear as Custom.");
                choice->addItems(choices);
                choice->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
                choice->setMinimumWidth(54);
                rowLayout->addWidget(choice, 2);
                scrub->setSingleStep(1);
                scrub->setPrefix("#");
                scrub->setToolTip(QString("Mode number (0 to %1). Fractional values are kept for animation.\n")
                                      .arg(choices.size() - 1) + scrub->toolTip());
                connect(choice, &QComboBox::activated, this, [scrub](int index) {
                    if (scrub->onEditingStarted) scrub->onEditingStarted();
                    scrub->setValue(index);
                });
                syncCompanion = [choice](double v) {
                    const QSignalBlocker block(choice);
                    choice->setCurrentIndex(std::abs(v - std::round(v)) < 1e-6 ? qRound(v) : -1);
                };
            } else if (param.maxVal > param.minVal) {
                auto* slider = new FocusWheel<QSlider>(Qt::Horizontal, rowWidget);
                slider->setObjectName("slider_" + paramName);
                slider->setFocusPolicy(Qt::StrongFocus);
                slider->setRange(0, 1000);
                slider->setSingleStep(5);
                slider->setPageStep(50);
                slider->setAccessibleName(display);
                slider->setToolTip(display + " · Enter an exact value in the number field");
                rowLayout->addWidget(slider, 2);
                const double min = param.minVal;
                const double span = param.maxVal - min;
                connect(slider, &QSlider::sliderPressed, this, [scrub] {
                    if (scrub->onEditingStarted) scrub->onEditingStarted();
                });
                connect(slider, &QSlider::valueChanged, this, [scrub, min, span](int pos) {
                    scrub->setValue(min + span * pos / 1000.0);
                });
                syncCompanion = [slider, min, span](double v) {
                    const QSignalBlocker block(slider);
                    slider->setValue(qRound((v - min) * 1000.0 / span));
                };
            }
            rowLayout->addWidget(scrub, 1);
            if (syncCompanion) {
                syncCompanion(scrub->value());
                connect(scrub, &QDoubleSpinBox::valueChanged, this, syncCompanion);
            }
            connect(scrub, &QDoubleSpinBox::valueChanged, this, [this, effectId, paramName, pIdx](double val) {
                if (pIdx < currentParameters.size()) {
                    currentParameters[pIdx].currentVal = val;
                    currentParameters[pIdx].curve.setDefaultValue(val);
                }
                emit parameterChanged(effectId, paramName, val);
            });
        }
        inputWidget->setAccessibleName(choices.isEmpty() ? display : display + " mode number");
        inputWidget->setObjectName("parameter_" + paramName);

        const int keyIndex = keyIndexAt(param.curve, currentPlayheadTime);
        const bool hasKfAtPlayhead = keyIndex >= 0;
        auto keyButton = [&](VectorIcon::Type type, const QString& name, const QString& tip) {
            auto* button = new QPushButton(rowWidget);
            button->setProperty("zRole", "key");
            button->setIcon(VectorIcon::create(type));
            button->setIconSize(QSize(UiMetrics::icon, UiMetrics::icon));
            button->setFixedWidth(UiMetrics::smallButton);
            button->setToolTip(tip);
            button->setAccessibleName(name + " " + display + " keyframe");
            return button;
        };
        auto* prevKfButton = keyButton(VectorIcon::Type::KeyframePrev, "Previous", "Jump to previous keyframe");
        auto* kfButton = keyButton(VectorIcon::Type::Keyframe, "Toggle",
                                   hasKfAtPlayhead ? "Remove keyframe at playhead" : "Add keyframe at playhead");
        kfButton->setObjectName("keyToggle_" + paramName);
        kfButton->setCheckable(true);
        kfButton->setChecked(hasKfAtPlayhead);
        auto* nextKfButton = keyButton(VectorIcon::Type::KeyframeNext, "Next", "Jump to next keyframe");

        const auto jumpToKey = [this, pIdx](bool forward) {
            if (pIdx >= currentParameters.size()) return;
            const auto& curve = currentParameters[pIdx].curve;
            const auto& keys = curve.getKeyframes();
            const int current = keyIndexAt(curve, currentPlayheadTime);
            const double anchor = current < 0 ? currentPlayheadTime : keys[current].time;
            if (forward) {
                const auto next = std::upper_bound(keys.begin(), keys.end(), anchor,
                    [](double time, const Keyframe& key) { return time < key.time; });
                if (next != keys.end()) emit scrubRequested(next->time);
            } else {
                const auto here = std::lower_bound(keys.begin(), keys.end(), anchor,
                    [](const Keyframe& key, double time) { return key.time < time; });
                if (here != keys.begin()) emit scrubRequested((here - 1)->time);
            }
        };
        prevKfButton->setObjectName("keyPrevious_" + paramName);
        nextKfButton->setObjectName("keyNext_" + paramName);
        connect(prevKfButton, &QPushButton::clicked, this, [jumpToKey] { jumpToKey(false); });
        connect(nextKfButton, &QPushButton::clicked, this, [jumpToKey] { jumpToKey(true); });

        auto addKey = [this, effectId, paramName, inputWidget, pIdx] {
            if (pIdx >= currentParameters.size()) return;
            const double value = currentParameters[pIdx].isBool
                ? (static_cast<QCheckBox*>(inputWidget)->isChecked() ? 1.0 : 0.0)
                : static_cast<ParameterEditor*>(inputWidget)->value();
            emit keyframeRequested(effectId, paramName, currentPlayheadTime, value);
        };
        connect(kfButton, &QPushButton::clicked, this, [this, effectId, paramName, addKey, pIdx] {
            if (pIdx >= currentParameters.size()) return;
            if (keyIndexAt(currentParameters[pIdx].curve, currentPlayheadTime) >= 0)
                emit keyframeRemoveRequested(effectId, paramName, currentPlayheadTime);
            else
                addKey();
        });
        auto* curvePreview = new CurvePreviewWidget(param, currentTime, this);
        curvePreview->onAddKeyframe = addKey;
        curvePreview->onRemoveKeyframe = [this, effectId, paramName]() {
            emit keyframeRemoveRequested(effectId, paramName, currentPlayheadTime);
        };

        // Temporal Interpolation for the keyframe at the playhead;
        // "Mixed" (not selectable) when its sides match no single command.
        auto* interpolation = new FocusWheel<QComboBox>(rowWidget);
        interpolation->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        interpolation->setMinimumContentsLength(6);
        interpolation->setObjectName("keyInterpolation_" + paramName);
        interpolation->setAccessibleName(display + " keyframe interpolation");
        curvePreview->setObjectName("keyCurve_" + paramName);
        curvePreview->setAccessibleName(display + " keyframe curve");
        for (int c = 0; c < static_cast<int>(KeyframeInterpolation::Count); ++c) {
            interpolation->addItem(QString::fromLatin1(AnimationCurve::commandName(static_cast<KeyframeInterpolation>(c))), c);
        }
        interpolation->addItem("Mixed", -1);
        if (auto* items = qobject_cast<QStandardItemModel*>(interpolation->model())) {
            items->item(interpolation->count() - 1)->setEnabled(false);
        }
        interpolation->setToolTip("Temporal interpolation of the keyframe at the playhead: Linear, Bezier (eases both ways), "
                                  "Auto Bezier (smooth through it), Hold, Ease In (slows into it), Ease Out (speeds away from it)");
        interpolation->setEnabled(hasKfAtPlayhead);
        if (keyIndex >= 0) {
            KeyframeInterpolation shown = KeyframeInterpolation::Linear;
            interpolation->setCurrentIndex(param.curve.describe(static_cast<size_t>(keyIndex), shown) ? static_cast<int>(shown)
                                                                                                     : interpolation->count() - 1);
        }
        connect(interpolation, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, effectId, paramName, interpolation](int index) {
            const int command = interpolation->itemData(index).toInt();
            if (command >= 0) emit keyframeInterpolationRequested(effectId, paramName, currentPlayheadTime, command);
        });

        const auto revealAnimation = [interpolation, curvePreview, prevKfButton, nextKfButton](bool animated) {
            interpolation->setVisible(animated);
            curvePreview->setVisible(animated);
            prevKfButton->setVisible(animated);
            nextKfButton->setVisible(animated);
        };
        revealAnimation(!param.curve.getKeyframes().empty());
        timeUpdateCallbacks.push_back([this, pIdx, inputWidget, valLabel, syncCompanion, revealAnimation, curvePreview,
                                       prevKfButton, kfButton, nextKfButton, interpolation](double t, bool dataChanged) {
            if (pIdx >= currentParameters.size()) return;
            const auto& curParam = currentParameters[pIdx];
            const auto& keys = curParam.curve.getKeyframes();
            const bool animated = !keys.empty();
            if (!dataChanged && !animated) return;
            if (curvePreview->isHidden() == animated) revealAnimation(animated);
            const int index = animated ? keyIndexAt(curParam.curve, t) : -1;
            const bool hasKey = index >= 0;
            const double value = curParam.curve.evaluate(t);
            const QSignalBlocker blocker(inputWidget);
            if (curParam.isBool) {
                static_cast<QCheckBox*>(inputWidget)->setChecked(value > 0.5);
                valLabel->setText(value > 0.5 ? "ON" : "OFF");
            } else {
                auto* spin = static_cast<ParameterEditor*>(inputWidget);
                if (!spin->hasFocus() || dataChanged) spin->setValue(value);
                if (syncCompanion) syncCompanion(value);
            }
            if (hasKey) {
                KeyframeInterpolation shown = KeyframeInterpolation::Linear;
                const bool known = curParam.curve.describe(static_cast<size_t>(index), shown);
                const QSignalBlocker ignore(interpolation);
                interpolation->setCurrentIndex(known ? static_cast<int>(shown) : interpolation->count() - 1);
            }
            if (animated) {
                prevKfButton->setEnabled(hasKey ? index > 0 : keys.front().time < t);
                nextKfButton->setEnabled(hasKey ? index + 1 < int(keys.size()) : keys.back().time > t);
                interpolation->setEnabled(hasKey);
                if (dataChanged) curvePreview->setParam(curParam);
                curvePreview->setPlayheadTime(t);
            }
            if (kfButton->isChecked() != hasKey) kfButton->setChecked(hasKey);
            const auto tip = hasKey ? "Remove keyframe at playhead" : "Add keyframe at playhead";
            if (kfButton->toolTip() != tip) kfButton->setToolTip(tip);
        });
        if (!param.curve.getKeyframes().empty()) timeUpdateCallbacks.back()(currentTime, false);

        rowLayout->addWidget(kfButton);
        auto* keyNavigation = new QHBoxLayout;
        keyNavigation->setSpacing(UiMetrics::gap);
        keyNavigation->addWidget(prevKfButton);
        keyNavigation->addWidget(interpolation, 1);
        keyNavigation->addWidget(nextKfButton);
        column->addLayout(keyNavigation);
        scrollLayout->addWidget(rowWidget);
        scrollLayout->addWidget(curvePreview);
    }
}
