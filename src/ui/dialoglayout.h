#pragma once

#include <QApplication>
#include <QFormLayout>
#include <QScreen>
#include <QScrollArea>
#include <QWidget>
#include <algorithm>

namespace DialogLayout {
// Work in logical pixels. The parent may be on a different monitor than
// the pointer; leave room for native title bars and the resize frame.
inline QRect workArea(const QWidget* owner) {
    const auto* screen = owner ? owner->screen() : QApplication::primaryScreen();
    const auto area = screen->availableGeometry();
    return area.adjusted(10, 36, -10, -12);
}

inline QRect contained(QRect desired, const QRect& bounds) {
    desired.setSize(desired.size().boundedTo(bounds.size()));
    desired.moveLeft(std::clamp(desired.left(), bounds.left(), bounds.right() - desired.width() + 1));
    desired.moveTop(std::clamp(desired.top(), bounds.top(), bounds.bottom() - desired.height() + 1));
    return desired;
}

inline void fit(QWidget* dialog, QSize preferred) {
    const auto bounds = workArea(dialog->parentWidget());
    dialog->resize(preferred.boundedTo(bounds.size()));
    if (dialog->isVisible()) {
        dialog->move(contained(QRect(dialog->pos(), dialog->frameSize()),
                               dialog->screen()->availableGeometry()).topLeft());
    }
}

inline QScrollArea* scrollPage(QWidget* page, const QString& name) {
    auto* view = new QScrollArea(page->parentWidget());
    view->setFrameShape(QFrame::NoFrame);
    view->setObjectName(name);
    view->setWidgetResizable(true);
    view->setFocusPolicy(Qt::NoFocus);
    view->setWidget(page);
    if (auto* form = qobject_cast<QFormLayout*>(page->layout())) {
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    }
    return view;
}
} // namespace DialogLayout
