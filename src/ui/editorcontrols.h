#pragma once

#include <QLabel>
#include <QPainter>
#include <QToolButton>
#include <QWheelEvent>
#include <utility>

// Moving through a panel must not change an edit under the pointer.
// WheelFocus would focus an unfocused control before wheelEvent runs.
template<class Control>
class FocusWheel : public Control {
public:
    template<typename... Args>
    explicit FocusWheel(Args&&... args) : Control(std::forward<Args>(args)...) {
        this->setFocusPolicy(Qt::StrongFocus);
    }

protected:
    void wheelEvent(QWheelEvent* event) override {
        if (this->hasFocus()) Control::wheelEvent(event);
        else event->ignore();
    }
};

template<class Editor>
void enableClearButton(Editor* editor, const QString& label) {
    editor->setClearButtonEnabled(true);
    if (auto* clear = editor->template findChild<QToolButton*>()) {
        clear->setAccessibleName(label);
        clear->setToolTip(label);
    }
}

// The text property and accessibility tree keep the full user-supplied name.
class ElidedLabel final : public QLabel {
public:
    explicit ElidedLabel(const QString& name, QWidget* parent) : QLabel(name, parent) {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setToolTip(name);
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        if (fontMetrics().horizontalAdvance(text()) <= contentsRect().width()) {
            QLabel::paintEvent(event);
            return;
        }
        QPainter painter(this);
        painter.setPen(palette().color(foregroundRole()));
        painter.drawText(contentsRect(), alignment() | Qt::TextSingleLine,
                         fontMetrics().elidedText(text(), Qt::ElideMiddle, contentsRect().width()));
    }
};
