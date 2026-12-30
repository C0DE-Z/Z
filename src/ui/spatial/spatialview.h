#pragma once

#include "ui/spatial/spatialviewport.h"

class QComboBox;
class QMenu;
class QToolButton;

// keyframes of the selected objects over the length of the scene
class SpatialKeyStrip : public QWidget {
    Q_OBJECT
public:
    explicit SpatialKeyStrip(SpatialEditor* editor, QWidget* parent = nullptr);
    QSize sizeHint() const override { return {200, 22}; }
    QSize minimumSizeHint() const override { return {60, 22}; }
    std::vector<double> times() const;
    double xAt(double time) const;

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;

private:
    SpatialEditor* editor;
    double held = -1.0, moved = 0.0;
    bool scrubbing = false;
    double timeAt(double x) const;
    double keyAt(double x) const; // below zero for none
};

// the viewport with its tool row and the keyframes under it
class SpatialView : public QWidget {
    Q_OBJECT
public:
    explicit SpatialView(SpatialEditor* editor, QWidget* parent = nullptr);
    SpatialViewport* viewport() const { return view; }
    // everything that can be put in a scene
    static void fillAddMenu(QMenu* menu, SpatialEditor* editor, QWidget* parent);

private:
    SpatialEditor* editor;
    SpatialViewport* view;
    SpatialKeyStrip* strip;
    std::vector<QToolButton*> tools;
    QToolButton* add;
    QToolButton* axes;
    QToolButton* snap;
    QComboBox* look;
    QComboBox* mode;
    void sync();
    void showMenu(const QPoint& global);
};
