#pragma once

#include "engine/videoframe.h"
#include "spatial/depthmap.h"
#include "spatial/scene.h"

#include <QObject>
#include <QSize>
#include <QStringList>

#include <functional>
#include <memory>

// the scene being worked on, shared by the viewport and the panels. changes go
// out as clip settings, so undo, autosave and the preview need nothing special
class SpatialEditor : public QObject {
    Q_OBJECT
public:
    // what the scene sits on at the playhead
    struct Shot {
        QString media; // empty without footage
        double time = 0.0;
        QRectF rect{0, 0, 1, 1};
        double fps = 30.0;
        double start = 0.0, length = 0.0; // the piece of the media under the scene
        bool playing = false; // the panels keep out of the way
    };

    explicit SpatialEditor(QObject* parent = nullptr) : QObject(parent) {}

    bool open() const { return !clip.isEmpty(); }
    const QString& clipId() const { return clip; }
    const Spatial::Scene& scene() const { return content; }
    double time() const { return now; }
    double length() const { return span; }
    const Shot& shot() const { return under; }
    QSize canvas() const { return frame; }

    void setClip(const QString& id, const QJsonObject& settings, QSize canvas);
    void setMoment(double time, double length, const Shot& shot);

    const QStringList& selection() const { return selected; }
    const Spatial::Object* active() const { return selected.isEmpty() ? nullptr : content.find(selected.last()); }
    void select(const QStringList& ids);

    // changes named the same in a row are one undo step
    void edit(const QString& what, const std::function<void(Spatial::Scene&)>& change);
    void editSelected(const QString& what, const std::function<void(Spatial::Object&)>& change);
    void set(Spatial::Property property, double value);
    // the next edit starts an undo step of its own
    void finishGesture() { ++gesture; }
    QString add(Spatial::ObjectType type, const QString& geometry, const QString& name, const std::function<void(Spatial::Object&)>& setup = {});
    void removeSelected();
    void duplicateSelected();
    void groupSelected();

    // set by the window
    std::function<std::shared_ptr<const DecodedVideoFrame>()> footageFrame;
    std::function<std::shared_ptr<const Spatial::DepthMap>()> depthMap;

signals:
    void sceneChanged();
    void selectionChanged();
    void momentChanged();
    void edited(const QJsonObject& settings, const QString& what, int gesture);
    void seekRequested(double time);
    void message(const QString& text);
    void depthChanged();

private:
    QString clip;
    QJsonObject stored;
    Spatial::Scene content;
    QStringList selected;
    QSize frame{1920, 1080};
    double now = 0.0, span = 0.0;
    Shot under;
    int gesture = 0;
};
