#include "ui/components/motionpanel.h"
#include "core/cliptime.h"
#include "ui/editorcontrols.h"
#include "ui/vector_icons.h"
#include "ui/thememanager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>

namespace {

QToolButton* smallButton(QWidget* parent, VectorIcon::Type icon, const QString& tip, const QString& name) {
    auto* button = new QToolButton(parent);
    button->setIcon(VectorIcon::create(icon));
    button->setIconSize(QSize(UiMetrics::icon, UiMetrics::icon));
    button->setAccessibleName(tip);
    button->setToolTip(tip);
    button->setObjectName(name);
    button->setAutoRaise(true);
    button->setFixedSize(20, 20);
    button->setProperty("zRole", "icon");
    return button;
}

QLabel* sectionLabel(QWidget* parent, const QString& text) {
    auto* label = new QLabel(text, parent);
    label->setProperty("zRole", "section");
    return label;
}


constexpr double kLaneMargin = 8.0; // keeps keyframes at the clip's ends whole

// one side of a keyframe icon (right: the outgoing side)
void addHalf(QPainterPath& path, QPointF c, double r, InterpolationMode mode, bool right) {
    const double s = right ? 1.0 : -1.0;
    switch (mode) {
    case InterpolationMode::Step: // half square: hold
        path.moveTo(c.x(), c.y() - r * 0.8);
        path.lineTo(c.x() + s * r * 0.8, c.y() - r * 0.8);
        path.lineTo(c.x() + s * r * 0.8, c.y() + r * 0.8);
        path.lineTo(c.x(), c.y() + r * 0.8);
        path.closeSubpath();
        break;
    case InterpolationMode::AutoBezier: { // half circle
        const double radius = r * 0.85;
        path.moveTo(c.x(), c.y() - radius);
        path.arcTo(QRectF(c.x() - radius, c.y() - radius, radius * 2.0, radius * 2.0), 90.0, right ? -180.0 : 180.0);
        path.closeSubpath();
        break;
    }
    case InterpolationMode::Bezier: // half hourglass: eased
        path.moveTo(c.x(), c.y() - r);
        path.lineTo(c.x() + s * r * 0.85, c.y() - r);
        path.lineTo(c.x(), c.y());
        path.lineTo(c.x() + s * r * 0.85, c.y() + r);
        path.lineTo(c.x(), c.y() + r);
        path.closeSubpath();
        break;
    case InterpolationMode::Linear: // half diamond
        path.moveTo(c.x(), c.y() - r);
        path.lineTo(c.x() + s * r, c.y());
        path.lineTo(c.x(), c.y() + r);
        path.closeSubpath();
        break;
    }
}

QString modeName(InterpolationMode mode) {
    switch (mode) {
    case InterpolationMode::Step: return "Hold";
    case InterpolationMode::Bezier: return "Bezier";
    case InterpolationMode::AutoBezier: return "Auto Bezier";
    case InterpolationMode::Linear: break;
    }
    return "Linear";
}

QString interpolationText(const AnimationCurve& curve, size_t index) {
    KeyframeInterpolation command = KeyframeInterpolation::Linear;
    if (curve.describe(index, command)) return QString::fromLatin1(AnimationCurve::commandName(command));
    return QString("in %1, out %2").arg(modeName(curve.incomingMode(index)), modeName(curve.getKeyframes()[index].mode));
}

} // namespace

KeyframeLane::KeyframeLane(MotionPanel* owner, int laneProperty) : QWidget(owner), panel(owner), property(laneProperty) {
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setToolTip(property < 0 ? QString("The clip's length: click or drag to move the playhead")
                            : QString("Keyframes: click to select (Ctrl toggles, Shift adds), drag to move, right-click for "
                                      "interpolation, Delete removes, double-click goes there. Click empty space to move the playhead."));
}

QSize KeyframeLane::sizeHint() const {
    return QSize(160, property < 0 ? 22 : 20);
}

QSize KeyframeLane::minimumSizeHint() const {
    return QSize(60, sizeHint().height());
}

double KeyframeLane::xAt(double time) const {
    const double usable = std::max(1.0, width() - 2.0 * kLaneMargin);
    const double elapsed = panel->reversePlayback ? panel->span - time : time;
    return kLaneMargin + (panel->span > 0.0 ? elapsed / panel->span : 0.0) * usable;
}

double KeyframeLane::timeAt(double x) const {
    const double usable = std::max(1.0, width() - 2.0 * kLaneMargin);
    const double elapsed = (x - kLaneMargin) / usable * panel->span;
    return panel->reversePlayback ? panel->span - elapsed : elapsed;
}

int KeyframeLane::hitKey(double x) const {
    if (property < 0 || !panel->clipShown) return -1;
    const auto& keys = panel->laneCurves[static_cast<size_t>(property)].getKeyframes();
    int best = -1;
    double bestDistance = 7.0;
    for (size_t i = 0; i < keys.size(); ++i) {
        const double distance = std::abs(xAt(keys[i].time) - x);
        if (distance <= bestDistance) {
            bestDistance = distance;
            best = static_cast<int>(i);
        }
    }
    return best;
}

void KeyframeLane::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    const auto& colors = ThemeManager::instance().palette();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), property < 0 ? colors.surface : colors.raised);
    if (!panel->clipShown || panel->span <= 0.0) return;
    const double middle = height() / 2.0;
    if (property < 0) {
        // keep time labels apart even on a very narrow, multi-hour clip
        const double pixelsPerSecond = std::max(1.0, width() - 2.0 * kLaneMargin) / panel->span;
        double tick = 300.0 * std::ceil(40.0 / (300.0 * pixelsPerSecond));
        for (const double candidate : {0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0}) {
            if (candidate * pixelsPerSecond >= 40.0) {
                tick = candidate;
                break;
            }
        }
        QFont font("Consolas");
        font.setStyleHint(QFont::Monospace);
        font.setPixelSize(std::clamp(fontMetrics().height() - 2, 11, 13));
        painter.setFont(font);
        for (int i = 0; i * tick <= panel->span + 1e-9; ++i) {
            const double seconds = i * tick;
            const double x = xAt(panel->reversePlayback ? panel->span - seconds : seconds);
            painter.setPen(colors.lineStrong);
            painter.drawLine(QPointF(x, height() - 5.0), QPointF(x, height()));
            const int whole = static_cast<int>(std::floor(seconds + 1e-9));
            const QString label = tick < 1.0 ? QString::number(seconds, 'f', 1)
                                             : QString("%1:%2").arg(whole / 60).arg(whole % 60, 2, 10, QChar('0'));
            painter.setPen(colors.inkMuted);
            if (x + 2 + painter.fontMetrics().horizontalAdvance(label) <= width()) {
                painter.drawText(QPointF(x + 2.0, height() - 6.0), label);
            }
        }
    } else {
        painter.setPen(colors.line);
        painter.drawLine(QPointF(xAt(0.0), middle), QPointF(xAt(panel->span), middle));
    }
    const double playheadX = xAt(panel->playhead);
    painter.setPen(QPen(colors.accent, 1.0));
    painter.drawLine(QPointF(playheadX, 0.0), QPointF(playheadX, height()));
    if (property < 0) {
        QPolygonF marker;
        marker << QPointF(playheadX - 4.0, 0.0) << QPointF(playheadX + 4.0, 0.0) << QPointF(playheadX, 5.0);
        painter.setPen(Qt::NoPen);
        painter.setBrush(colors.accent);
        painter.drawPolygon(marker);
        return;
    }
    const AnimationCurve& curve = panel->laneCurves[static_cast<size_t>(property)];
    const auto& keys = curve.getKeyframes();
    const double radius = std::clamp(middle - 3.0, 3.0, 7.0);
    for (size_t i = 0; i < keys.size(); ++i) {
        const bool selected = panel->isSelected(property, keys[i].time);
        const double time = keys[i].time + (selected && panel->dragActive ? panel->dragDelta : 0.0);
        const QPointF centre(xAt(time), middle);
        QPainterPath path;
        addHalf(path, centre, radius, curve.incomingMode(i), panel->reversePlayback);
        addHalf(path, centre, radius, keys[i].mode, !panel->reversePlayback);
        painter.setPen(QPen(selected ? colors.ink : colors.canvas, 1.0));
        painter.setBrush(selected ? colors.accent : colors.inkMuted);
        painter.drawPath(path);
    }
}

void KeyframeLane::mousePressEvent(QMouseEvent* event) {
    if (!panel->clipShown || panel->span <= 0.0) return;
    setFocus(Qt::MouseFocusReason);
    const double x = event->position().x();
    const int hit = hitKey(x);
    if (event->button() == Qt::RightButton) {
        if (hit >= 0) {
            const double time = panel->laneCurves[static_cast<size_t>(property)].getKeyframes()[static_cast<size_t>(hit)].time;
            if (!panel->isSelected(property, time)) panel->select(property, time, false, false);
            panel->updateLanes();
            panel->showKeyMenu(event->globalPosition().toPoint());
        }
        return;
    }
    if (event->button() != Qt::LeftButton) return;
    const bool toggle = event->modifiers() & Qt::ControlModifier;
    const bool add = event->modifiers() & Qt::ShiftModifier;
    if (hit >= 0) {
        const double time = panel->laneCurves[static_cast<size_t>(property)].getKeyframes()[static_cast<size_t>(hit)].time;
        panel->select(property, time, add, toggle);
        if (panel->isSelected(property, time)) {
            draggingKeys = true;
            pressX = x;
            pressedTime = time;
        }
    } else {
        // the ruler keeps the selection; an empty lane click clears it
        if (property >= 0 && !toggle && !add) panel->clearSelection();
        scrubbing = true;
        emit panel->scrubRequested(std::clamp(timeAt(x), 0.0, panel->span));
    }
    panel->updateLanes();
}

void KeyframeLane::mouseMoveEvent(QMouseEvent* event) {
    const double x = event->position().x();
    if (draggingKeys) {
        const double pixelsPerSecond = std::max(1e-9, (width() - 2.0 * kLaneMargin) / std::max(1e-9, panel->span));
        panel->dragTo(timeAt(x) - timeAt(pressX), pressedTime, pixelsPerSecond);
        return;
    }
    if (scrubbing) {
        emit panel->scrubRequested(std::clamp(timeAt(x), 0.0, panel->span));
        return;
    }
    const int hit = hitKey(x);
    if (hit >= 0) {
        const AnimationCurve& curve = panel->laneCurves[static_cast<size_t>(property)];
        setToolTip(QString("%1 keyframe at %2 s: %3")
                       .arg(QString::fromLatin1(ClipTransform::label(static_cast<ClipTransform::Property>(property))))
                       .arg(curve.getKeyframes()[static_cast<size_t>(hit)].time, 0, 'f', 2)
                       .arg(interpolationText(curve, static_cast<size_t>(hit))));
    } else if (property >= 0) {
        setToolTip("Keyframes: click to select (Ctrl toggles, Shift adds), drag to move, right-click for interpolation, "
                   "Delete removes, double-click goes there. Click empty space to move the playhead.");
    }
}

void KeyframeLane::mouseReleaseEvent(QMouseEvent*) {
    if (draggingKeys) {
        draggingKeys = false;
        panel->finishDrag();
    }
    scrubbing = false;
}

void KeyframeLane::mouseDoubleClickEvent(QMouseEvent* event) {
    const int hit = hitKey(event->position().x());
    if (hit < 0) return;
    emit panel->scrubRequested(panel->laneCurves[static_cast<size_t>(property)].getKeyframes()[static_cast<size_t>(hit)].time);
}

bool KeyframeLane::event(QEvent* event) {
    // with keyframes selected, delete / backspace remove them, not the clip:
    // the lane takes the key before the window's shortcuts see it
    if (event->type() == QEvent::ShortcutOverride && !panel->selection.empty()) {
        auto* key = static_cast<QKeyEvent*>(event);
        if ((key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace) && key->modifiers() == Qt::NoModifier) {
            event->accept();
            return true;
        }
    }
    return QWidget::event(event);
}

void KeyframeLane::keyPressEvent(QKeyEvent* event) {
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && !panel->selection.empty()) {
        panel->deleteSelection();
        return;
    }
    QWidget::keyPressEvent(event);
}

MotionPanel::MotionPanel(QWidget* parent) : QWidget(parent) {
    setObjectName("motionPanel");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 6);
    layout->setSpacing(UiMetrics::tight);
    title = new ElidedLabel({}, this);
    title->setObjectName("motionPanelTitle");
    title->setProperty("zRole", "hint");
    layout->addWidget(title);

    controls = new QWidget(this);
    // the dock can shrink horizontally; additional rows should scroll vertically
    controls->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    auto* grid = new QGridLayout(controls);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(UiMetrics::tight);
    grid->setVerticalSpacing(3);
    int gridRow = 0;
    const auto addHeader = [&](const QString& text, QToolButton*& reset, bool motion) {
        auto* header = new QHBoxLayout();
        header->addWidget(sectionLabel(this, text));
        header->addStretch();
        if (motion) {
            // direct manipulation: the clip's box in the program monitor
            directManipulation = smallButton(this, VectorIcon::Type::Transform,
                                             "Edit Motion in the Program Monitor: drag the clip to move it, a handle to scale, "
                                             "the round handle (or just outside a corner) to rotate, the crosshair to move the anchor point",
                                             "motionDirectManipulation");
            directManipulation->setCheckable(true);
            directManipulation->setChecked(true);
            connect(directManipulation, &QToolButton::toggled, this, &MotionPanel::directManipulationToggled);
            header->addWidget(directManipulation);
        }
        reset = smallButton(this, VectorIcon::Type::Reset, QString("Reset %1").arg(text),
                            motion ? "motionReset" : "opacityReset");
        connect(reset, &QToolButton::clicked, this, [this, motion] { emit resetRequested(motion); });
        header->addWidget(reset);
        grid->addLayout(header, gridRow, 0, 1, 3);
        if (motion) {
            ruler = new KeyframeLane(this, -1);
            ruler->setObjectName("motionKeyRuler");
            ++gridRow;
        }
        ++gridRow;
    };
    const auto group = [this](std::initializer_list<QWidget*> widgets) {
        auto* container = new QWidget(controls);
        auto* line = new QHBoxLayout(container);
        line->setContentsMargins(0, 0, 0, 0);
        line->setSpacing(UiMetrics::tight);
        for (auto* widget : widgets) line->addWidget(widget);
        return container;
    };
    const auto addRow = [&](ClipTransform::Property property, const QString& suffix, int decimals, double step) {
        Row& row = rows[property];
        const QString key = QString::fromLatin1(ClipTransform::key(property));
        row.stopwatch = smallButton(this, VectorIcon::Type::Stopwatch, "Animate (stopwatch): keyframes on or off",
                                    "motionStopwatch_" + key);
        row.stopwatch->setCheckable(true);
        row.label = new QLabel(ClipTransform::label(property), this);
        row.spin = new FocusWheel<QDoubleSpinBox>(this);
        row.spin->setObjectName("motion_" + key);
        row.spin->setMinimumWidth(94);
        row.spin->setButtonSymbols(QAbstractSpinBox::PlusMinus);
        row.spin->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        row.label->setBuddy(row.spin);
        row.spin->setAccessibleName(row.label->text());
        row.stopwatch->setAccessibleName("Animate " + row.label->text());
        row.spin->setDecimals(decimals);
        row.spin->setSingleStep(step);
        row.spin->setSuffix(suffix);
        row.spin->setRange(-1e6, 1e6);
        row.spin->setKeyboardTracking(false);
        row.spin->setAccelerated(true);
        row.previous = smallButton(this, VectorIcon::Type::KeyframePrev, "Go to the previous keyframe", "motionPrev_" + key);
        row.key = smallButton(this, VectorIcon::Type::Keyframe, "Add or remove a keyframe at the playhead", "motionKey_" + key);
        row.key->setCheckable(true);
        row.next = smallButton(this, VectorIcon::Type::KeyframeNext, "Go to the next keyframe", "motionNext_" + key);
        row.previous->setAccessibleName("Previous " + row.label->text() + " keyframe");
        row.next->setAccessibleName("Next " + row.label->text() + " keyframe");
        row.key->setAccessibleName("Toggle " + row.label->text() + " keyframe");
        row.line = gridRow;
        row.caption = group({row.stopwatch, row.label});
        row.navigation = group({row.previous, row.key, row.next});
        row.lane = new KeyframeLane(this, static_cast<int>(property));
        row.lane->setObjectName("motionLane_" + key);
        gridRow += 3;
        const int index = static_cast<int>(property);
        connect(row.spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, index](double shown) {
            if (updating) return;
            emit propertyChanged(index, fromDisplay(index, shown));
        });
        connect(row.stopwatch, &QToolButton::toggled, this, [this, index](bool on) {
            if (updating) return;
            emit animationToggled(index, on);
        });
        connect(row.key, &QToolButton::clicked, this, [this, index] {
            if (updating) return;
            emit keyframeToggled(index);
        });
        connect(row.previous, &QToolButton::clicked, this, [this, index] { emit keyframeNavigate(index, -1); });
        connect(row.next, &QToolButton::clicked, this, [this, index] { emit keyframeNavigate(index, 1); });
    };

    addHeader("Motion", resetMotion, true);
    addRow(ClipTransform::PositionX, " px", 1, 1.0);
    addRow(ClipTransform::PositionY, " px", 1, 1.0);
    addRow(ClipTransform::Scale, " %", 1, 1.0);
    addRow(ClipTransform::ScaleWidth, " %", 1, 1.0);
    uniformScale = new QCheckBox("Uniform Scale", this);
    uniformScale->setObjectName("motionUniformScale");
    uniformScale->setChecked(true);
    connect(uniformScale, &QCheckBox::toggled, this, [this](bool on) {
        rows[ClipTransform::ScaleWidth].spin->setEnabled(!on && clipShown);
        rows[ClipTransform::Scale].label->setText(on ? "Scale" : "Scale Height");
        if (!updating) emit uniformScaleChanged(on);
    });
    grid->addWidget(uniformScale, gridRow++, 0, 1, -1);
    addRow(ClipTransform::Rotation, QString::fromUtf8(" \xC2\xB0"), 1, 1.0);
    addRow(ClipTransform::AnchorX, " px", 1, 1.0);
    addRow(ClipTransform::AnchorY, " px", 1, 1.0);
    addHeader("Opacity", resetOpacity, false);
    addRow(ClipTransform::Opacity, " %", 1, 1.0);
    blendMode = new FocusWheel<QComboBox>(this);
    blendMode->setObjectName("motionBlendMode");
    for (const Blend::Info& info : Blend::all()) {
        if (info.groupStart) blendMode->insertSeparator(blendMode->count());
        blendMode->addItem(info.name, static_cast<int>(info.mode));
    }
    connect(blendMode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (updating || index < 0) return;
        emit blendModeChanged(blendMode->itemData(index).toInt());
    });
    auto* blendLabel = new QLabel("Blend mode", this);
    blendLabel->setBuddy(blendMode);
    blendMode->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    blendRow = new QHBoxLayout();
    blendRow->addWidget(blendLabel);
    blendRow->addWidget(blendMode, 1);
    grid->addLayout(blendRow, gridRow, 0, 1, -1);
    controls->setMinimumWidth(rows.front().navigation->sizeHint().width() + grid->horizontalSpacing() +
                              ruler->minimumSizeHint().width());
    layout->addWidget(controls);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &MotionPanel::arrangeRows);
    arrangeRows();
    setClip(nullptr, 0.0, 0.0, frame, source, QString());
}

void MotionPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    arrangeRows();
}

void MotionPanel::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::FontChange && blendRow) arrangeRows();
}

void MotionPanel::arrangeRows() {
    auto* grid = static_cast<QGridLayout*>(controls->layout());
    const auto& first = rows.front();
    const int gap = grid->horizontalSpacing();
    const int navigation = first.navigation->sizeHint().width();
    const int lane = ruler->minimumSizeHint().width();
    const int available = contentsRect().width();
    int caption = first.stopwatch->width() + gap + first.label->fontMetrics().horizontalAdvance("Scale Height");
    int value = first.spin->minimumWidth();
    for (const auto& row : rows) {
        caption = std::max(caption, row.caption->sizeHint().width());
        value = std::max(value, row.spin->sizeHint().width());
    }

    const int blendWidth = blendRow->itemAt(0)->sizeHint().width() + blendRow->spacing() + blendMode->sizeHint().width();
    blendRow->setDirection(available < blendWidth ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);

    const int roomForValue = available - gap - std::max(navigation, lane);
    const int minimumValue = std::max(first.spin->minimumWidth(), value - 2 * first.spin->fontMetrics().horizontalAdvance('0'));
    RowLayout mode = RowLayout::Stacked;
    if (available >= caption + value + navigation + lane + 3 * gap) mode = RowLayout::Inline;
    else if (roomForValue >= std::max(caption, minimumValue)) mode = RowLayout::Wrapped;

    const bool wide = mode == RowLayout::Inline;
    grid->setColumnMinimumWidth(0, mode == RowLayout::Wrapped ? std::min(value, roomForValue) : 0);
    grid->setColumnMinimumWidth(1, wide ? value : 0);
    if (mode == rowLayout) return;
    rowLayout = mode;

    // keep the ruler and lanes in the same expanding column. no button shares
    // a cell with the value editor, even during a live dock resize
    grid->setColumnStretch(1, wide ? 0 : 1);
    grid->setColumnStretch(3, wide ? 1 : 0);
    grid->addWidget(ruler, wide ? 0 : 1, wide ? 3 : 1, 1, -1);
    for (const auto& row : rows) {
        const int line = row.line;
        if (wide) {
            grid->addWidget(row.caption, line, 0);
            grid->addWidget(row.spin, line, 1);
            grid->addWidget(row.navigation, line, 2);
            grid->addWidget(row.lane, line, 3);
        } else if (mode == RowLayout::Wrapped) {
            grid->addWidget(row.caption, line, 0);
            grid->addWidget(row.navigation, line, 1, 1, -1, Qt::AlignRight);
            grid->addWidget(row.spin, line + 1, 0);
            grid->addWidget(row.lane, line + 1, 1, 1, -1);
        } else {
            grid->addWidget(row.caption, line, 0, 1, -1);
            grid->addWidget(row.spin, line + 1, 0, 1, -1);
            grid->addWidget(row.navigation, line + 2, 0);
            grid->addWidget(row.lane, line + 2, 1, 1, -1);
        }
    }
    controls->updateGeometry();
}

double MotionPanel::toDisplay(int property, double value) const {
    switch (property) {
    case ClipTransform::PositionX: return value * frame.width();
    case ClipTransform::PositionY: return value * frame.height();
    case ClipTransform::AnchorX: return value * source.width();
    case ClipTransform::AnchorY: return value * source.height();
    default: return value;
    }
}

double MotionPanel::fromDisplay(int property, double shown) const {
    switch (property) {
    case ClipTransform::PositionX: return shown / std::max(1, frame.width());
    case ClipTransform::PositionY: return shown / std::max(1, frame.height());
    case ClipTransform::AnchorX: return shown / std::max(1, source.width());
    case ClipTransform::AnchorY: return shown / std::max(1, source.height());
    default: return shown;
    }
}

void MotionPanel::setClip(const ClipTransform* transform, double contentTime, double contentSpan, QSize frameSize,
                          QSize sourceSize, const QString& clipName, bool reversed) {
    updating = true;
    const bool updateLayout = transform && (!clipShown || frameSize != frame ||
        (sourceSize.isEmpty() ? frameSize : sourceSize) != source);
    clipShown = transform != nullptr;
    reversePlayback = clipShown && reversed;
    controls->setVisible(clipShown);
    // lanes: a copy of the keyframes; the selection survives refreshes of
    // the same clip for keyframes that still exist
    if (transform != shownTransform) selection.clear();
    shownTransform = transform;
    for (int p = 0; p < ClipTransform::PropertyCount; ++p) {
        auto& lane = laneCurves[p];
        lane = transform ? transform->curves[p] : AnimationCurve();
        // hidden control keys shape the curve but aren't editable in this piece
        std::erase_if(lane.getKeyframes(), [contentSpan, reversed](const Keyframe& key) {
            return !ClipTime::visibleKey(key.time, contentSpan, reversed);
        });
    }
    for (auto it = selection.begin(); it != selection.end();) {
        if (laneCurves[static_cast<size_t>(it->first)].indexAt(it->second, 1e-6) < 0) {
            it = selection.erase(it);
        } else {
            ++it;
        }
    }
    span = transform ? std::max(0.0, contentSpan) : 0.0;
    playhead = contentTime;
    dragActive = false;
    dragDelta = 0.0;
    if (frameSize.isValid() && !frameSize.isEmpty()) frame = frameSize;
    source = sourceSize.isValid() && !sourceSize.isEmpty() ? sourceSize : frame;
    title->setToolTip(clipName);
    title->setText(transform ? QString("Motion and Opacity of \"%1\"").arg(clipName)
                             : QString("Select a video clip to move, resize or rotate it, change opacity and add keyframes."));
    for (int p = 0; p < ClipTransform::PropertyCount; ++p) {
        const auto property = static_cast<ClipTransform::Property>(p);
        Row& row = rows[p];
        const double low = toDisplay(p, ClipTransform::minimum(property));
        const double high = toDisplay(p, ClipTransform::maximum(property));
        row.spin->setRange(std::min(low, high), std::max(low, high));
        const bool animated = transform && transform->animated(property);
        const bool keyHere = animated && transform->curves[p].hasKeyframeAt(contentTime, 0.0005);
        row.spin->setValue(toDisplay(p, transform ? transform->at(property, contentTime) : ClipTransform::defaultValue(property)));
        row.stopwatch->setChecked(animated);
        row.key->setChecked(keyHere);
        row.spin->setEnabled(clipShown && (p != ClipTransform::ScaleWidth || !(transform && transform->uniformScale)));
        row.stopwatch->setEnabled(clipShown);
        row.key->setEnabled(clipShown);
        const auto& keys = laneCurves[p].getKeyframes();
        const bool lower = !keys.empty() && keys.front().time < contentTime - 1e-4;
        const bool higher = !keys.empty() && keys.back().time > contentTime + 1e-4;
        row.previous->setEnabled(reversePlayback ? higher : lower);
        row.next->setEnabled(reversePlayback ? lower : higher);
    }
    uniformScale->setChecked(!transform || transform->uniformScale);
    uniformScale->setEnabled(clipShown);
    rows[ClipTransform::Scale].label->setText(!transform || transform->uniformScale ? "Scale" : "Scale Height");
    blendMode->setCurrentIndex(std::max(0, blendMode->findData(static_cast<int>(transform ? transform->blend : BlendMode::Normal))));
    blendMode->setEnabled(clipShown);
    resetMotion->setEnabled(clipShown);
    resetOpacity->setEnabled(clipShown);
    if (updateLayout) arrangeRows();
    updating = false;
    updateLanes();
}

bool MotionPanel::directManipulationOn() const {
    return directManipulation && directManipulation->isChecked();
}

void MotionPanel::setDirectManipulation(bool on) {
    if (directManipulation) directManipulation->setChecked(on);
}

bool MotionPanel::isSelected(int property, double time) const {
    return std::any_of(selection.begin(), selection.end(), [&](const std::pair<int, double>& key) {
        return key.first == property && std::abs(key.second - time) < 1e-6;
    });
}

void MotionPanel::select(int property, double time, bool add, bool toggle) {
    if (toggle) {
        for (auto it = selection.begin(); it != selection.end(); ++it) {
            if (it->first == property && std::abs(it->second - time) < 1e-6) {
                selection.erase(it);
                return;
            }
        }
        selection.insert({property, time});
        return;
    }
    if (!add) selection.clear();
    selection.insert({property, time});
}

void MotionPanel::clearSelection() {
    selection.clear();
}

MotionPanel::KeyRefs MotionPanel::selectedKeys() const {
    KeyRefs keys;
    for (const auto& [property, time] : selection) keys.append({property, time});
    return keys;
}

void MotionPanel::setSelectedKeys(const KeyRefs& keys) {
    selection.clear();
    for (const auto& key : keys) {
        if (key.first < 0 || key.first >= ClipTransform::PropertyCount) continue;
        const AnimationCurve& curve = laneCurves[static_cast<size_t>(key.first)];
        const int index = curve.indexAt(key.second, 1e-4);
        if (index >= 0) selection.insert({key.first, curve.getKeyframes()[static_cast<size_t>(index)].time});
    }
    updateLanes();
}

void MotionPanel::applyToSelection(KeyframeInterpolation command) {
    if (selection.empty() || command == KeyframeInterpolation::Count) return;
    emit keyframesInterpolationRequested(selectedKeys(), static_cast<int>(command));
}

void MotionPanel::deleteSelection() {
    if (selection.empty()) return;
    const KeyRefs keys = selectedKeys();
    selection.clear();
    emit keyframesDeleteRequested(keys);
    updateLanes();
}

QWidget* MotionPanel::laneWidget(int property) const {
    return property >= 0 && property < ClipTransform::PropertyCount ? rows[static_cast<size_t>(property)].lane : ruler;
}

QPoint MotionPanel::lanePoint(int property, double contentTime) const {
    const KeyframeLane* lane = static_cast<KeyframeLane*>(laneWidget(property));
    return lane ? QPoint(static_cast<int>(std::lround(lane->xAt(contentTime))), lane->height() / 2) : QPoint();
}

void MotionPanel::dragTo(double delta, double pressedTime, double pixelsPerSecond) {
    if (selection.empty()) return;
    // the pressed keyframe snaps to the playhead within 5 pixels
    if (std::abs(pressedTime + delta - playhead) * pixelsPerSecond <= 5.0) delta = playhead - pressedTime;
    // every selected keyframe stays inside the clip
    double earliest = std::numeric_limits<double>::infinity();
    double latest = -std::numeric_limits<double>::infinity();
    for (const auto& key : selection) {
        earliest = std::min(earliest, key.second);
        latest = std::max(latest, key.second);
    }
    const double lowest = -earliest;
    const double highest = span - latest;
    delta = lowest <= highest ? std::clamp(delta, lowest, highest) : 0.0;
    dragDelta = delta;
    dragActive = true;
    updateLanes();
}

void MotionPanel::finishDrag() {
    const double delta = dragDelta;
    dragActive = false;
    dragDelta = 0.0;
    if (std::abs(delta) > 1e-6 && !selection.empty()) {
        const KeyRefs keys = selectedKeys();
        // the moved keyframes stay selected once the panel shows them again
        std::set<std::pair<int, double>> moved;
        for (const auto& key : selection) moved.insert({key.first, key.second + delta});
        selection = std::move(moved);
        emit keyframesMoveRequested(keys, delta);
    }
    updateLanes();
}

void MotionPanel::showKeyMenu(const QPoint& globalPos) {
    if (selection.empty()) return;
    QMenu menu(this);
    menu.setObjectName("motionKeyMenu");
    menu.addSection("Temporal Interpolation");
    // a check mark on the command every selected keyframe already has
    bool same = true;
    bool first = true;
    KeyframeInterpolation shared = KeyframeInterpolation::Linear;
    for (const auto& [property, time] : selection) {
        const AnimationCurve& curve = laneCurves[static_cast<size_t>(property)];
        const int index = curve.indexAt(time, 1e-6);
        KeyframeInterpolation command = KeyframeInterpolation::Linear;
        if (index < 0 || !curve.describe(static_cast<size_t>(index), command) || (!first && command != shared)) {
            same = false;
            break;
        }
        shared = command;
        first = false;
    }
    for (int c = 0; c < static_cast<int>(KeyframeInterpolation::Count); ++c) {
        const auto command = static_cast<KeyframeInterpolation>(c);
        QAction* action = menu.addAction(QString::fromLatin1(AnimationCurve::commandName(command)));
        action->setCheckable(true);
        action->setChecked(same && shared == command);
        connect(action, &QAction::triggered, this, [this, command] { applyToSelection(command); });
    }
    menu.addSeparator();
    QAction* remove = menu.addAction(selection.size() == 1 ? QString("Delete Keyframe") : QString("Delete Keyframes"));
    connect(remove, &QAction::triggered, this, [this] { deleteSelection(); });
    menu.exec(globalPos);
}

void MotionPanel::updateLanes() {
    if (ruler) ruler->update();
    for (Row& row : rows) {
        if (row.lane) row.lane->update();
    }
}
