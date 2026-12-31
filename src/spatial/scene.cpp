#include "spatial/scene.h"

#include "core/keyframejson.h"
#include "spatial/planepose.h"

#include <QJsonArray>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <functional>

namespace Spatial {
namespace {

constexpr std::array<PropertyInfo, PropertyCount> kProperties{{
    {"px", "Position X", 0, -10000, 10000, 0.1}, {"py", "Position Y", 0, -10000, 10000, 0.1}, {"pz", "Position Z", 0, -10000, 10000, 0.1},
    {"rx", "Rotation X", 0, -36000, 36000, 1}, {"ry", "Rotation Y", 0, -36000, 36000, 1}, {"rz", "Rotation Z", 0, -36000, 36000, 1},
    {"sx", "Scale X", 1, -1000, 1000, 0.05}, {"sy", "Scale Y", 1, -1000, 1000, 0.05}, {"sz", "Scale Z", 1, -1000, 1000, 0.05},
    {"visible", "Visible", 1, 0, 1, 1},
    {"opacity", "Opacity", 1, 0, 1, 0.05}, {"r", "Red", 0.8, 0, 1, 0.05}, {"g", "Green", 0.8, 0, 1, 0.05}, {"b", "Blue", 0.8, 0, 1, 0.05},
    {"emission", "Emission", 0, 0, 50, 0.1}, {"metallic", "Metallic", 0, 0, 1, 0.05}, {"roughness", "Roughness", 0.5, 0.02, 1, 0.05},
    {"intensity", "Intensity", 3, 0, 1000, 0.25}, {"fov", "Field of view", 40, 2, 150, 1}, {"amount", "Amount", 1, 0, 1, 0.05},
    {"tx", "Texture X", 0, -1000, 1000, 0.05}, {"ty", "Texture Y", 0, -1000, 1000, 0.05},
}};

double finite(const QJsonValue& value, double fallback) {
    const double number = value.toDouble(fallback);
    return std::isfinite(number) ? number : fallback;
}

double bounded(const QJsonValue& value, double fallback, double low, double high) {
    return std::clamp(finite(value, fallback), low, high);
}

QColor colorOf(const QJsonValue& value, const QColor& fallback) {
    const QColor color(value.toString());
    return color.isValid() ? color : fallback;
}

template <typename Enum>
Enum enumOf(const QJsonValue& value, Enum last) {
    return static_cast<Enum>(std::clamp(value.toInt(0), 0, static_cast<int>(last)));
}

QJsonArray vectorJson(const QVector3D& v) { return {v.x(), v.y(), v.z()}; }

QVector3D vectorOf(const QJsonValue& value, const QVector3D& fallback = {}) {
    const QJsonArray a = value.toArray();
    if (a.size() != 3) return fallback;
    return {float(finite(a[0], 0)), float(finite(a[1], 0)), float(finite(a[2], 0))};
}

QJsonObject objectJson(const Object& o) {
    const Object plain;
    QJsonObject json{{"id", o.id}, {"name", o.name}, {"type", int(o.type)}};
    // only what differs, scenes get copied on every undo step
    const auto put = [&json](const char* key, const auto& value, const auto& normal) {
        if (value != normal) json[QLatin1String(key)] = value;
    };
    put("parent", o.parent, plain.parent);
    put("collection", o.collection, plain.collection);
    put("hidden", o.hidden, plain.hidden);
    put("locked", o.locked, plain.locked);
    QJsonObject props;
    for (int p = 0; p < PropertyCount; ++p) {
        const auto property = static_cast<Property>(p);
        const auto key = QLatin1String(info(property).key);
        if (o.animated(property)) {
            QJsonArray keys;
            for (const Keyframe& k : o.curves[p].getKeyframes()) keys.append(KeyframeJson::write(k));
            props[key] = QJsonObject{{"value", o.values[p]}, {"keys", keys}};
        } else if (o.values[p] != info(property).initial) {
            props[key] = o.values[p];
        }
    }
    if (!props.isEmpty()) json["props"] = props;
    put("geometry", o.geometry, plain.geometry);
    put("asset", o.asset, plain.asset);
    put("segments", o.segments, plain.segments);
    put("depth", o.depth, plain.depth);
    put("text", o.text, plain.text);
    put("font", o.font, plain.font);
    put("bold", o.bold, plain.bold);
    if (!o.outline.empty()) {
        QJsonArray points;
        for (const QPointF& point : o.outline) {
            points.append(point.x());
            points.append(point.y());
        }
        json["outline"] = points;
    }
    put("shading", int(o.shading), int(plain.shading));
    put("texture", o.texture, plain.texture);
    put("textureScale", o.textureScale, plain.textureScale);
    put("doubleSided", o.doubleSided, plain.doubleSided);
    put("billboard", o.billboard, plain.billboard);
    put("castShadow", o.castShadow, plain.castShadow);
    put("receiveShadow", o.receiveShadow, plain.receiveShadow);
    put("occluded", o.occluded, plain.occluded);
    put("occlusionBias", o.occlusionBias, plain.occlusionBias);
    put("outlineWidth", o.outlineWidth, plain.outlineWidth);
    put("outlineColor", o.outlineColor.name(), plain.outlineColor.name());
    put("glow", o.glow, plain.glow);
    if (o.type == ObjectType::Light) {
        json["light"] = int(o.light);
        put("cone", o.cone, plain.cone);
        put("softness", o.softness, plain.softness);
        put("range", o.range, plain.range);
    }
    if (o.type == ObjectType::Particles) {
        json["particles"] = o.particles;
        put("count", o.count, plain.count);
        put("size", o.size, plain.size);
        put("speed", o.speed, plain.speed);
        put("lifetime", o.lifetime, plain.lifetime);
        put("floor", o.floor, plain.floor);
        put("seed", o.seed, plain.seed);
    } else {
        put("size", o.size, plain.size);
    }
    put("track", o.track, plain.track);
    return json;
}

Object objectOf(const QJsonObject& json) {
    Object o;
    o.id = json["id"].toString();
    if (o.id.isEmpty()) o.id = newId();
    o.name = json["name"].toString("Object");
    o.parent = json["parent"].toString();
    o.collection = json["collection"].toString();
    o.type = enumOf(json["type"], ObjectType::Cloud);
    o.hidden = json["hidden"].toBool(false);
    o.locked = json["locked"].toBool(false);
    const QJsonObject props = json["props"].toObject();
    for (int p = 0; p < PropertyCount; ++p) {
        const PropertyInfo& meta = info(static_cast<Property>(p));
        const QJsonValue stored = props[QLatin1String(meta.key)];
        if (stored.isUndefined()) continue;
        if (!stored.isObject()) {
            o.values[p] = bounded(stored, meta.initial, meta.minimum, meta.maximum);
            continue;
        }
        o.values[p] = bounded(stored.toObject()["value"], meta.initial, meta.minimum, meta.maximum);
        for (const QJsonValue& key : stored.toObject()["keys"].toArray()) {
            QJsonObject keyJson = key.toObject();
            keyJson["value"] = bounded(keyJson["value"], meta.initial, meta.minimum, meta.maximum);
            KeyframeJson::read(o.curves[p], keyJson);
        }
    }
    o.geometry = json["geometry"].toString(o.geometry);
    o.asset = json["asset"].toString();
    o.segments = std::clamp(json["segments"].toInt(o.segments), 3, 256);
    o.depth = bounded(json["depth"], o.depth, 0.0, 100.0);
    o.text = json["text"].toString(o.text);
    o.font = json["font"].toString(o.font);
    o.bold = json["bold"].toBool(o.bold);
    const QJsonArray outline = json["outline"].toArray();
    for (int i = 0; i + 1 < outline.size() && i < 4000; i += 2) o.outline.emplace_back(finite(outline[i], 0), finite(outline[i + 1], 0));
    o.shading = enumOf(json["shading"], Shading::Holdout);
    o.texture = json["texture"].toString();
    o.textureScale = bounded(json["textureScale"], 1.0, 0.001, 1000.0);
    o.doubleSided = json["doubleSided"].toBool(o.doubleSided);
    o.billboard = json["billboard"].toBool(false);
    o.castShadow = json["castShadow"].toBool(true);
    o.receiveShadow = json["receiveShadow"].toBool(true);
    o.occluded = json["occluded"].toBool(true);
    o.occlusionBias = bounded(json["occlusionBias"], 0.0, -1000.0, 1000.0);
    o.outlineWidth = bounded(json["outlineWidth"], 0.0, 0.0, 100.0);
    o.outlineColor = colorOf(json["outlineColor"], o.outlineColor);
    o.glow = bounded(json["glow"], 0.0, 0.0, 10.0);
    o.light = enumOf(json["light"], LightKind::Area);
    o.cone = bounded(json["cone"], o.cone, 1.0, 170.0);
    o.softness = bounded(json["softness"], o.softness, 0.0, 20.0);
    o.range = bounded(json["range"], o.range, 0.1, 10000.0);
    o.particles = json["particles"].toString(o.particles);
    o.count = std::clamp(json["count"].toInt(o.count), 1, 20000);
    o.size = bounded(json["size"], o.size, 0.0005, 10.0);
    o.speed = bounded(json["speed"], o.speed, 0.0, 100.0);
    o.lifetime = bounded(json["lifetime"], o.lifetime, 0.05, 1000.0);
    o.floor = bounded(json["floor"], o.floor, -10000.0, 10000.0);
    o.seed = json["seed"].toInt(1);
    o.track = json["track"].toString();
    return o;
}

} // namespace

const PropertyInfo& info(Property property) { return kProperties[property]; }

QString newId() { return QUuid::createUuid().toString(QUuid::Id128).left(12); }

Object::Object() {
    for (int p = 0; p < PropertyCount; ++p) values[p] = kProperties[p].initial;
}

double Object::at(Property property, double time) const {
    const double value = animated(property) ? curves[property].evaluate(time) : values[property];
    return std::clamp(value, info(property).minimum, info(property).maximum);
}

void Object::set(Property property, double value, double time) {
    if (!std::isfinite(value)) return;
    value = std::clamp(value, info(property).minimum, info(property).maximum);
    if (animated(property)) curves[property].insertKeyframe(time, value);
    else values[property] = value;
}

void Object::setAnimated(Property property, bool on, double time) {
    if (on == animated(property)) return;
    if (on) {
        curves[property].insertKeyframe(time, values[property]);
    } else {
        values[property] = at(property, time);
        curves[property].clear();
    }
}

bool Object::anyAnimation() const {
    return std::any_of(curves.begin(), curves.end(), [](const AnimationCurve& c) { return !c.getKeyframes().empty(); });
}

QVector3D Object::position(double time) const {
    return {float(at(PositionX, time)), float(at(PositionY, time)), float(at(PositionZ, time))};
}

QVector3D Object::scale(double time) const {
    return {float(at(ScaleX, time)), float(at(ScaleY, time)), float(at(ScaleZ, time))};
}

QColor Object::color(double time) const {
    return QColor::fromRgbF(float(at(Red, time)), float(at(Green, time)), float(at(Blue, time)));
}

QMatrix4x4 Object::local(double time) const {
    QMatrix4x4 m;
    m.translate(position(time));
    m.rotate(rotationOf({float(at(RotationX, time)), float(at(RotationY, time)), float(at(RotationZ, time))}));
    m.scale(scale(time));
    return m;
}

QQuaternion rotationOf(const QVector3D& e) {
    return QQuaternion::fromAxisAndAngle(0, 0, 1, e.z()) * QQuaternion::fromAxisAndAngle(0, 1, 0, e.y()) *
           QQuaternion::fromAxisAndAngle(1, 0, 0, e.x());
}

QVector3D eulerOf(const QQuaternion& rotation) {
    const QMatrix3x3 m = rotation.normalized().toRotationMatrix();
    constexpr double degrees = 180.0 / 3.14159265358979323846;
    const double sy = std::clamp(-double(m(2, 0)), -1.0, 1.0);
    if (std::abs(sy) > 0.99999) {
        return {float(std::atan2(-double(m(1, 2)), double(m(1, 1))) * degrees), float(std::asin(sy) * degrees), 0.0f};
    }
    return {float(std::atan2(double(m(2, 1)), double(m(2, 2))) * degrees), float(std::asin(sy) * degrees),
            float(std::atan2(double(m(1, 0)), double(m(0, 0))) * degrees)};
}

void applyMatrix(Object& object, const QMatrix4x4& m, double time) {
    QVector3D x = m.column(0).toVector3D(), y = m.column(1).toVector3D(), z = m.column(2).toVector3D();
    QVector3D scale(x.length(), y.length(), z.length());
    if (scale.x() < 1e-9f || scale.y() < 1e-9f || scale.z() < 1e-9f) return;
    if (QVector3D::dotProduct(QVector3D::crossProduct(x, y), z) < 0) scale.setX(-scale.x());
    x /= scale.x();
    y /= scale.y();
    z /= scale.z();
    const QVector3D euler = eulerOf(QQuaternion::fromAxes(x, y, z));
    const QVector3D position = m.column(3).toVector3D();
    for (int axis = 0; axis < 3; ++axis) {
        object.set(static_cast<Property>(PositionX + axis), position[axis], time);
        // stay on the turn the object already made instead of snapping back to -180..180
        const double now = object.at(static_cast<Property>(RotationX + axis), time);
        object.set(static_cast<Property>(RotationX + axis), euler[axis] + 360.0 * std::round((now - euler[axis]) / 360.0), time);
        object.set(static_cast<Property>(ScaleX + axis), scale[axis], time);
    }
}

QMatrix4x4 projection(double fov, double aspect, const QRectF& rect, double nearPlane, double farPlane) {
    QMatrix4x4 lens;
    lens.perspective(float(fov), float(aspect), float(nearPlane), float(farPlane));
    QMatrix4x4 place;
    place.translate(float(rect.center().x() * 2.0 - 1.0), float(1.0 - rect.center().y() * 2.0));
    place.scale(float(rect.width()), float(rect.height()), 1.0f);
    return place * lens;
}

double DepthSettings::distance(double value) const {
    const double span = std::max(1e-6, high - low);
    const double v = std::pow(std::clamp((value - low) / span, 0.0, 1.0), std::max(0.05, gamma));
    // the network returns inverse depth, so blend 1/z
    const double inverse = 1.0 / std::max(0.01, farthest) + v * (1.0 / std::max(0.01, nearest) - 1.0 / std::max(0.01, farthest));
    return 1.0 / std::max(1e-6, inverse) + bias;
}

double DepthSettings::valueAt(double distance) const {
    const double inverse = 1.0 / std::max(1e-6, distance - bias);
    const double a = 1.0 / std::max(0.01, farthest), b = 1.0 / std::max(0.01, nearest);
    const double v = std::clamp((inverse - a) / std::max(1e-9, b - a), 0.0, 1.0);
    return low + std::pow(v, 1.0 / std::max(0.05, gamma)) * (high - low);
}

Pose CameraSolve::at(double time) const {
    if (poses.empty()) return {};
    auto next = std::lower_bound(poses.begin(), poses.end(), time, [](const Pose& p, double t) { return p.time < t; });
    if (next == poses.begin()) return poses.front();
    if (next == poses.end()) return poses.back();
    const Pose& a = *(next - 1);
    const Pose& b = *next;
    const float f = float(std::clamp((time - a.time) / std::max(1e-9, b.time - a.time), 0.0, 1.0));
    return {time, a.position + (b.position - a.position) * f, QQuaternion::slerp(a.rotation, b.rotation, f)};
}

QMatrix4x4 CameraSolve::alignment() const {
    QMatrix4x4 m;
    m.translate(offset);
    m.rotate(rotationOf(turn));
    m.scale(float(scale));
    return m;
}

const SurfaceFrame* SurfaceTrack::nearest(double time) const {
    if (frames.empty()) return nullptr;
    const auto next = std::lower_bound(frames.begin(), frames.end(), time, [](const SurfaceFrame& f, double t) { return f.time < t; });
    if (next == frames.begin()) return &frames.front();
    if (next == frames.end()) return &frames.back();
    return time - (next - 1)->time < next->time - time ? &*(next - 1) : &*next;
}

std::array<QPointF, 4> SurfaceTrack::cornersAt(double time) const {
    if (frames.empty()) return {};
    const auto next = std::lower_bound(frames.begin(), frames.end(), time, [](const SurfaceFrame& f, double t) { return f.time < t; });
    if (next == frames.begin()) return frames.front().corners;
    if (next == frames.end()) return frames.back().corners;
    const auto& a = *(next - 1);
    const double f = std::clamp((time - a.time) / std::max(1e-9, next->time - a.time), 0.0, 1.0);
    std::array<QPointF, 4> out;
    for (int i = 0; i < 4; ++i) out[i] = a.corners[i] * (1.0 - f) + next->corners[i] * f;
    return out;
}

void SurfaceTrack::correct(double time, const std::array<QPointF, 4>& corners) {
    const std::array<QPointF, 4> before = frames.empty() ? corners : cornersAt(time);
    std::array<QPointF, 4> change;
    for (size_t i = 0; i < 4; ++i) change[i] = corners[i] - before[i];
    auto at = std::lower_bound(frames.begin(), frames.end(), time - 0.004, [](const SurfaceFrame& f, double t) { return f.time < t; });
    if (at == frames.end() || at->time > time + 0.004) {
        SurfaceFrame f;
        f.time = time;
        at = frames.insert(at, f);
    }
    const size_t here = size_t(at - frames.begin());
    const auto share = [&](size_t from, size_t to, double fixed) {
        // `fixed` is the time of the hand set frame the change fades out towards, nan without one
        for (size_t k = from; k < to; ++k) {
            const double weight = std::isnan(fixed) ? 1.0 : std::clamp((frames[k].time - fixed) / (time - fixed), 0.0, 1.0);
            for (size_t i = 0; i < 4; ++i) frames[k].corners[i] += change[i] * weight;
        }
    };
    size_t left = here, right = here;
    while (left > 0 && !frames[left - 1].manual) --left;
    while (right + 1 < frames.size() && !frames[right + 1].manual) ++right;
    share(left, here, left > 0 ? frames[left - 1].time : std::nan(""));
    share(here + 1, right + 1, right + 1 < frames.size() ? frames[right + 1].time : std::nan(""));
    frames[here].corners = corners;
    frames[here].manual = true;
    frames[here].confidence = 1.0f;
}

std::optional<QMatrix4x4> SurfaceTrack::poseAt(double time, double lens) const {
    if (frames.empty()) return std::nullopt;
    return PlanePose::fromCorners(cornersAt(time), lens > 0 ? lens : fov, footageAspect, width, width / std::max(1e-6, aspect));
}

Object* Scene::find(const QString& id) {
    for (Object& o : objects) if (o.id == id) return &o;
    return nullptr;
}

const Object* Scene::find(const QString& id) const { return const_cast<Scene*>(this)->find(id); }

SurfaceTrack* Scene::track(const QString& id) {
    for (SurfaceTrack& t : tracks) if (t.id == id) return &t;
    return nullptr;
}

const SurfaceTrack* Scene::track(const QString& id) const { return const_cast<Scene*>(this)->track(id); }

void Scene::setSurfaceWidth(const QString& id, double width) {
    SurfaceTrack* t = track(id);
    if (!t || t->width <= 0 || width <= 0) return;
    const double was = t->width;
    t->width = width;
    for (Object& o : objects) {
        if (o.track != id || o.geometry != "plane" || std::abs(o.values[ScaleX] - was) > was * 0.01) continue;
        o.values[ScaleX] *= width / was;
        o.values[ScaleY] *= width / was;
    }
}

const Object* Scene::camera() const {
    const Object* chosen = find(activeCamera);
    if (chosen && chosen->type == ObjectType::Camera) return chosen;
    for (const Object& o : objects) if (o.type == ObjectType::Camera) return &o;
    return nullptr;
}

Object& Scene::add(ObjectType type, const QString& geometry, const QString& name) {
    Object o;
    o.id = newId();
    o.type = type;
    if (!geometry.isEmpty()) o.geometry = geometry;
    QSet<QString> taken;
    for (const Object& other : objects) taken.insert(other.name);
    o.name = name;
    for (int n = 2; taken.contains(o.name); ++n) o.name = QString("%1 %2").arg(name).arg(n);
    objects.push_back(std::move(o));
    return objects.back();
}

void Scene::remove(const QString& id) {
    QSet<QString> doomed{id};
    for (bool grew = true; grew;) {
        grew = false;
        for (const Object& o : objects) {
            if (doomed.contains(o.parent) && !doomed.contains(o.id)) {
                doomed.insert(o.id);
                grew = true;
            }
        }
    }
    std::erase_if(objects, [&](const Object& o) { return doomed.contains(o.id); });
    if (doomed.contains(activeCamera)) activeCamera.clear();
}

QString Scene::duplicate(const QString& id) {
    std::vector<Object> copies;
    std::function<QString(const QString&, const QString&)> copy = [&](const QString& from, const QString& parent) {
        const Object* source = find(from);
        if (!source) return QString();
        Object o = *source;
        o.id = newId();
        o.parent = parent;
        const QString made = o.id;
        copies.push_back(std::move(o));
        for (const Object& child : objects) if (child.parent == from) copy(child.id, made);
        return made;
    };
    const Object* original = find(id);
    if (!original) return {};
    const QString made = copy(id, original->parent);
    copies.front().name += " copy";
    objects.insert(objects.end(), copies.begin(), copies.end());
    return made;
}

bool Scene::canParent(const QString& child, const QString& parent) const {
    QString id = parent;
    for (size_t steps = 0; !id.isEmpty() && steps <= objects.size(); ++steps) {
        if (id == child) return false;
        const Object* o = find(id);
        if (!o) return parent.isEmpty();
        id = o->parent;
    }
    return true;
}

bool Scene::setParent(const QString& child, const QString& parent, double time, double footageTime) {
    Object* o = find(child);
    if (!o || !canParent(child, parent)) return false;
    const QMatrix4x4 before = placement(*o, time, footageTime);
    o->parent = parent;
    bool invertible = false;
    const QMatrix4x4 inverse = parentWorld(*o, time, footageTime).inverted(&invertible);
    if (invertible) applyMatrix(*o, inverse * before, time);
    return true;
}

bool Scene::visible(const Object& object, double time) const {
    const Object* o = &object;
    for (size_t steps = 0; o && steps <= objects.size(); ++steps) {
        if (o->hidden || o->at(Visible, time) < 0.5) return false;
        o = o->parent.isEmpty() ? nullptr : find(o->parent);
    }
    return true;
}

QMatrix4x4 Scene::parentWorld(const Object& object, double time, double footageTime) const {
    QMatrix4x4 out;
    if (const SurfaceTrack* carrier = object.track.isEmpty() ? nullptr : track(object.track)) {
        if (const auto pose = carrier->poseAt(footageTime, fov(time))) return cameraPose(time, footageTime) * *pose;
    }
    if (const Object* up = object.parent.isEmpty() ? nullptr : find(object.parent)) {
        if (canParent(object.id, object.parent)) out = placement(*up, time, footageTime);
    }
    return out;
}

QMatrix4x4 Scene::placement(const Object& object, double time, double footageTime) const {
    return parentWorld(object, time, footageTime) * object.local(time);
}

QMatrix4x4 Scene::cameraPose(double time, double footageTime) const {
    if (solve.enabled && !solve.empty()) {
        const Pose pose = solve.at(footageTime);
        const QQuaternion turn = rotationOf(solve.turn);
        QMatrix4x4 m;
        m.translate(solve.alignment().map(pose.position));
        m.rotate(turn * pose.rotation);
        return m;
    }
    const Object* eye = camera();
    if (!eye) return {};
    // a camera's scale means nothing and a tracked camera would chase itself
    QMatrix4x4 m;
    if (!eye->parent.isEmpty() && eye->track.isEmpty()) {
        const Object* up = find(eye->parent);
        if (up && up->track.isEmpty() && canParent(eye->id, eye->parent)) m = placement(*up, time, footageTime);
    }
    m.translate(eye->position(time));
    m.rotate(rotationOf({float(eye->at(RotationX, time)), float(eye->at(RotationY, time)), float(eye->at(RotationZ, time))}));
    return m;
}

double Scene::fov(double time) const {
    if (solve.enabled && !solve.empty()) return solve.fov;
    const Object* eye = camera();
    return eye ? eye->at(Fov, time) : 40.0;
}

bool Scene::animated() const {
    if (solve.enabled && !solve.empty()) return true;
    return std::any_of(objects.begin(), objects.end(), [](const Object& o) {
        return o.anyAnimation() || o.type == ObjectType::Particles || !o.track.isEmpty() || o.shading == Shading::Hologram ||
               o.shading == Shading::Portal;
    });
}

QJsonObject Scene::toJson() const {
    QJsonObject json{{"version", 1}};
    QJsonArray list;
    for (const Object& o : objects) list.append(objectJson(o));
    json["objects"] = list;
    json["camera"] = activeCamera;
    json["world"] = QJsonObject{{"sky", world.sky.name()}, {"ground", world.ground.name()}, {"ambient", world.ambient},
        {"environment", world.environment}, {"environmentTurn", world.environmentTurn}, {"reflections", world.reflections},
        {"shadows", world.shadows}, {"shadowStrength", world.shadowStrength}, {"occlusion", world.occlusion},
        {"occlusionStrength", world.occlusionStrength}, {"fog", world.fog}, {"fogColor", world.fogColor.name()},
        {"fogStart", world.fogStart}, {"fogDensity", world.fogDensity}};
    QJsonObject map{{"enabled", depth.enabled}, {"model", depth.model}, {"near", depth.nearest}, {"far", depth.farthest},
        {"low", depth.low}, {"high", depth.high}, {"gamma", depth.gamma}, {"softness", depth.softness}, {"bias", depth.bias},
        {"refine", depth.refineEdges}, {"smoothing", depth.smoothing}, {"interval", depth.interval}, {"detail", depth.detail}, {"maps", depth.maps}};
    if (depth.subjects != DepthSettings::Subjects::Ignore) map["subjects"] = int(depth.subjects);
    if (depth.frozen) map["frozen"] = *depth.frozen;
    json["depth"] = map;
    json["footage"] = int(footage);
    json["footageAmount"] = footageAmount;
    json["focus"] = focus;
    json["scan"] = QJsonObject{{"whole", scan.whole}, {"detail", scan.detail}, {"cleaning", scan.cleaning}, {"smoothing", scan.smoothing}, {"reach", scan.reach}};
    if (!solve.empty()) {
        QJsonArray poses, points;
        for (const Pose& p : solve.poses) {
            for (double v : {p.time, double(p.position.x()), double(p.position.y()), double(p.position.z()), double(p.rotation.scalar()),
                             double(p.rotation.x()), double(p.rotation.y()), double(p.rotation.z())}) poses.append(v);
        }
        for (const CloudPoint& p : solve.points) {
            for (double v : {double(p.position.x()), double(p.position.y()), double(p.position.z()), double(p.color & 0xffffff)}) points.append(v);
        }
        json["solve"] = QJsonObject{{"enabled", solve.enabled}, {"source", solve.source}, {"fov", solve.fov}, {"aspect", solve.aspect},
            {"error", solve.error}, {"rotationOnly", solve.rotationOnly}, {"poses", poses}, {"points", points},
            {"offset", vectorJson(solve.offset)}, {"turn", vectorJson(solve.turn)}, {"scale", solve.scale}};
    }
    QJsonArray surfaces;
    for (const SurfaceTrack& t : tracks) {
        QJsonArray frames;
        for (const SurfaceFrame& f : t.frames) {
            frames.append(f.time);
            for (const QPointF& corner : f.corners) {
                frames.append(corner.x());
                frames.append(corner.y());
            }
            frames.append(f.manual ? 1 : 0);
            frames.append(double(f.confidence));
        }
        surfaces.append(QJsonObject{{"id", t.id}, {"name", t.name}, {"source", t.source}, {"fov", t.fov}, {"footageAspect", t.footageAspect},
            {"aspect", t.aspect}, {"width", t.width}, {"frames", frames}});
    }
    if (!surfaces.isEmpty()) json["surfaces"] = surfaces;
    return json;
}

Scene Scene::fromJson(const QJsonObject& json) {
    Scene scene;
    QSet<QString> seen;
    for (const QJsonValue& value : json["objects"].toArray()) {
        Object o = objectOf(value.toObject());
        if (seen.contains(o.id)) o.id = newId();
        seen.insert(o.id);
        scene.objects.push_back(std::move(o));
    }
    scene.activeCamera = json["camera"].toString();
    World& w = scene.world;
    const QJsonObject world = json["world"].toObject();
    w.sky = colorOf(world["sky"], w.sky);
    w.ground = colorOf(world["ground"], w.ground);
    w.ambient = bounded(world["ambient"], w.ambient, 0, 20);
    w.environment = world["environment"].toString();
    w.environmentTurn = bounded(world["environmentTurn"], 0, -36000, 36000);
    w.reflections = bounded(world["reflections"], w.reflections, 0, 4);
    w.shadows = world["shadows"].toBool(w.shadows);
    w.shadowStrength = bounded(world["shadowStrength"], w.shadowStrength, 0, 1);
    w.occlusion = world["occlusion"].toBool(w.occlusion);
    w.occlusionStrength = bounded(world["occlusionStrength"], w.occlusionStrength, 0, 2);
    w.fog = world["fog"].toBool(false);
    w.fogColor = colorOf(world["fogColor"], w.fogColor);
    w.fogStart = bounded(world["fogStart"], w.fogStart, 0, 10000);
    w.fogDensity = bounded(world["fogDensity"], w.fogDensity, 0, 10);
    DepthSettings& d = scene.depth;
    const QJsonObject depth = json["depth"].toObject();
    d.enabled = depth["enabled"].toBool(d.enabled);
    d.model = depth["model"].toString();
    d.nearest = bounded(depth["near"], d.nearest, 0.01, 100000);
    d.farthest = bounded(depth["far"], d.farthest, 0.02, 100000);
    d.low = bounded(depth["low"], 0, 0, 1);
    d.high = bounded(depth["high"], 1, 0, 1);
    d.gamma = bounded(depth["gamma"], 1, 0.05, 10);
    d.softness = bounded(depth["softness"], d.softness, 0, 1);
    d.bias = bounded(depth["bias"], 0, -1000, 1000);
    d.refineEdges = depth["refine"].toBool(true);
    d.smoothing = bounded(depth["smoothing"], d.smoothing, 0, 0.95);
    d.interval = bounded(depth["interval"], 0, 0, 10);
    d.detail = int(bounded(depth["detail"], d.detail, 140, 1036));
    d.maps = depth["maps"].toString();
    d.subjects = enumOf(depth["subjects"], DepthSettings::Subjects::Only);
    if (depth["frozen"].isDouble()) d.frozen = finite(depth["frozen"], 0);
    scene.footage = enumOf(json["footage"], FootageEffect::DepthColor);
    scene.footageAmount = bounded(json["footageAmount"], 0.5, 0, 1);
    scene.focus = bounded(json["focus"], 5, 0.01, 100000);
    const QJsonObject scan = json["scan"].toObject();
    scene.scan.whole = scan["whole"].toBool(true);
    scene.scan.detail = int(bounded(scan["detail"], 2, 0, 3));
    scene.scan.cleaning = bounded(scan["cleaning"], 0.5, 0, 1);
    scene.scan.smoothing = bounded(scan["smoothing"], 0.3, 0, 1);
    scene.scan.reach = bounded(scan["reach"], 30, 0.1, 100000);
    const QJsonObject solve = json["solve"].toObject();
    if (!solve.isEmpty()) {
        CameraSolve& s = scene.solve;
        s.enabled = solve["enabled"].toBool(true);
        s.source = solve["source"].toString();
        s.fov = bounded(solve["fov"], 40, 2, 150);
        s.aspect = bounded(solve["aspect"], 16.0 / 9.0, 0.05, 20);
        s.error = finite(solve["error"], 0);
        s.rotationOnly = solve["rotationOnly"].toBool(false);
        s.offset = vectorOf(solve["offset"]);
        s.turn = vectorOf(solve["turn"]);
        s.scale = bounded(solve["scale"], 1, 1e-4, 1e4);
        const QJsonArray poses = solve["poses"].toArray();
        for (int i = 0; i + 7 < poses.size(); i += 8) {
            const auto v = [&](int k) { return float(finite(poses[i + k], 0)); };
            QQuaternion q(v(4), v(5), v(6), v(7));
            if (q.isNull()) q = QQuaternion();
            s.poses.push_back({finite(poses[i], 0), {v(1), v(2), v(3)}, q.normalized()});
        }
        std::stable_sort(s.poses.begin(), s.poses.end(), [](const Pose& a, const Pose& b) { return a.time < b.time; });
        const QJsonArray points = solve["points"].toArray();
        for (int i = 0; i + 3 < points.size(); i += 4) {
            const auto v = [&](int k) { return float(finite(points[i + k], 0)); };
            s.points.push_back({{v(0), v(1), v(2)}, 0xff000000u | QRgb(points[i + 3].toInt())});
        }
    }
    for (const QJsonValue& value : json["surfaces"].toArray()) {
        const QJsonObject o = value.toObject();
        SurfaceTrack t;
        t.id = o["id"].toString();
        if (t.id.isEmpty()) t.id = newId();
        t.name = o["name"].toString("Surface");
        t.source = o["source"].toString();
        t.fov = bounded(o["fov"], 40, 2, 150);
        t.footageAspect = bounded(o["footageAspect"], 16.0 / 9.0, 0.05, 20);
        t.aspect = bounded(o["aspect"], 1, 0.01, 100);
        t.width = bounded(o["width"], 2, 0.001, 10000);
        const QJsonArray frames = o["frames"].toArray();
        for (int i = 0; i + 10 < frames.size(); i += 11) {
            SurfaceFrame f;
            f.time = finite(frames[i], 0);
            for (int c = 0; c < 4; ++c) f.corners[c] = {finite(frames[i + 1 + c * 2], 0), finite(frames[i + 2 + c * 2], 0)};
            f.manual = frames[i + 9].toInt() != 0;
            f.confidence = float(finite(frames[i + 10], 1));
            t.frames.push_back(f);
        }
        std::stable_sort(t.frames.begin(), t.frames.end(), [](const SurfaceFrame& a, const SurfaceFrame& b) { return a.time < b.time; });
        scene.tracks.push_back(std::move(t));
    }
    return scene;
}

Scene Scene::starter() {
    Scene scene;
    Object& camera = scene.add(ObjectType::Camera, {}, "Camera");
    camera.values[PositionY] = 1.2;
    camera.values[PositionZ] = 6.0;
    scene.activeCamera = camera.id;
    Object& sun = scene.add(ObjectType::Light, {}, "Sun");
    sun.light = LightKind::Sun;
    sun.values[PositionX] = 3.0;
    sun.values[PositionY] = 5.0;
    sun.values[PositionZ] = 3.0;
    sun.values[RotationX] = -50.0;
    sun.values[RotationY] = 35.0;
    for (int p : {Red, Green, Blue}) sun.values[p] = 1.0;
    return scene;
}

} // namespace Spatial
