#pragma once

#include <QColor>
#include <QImage>
#include <QPainterPath>
#include <QString>
#include <QVector2D>
#include <QVector3D>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace Spatial {

struct Object;

struct Vertex {
    QVector3D position;
    QVector3D normal;
    QVector2D uv;
    uint32_t color = 0xffffffffu; // r in the low byte
};

struct MeshPart {
    int first = 0;
    int count = 0;
    QColor color = Qt::white;
    float metallic = -1.0f; // below zero: the object decides
    float roughness = -1.0f;
    QColor emission = Qt::black;
    QImage texture;
    bool doubleSided = false;
    bool blended = false;
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<MeshPart> parts;
    QVector3D low, high;
    QStringList notes; // what an importer had to leave out

    void finish(); // bounds, a part when there is none
    void computeNormals();
    bool empty() const { return indices.empty(); }
    size_t bytes() const { return vertices.size() * sizeof(Vertex) + indices.size() * 4; }
};

namespace Geometry {
Mesh cube();
Mesh sphere(int segments);
Mesh cylinder(int segments);
Mesh cone(int segments);
Mesh torus(int segments, double tube = 0.25);
Mesh plane();
// front, back and sides of a filled outline, centred in depth. holes stay open
Mesh extrude(const QPainterPath& path, double depth);
Mesh text(const QString& text, const QString& font, bool bold, double depth);
Mesh outline(const std::vector<QPointF>& points, double depth);
std::vector<QPointF> preset(const QString& name); // star arrow heart ring-less shapes
// ear clipping, any winding. returns index triples into `ring`
std::vector<int> triangulate(const std::vector<QPointF>& ring);
} // namespace Geometry

namespace MeshFile {
// obj, gltf, glb and ply. centred on its base and sized to about two units when `fit`
std::shared_ptr<Mesh> load(const QString& path, QString* error, bool fit = true);
bool saveObj(const Mesh& mesh, const QString& path, QString* error);
bool savePly(const Mesh& mesh, const QString& path, QString* error);
} // namespace MeshFile

// geometry of a mesh object, cached and shared. null with a reason when an asset is missing.
// safe from any thread
std::shared_ptr<const Mesh> meshFor(const Object& object, QString* error = nullptr);
// only what is loaded already. anything else starts loading in the background and shows up
// after `setMeshLoaded` was told, from whatever thread it loaded on
std::shared_ptr<const Mesh> meshNow(const Object& object, QString* error = nullptr);
void setMeshLoaded(std::function<void()> told);
void clearMeshCache();
// where a saved project lives, so assets that moved along with it are still found
void setAssetFolder(const QString& folder);
QString resolveAsset(const QString& path);

} // namespace Spatial
