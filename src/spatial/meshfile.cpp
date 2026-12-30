#include "spatial/mesh.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QSaveFile>
#include <QTextStream>
#include <QUrl>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace Spatial::MeshFile {
namespace {

constexpr qint64 kMaxFile = qint64(1) << 30;
constexpr size_t kMaxVertices = 20'000'000;

bool fail(QString* error, const QString& why) {
    if (error) *error = why;
    return false;
}

uint32_t packed(double r, double g, double b, double a = 1.0) {
    const auto byte = [](double v) { return uint32_t(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); };
    return byte(r) | byte(g) << 8 | byte(b) << 16 | byte(a) << 24;
}

// ---- obj

struct ObjMaterial {
    QColor color = Qt::white;
    QColor emission = Qt::black;
    QString texture;
    double opacity = 1.0;
};

QHash<QString, ObjMaterial> readMtl(const QString& path) {
    QHash<QString, ObjMaterial> out;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024 * 1024) return out;
    QString name;
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        const QString key = line.section(' ', 0, 0, QString::SectionSkipEmpty), rest = line.section(' ', 1, -1, QString::SectionSkipEmpty);
        const QStringList numbers = rest.split(' ', Qt::SkipEmptyParts);
        const auto color = [&] {
            const auto n = [&](int i) { return float(std::clamp(numbers.value(i).toDouble(), 0.0, 1.0)); };
            return QColor::fromRgbF(n(0), n(1), n(2));
        };
        if (key == "newmtl") name = rest;
        else if (name.isEmpty()) continue;
        else if (key == "Kd") out[name].color = color();
        else if (key == "Ke") out[name].emission = color();
        else if (key == "d") out[name].opacity = std::clamp(rest.toDouble(), 0.0, 1.0);
        else if (key == "map_Kd") out[name].texture = QFileInfo(path).dir().absoluteFilePath(rest.section(" -", -1).trimmed().replace('\\', '/'));
    }
    return out;
}

bool loadObj(const QString& path, Mesh& mesh, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return fail(error, "The file could not be opened.");
    if (file.size() > kMaxFile) return fail(error, "The file is too large.");
    std::vector<QVector3D> positions, normals;
    std::vector<uint32_t> colors;
    std::vector<QVector2D> uvs;
    QHash<QString, ObjMaterial> materials;
    QHash<QString, std::vector<uint32_t>> groups;
    QStringList order;
    QString material;
    struct Corner {
        int p, t, n;
        bool operator==(const Corner&) const = default;
    };
    struct Hash {
        size_t operator()(const Corner& c) const { return size_t(c.p) * 73856093u ^ size_t(c.t) * 19349663u ^ size_t(c.n) * 83492791u; }
    };
    std::unordered_map<Corner, uint32_t, Hash> known;
    bool missingNormals = false;
    std::vector<uint32_t> face;
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (line.size() < 2 || line[0] == '#') continue;
        const char* at = line.constData();
        const auto number = [&at] {
            char* end = nullptr;
            const double v = std::strtod(at, &end);
            if (end == at) return std::nan("");
            at = end;
            return v;
        };
        if (line.startsWith("v ")) {
            ++at;
            const double x = number(), y = number(), z = number(), r = number(), g = number(), b = number();
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return fail(error, "The file has a damaged vertex.");
            if (positions.size() >= kMaxVertices) return fail(error, "The model has too many points.");
            positions.push_back({float(x), float(y), float(z)});
            colors.push_back(std::isfinite(b) ? packed(r, g, b) : 0xffffffffu);
        } else if (line.startsWith("vt ")) {
            at += 2;
            const double u = number(), v = number();
            uvs.push_back({float(std::isfinite(u) ? u : 0), float(std::isfinite(v) ? v : 0)});
        } else if (line.startsWith("vn ")) {
            at += 2;
            const double x = number(), y = number(), z = number();
            normals.push_back(std::isfinite(x + y + z) ? QVector3D(float(x), float(y), float(z)) : QVector3D(0, 1, 0));
        } else if (line.startsWith("f ")) {
            ++at;
            face.clear();
            while (*at) {
                while (*at == ' ' || *at == '\t') ++at;
                if (!*at) break;
                long index[3] = {0, 0, 0};
                for (int i = 0; i < 3; ++i) {
                    char* end = nullptr;
                    if (*at != '/') {
                        index[i] = std::strtol(at, &end, 10);
                        if (end == at) return fail(error, "The file has a damaged face.");
                        at = end;
                    }
                    if (*at != '/') break;
                    ++at;
                }
                // negative numbers count back from the latest point
                const auto resolve = [](long i, size_t size) { return i > 0 ? i - 1 : i < 0 ? long(size) + i : -1; };
                const Corner corner{int(resolve(index[0], positions.size())), int(resolve(index[1], uvs.size())), int(resolve(index[2], normals.size()))};
                if (corner.p < 0 || size_t(corner.p) >= positions.size()) return fail(error, "A face points at a vertex that does not exist.");
                const auto [it, fresh] = known.try_emplace(corner, uint32_t(mesh.vertices.size()));
                if (fresh) {
                    Vertex v;
                    v.position = positions[size_t(corner.p)];
                    v.color = colors[size_t(corner.p)];
                    if (corner.t >= 0 && size_t(corner.t) < uvs.size()) v.uv = uvs[size_t(corner.t)];
                    if (corner.n >= 0 && size_t(corner.n) < normals.size()) v.normal = normals[size_t(corner.n)];
                    else missingNormals = true;
                    mesh.vertices.push_back(v);
                }
                face.push_back(it->second);
            }
            if (!groups.contains(material)) order << material;
            auto& group = groups[material];
            for (size_t i = 2; i < face.size(); ++i) group.insert(group.end(), {face[0], face[i - 1], face[i]});
        } else if (line.startsWith("usemtl")) {
            material = QString::fromUtf8(line.mid(6)).trimmed();
        } else if (line.startsWith("mtllib")) {
            const QString name = QString::fromUtf8(line.mid(6)).trimmed().replace('\\', '/');
            const QString mtl = QFileInfo(path).dir().absoluteFilePath(name);
            materials = readMtl(mtl);
            if (!QFileInfo(mtl).isFile()) mesh.notes << QString("%1 is missing, so the model has no materials.").arg(name);
        }
    }
    for (const QString& name : order) {
        MeshPart part;
        part.first = int(mesh.indices.size());
        const auto& group = groups[name];
        mesh.indices.insert(mesh.indices.end(), group.begin(), group.end());
        part.count = int(group.size());
        if (materials.contains(name)) {
            const ObjMaterial& m = materials[name];
            part.color = m.color;
            part.color.setAlphaF(float(m.opacity));
            part.emission = m.emission;
            part.blended = m.opacity < 1.0;
            if (!m.texture.isEmpty() && !part.texture.load(m.texture)) mesh.notes << QString("%1 is missing.").arg(QFileInfo(m.texture).fileName());
        }
        mesh.parts.push_back(std::move(part));
    }
    if (missingNormals) mesh.computeNormals();
    return true;
}

// ---- gltf

class Gltf {
public:
    Gltf(const QString& path, Mesh& mesh) : folder(QFileInfo(path).dir()), mesh(mesh) {}

    bool read(const QByteArray& data, QString* error) {
        QByteArray text = data;
        QByteArray embedded;
        if (data.startsWith("glTF")) {
            if (data.size() < 20 || word(data, 4) != 2) return fail(error, "Only glTF 2 files can be read.");
            qsizetype at = 12;
            text.clear();
            while (at + 8 <= data.size()) {
                const qint64 length = word(data, at);
                const uint32_t kind = word(data, at + 4);
                if (length > data.size() - at - 8) return fail(error, "The file is cut short.");
                if (kind == 0x4E4F534A) text = data.mid(at + 8, length);
                else if (kind == 0x004E4942 && embedded.isEmpty()) embedded = data.mid(at + 8, length);
                at += 8 + length;
            }
        }
        root = QJsonDocument::fromJson(text).object();
        if (root["asset"].toObject()["version"].toString().left(1) != "2") return fail(error, "This is not a glTF 2 file.");
        for (const QJsonValue& extension : root["extensionsRequired"].toArray()) {
            const QString name = extension.toString();
            if (name.contains("draco") || name.contains("meshopt")) return fail(error, "The model is compressed. Export it again without mesh compression.");
        }
        for (const QJsonValue& value : root["buffers"].toArray()) {
            const QString uri = value.toObject()["uri"].toString();
            QByteArray bytes = uri.isEmpty() ? embedded : fetch(uri);
            if (bytes.size() < value.toObject()["byteLength"].toInteger()) return fail(error, uri.isEmpty() || uri.startsWith("data:")
                ? QString("The file is damaged.") : QString("%1 is missing or cut short.").arg(uri));
            buffers.push_back(std::move(bytes));
        }
        if (!root["animations"].toArray().isEmpty()) mesh.notes << "Animations inside the model were left out.";
        if (!root["skins"].toArray().isEmpty()) mesh.notes << "The model has a skeleton, it comes in as its rest pose.";
        const QJsonArray scenes = root["scenes"].toArray(), nodes = root["nodes"].toArray();
        const QJsonArray top = scenes.at(root["scene"].toInt(0)).toObject()["nodes"].toArray();
        QJsonArray start = top;
        if (scenes.isEmpty()) for (int i = 0; i < nodes.size(); ++i) start.append(i);
        for (const QJsonValue& node : start) if (!visit(nodes, node.toInt(-1), QMatrix4x4(), 0, error)) return false;
        if (mesh.indices.empty()) return fail(error, "There is no geometry in the file.");
        return true;
    }

private:
    QDir folder;
    Mesh& mesh;
    QJsonObject root;
    std::vector<QByteArray> buffers;
    QHash<int, QImage> images;

    static uint32_t word(const QByteArray& data, qsizetype at) {
        uint32_t v = 0;
        if (at + 4 <= data.size()) std::memcpy(&v, data.constData() + at, 4);
        return v;
    }

    QByteArray fetch(const QString& uri) const {
        if (uri.startsWith("data:")) return QByteArray::fromBase64(uri.section(',', 1).toLatin1());
        QFile file(folder.absoluteFilePath(QUrl::fromPercentEncoding(uri.toUtf8())));
        if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxFile) return {};
        return file.readAll();
    }

    struct View {
        const char* data = nullptr;
        qsizetype size = 0;
        int stride = 0;
    };

    View view(int index) const {
        const QJsonObject o = root["bufferViews"].toArray().at(index).toObject();
        const int buffer = o["buffer"].toInt(-1);
        const qint64 offset = o["byteOffset"].toInteger(0), length = o["byteLength"].toInteger(0);
        if (buffer < 0 || size_t(buffer) >= buffers.size() || offset < 0 || length < 0 || offset > buffers[size_t(buffer)].size() ||
            length > buffers[size_t(buffer)].size() - offset) return {};
        return {buffers[size_t(buffer)].constData() + offset, qsizetype(length), o["byteStride"].toInt(0)};
    }

    bool accessor(int index, int wanted, std::vector<double>& out) const {
        const QJsonObject o = root["accessors"].toArray().at(index).toObject();
        const int type = o["componentType"].toInt();
        const int size = type == 5120 || type == 5121 ? 1 : type == 5122 || type == 5123 ? 2 : type == 5125 || type == 5126 ? 4 : 0;
        const QString shape = o["type"].toString();
        const int width = shape == "SCALAR" ? 1 : shape == "VEC2" ? 2 : shape == "VEC3" ? 3 : shape == "VEC4" ? 4 : 0;
        const qint64 count = o["count"].toInteger(0), offset = o["byteOffset"].toInteger(0);
        if (!size || width < wanted || count <= 0 || size_t(count) > kMaxVertices * 3 || offset < 0 || o.contains("sparse")) return false;
        const View v = view(o["bufferView"].toInt(-1));
        const qint64 stride = v.stride > 0 ? v.stride : qint64(size) * width;
        if (!v.data || stride < size * width || offset + stride * (count - 1) + size * width > v.size) return false;
        const bool normalized = o["normalized"].toBool(false);
        out.resize(size_t(count) * wanted);
        for (qint64 i = 0; i < count; ++i) {
            for (int k = 0; k < wanted; ++k) {
                const char* at = v.data + offset + stride * i + size * k;
                double value = 0;
                const auto take = [&](auto kind, double scale) {
                    std::memcpy(&kind, at, sizeof(kind));
                    value = normalized && scale > 0 ? double(kind) / scale : double(kind);
                };
                switch (type) {
                case 5120: take(int8_t(), 127); break;
                case 5121: take(uint8_t(), 255); break;
                case 5122: take(int16_t(), 32767); break;
                case 5123: take(uint16_t(), 65535); break;
                case 5125: take(uint32_t(), 0); break;
                case 5126: take(float(), 0); break;
                }
                if (!std::isfinite(value)) return false;
                out[size_t(i) * wanted + k] = value;
            }
        }
        return true;
    }

    QImage image(int texture) {
        const int source = root["textures"].toArray().at(texture).toObject()["source"].toInt(-1);
        if (source < 0) return {};
        if (images.contains(source)) return images[source];
        const QJsonObject o = root["images"].toArray().at(source).toObject();
        QByteArray bytes;
        if (o.contains("bufferView")) {
            const View v = view(o["bufferView"].toInt(-1));
            if (v.data) bytes = QByteArray(v.data, v.size);
        } else {
            bytes = fetch(o["uri"].toString());
        }
        QImage picture = QImage::fromData(bytes);
        if (picture.isNull()) mesh.notes << "A texture in the model could not be read.";
        images.insert(source, picture);
        return picture;
    }

    bool visit(const QJsonArray& nodes, int index, QMatrix4x4 parent, int level, QString* error) {
        if (index < 0 || index >= nodes.size() || level > 64) return fail(error, "The file has a damaged node tree.");
        const QJsonObject node = nodes[index].toObject();
        const auto numbers = [&](const char* key, int count, double fallback) {
            const QJsonArray a = node[QLatin1String(key)].toArray();
            std::vector<float> out(static_cast<size_t>(count), static_cast<float>(fallback));
            for (int i = 0; i < count && a.size() == count; ++i) out[size_t(i)] = float(a[i].toDouble());
            return out;
        };
        QMatrix4x4 local;
        if (node.contains("matrix")) {
            const auto m = numbers("matrix", 16, 0);
            local = QMatrix4x4(m.data()).transposed();
        } else {
            const auto t = numbers("translation", 3, 0), s = numbers("scale", 3, 1);
            local.translate(t[0], t[1], t[2]);
            if (node["rotation"].toArray().size() == 4) {
                const auto r = numbers("rotation", 4, 0);
                local.rotate(QQuaternion(r[3], r[0], r[1], r[2]));
            }
            local.scale(s[0], s[1], s[2]);
        }
        const QMatrix4x4 placed = parent * local;
        if (node.contains("mesh")) {
            for (const QJsonValue& value : root["meshes"].toArray().at(node["mesh"].toInt(-1)).toObject()["primitives"].toArray()) {
                if (!primitive(value.toObject(), placed, error)) return false;
            }
        }
        for (const QJsonValue& child : node["children"].toArray()) if (!visit(nodes, child.toInt(-1), placed, level + 1, error)) return false;
        return true;
    }

    bool primitive(const QJsonObject& o, const QMatrix4x4& placed, QString* error) {
        if (o["mode"].toInt(4) != 4) {
            const QString note = "Lines, points and strips in the model were left out.";
            if (!mesh.notes.contains(note)) mesh.notes << note;
            return true;
        }
        const QJsonObject attributes = o["attributes"].toObject();
        std::vector<double> position, normal, uv, color, index;
        if (!accessor(attributes["POSITION"].toInt(-1), 3, position)) return fail(error, "The model's points are damaged or stored in a way Z cannot read.");
        const size_t count = position.size() / 3, base = mesh.vertices.size();
        if (base + count > kMaxVertices) return fail(error, "The model has too many points.");
        const bool normals = accessor(attributes["NORMAL"].toInt(-1), 3, normal) && normal.size() == count * 3;
        const bool uvs = accessor(attributes["TEXCOORD_0"].toInt(-1), 2, uv) && uv.size() == count * 2;
        const bool colors = accessor(attributes["COLOR_0"].toInt(-1), 3, color) && color.size() == count * 3;
        const QMatrix3x3 turn = placed.normalMatrix();
        mesh.vertices.resize(base + count);
        for (size_t i = 0; i < count; ++i) {
            Vertex& v = mesh.vertices[base + i];
            v.position = placed.map(QVector3D(float(position[i * 3]), float(position[i * 3 + 1]), float(position[i * 3 + 2])));
            if (normals) {
                const float x = float(normal[i * 3]), y = float(normal[i * 3 + 1]), z = float(normal[i * 3 + 2]);
                v.normal = QVector3D(turn(0, 0) * x + turn(0, 1) * y + turn(0, 2) * z, turn(1, 0) * x + turn(1, 1) * y + turn(1, 2) * z,
                                     turn(2, 0) * x + turn(2, 1) * y + turn(2, 2) * z).normalized();
            }
            // gltf counts v from the top
            if (uvs) v.uv = {float(uv[i * 2]), float(1.0 - uv[i * 2 + 1])};
            if (colors) v.color = packed(color[i * 3], color[i * 3 + 1], color[i * 3 + 2]);
        }
        MeshPart part;
        part.first = int(mesh.indices.size());
        const bool flipped = placed.determinant() < 0;
        if (o.contains("indices")) {
            if (!accessor(o["indices"].toInt(-1), 1, index)) return fail(error, "The model's faces are damaged.");
        } else {
            index.resize(count);
            for (size_t i = 0; i < count; ++i) index[i] = double(i);
        }
        for (size_t i = 0; i + 2 < index.size(); i += 3) {
            uint32_t t[3];
            for (int k = 0; k < 3; ++k) {
                if (index[i + k] < 0 || index[i + k] >= double(count)) return fail(error, "A face points at a vertex that does not exist.");
                t[k] = uint32_t(base) + uint32_t(index[i + k]);
            }
            if (flipped) std::swap(t[1], t[2]);
            mesh.indices.insert(mesh.indices.end(), t, t + 3);
        }
        part.count = int(mesh.indices.size()) - part.first;
        if (!normals) {
            for (size_t i = size_t(part.first); i + 2 < mesh.indices.size(); i += 3) {
                Vertex &a = mesh.vertices[mesh.indices[i]], &b = mesh.vertices[mesh.indices[i + 1]], &c = mesh.vertices[mesh.indices[i + 2]];
                const QVector3D n = QVector3D::crossProduct(b.position - a.position, c.position - a.position);
                a.normal += n;
                b.normal += n;
                c.normal += n;
            }
            for (size_t i = base; i < mesh.vertices.size(); ++i) mesh.vertices[i].normal.normalize();
        }
        const QJsonObject material = root["materials"].toArray().at(o["material"].toInt(-1)).toObject();
        const QJsonObject pbr = material["pbrMetallicRoughness"].toObject();
        const QJsonArray factor = pbr["baseColorFactor"].toArray(), glow = material["emissiveFactor"].toArray();
        const auto channel = [](const QJsonArray& a, int i, double fallback) { return float(std::clamp(a.at(i).toDouble(fallback), 0.0, 1.0)); };
        // factors are linear, colours in z are not
        const auto screen = [](float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; };
        part.color = QColor::fromRgbF(screen(channel(factor, 0, 1)), screen(channel(factor, 1, 1)), screen(channel(factor, 2, 1)), channel(factor, 3, 1));
        part.emission = QColor::fromRgbF(screen(channel(glow, 0, 0)), screen(channel(glow, 1, 0)), screen(channel(glow, 2, 0)));
        if (!material.isEmpty()) {
            part.metallic = float(std::clamp(pbr["metallicFactor"].toDouble(1), 0.0, 1.0));
            part.roughness = float(std::clamp(pbr["roughnessFactor"].toDouble(1), 0.02, 1.0));
        }
        part.doubleSided = material["doubleSided"].toBool(false);
        part.blended = material["alphaMode"].toString() == "BLEND";
        if (pbr.contains("baseColorTexture")) part.texture = image(pbr["baseColorTexture"].toObject()["index"].toInt(-1));
        mesh.parts.push_back(std::move(part));
        return true;
    }
};

// ---- ply

bool loadPly(const QString& path, Mesh& mesh, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return fail(error, "The file could not be opened.");
    if (file.size() > kMaxFile) return fail(error, "The file is too large.");
    if (file.readLine(64).trimmed() != "ply") return fail(error, "This is not a PLY file.");
    struct Field {
        QByteArray name;
        int size = 0;
        char kind = 'f'; // f float, d double, i signed, u unsigned
        int listSize = 0;
    };
    const auto sizeOf = [](const QByteArray& type, char& kind) {
        kind = type.startsWith('u') ? 'u' : type.startsWith("float") ? 'f' : type.startsWith("double") ? 'd' : 'i';
        if (type.contains("64") || type == "double") {
            if (kind == 'f') kind = 'd';
            return 8;
        }
        return type.contains("char") || type.endsWith("int8") ? 1 : type.contains("short") || type.contains("16") ? 2 : 4;
    };
    std::vector<Field> vertexFields, faceFields;
    qint64 vertices = 0, faces = 0;
    int section = 0;
    bool ascii = false;
    for (int lines = 0;; ++lines) {
        const QByteArray line = file.readLine(1024).trimmed();
        if (lines > 500 || (line.isEmpty() && file.atEnd())) return fail(error, "The file is damaged.");
        const QList<QByteArray> w = line.simplified().split(' ');
        if (w[0] == "end_header") break;
        if (w[0] == "format") {
            if (w.value(1) == "binary_big_endian") return fail(error, "Big endian PLY files cannot be read.");
            ascii = w.value(1) == "ascii";
        } else if (w[0] == "element") {
            section = w.value(1) == "vertex" ? 1 : w.value(1) == "face" ? 2 : 3;
            if (section == 1) vertices = w.value(2).toLongLong();
            else if (section == 2) faces = w.value(2).toLongLong();
        } else if (w[0] == "property" && (section == 1 || section == 2)) {
            Field f;
            char count = 'u';
            if (w.value(1) == "list") f.listSize = sizeOf(w.value(2), count);
            f.size = sizeOf(w.value(f.listSize ? 3 : 1), f.kind);
            f.name = w.last();
            (section == 1 ? vertexFields : faceFields).push_back(f);
        }
    }
    if (vertices <= 0 || size_t(vertices) > kMaxVertices || faces < 0 || size_t(faces) > kMaxVertices) return fail(error, "The file has no points Z can read.");
    const QByteArray data = file.readAll();
    qsizetype at = 0;
    bool ok = true;
    const auto take = [&](int size, char kind) {
        if (ascii) {
            while (at < data.size() && std::isspace(static_cast<unsigned char>(data[at]))) ++at;
            char* end = nullptr;
            const double v = at < data.size() ? std::strtod(data.constData() + at, &end) : 0.0;
            if (!end || end == data.constData() + at) ok = false;
            else at = end - data.constData();
            return v;
        }
        if (at + size > data.size()) {
            ok = false;
            return 0.0;
        }
        const char* p = data.constData() + at;
        at += size;
        const auto as = [p](auto v) {
            std::memcpy(&v, p, sizeof v);
            return double(v);
        };
        if (kind == 'f') return as(float());
        if (kind == 'd') return as(double());
        if (kind == 'u') return size == 1 ? as(uint8_t()) : size == 2 ? as(uint16_t()) : as(uint32_t());
        return size == 1 ? as(int8_t()) : size == 2 ? as(int16_t()) : as(int32_t());
    };
    mesh.vertices.resize(size_t(vertices));
    bool normals = false;
    for (Vertex& v : mesh.vertices) {
        double c[3] = {1, 1, 1};
        for (const Field& f : vertexFields) {
            const double value = take(f.size, f.kind);
            const double shade = f.kind == 'u' ? value / 255.0 : value;
            if (f.name == "x") v.position.setX(float(value));
            else if (f.name == "y") v.position.setY(float(value));
            else if (f.name == "z") v.position.setZ(float(value));
            else if (f.name == "nx") v.normal.setX(float(value)), normals = true;
            else if (f.name == "ny") v.normal.setY(float(value));
            else if (f.name == "nz") v.normal.setZ(float(value));
            else if (f.name == "red") c[0] = shade;
            else if (f.name == "green") c[1] = shade;
            else if (f.name == "blue") c[2] = shade;
        }
        if (!ok || !std::isfinite(v.position.lengthSquared())) return fail(error, "The file is damaged or cut short.");
        v.color = packed(c[0], c[1], c[2]);
    }
    std::vector<uint32_t> ring;
    for (qint64 i = 0; i < faces && ok; ++i) {
        for (const Field& f : faceFields) {
            const int count = f.listSize ? int(take(f.listSize, 'u')) : 1;
            if (count < 0 || count > 255) return fail(error, "The file is damaged.");
            ring.clear();
            for (int k = 0; k < count && ok; ++k) {
                const double index = take(f.size, f.kind);
                if (!f.name.startsWith("vertex_ind")) continue;
                if (index < 0 || index >= double(vertices)) return fail(error, "A face points at a vertex that does not exist.");
                ring.push_back(uint32_t(index));
            }
            for (size_t k = 2; k < ring.size(); ++k) mesh.indices.insert(mesh.indices.end(), {ring[0], ring[k - 1], ring[k]});
        }
    }
    if (!ok) return fail(error, "The file is cut short.");
    if (!normals && !mesh.indices.empty()) mesh.computeNormals();
    return true;
}

} // namespace

std::shared_ptr<Mesh> load(const QString& path, QString* error, bool fit) {
    auto mesh = std::make_shared<Mesh>();
    const QString suffix = QFileInfo(path).suffix().toLower();
    bool ok = false;
    if (suffix == "obj") {
        ok = loadObj(path, *mesh, error);
    } else if (suffix == "glb" || suffix == "gltf") {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) fail(error, "The file could not be opened.");
        else if (file.size() > kMaxFile) fail(error, "The file is too large.");
        else ok = Gltf(path, *mesh).read(file.readAll(), error);
    } else if (suffix == "ply") {
        ok = loadPly(path, *mesh, error);
    } else if (suffix == "fbx" || suffix == "blend") {
        fail(error, "FBX and Blend files cannot be read. Export the model as GLB instead.");
    } else {
        fail(error, "Z reads GLB, glTF, OBJ and PLY models.");
    }
    if (!ok) return nullptr;
    if (mesh->empty() && mesh->vertices.empty()) {
        fail(error, "There is no geometry in the file.");
        return nullptr;
    }
    mesh->finish();
    if (fit) {
        const QVector3D size = mesh->high - mesh->low;
        const float largest = std::max({size.x(), size.y(), size.z(), 1e-9f}), scale = 2.0f / largest;
        const QVector3D base((mesh->low.x() + mesh->high.x()) / 2, mesh->low.y(), (mesh->low.z() + mesh->high.z()) / 2);
        for (Vertex& v : mesh->vertices) v.position = (v.position - base) * scale;
        mesh->finish();
    }
    return mesh;
}

bool saveObj(const Mesh& mesh, const QString& path, QString* error) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return fail(error, file.errorString());
    QByteArray chunk = "# exported from z\n";
    const auto flush = [&](bool all) {
        if (all || chunk.size() > 1 << 20) {
            file.write(chunk);
            chunk.clear();
        }
    };
    char line[160];
    for (const Vertex& v : mesh.vertices) {
        std::snprintf(line, sizeof line, "v %.6g %.6g %.6g %.4g %.4g %.4g\n", v.position.x(), v.position.y(), v.position.z(), (v.color & 255) / 255.0,
                      (v.color >> 8 & 255) / 255.0, (v.color >> 16 & 255) / 255.0);
        chunk += line;
        flush(false);
    }
    for (const Vertex& v : mesh.vertices) {
        std::snprintf(line, sizeof line, "vt %.6g %.6g\nvn %.5g %.5g %.5g\n", v.uv.x(), v.uv.y(), v.normal.x(), v.normal.y(), v.normal.z());
        chunk += line;
        flush(false);
    }
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t a = mesh.indices[i] + 1, b = mesh.indices[i + 1] + 1, c = mesh.indices[i + 2] + 1;
        std::snprintf(line, sizeof line, "f %u/%u/%u %u/%u/%u %u/%u/%u\n", a, a, a, b, b, b, c, c, c);
        chunk += line;
        flush(false);
    }
    flush(true);
    return file.commit() || fail(error, file.errorString());
}

bool savePly(const Mesh& mesh, const QString& path, QString* error) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return fail(error, file.errorString());
    file.write(QString("ply\nformat binary_little_endian 1.0\ncomment exported from z\nelement vertex %1\nproperty float x\nproperty float y\n"
                       "property float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\nelement face %2\n"
                       "property list uchar int vertex_indices\nend_header\n").arg(mesh.vertices.size()).arg(mesh.indices.size() / 3).toLatin1());
    QByteArray bytes;
    bytes.reserve(qsizetype(mesh.vertices.size() * 15 + mesh.indices.size() / 3 * 13));
    for (const Vertex& v : mesh.vertices) {
        const float p[3] = {v.position.x(), v.position.y(), v.position.z()};
        bytes.append(reinterpret_cast<const char*>(p), 12);
        for (int shift : {0, 8, 16}) bytes.append(char(v.color >> shift & 255));
    }
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        bytes.append(char(3));
        bytes.append(reinterpret_cast<const char*>(&mesh.indices[i]), 12);
    }
    file.write(bytes);
    return file.commit() || fail(error, file.errorString());
}

} // namespace Spatial::MeshFile
