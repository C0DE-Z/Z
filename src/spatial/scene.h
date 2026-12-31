#pragma once

// a 3d scene that lives inside a timeline clip. y is up, cameras look down -z,
// units are roughly metres. animation runs on the clip's clock, camera and
// surface tracks on the footage's clock so they survive trims and retimes

#include "core/keyframe.h"

#include <QColor>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QRectF>
#include <QString>
#include <QVector3D>

#include <array>
#include <optional>
#include <vector>

namespace Spatial {

enum class ObjectType { Empty, Mesh, Light, Camera, Particles, Cloud };
enum class LightKind { Sun, Point, Spot, Area };
enum class Shading { Standard, Unlit, Wireframe, Hologram, Portal, ShadowCatcher, Holdout };
enum class FootageEffect { None, Blur, Displace, DepthGrey, DepthColor };

// everything that can hold keyframes
enum Property {
    PositionX, PositionY, PositionZ,
    RotationX, RotationY, RotationZ, // degrees, applied x then y then z
    ScaleX, ScaleY, ScaleZ,
    Visible,
    Opacity, Red, Green, Blue,
    Emission, Metallic, Roughness,
    Intensity, // lights
    Fov,       // cameras, vertical degrees
    Amount,    // particles, 0..1 of the count
    TextureX, TextureY,
    PropertyCount
};

struct PropertyInfo {
    const char* key;
    const char* label;
    double initial, minimum, maximum, step;
};
const PropertyInfo& info(Property property);

struct Object {
    QString id;
    QString name;
    QString parent;
    QString collection;
    ObjectType type = ObjectType::Mesh;
    bool hidden = false;
    bool locked = false;

    std::array<double, PropertyCount> values;
    std::array<AnimationCurve, PropertyCount> curves;

    // cube sphere cylinder cone plane torus text outline asset scan. a scan keeps the size of its file
    QString geometry = "cube";
    QString asset;
    int segments = 32;
    double depth = 0.2; // how far text and outlines are extruded
    QString text = "Text";
    QString font = "Arial";
    bool bold = true;
    std::vector<QPointF> outline;

    Shading shading = Shading::Standard;
    QString texture;
    double textureScale = 1.0;
    bool doubleSided = false;
    bool billboard = false;
    bool castShadow = true;
    bool receiveShadow = true;
    bool occluded = true; // hidden by nearer things in the footage
    double occlusionBias = 0.0;
    double outlineWidth = 0.0; // pixels at 1080 lines
    QColor outlineColor = QColor("#FFFFFF");
    double glow = 0.0;

    LightKind light = LightKind::Sun;
    double cone = 45.0;
    double softness = 0.3; // shadow blur, or the size of an area light
    double range = 20.0;

    // dust snow rain sparks
    QString particles = "dust";
    int count = 400;
    double size = 0.03;
    double speed = 1.0;
    double lifetime = 4.0;
    double floor = 0.0; // where sparks bounce and rain and snow stop
    int seed = 1;

    QString track; // a surface track that carries this object

    Object();
    bool animated(Property property) const { return !curves[property].getKeyframes().empty(); }
    double at(Property property, double time) const;
    void set(Property property, double value, double time);
    void setAnimated(Property property, bool on, double time);
    bool anyAnimation() const;
    bool fromFile() const { return geometry == "asset" || geometry == "scan"; }
    QVector3D position(double time) const;
    QVector3D scale(double time) const;
    QMatrix4x4 local(double time) const;
    QColor color(double time) const;
};

struct World {
    QColor sky = QColor("#8FA6C4");
    QColor ground = QColor("#4A4640");
    double ambient = 0.6;
    QString environment; // equirect picture, .hdr or anything qt reads
    double environmentTurn = 0.0;
    double reflections = 0.8;
    bool shadows = true;
    double shadowStrength = 0.7;
    bool occlusion = true; // ambient occlusion between objects
    double occlusionStrength = 0.6;
    bool fog = false;
    QColor fogColor = QColor("#B8C2CC");
    double fogStart = 4.0;
    double fogDensity = 0.08;
};

// how a relative depth map turns into scene distance
struct DepthSettings {
    bool enabled = true;
    QString model;
    double nearest = 1.5;
    double farthest = 30.0;
    double low = 0.0;  // clipped ends of the map, 0 far to 1 near
    double high = 1.0;
    double gamma = 1.0;
    double softness = 0.03; // blend at an edge, relative to the distance
    double bias = 0.0;
    bool refineEdges = true;
    double smoothing = 0.5; // towards the previous frames when generating
    double interval = 0.0;  // seconds between maps, 0 every frame
    int detail = 518;       // short side the network sees
    QString maps;           // which stored maps belong to this, set when they are made
    std::optional<double> frozen; // hold the map of this footage time
    enum class Subjects { Ignore, Whole, Only };
    Subjects subjects = Subjects::Ignore; // what to do with the ones a scan found

    // view distance for a map value of 0 (far) to 1 (near)
    double distance(double value) const;
    double valueAt(double distance) const;
};

struct Pose {
    double time = 0.0; // footage seconds
    QVector3D position;
    QQuaternion rotation;
};

struct CloudPoint {
    QVector3D position;
    QRgb color = 0xffffffff;
};

struct CameraSolve {
    bool enabled = true;
    QString source; // the footage it belongs to
    double fov = 40.0;
    double aspect = 16.0 / 9.0;
    double error = 0.0; // mean reprojection, pixels at 1080 lines
    bool rotationOnly = false;
    std::vector<Pose> poses;
    std::vector<CloudPoint> points;
    // user alignment on top of the solve
    QVector3D offset;
    QVector3D turn;
    double scale = 1.0;

    bool empty() const { return poses.empty(); }
    Pose at(double time) const;
    QMatrix4x4 alignment() const;
};

struct SurfaceFrame {
    double time = 0.0;
    std::array<QPointF, 4> corners; // 0..1 of the footage from the top left, clockwise
    bool manual = false;
    float confidence = 1.0f;
};

struct SurfaceTrack {
    QString id;
    QString name;
    QString source;
    double fov = 40.0;
    double footageAspect = 16.0 / 9.0;
    double aspect = 1.0; // width over height of the real surface
    double width = 2.0;  // in scene units, sets how far away it is
    std::vector<SurfaceFrame> frames;

    const SurfaceFrame* nearest(double time) const;
    std::array<QPointF, 4> cornersAt(double time) const;
    // the surface in camera space: x right, y up, centred, facing the camera
    // `lens` is the field of view it is drawn with, 0 for the one it was made with
    std::optional<QMatrix4x4> poseAt(double time, double lens = 0.0) const;
    // puts the corners right at `time` and shares the change out up to the next frames
    // that were set by hand. without one on a side it holds to the end
    void correct(double time, const std::array<QPointF, 4>& corners);
};

struct ScanSettings {
    bool whole = true; // from all over the shot, or only the frame at the playhead
    int detail = 2;
    double cleaning = 0.5;
    double smoothing = 0.3;
    double reach = 30.0;
};

struct Scene {
    std::vector<Object> objects;
    QString activeCamera;
    World world;
    DepthSettings depth;
    CameraSolve solve;
    std::vector<SurfaceTrack> tracks;
    ScanSettings scan;
    FootageEffect footage = FootageEffect::None;
    double footageAmount = 0.5;
    double focus = 5.0; // distance that stays sharp

    Object* find(const QString& id);
    const Object* find(const QString& id) const;
    const SurfaceTrack* track(const QString& id) const;
    SurfaceTrack* track(const QString& id);
    // how wide a surface really is. the plane that covers it stays the right size
    void setSurfaceWidth(const QString& id, double width);
    const Object* camera() const;
    Object& add(ObjectType type, const QString& geometry, const QString& name);
    // with everything parented to it
    void remove(const QString& id);
    QString duplicate(const QString& id);
    // false for itself or its own descendants
    bool canParent(const QString& child, const QString& parent) const;
    // keeps the object where it is on screen
    bool setParent(const QString& child, const QString& parent, double time, double footageTime);

    bool visible(const Object& object, double time) const;
    QMatrix4x4 placement(const Object& object, double time, double footageTime) const;
    QMatrix4x4 parentWorld(const Object& object, double time, double footageTime) const;
    // camera to world
    QMatrix4x4 cameraPose(double time, double footageTime) const;
    double fov(double time) const;
    // needs a new picture every frame even over the same footage
    bool animated() const;

    QJsonObject toJson() const;
    static Scene fromJson(const QJsonObject& json);
    static Scene starter();
};

QString newId();
// a projection whose picture fills `rect` (0..1, y down) of the canvas
QMatrix4x4 projection(double fov, double aspect, const QRectF& rect, double nearPlane = 0.05, double farPlane = 500.0);
// splits a matrix back into the object's position, rotation and scale
void applyMatrix(Object& object, const QMatrix4x4& local, double time);
QVector3D eulerOf(const QQuaternion& rotation);
QQuaternion rotationOf(const QVector3D& euler);

} // namespace Spatial
