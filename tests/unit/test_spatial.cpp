#include "spatial/lightmatch.h"
#include "spatial/mesh.h"
#include "spatial/particles.h"
#include "spatial/planepose.h"
#include "spatial/presets.h"
#include "spatial/scene.h"
#include "test_checks.h"

#include <QDateTime>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThreadPool>

#include <atomic>
#include <cmath>
#include <map>

using namespace Spatial;
using ZTest::check;

namespace {

bool near(double a, double b, double tolerance = 1e-4) { return std::abs(a - b) <= tolerance; }
bool near(const QVector3D& a, const QVector3D& b, double tolerance = 1e-4) { return (a - b).length() <= tolerance; }

double surface(const Mesh& m) {
    double sum = 0;
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        const auto &a = m.vertices[m.indices[i]].position, &b = m.vertices[m.indices[i + 1]].position, &c = m.vertices[m.indices[i + 2]].position;
        sum += QVector3D::crossProduct(b - a, c - a).length() / 2;
    }
    return sum;
}

double volume(const Mesh& m) {
    double sum = 0;
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        const auto &a = m.vertices[m.indices[i]].position, &b = m.vertices[m.indices[i + 1]].position, &c = m.vertices[m.indices[i + 2]].position;
        sum += QVector3D::dotProduct(a, QVector3D::crossProduct(b, c)) / 6;
    }
    return sum;
}

// every edge is walked once each way, so nothing leaks
bool closed(const Mesh& m) {
    const auto key = [](const QVector3D& p) {
        return QString("%1,%2,%3").arg(std::lround(p.x() * 1e4)).arg(std::lround(p.y() * 1e4)).arg(std::lround(p.z() * 1e4));
    };
    std::map<std::pair<QString, QString>, int> edges;
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        QString k[3];
        for (int j = 0; j < 3; ++j) k[j] = key(m.vertices[m.indices[i + j]].position);
        for (int j = 0; j < 3; ++j) if (k[j] != k[(j + 1) % 3]) ++edges[{k[j], k[(j + 1) % 3]}];
    }
    for (const auto& [edge, count] : edges) {
        const auto back = edges.find({edge.second, edge.first});
        if (back == edges.end() || back->second != count) return false;
    }
    return !edges.empty();
}

void testPrimitives() {
    check(near(volume(Geometry::cube()), 1.0) && near(surface(Geometry::cube()), 6.0) && closed(Geometry::cube()), "cube is closed, outward and one unit");
    const Mesh ball = Geometry::sphere(96);
    check(near(volume(ball), 0.5236, 0.002) && closed(ball), "sphere volume and seams");
    check(near(volume(Geometry::cylinder(128)), 0.7854, 0.001) && closed(Geometry::cylinder(32)), "cylinder volume and caps");
    check(near(volume(Geometry::cone(128)), 0.2618, 0.001) && closed(Geometry::cone(32)), "cone volume and base");
    check(volume(Geometry::torus(64)) > 0 && closed(Geometry::torus(24)), "torus is closed and outward");
    bool facing = true;
    for (const Mesh& m : {Geometry::sphere(16), Geometry::cylinder(16), Geometry::cone(16), Geometry::torus(16)}) {
        for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
            const Vertex &a = m.vertices[m.indices[i]], &b = m.vertices[m.indices[i + 1]], &c = m.vertices[m.indices[i + 2]];
            const QVector3D n = QVector3D::crossProduct(b.position - a.position, c.position - a.position);
            if (n.length() > 1e-6f) facing = facing && QVector3D::dotProduct(n, a.normal + b.normal + c.normal) > 0;
        }
    }
    check(facing, "winding agrees with the normals");
}

void testExtrusion() {
    QPainterPath frame;
    frame.addRect(0, 0, 4, 4);
    frame.addRect(1, 1, 1, 1);
    frame.addRect(2.5, 2.5, 1, 1);
    const Mesh m = Geometry::extrude(frame, 2.0);
    check(near(volume(m), (16 - 2) * 2.0, 1e-3) && closed(m), "holes stay open through the extrusion");
    QPainterPath island = frame;
    island.addRect(1.25, 1.25, 0.5, 0.5);
    check(near(volume(Geometry::extrude(island, 1.0)), 14.25, 1e-3), "an island inside a hole is solid again");
    const Mesh star = Geometry::outline(Geometry::preset("star"), 0.5);
    check(volume(star) > 0 && closed(star), "a concave outline extrudes cleanly");
    const auto spiral = [] {
        std::vector<QPointF> ring;
        for (int i = 0; i <= 200; ++i) ring.emplace_back((1 + i * 0.02) * std::cos(i * 0.1), (1 + i * 0.02) * std::sin(i * 0.1));
        for (int i = 200; i >= 0; --i) ring.emplace_back((0.95 + i * 0.02) * std::cos(i * 0.1), (0.95 + i * 0.02) * std::sin(i * 0.1));
        return ring;
    }();
    check(Geometry::triangulate(spiral).size() == (spiral.size() - 2) * 3, "a long spiral triangulates completely");
    check(Geometry::triangulate({{0, 0}, {1, 1}}).empty() && Geometry::extrude({}, 1).empty(), "nothing in, nothing out");
}

void testScene() {
    Scene scene = Scene::starter();
    Object& box = scene.add(ObjectType::Mesh, "cube", "Box");
    const QString boxId = box.id;
    box.values[PositionX] = 2;
    box.set(RotationY, 90, 0);
    Object& child = scene.add(ObjectType::Mesh, "sphere", "Ball");
    const QString ballId = child.id;
    child.parent = boxId;
    child.values[PositionZ] = 1;
    check(near(scene.placement(*scene.find(ballId), 0, 0).map(QVector3D()), {3, 0, 0}), "a child follows its parent's turn");
    check(!scene.canParent(boxId, ballId) && !scene.setParent(boxId, ballId, 0, 0) && scene.canParent(boxId, {}), "a parent cant hang from its own child");
    check(scene.setParent(ballId, {}, 0, 0) && near(scene.placement(*scene.find(ballId), 0, 0).map(QVector3D()), {3, 0, 0}),
          "unparenting leaves the object where it was");
    scene.setParent(ballId, boxId, 0, 0);
    check(near(scene.find(ballId)->values[PositionZ], 1), "parenting back restores the offset");

    Object& moving = *scene.find(boxId);
    moving.setAnimated(PositionY, true, 0);
    moving.set(PositionY, 4, 2);
    check(near(moving.at(PositionY, 1), 2) && scene.animated(), "keys interpolate");
    scene.find(boxId)->hidden = true;
    check(!scene.visible(*scene.find(ballId), 0), "hiding a parent hides its children");
    scene.find(boxId)->hidden = false;

    scene.world.fog = true;
    scene.depth.frozen = 1.25;
    scene.solve.poses = {{0, {0, 0, 0}, {}}, {1, {2, 0, 0}, QQuaternion::fromAxisAndAngle(0, 1, 0, 90)}};
    scene.solve.points = {{{1, 2, 3}, qRgb(10, 20, 30)}};
    SurfaceTrack track;
    track.id = "wall";
    track.frames = {{0, {{{0.2, 0.2}, {0.8, 0.2}, {0.8, 0.8}, {0.2, 0.8}}}, true, 1}, {1, {{{0.3, 0.2}, {0.9, 0.2}, {0.9, 0.8}, {0.3, 0.8}}}, false, 0.5f}};
    scene.tracks.push_back(track);
    const QJsonObject json = scene.toJson();
    const Scene again = Scene::fromJson(QJsonDocument::fromJson(QJsonDocument(json).toJson()).object());
    check(again.toJson() == json, "a scene survives a round trip unchanged");
    check(again.depth.frozen && near(again.solve.at(0.5).position, {1, 0, 0}) && near(again.tracks[0].cornersAt(0.5)[0].x(), 0.25),
          "tracks and camera poses interpolate after loading");

    const QString copy = scene.duplicate(boxId);
    int copies = 0;
    for (const Object& o : scene.objects) if (o.parent == copy) ++copies;
    check(copies == 1 && scene.find(copy)->animated(PositionY), "duplicating takes the children and the keys");
    const size_t before = scene.objects.size();
    scene.remove(copy);
    check(scene.objects.size() == before - 2, "deleting takes the children");

    // hostile project data must not take the editor down
    const Scene odd = Scene::fromJson(QJsonDocument::fromJson(R"({"objects":[{"id":"a","parent":"b","type":99,"props":{"px":1e300,"sx":"no"}},
        {"id":"b","parent":"a"},{"id":"a"}],"camera":"zzz","depth":{"near":-5},"solve":{"poses":[1,2,3]},"surfaces":[{"frames":[1]}]})").object());
    check(odd.objects.size() == 3 && odd.objects[2].id != "a" && odd.camera() == nullptr, "damaged scenes load as something sane");
    odd.placement(odd.objects[0], 0, 0);
    odd.visible(odd.objects[0], 0);
    check(Scene::fromJson({}).objects.empty(), "an empty scene is fine");
}

void testMatrices() {
    Object o;
    const QVector3D euler(20, -35, 130), scale(2, 0.5f, 3);
    QMatrix4x4 m;
    m.translate(1, 2, 3);
    m.rotate(rotationOf(euler));
    m.scale(scale);
    applyMatrix(o, m, 0);
    check(near({float(o.values[RotationX]), float(o.values[RotationY]), float(o.values[RotationZ])}, euler, 1e-2) &&
              near({float(o.values[ScaleX]), float(o.values[ScaleY]), float(o.values[ScaleZ])}, scale, 1e-3), "a matrix splits back into its parts");
    o.values[RotationY] = 720;
    applyMatrix(o, QMatrix4x4(), 0);
    check(near(o.values[RotationY], 720), "extra turns are kept");
    const QMatrix4x4 whole = projection(60, 2, QRectF(0, 0, 1, 1)), corner = projection(60, 2, QRectF(0.5, 0, 0.5, 0.5));
    const QVector3D p(1, 0.5f, -4), a = whole.map(p), b = corner.map(p);
    check(near(b.x(), a.x() * 0.5 + 0.5) && near(b.y(), a.y() * 0.5 + 0.5) && near(b.z(), a.z()), "the picture can fill any part of the canvas");
    DepthSettings depth;
    check(near(depth.distance(1), depth.nearest) && near(depth.distance(0), depth.farthest) && near(depth.valueAt(depth.distance(0.3)), 0.3),
          "depth values and distances convert both ways");
}

void testPlanePose() {
    double worst = 0, worstTurn = 0;
    for (int i = 0; i < 60; ++i) {
        QMatrix4x4 pose;
        pose.translate(float(std::sin(i) * 1.5), float(std::cos(i * 1.7) * 0.8), float(-4 - i % 7));
        pose.rotate(rotationOf({float(std::sin(i * 2.1) * 55), float(std::cos(i * 1.3) * 60), float(i * 11)}));
        const auto corners = PlanePose::project(pose, 47, 1.7, 2.0, 1.2);
        const auto found = PlanePose::fromCorners(corners, 47, 1.7, 2.0, 1.2);
        if (!found) {
            worst = 1e9;
            break;
        }
        worst = std::max(worst, double((found->column(3) - pose.column(3)).toVector3D().length()));
        for (int c = 0; c < 3; ++c) worstTurn = std::max(worstTurn, double((found->column(c) - pose.column(c)).length()));
    }
    std::printf("info: plane pose error %.2e, axes %.2e\n", worst, worstTurn);
    check(worst < 2e-3 && worstTurn < 2e-3, "a rectangle's pose comes back from its corners");
    QMatrix4x4 tilted;
    tilted.translate(0.4f, 0.1f, -5);
    tilted.rotate(rotationOf({-35, 40, 5}));
    const auto shape = PlanePose::estimateShape(PlanePose::project(tilted, 52, 16.0 / 9.0, 3, 2), 30, 16.0 / 9.0);
    check(shape.fovFromPerspective && near(shape.fov, 52, 0.1) && near(shape.aspect, 1.5, 0.01), "lens and proportions come from perspective");
    check(!PlanePose::homography({{{0, 0}, {0, 0}, {0, 0}, {0, 0}}}), "a collapsed surface has no pose");
}

void testModels() {
    QTemporaryDir dir;
    Z_REQUIRE(dir.isValid());
    const auto write = [&](const QString& name, const QByteArray& data) {
        QFile file(dir.filePath(name));
        Z_REQUIRE(file.open(QIODevice::WriteOnly) && file.write(data) == data.size());
        return file.fileName();
    };
    write("m.mtl", "newmtl red\nKd 1 0 0\nd 0.5\n");
    const QString obj = write("m.obj", "mtllib m.mtl\nv 0 0 0\nv 4 0 0\nv 4 4 0\nv 0 4 0\nusemtl red\nf 1 2 3 4\nf -4 -3 -2\n");
    QString error;
    const auto quad = MeshFile::load(obj, &error);
    check(quad && quad->indices.size() == 9 && quad->parts.size() == 1 && quad->parts[0].color.red() == 255 && quad->parts[0].blended &&
              near(quad->high.y(), 2) && near(quad->low.y(), 0), "obj with quads, negative indices and a material");
    check(!MeshFile::load(write("bad.obj", "v 0 0 0\nf 1 2 9\n"), &error) && !error.isEmpty(), "obj with a missing vertex is refused");

    const float positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const uint16_t faces[3] = {0, 1, 2};
    QByteArray bin(reinterpret_cast<const char*>(positions), 36);
    bin.append(reinterpret_cast<const char*>(faces), 6);
    bin.append(2, '\0');
    const auto gltf = [&](int count, bool embed) {
        QJsonObject buffer{{"byteLength", bin.size()}};
        if (embed) buffer["uri"] = "data:application/octet-stream;base64," + QString::fromLatin1(bin.toBase64());
        return QJsonDocument(QJsonObject{{"asset", QJsonObject{{"version", "2.0"}}}, {"scene", 0},
            {"scenes", QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}}},
            {"nodes", QJsonArray{QJsonObject{{"translation", QJsonArray{5, 0, 0}}, {"children", QJsonArray{1}}},
                                 QJsonObject{{"mesh", 0}, {"scale", QJsonArray{2, 2, 2}}}}},
            {"meshes", QJsonArray{QJsonObject{{"primitives", QJsonArray{QJsonObject{{"attributes", QJsonObject{{"POSITION", 0}}}, {"indices", 1}, {"material", 0}}}}}}},
            {"materials", QJsonArray{QJsonObject{{"pbrMetallicRoughness", QJsonObject{{"baseColorFactor", QJsonArray{0, 1, 0, 1}}, {"metallicFactor", 0.25}}}}}},
            {"accessors", QJsonArray{QJsonObject{{"bufferView", 0}, {"componentType", 5126}, {"count", count}, {"type", "VEC3"}},
                                     QJsonObject{{"bufferView", 1}, {"componentType", 5123}, {"count", 3}, {"type", "SCALAR"}}}},
            {"bufferViews", QJsonArray{QJsonObject{{"buffer", 0}, {"byteLength", 36}}, QJsonObject{{"buffer", 0}, {"byteOffset", 36}, {"byteLength", 6}}}},
            {"buffers", QJsonArray{buffer}}}).toJson(QJsonDocument::Compact);
    };
    const auto glb = [&](QByteArray text) {
        while (text.size() % 4) text.append(' ');
        QByteArray out("glTF");
        const auto word = [&](uint32_t v) { out.append(reinterpret_cast<const char*>(&v), 4); };
        word(2);
        word(uint32_t(28 + text.size() + bin.size()));
        word(uint32_t(text.size()));
        word(0x4E4F534A);
        out += text;
        word(uint32_t(bin.size()));
        word(0x004E4942);
        return out + bin;
    };
    const QByteArray good = glb(gltf(3, false));
    const auto binary = MeshFile::load(write("t.glb", good), &error, false);
    check(binary && near(binary->low, {5, 0, 0}) && near(binary->high, {7, 2, 0}) && near(binary->parts[0].metallic, 0.25) &&
              near(binary->vertices[0].normal, {0, 0, 1}), "glb places its nodes and fills in normals");
    check(MeshFile::load(write("t.gltf", gltf(3, true)), &error) != nullptr, "gltf with an embedded buffer");
    check(!MeshFile::load(write("long.glb", glb(gltf(4000, false))), &error), "an accessor past the end is refused");
    bool survived = true;
    for (int cut = 0; cut < good.size(); cut += 7) survived = survived && !MeshFile::load(write("cut.glb", good.left(cut)), &error);
    check(survived, "cut short glb files are refused at every length");
    check(!MeshFile::load(write("x.fbx", "x"), &error) && error.contains("GLB"), "fbx says what to do instead");

    const QString saved = dir.filePath("out.obj");
    check(MeshFile::saveObj(Geometry::cube(), saved, &error) && near(volume(*MeshFile::load(saved, &error, false)), 1), "exported obj reads back");
    check(MeshFile::savePly(Geometry::cube(), dir.filePath("out.ply"), &error) && QFileInfo(dir.filePath("out.ply")).size() > 24 * 15, "ply export");
    const auto ply = MeshFile::load(dir.filePath("out.ply"), &error, false);
    check(ply && near(volume(*ply), 1), "exported ply reads back");
    survived = true;
    QFile whole(dir.filePath("out.ply"));
    const bool opened = whole.open(QIODevice::ReadOnly);
    const QByteArray plyBytes = whole.readAll();
    for (int cut = 0; cut < plyBytes.size() - 1; cut += 41) survived = survived && !MeshFile::load(write("cut.ply", plyBytes.left(cut)), &error);
    check(opened && survived, "cut short ply files are refused");

    Object asset;
    asset.geometry = "asset";
    asset.asset = "D:/somewhere/else/models/out.obj";
    check(!meshFor(asset, &error) && error.contains("missing"), "a missing asset says so");
    QDir(dir.path()).mkdir("models");
    QFile::copy(saved, dir.filePath("models/out.obj"));
    setAssetFolder(dir.path());
    check(meshFor(asset, &error) != nullptr, "an asset that moved with the project is found");
    setAssetFolder({});
}

void testParticles() {
    for (const char* kind : {"dust", "snow", "rain", "sparks"}) {
        Object o;
        o.type = ObjectType::Particles;
        o.particles = kind;
        o.floor = 0;
        QMatrix4x4 place;
        place.translate(0, 2, 0);
        const auto a = particlesAt(o, place, 2.5), later = particlesAt(o, place, 2.6), again = particlesAt(o, place, 2.5);
        bool same = a.size() == again.size() && !a.empty(), above = true, moved = false;
        for (size_t i = 0; same && i < a.size(); ++i) {
            same = near(a[i].position, again[i].position, 0);
            above = above && std::isfinite(a[i].position.y()) && (o.particles == "dust" || a[i].position.y() >= -0.01f);
            moved = moved || (i < later.size() && !near(a[i].position, later[i].position));
        }
        check(same && above && moved, kind);
        o.values[Amount] = 0;
        check(particlesAt(o, place, 2.5).empty(), "none at zero");
    }
}

void testSurfaceFixes() {
    SurfaceTrack t;
    for (int i = 0; i <= 10; ++i) {
        SurfaceFrame f;
        f.time = i / 10.0;
        f.corners = {QPointF(0.2, 0.2), QPointF(0.4, 0.2), QPointF(0.4, 0.4), QPointF(0.2, 0.4)};
        f.manual = i == 0;
        t.frames.push_back(f);
    }
    auto moved = t.frames[5].corners;
    for (auto& c : moved) c += QPointF(0.1, 0);
    t.correct(0.5, moved);
    const auto x = [&](int i) { return t.frames[size_t(i)].corners[0].x(); };
    check(t.frames.size() == 11 && near(x(5), 0.3) && near(x(0), 0.2) && near(x(3), 0.26) && near(x(10), 0.3) && t.frames[5].manual,
          "a fix fades out towards the last hand set frame and holds to the end");
    t.correct(0.8, t.frames[2].corners);
    check(near(x(5), 0.3) && near(x(10), x(8)) && x(7) < 0.3, "a second fix leaves the first one alone");
}

void testSurfaceWidth() {
    Scene s = Scene::starter();
    SurfaceTrack t;
    t.id = "wall";
    t.width = 2;
    s.tracks.push_back(t);
    const QString cover = s.add(ObjectType::Mesh, "plane", "Cover").id, box = s.add(ObjectType::Mesh, "cube", "Box").id;
    for (const QString& id : {cover, box}) s.find(id)->track = "wall";
    s.find(cover)->values[ScaleX] = 2;
    s.setSurfaceWidth("wall", 5);
    check(near(s.track("wall")->width, 5) && near(s.find(cover)->values[ScaleX], 5) && near(s.find(cover)->values[ScaleY], 2.5) && near(s.find(box)->values[ScaleX], 1),
          "the plane on a surface grows with it, things attached to it keep their size");
}

void testBackgroundLoading() {
    QTemporaryDir dir;
    const QString path = dir.filePath("later.obj");
    const auto write = [&](const char* words) {
        QFile f(path);
        check(f.open(QIODevice::WriteOnly) && f.write(words) > 0, "wrote a model");
    };
    write("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    Object o;
    o.type = ObjectType::Mesh;
    o.geometry = "asset";
    o.asset = path;
    std::atomic<int> told{0};
    setMeshLoaded([&] { ++told; });
    check(!meshNow(o), "a model that isnt loaded yet isnt waited for");
    QThreadPool::globalInstance()->waitForDone();
    const auto mesh = meshNow(o);
    check(told == 1 && mesh && mesh->indices.size() == 3, "it is there after the background load");
    clearMeshCache();
    QFile::remove(path);
    QString why;
    check(!meshNow(o, &why) && why.contains("missing"), "a missing model says so");
    write("this is no model\n");
    QFile f(path);
    if (f.open(QIODevice::ReadWrite)) f.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime);
    f.close();
    why.clear();
    meshNow(o);
    QThreadPool::globalInstance()->waitForDone();
    check(!meshNow(o, &why) && !why.isEmpty() && told == 2, "a broken one says what is wrong and isnt tried again");
    setMeshLoaded({});
}

void testLight() {
    QImage day(160, 90, QImage::Format_RGB32);
    for (int y = 0; y < 90; ++y) for (int x = 0; x < 160; ++x) day.setPixel(x, y, y < 40 ? (x > 120 && y < 20 ? qRgb(255, 250, 230) : qRgb(90, 140, 220)) : qRgb(70, 60, 40));
    const LightGuess g = guessLight(day);
    check(g.sky.blueF() > g.sky.redF() * 1.2 && g.ground.redF() > g.ground.blueF(), "sky and ground take the colors of the picture");
    Scene s = Scene::starter();
    applyLight(g, s, 0);
    const QVector3D towards = s.placement(s.objects[1], 0, 0).mapVector(QVector3D(0, 0, 1));
    check(towards.z() < 0 && towards.x() > 0 && towards.y() > 0.2f, "a sun high in the picture on the right shines from there");
    QImage night(160, 90, QImage::Format_RGB32);
    night.fill(qRgb(8, 9, 14));
    check(guessLight(night).ambient < g.ambient * 0.6, "and a dark picture is dark");
}

void testPresets() {
    for (const auto& p : Presets::all()) {
        const Scene s = Presets::build(p.id, 4.0), back = Scene::fromJson(s.toJson());
        check(s.camera() && back.toJson() == s.toJson() && (s.objects.size() > 2 || s.world.fog || s.footage != FootageEffect::None), p.id);
    }
    check(!Presets::find("spatial:nothing") && !Presets::find("blur"), "other ids are not presets");
}

void testText() {
    const Mesh hello = Geometry::text("Bo8", "Arial", true, 0.3);
    if (hello.empty()) {
        std::printf("skip: no fonts here\n");
        return;
    }
    check(volume(hello) > 0 && closed(hello) && near(hello.high.z(), 0.15), "letters with holes make a closed solid");
}

} // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    testPrimitives();
    testExtrusion();
    testScene();
    testMatrices();
    testPlanePose();
    testModels();
    testParticles();
    testSurfaceFixes();
    testSurfaceWidth();
    testBackgroundLoading();
    testLight();
    testPresets();
    testText();
    if (ZTest::failures) std::printf("%d FAILURE(S)\n", ZTest::failures);
    return ZTest::failures ? 1 : 0;
}
