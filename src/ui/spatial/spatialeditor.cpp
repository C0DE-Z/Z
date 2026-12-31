#include "ui/spatial/spatialeditor.h"

using namespace Spatial;

void SpatialEditor::setClip(const QString& id, const QJsonObject& settings, QSize canvas) {
    const bool other = id != clip;
    if (!other && settings == stored && canvas == frame) return;
    clip = id;
    stored = settings;
    frame = canvas;
    content = id.isEmpty() ? Scene() : Scene::fromJson(settings);
    QStringList kept;
    for (const QString& s : std::as_const(selected)) if (content.find(s)) kept << s;
    const bool lost = kept != selected;
    selected = kept;
    if (other) ++gesture;
    emit sceneChanged();
    if (lost || other) emit selectionChanged();
}

void SpatialEditor::setMoment(double time, double length, const Shot& shot) {
    now = time;
    span = length;
    under = shot;
    emit momentChanged();
}

void SpatialEditor::select(const QStringList& ids) {
    QStringList known;
    for (const QString& id : ids) if (content.find(id) && !known.contains(id)) known << id;
    if (known == selected) return;
    selected = known;
    ++gesture;
    emit selectionChanged();
}

void SpatialEditor::edit(const QString& what, const std::function<void(Scene&)>& change) {
    if (!open()) return;
    change(content);
    const QJsonObject next = content.toJson();
    if (next == stored) return;
    stored = next;
    QStringList kept;
    for (const QString& s : std::as_const(selected)) if (content.find(s)) kept << s;
    const bool lost = kept != selected;
    selected = kept;
    emit edited(stored, what, gesture);
    emit sceneChanged();
    if (lost) emit selectionChanged();
}

void SpatialEditor::editSelected(const QString& what, const std::function<void(Object&)>& change) {
    edit(what, [&](Scene& scene) {
        for (const QString& id : std::as_const(selected)) {
            Object* object = scene.find(id);
            if (object && !object->locked) change(*object);
        }
    });
}

void SpatialEditor::set(Property property, double value) {
    editSelected(QString("Change %1").arg(QString::fromLatin1(info(property).label)), [&](Object& o) { o.set(property, value, now); });
}

QString SpatialEditor::add(ObjectType type, const QString& geometry, const QString& name, const std::function<void(Object&)>& setup) {
    if (!open()) return {};
    QString id;
    finishGesture();
    edit(QString("Add %1").arg(name), [&](Scene& scene) {
        Object& o = scene.add(type, geometry, name);
        id = o.id;
        if (setup) setup(o);
        if (type == ObjectType::Camera && !scene.camera()) scene.activeCamera = id;
    });
    select({id});
    return id;
}

void SpatialEditor::removeSelected() {
    const QStringList ids = selected;
    finishGesture();
    edit(ids.size() == 1 ? "Delete object" : "Delete objects", [&](Scene& scene) {
        for (const QString& id : ids) {
            const Object* o = scene.find(id);
            if (o && !o->locked) scene.remove(id);
        }
    });
}

void SpatialEditor::duplicateSelected() {
    QStringList made;
    finishGesture();
    edit("Duplicate", [&](Scene& scene) {
        for (const QString& id : std::as_const(selected)) made << scene.duplicate(id);
    });
    select(made);
}

void SpatialEditor::groupSelected() {
    if (selected.isEmpty()) return;
    const QStringList ids = selected;
    QString group;
    finishGesture();
    edit("Group", [&](Scene& scene) {
        QVector3D middle;
        for (const QString& id : ids) middle += scene.placement(*scene.find(id), now, under.time).column(3).toVector3D() / float(ids.size());
        Object& empty = scene.add(ObjectType::Empty, {}, "Group");
        group = empty.id;
        for (int axis = 0; axis < 3; ++axis) empty.values[PositionX + axis] = middle[axis];
        for (const QString& id : ids) scene.setParent(id, group, now, under.time);
    });
    select({group});
}
