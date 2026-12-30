#include "spatial/mesh.h"

#include "spatial/scene.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QHash>
#include <QMutex>
#include <QSet>
#include <QThreadPool>

#include <algorithm>
#include <cmath>
#include <list>

namespace Spatial {
namespace {
constexpr double kPi = 3.14159265358979323846;

void quad(Mesh& m, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { m.indices.insert(m.indices.end(), {a, b, c, a, c, d}); }

double area(const std::vector<QPointF>& ring) {
    double sum = 0.0;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) sum += ring[j].x() * ring[i].y() - ring[i].x() * ring[j].y();
    return sum / 2.0;
}

double cross(const QPointF& a, const QPointF& b, const QPointF& c) {
    return (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
}

bool inside(const std::vector<QPointF>& ring, const QPointF& p) {
    bool in = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        if ((ring[i].y() > p.y()) != (ring[j].y() > p.y()) &&
            p.x() < (ring[j].x() - ring[i].x()) * (p.y() - ring[i].y()) / (ring[j].y() - ring[i].y()) + ring[i].x()) in = !in;
    }
    return in;
}

std::vector<QPointF> tidy(const QPolygonF& polygon) {
    std::vector<QPointF> ring;
    for (const QPointF& p : polygon) {
        if (!std::isfinite(p.x()) || !std::isfinite(p.y())) continue;
        if (ring.empty() || std::hypot(p.x() - ring.back().x(), p.y() - ring.back().y()) > 1e-7) ring.push_back(p);
    }
    while (ring.size() > 1 && std::hypot(ring.front().x() - ring.back().x(), ring.front().y() - ring.back().y()) < 1e-7) ring.pop_back();
    return ring;
}

// cut a slit from the outer ring to each hole so one ring covers it all
std::vector<QPointF> bridge(std::vector<QPointF> outer, std::vector<std::vector<QPointF>> holes) {
    const auto rightmost = [](const std::vector<QPointF>& ring) {
        return size_t(std::max_element(ring.begin(), ring.end(), [](const QPointF& a, const QPointF& b) { return a.x() < b.x(); }) - ring.begin());
    };
    std::sort(holes.begin(), holes.end(), [&](const auto& a, const auto& b) { return a[rightmost(a)].x() > b[rightmost(b)].x(); });
    for (const auto& hole : holes) {
        const size_t start = rightmost(hole);
        const QPointF h = hole[start];
        size_t best = outer.size();
        double bestDistance = 1e300;
        for (size_t i = 0; i < outer.size(); ++i) {
            const double distance = std::hypot(outer[i].x() - h.x(), outer[i].y() - h.y());
            if (distance >= bestDistance) continue;
            bool blocked = false;
            const auto crosses = [&](const QPointF& a, const QPointF& b) {
                if (a == outer[i] || b == outer[i] || a == h || b == h) return false;
                return cross(h, outer[i], a) * cross(h, outer[i], b) < 0 && cross(a, b, h) * cross(a, b, outer[i]) < 0;
            };
            for (size_t k = 0; k < outer.size() && !blocked; ++k) blocked = crosses(outer[k], outer[(k + 1) % outer.size()]);
            for (size_t k = 0; k < hole.size() && !blocked; ++k) blocked = crosses(hole[k], hole[(k + 1) % hole.size()]);
            // a slit point sits in the ring twice, only the side facing the hole works
            const QPointF& before = outer[(i + outer.size() - 1) % outer.size()];
            const QPointF& after = outer[(i + 1) % outer.size()];
            const bool convex = cross(before, outer[i], after) >= 0;
            const bool left = cross(before, outer[i], h) >= -1e-12, right = cross(outer[i], after, h) >= -1e-12;
            if (convex ? !(left && right) : !(left || right)) blocked = true;
            if (!blocked) {
                best = i;
                bestDistance = distance;
            }
        }
        if (best == outer.size()) continue;
        std::vector<QPointF> joined(outer.begin(), outer.begin() + best + 1);
        for (size_t k = 0; k <= hole.size(); ++k) joined.push_back(hole[(start + k) % hole.size()]);
        joined.insert(joined.end(), outer.begin() + best, outer.end());
        outer = std::move(joined);
    }
    return outer;
}

} // namespace

void Mesh::finish() {
    if (parts.empty() && !indices.empty()) {
        MeshPart part;
        part.count = int(indices.size());
        parts.push_back(part);
    }
    low = high = vertices.empty() ? QVector3D() : vertices.front().position;
    for (const Vertex& v : vertices) {
        for (int i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], v.position[i]);
            high[i] = std::max(high[i], v.position[i]);
        }
    }
}

void Mesh::computeNormals() {
    for (Vertex& v : vertices) v.normal = {};
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        Vertex &a = vertices[indices[i]], &b = vertices[indices[i + 1]], &c = vertices[indices[i + 2]];
        const QVector3D n = QVector3D::crossProduct(b.position - a.position, c.position - a.position);
        a.normal += n;
        b.normal += n;
        c.normal += n;
    }
    for (Vertex& v : vertices) v.normal = v.normal.isNull() ? QVector3D(0, 1, 0) : v.normal.normalized();
}

namespace Geometry {

Mesh cube() {
    Mesh m;
    const QVector3D normals[6] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
    const QVector3D rights[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, -1}, {0, 0, 1}, {1, 0, 0}, {1, 0, 0}};
    for (int f = 0; f < 6; ++f) {
        const QVector3D n = normals[f], r = rights[f], u = QVector3D::crossProduct(n, r);
        const uint32_t base = uint32_t(m.vertices.size());
        for (int i = 0; i < 4; ++i) {
            const float x = (i == 1 || i == 2) ? 1.0f : 0.0f, y = i >= 2 ? 1.0f : 0.0f;
            m.vertices.push_back({n * 0.5f + r * (x - 0.5f) + u * (y - 0.5f), n, {x, y}});
        }
        quad(m, base, base + 1, base + 2, base + 3);
    }
    m.finish();
    return m;
}

Mesh sphere(int segments) {
    Mesh m;
    const int around = std::clamp(segments, 6, 256), rings = std::max(3, around / 2);
    for (int y = 0; y <= rings; ++y) {
        const double v = double(y) / rings, polar = v * kPi;
        for (int x = 0; x <= around; ++x) {
            const double u = double(x) / around, turn = u * 2 * kPi;
            const QVector3D n(float(std::sin(polar) * std::sin(turn)), float(std::cos(polar)), float(std::sin(polar) * std::cos(turn)));
            m.vertices.push_back({n * 0.5f, n, {float(u), float(1 - v)}});
        }
    }
    const uint32_t stride = uint32_t(around + 1);
    for (uint32_t y = 0; y < uint32_t(rings); ++y) {
        for (uint32_t x = 0; x < uint32_t(around); ++x) {
            const uint32_t a = y * stride + x;
            if (y > 0) m.indices.insert(m.indices.end(), {a, a + stride + 1, a + 1});
            if (y + 1 < uint32_t(rings)) m.indices.insert(m.indices.end(), {a, a + stride, a + stride + 1});
            else if (y == 0) continue;
            if (y + 1 == uint32_t(rings)) {
                // the last ring meets in one point
                m.indices.resize(m.indices.size() - 3);
                m.indices.insert(m.indices.end(), {a, a + stride, a + 1});
            }
        }
    }
    m.finish();
    return m;
}

static Mesh lathe(int segments, double top) {
    Mesh m;
    const int n = std::clamp(segments, 3, 256);
    const float slope = float(0.5 - top);
    for (int x = 0; x <= n; ++x) {
        const double u = double(x) / n, turn = u * 2 * kPi;
        const float s = float(std::sin(turn)), c = float(std::cos(turn));
        const QVector3D normal = QVector3D(s, slope, c).normalized();
        m.vertices.push_back({{s * 0.5f, -0.5f, c * 0.5f}, normal, {float(u), 0}});
        m.vertices.push_back({{s * float(top), 0.5f, c * float(top)}, normal, {float(u), 1}});
    }
    for (uint32_t x = 0; x < uint32_t(n); ++x) {
        m.indices.insert(m.indices.end(), {x * 2, x * 2 + 2, x * 2 + 3});
        if (top > 0) m.indices.insert(m.indices.end(), {x * 2, x * 2 + 3, x * 2 + 1});
    }
    for (int side = 0; side < (top > 0 ? 2 : 1); ++side) {
        const float y = side ? 0.5f : -0.5f, r = side ? float(top) : 0.5f;
        const QVector3D normal(0, side ? 1.0f : -1.0f, 0);
        const uint32_t centre = uint32_t(m.vertices.size());
        m.vertices.push_back({{0, y, 0}, normal, {0.5f, 0.5f}});
        for (int x = 0; x <= n; ++x) {
            const double turn = double(x) / n * 2 * kPi;
            const float s = float(std::sin(turn)), c = float(std::cos(turn));
            m.vertices.push_back({{s * r, y, c * r}, normal, {0.5f + s * 0.5f, 0.5f - c * 0.5f}});
        }
        for (uint32_t x = 0; x < uint32_t(n); ++x) {
            if (side) m.indices.insert(m.indices.end(), {centre, centre + 1 + x, centre + 2 + x});
            else m.indices.insert(m.indices.end(), {centre, centre + 2 + x, centre + 1 + x});
        }
    }
    m.finish();
    return m;
}

Mesh cylinder(int segments) { return lathe(segments, 0.5); }
Mesh cone(int segments) { return lathe(segments, 0.0); }

Mesh torus(int segments, double tube) {
    Mesh m;
    const int major = std::clamp(segments, 6, 256), minor = std::max(6, major / 2);
    const double r = tube * 0.5, ring = 0.5 - r;
    for (int i = 0; i <= major; ++i) {
        const double a = double(i) / major * 2 * kPi;
        for (int j = 0; j <= minor; ++j) {
            const double b = double(j) / minor * 2 * kPi;
            const QVector3D n(float(std::cos(b) * std::sin(a)), float(std::sin(b)), float(std::cos(b) * std::cos(a)));
            m.vertices.push_back({QVector3D(float(ring * std::sin(a)), 0, float(ring * std::cos(a))) + n * float(r), n,
                                  {float(i) / major, float(j) / minor}});
        }
    }
    const uint32_t stride = uint32_t(minor + 1);
    for (uint32_t i = 0; i < uint32_t(major); ++i) {
        for (uint32_t j = 0; j < uint32_t(minor); ++j) quad(m, i * stride + j, (i + 1) * stride + j, (i + 1) * stride + j + 1, i * stride + j + 1);
    }
    m.finish();
    return m;
}

Mesh plane() {
    Mesh m;
    for (int i = 0; i < 4; ++i) {
        const float x = (i == 1 || i == 2) ? 1.0f : 0.0f, y = i >= 2 ? 1.0f : 0.0f;
        m.vertices.push_back({{x - 0.5f, y - 0.5f, 0}, {0, 0, 1}, {x, y}});
    }
    quad(m, 0, 1, 2, 3);
    m.finish();
    return m;
}

std::vector<int> triangulate(const std::vector<QPointF>& ring) {
    std::vector<int> out, left(ring.size());
    if (ring.size() < 3) return out;
    for (size_t i = 0; i < ring.size(); ++i) left[i] = int(i);
    if (area(ring) < 0) std::reverse(left.begin(), left.end());
    size_t at = 0, idle = 0;
    while (left.size() > 3 && idle < left.size() * 2) {
        const size_t n = left.size();
        const int ia = left[(at + n - 1) % n], ib = left[at % n], ic = left[(at + 1) % n];
        const QPointF &a = ring[ia], &b = ring[ib], &c = ring[ic];
        const double turn = cross(a, b, c);
        bool ear = turn > 1e-14;
        // give up on being picky once nothing else is left, slivers beat holes
        if (!ear && idle >= n && turn > -1e-12) ear = true;
        for (size_t k = 0; k < n && ear && idle < n; ++k) {
            const QPointF& p = ring[left[k]];
            if (p == a || p == b || p == c) continue;
            if (cross(a, b, p) >= 0 && cross(b, c, p) >= 0 && cross(c, a, p) >= 0) ear = false;
        }
        if (ear) {
            if (turn > 0) out.insert(out.end(), {ia, ib, ic});
            left.erase(left.begin() + (at % n));
            idle = 0;
            at = at % n == 0 ? 0 : at % n - 1;
        } else {
            at = (at + 1) % n;
            ++idle;
        }
    }
    if (left.size() == 3 && cross(ring[left[0]], ring[left[1]], ring[left[2]]) > 0) out.insert(out.end(), left.begin(), left.end());
    return out;
}

Mesh extrude(const QPainterPath& path, double depth) {
    Mesh m;
    std::vector<std::vector<QPointF>> rings;
    for (const QPolygonF& polygon : path.toSubpathPolygons()) {
        auto ring = tidy(polygon);
        if (ring.size() >= 3 && std::abs(area(ring)) > 1e-10) rings.push_back(std::move(ring));
    }
    std::vector<int> nesting(rings.size(), 0);
    for (size_t i = 0; i < rings.size(); ++i) {
        for (size_t j = 0; j < rings.size(); ++j) {
            if (i != j && std::abs(area(rings[j])) > std::abs(area(rings[i])) && inside(rings[j], rings[i].front())) ++nesting[i];
        }
    }
    const float front = float(depth / 2), back = -front;
    for (size_t i = 0; i < rings.size(); ++i) {
        const bool hole = nesting[i] % 2 == 1;
        if ((area(rings[i]) < 0) != hole) std::reverse(rings[i].begin(), rings[i].end());
    }
    const QRectF box = path.boundingRect();
    const auto uv = [&](const QPointF& p) {
        return QVector2D(float((p.x() - box.left()) / std::max(1e-9, box.width())), float((p.y() - box.top()) / std::max(1e-9, box.height())));
    };
    for (size_t i = 0; i < rings.size(); ++i) {
        if (nesting[i] % 2) continue;
        std::vector<std::vector<QPointF>> holes;
        for (size_t j = 0; j < rings.size(); ++j) {
            if (nesting[j] == nesting[i] + 1 && inside(rings[i], rings[j].front())) holes.push_back(rings[j]);
        }
        const auto ring = bridge(rings[i], std::move(holes));
        const auto triangles = triangulate(ring);
        for (int side = 0; side < (depth > 0 ? 2 : 1); ++side) {
            const uint32_t base = uint32_t(m.vertices.size());
            for (const QPointF& p : ring) m.vertices.push_back({{float(p.x()), float(p.y()), side ? back : front}, {0, 0, side ? -1.0f : 1.0f}, uv(p)});
            for (size_t t = 0; t + 2 < triangles.size(); t += 3) {
                m.indices.push_back(base + uint32_t(triangles[t]));
                m.indices.push_back(base + uint32_t(triangles[t + (side ? 2 : 1)]));
                m.indices.push_back(base + uint32_t(triangles[t + (side ? 1 : 2)]));
            }
        }
    }
    if (depth > 0) {
        for (const auto& ring : rings) {
            const size_t n = ring.size();
            const auto edge = [&](size_t k) {
                const QPointF d = ring[(k + 1) % n] - ring[k % n];
                return QVector3D(float(d.y()), float(-d.x()), 0).normalized();
            };
            for (size_t k = 0; k < n; ++k) {
                // round letters look round, corners stay sharp
                const QVector3D here = edge(k), before = edge(k + n - 1), after = edge(k + 1);
                const QVector3D a = QVector3D::dotProduct(here, before) > 0.8f ? (here + before).normalized() : here;
                const QVector3D b = QVector3D::dotProduct(here, after) > 0.8f ? (here + after).normalized() : here;
                const QPointF &p = ring[k], &q = ring[(k + 1) % n];
                const uint32_t base = uint32_t(m.vertices.size());
                m.vertices.push_back({{float(p.x()), float(p.y()), back}, a, uv(p)});
                m.vertices.push_back({{float(q.x()), float(q.y()), back}, b, uv(q)});
                m.vertices.push_back({{float(q.x()), float(q.y()), front}, b, uv(q)});
                m.vertices.push_back({{float(p.x()), float(p.y()), front}, a, uv(p)});
                quad(m, base, base + 1, base + 2, base + 3);
            }
        }
    }
    m.finish();
    return m;
}

Mesh text(const QString& text, const QString& family, bool bold, double depth) {
    QFont font(family);
    font.setBold(bold);
    // big enough that qt flattens the curves finely
    font.setPixelSize(100);
    font.setHintingPreference(QFont::PreferNoHinting);
    const QFontMetricsF metrics(font);
    QPainterPath path;
    const QStringList lines = text.left(2000).split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        path.addText(QPointF(-metrics.horizontalAdvance(lines[i]) / 2, metrics.height() * i), font, lines[i]);
    }
    // overlapping strokes of one glyph would confuse the hole test
    path.setFillRule(Qt::WindingFill);
    path = path.simplified();
    const QRectF box = path.boundingRect();
    QTransform fit;
    // one unit per line, y up, centred
    fit.scale(0.01, -0.01);
    fit.translate(0, -box.center().y());
    return extrude(fit.map(path), depth);
}

Mesh outline(const std::vector<QPointF>& points, double depth) {
    QPolygonF polygon;
    for (const QPointF& p : points) polygon << p;
    QPainterPath path;
    path.addPolygon(polygon);
    path.closeSubpath();
    return extrude(path.simplified(), depth);
}

std::vector<QPointF> preset(const QString& name) {
    std::vector<QPointF> out;
    if (name == "arrow") return {{-0.5, -0.15}, {0.1, -0.15}, {0.1, -0.35}, {0.5, 0}, {0.1, 0.35}, {0.1, 0.15}, {-0.5, 0.15}};
    if (name == "heart") {
        for (int i = 0; i < 48; ++i) {
            const double t = i / 48.0 * 2 * kPi, s = std::sin(t);
            out.emplace_back(16 * s * s * s / 34.0, (13 * std::cos(t) - 5 * std::cos(2 * t) - 2 * std::cos(3 * t) - std::cos(4 * t)) / 34.0);
        }
        return out;
    }
    for (int i = 0; i < 10; ++i) {
        const double t = i / 10.0 * 2 * kPi, r = i % 2 ? 0.2 : 0.5;
        out.emplace_back(-std::sin(t) * r, std::cos(t) * r);
    }
    return out;
}

} // namespace Geometry

namespace {
struct Cached {
    QString key;
    std::shared_ptr<const Mesh> mesh;
};
QMutex cacheMutex;
std::list<Cached> cache;
QString assetFolder;
constexpr size_t kCacheBytes = 512u * 1024 * 1024;
} // namespace

void clearMeshCache() {
    QMutexLocker lock(&cacheMutex);
    cache.clear();
}

void setAssetFolder(const QString& folder) {
    QMutexLocker lock(&cacheMutex);
    assetFolder = folder;
}

QString resolveAsset(const QString& stored) {
    if (stored.isEmpty() || QFileInfo(stored).isFile()) return stored;
    QString folder;
    {
        QMutexLocker lock(&cacheMutex);
        folder = assetFolder;
    }
    if (folder.isEmpty()) return stored;
    QString path = stored;
    path.replace('\\', '/');
    // keep as much of the old folder structure as still matches
    const QStringList pieces = path.split('/', Qt::SkipEmptyParts);
    for (int i = 0; i < pieces.size(); ++i) {
        const QString candidate = folder + '/' + pieces.mid(i).join('/');
        if (QFileInfo(candidate).isFile()) return candidate;
    }
    return stored;
}

namespace {

// `quick` leaves files that arent loaded alone and says so
std::shared_ptr<const Mesh> lookUp(const Object& o, QString* error, bool* quick) {
    if (o.type != ObjectType::Mesh && o.type != ObjectType::Cloud) return nullptr;
    QString key, path;
    if (o.fromFile()) {
        path = resolveAsset(o.asset);
        const QFileInfo file(path);
        if (!file.isFile()) {
            if (error) *error = QString("%1 is missing.").arg(QFileInfo(o.asset).fileName());
            return nullptr;
        }
        key = "asset|" + path + '|' + QString::number(file.lastModified().toMSecsSinceEpoch()) + (o.type == ObjectType::Cloud || o.geometry == "scan" ? "|raw" : "");
    } else if (o.geometry == "text") {
        key = QString("text|%1|%2|%3|%4").arg(o.font).arg(o.bold).arg(o.depth).arg(o.text);
    } else if (o.geometry == "outline") {
        key = QString("outline|%1").arg(o.depth);
        for (const QPointF& p : o.outline) key += QString("|%1,%2").arg(p.x()).arg(p.y());
    } else {
        key = QString("%1|%2").arg(o.geometry).arg(o.geometry == "cube" || o.geometry == "plane" ? 0 : o.segments);
    }
    {
        QMutexLocker lock(&cacheMutex);
        for (auto it = cache.begin(); it != cache.end(); ++it) {
            if (it->key != key) continue;
            cache.splice(cache.begin(), cache, it);
            return it->mesh;
        }
    }
    if (quick && o.fromFile()) {
        *quick = true;
        return nullptr;
    }
    std::shared_ptr<const Mesh> made;
    if (o.fromFile()) made = MeshFile::load(path, error, o.type != ObjectType::Cloud && o.geometry != "scan");
    else if (o.geometry == "text") made = std::make_shared<Mesh>(Geometry::text(o.text, o.font, o.bold, o.depth));
    else if (o.geometry == "outline") made = std::make_shared<Mesh>(Geometry::outline(o.outline.empty() ? Geometry::preset("star") : o.outline, o.depth));
    else if (o.geometry == "sphere") made = std::make_shared<Mesh>(Geometry::sphere(o.segments));
    else if (o.geometry == "cylinder") made = std::make_shared<Mesh>(Geometry::cylinder(o.segments));
    else if (o.geometry == "cone") made = std::make_shared<Mesh>(Geometry::cone(o.segments));
    else if (o.geometry == "torus") made = std::make_shared<Mesh>(Geometry::torus(o.segments));
    else if (o.geometry == "plane") made = std::make_shared<Mesh>(Geometry::plane());
    else made = std::make_shared<Mesh>(Geometry::cube());
    if (!made) return nullptr;
    QMutexLocker lock(&cacheMutex);
    cache.push_front({key, made});
    size_t total = 0, kept = 0;
    for (auto it = cache.begin(); it != cache.end();) {
        total += it->mesh->bytes();
        if (kept > 0 && (total > kCacheBytes || kept > 64)) it = cache.erase(it);
        else {
            ++kept;
            ++it;
        }
    }
    return made;
}

std::function<void()> loadedHook;
QSet<QString> loading;
QHash<QString, QString> failed; // why, until the file changes

} // namespace

std::shared_ptr<const Mesh> meshFor(const Object& object, QString* error) { return lookUp(object, error, nullptr); }

void setMeshLoaded(std::function<void()> told) {
    QMutexLocker lock(&cacheMutex);
    loadedHook = std::move(told);
}

std::shared_ptr<const Mesh> meshNow(const Object& object, QString* error) {
    bool later = false;
    if (auto mesh = lookUp(object, error, &later)) return mesh;
    if (!later) return nullptr;
    const QString path = resolveAsset(object.asset);
    const QString version = path + '|' + QString::number(QFileInfo(path).lastModified().toMSecsSinceEpoch());
    {
        QMutexLocker lock(&cacheMutex);
        if (const auto it = failed.constFind(version); it != failed.constEnd()) {
            if (error) *error = *it;
            return nullptr;
        }
        if (loading.contains(version)) return nullptr;
        loading.insert(version);
    }
    QThreadPool::globalInstance()->start([object, version] {
        QString why;
        const auto mesh = lookUp(object, &why, nullptr);
        std::function<void()> told;
        {
            QMutexLocker lock(&cacheMutex);
            loading.remove(version);
            if (!mesh) failed.insert(version, why);
            told = loadedHook;
        }
        if (told) told();
    });
    return nullptr;
}

} // namespace Spatial
