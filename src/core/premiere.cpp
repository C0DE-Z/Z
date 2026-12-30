#include "core/premiere.h"

#include "core/labels.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QUuid>
#include <QXmlStreamReader>

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>

namespace Premiere {
namespace {

// far beyond any real project, small enough that a zip bomb cant eat the machine
constexpr qint64 kMaxXmlBytes = qint64(1) << 30;
// longer leaf text is a binary blob (thumbnails, lumetri) we never read
constexpr qsizetype kMaxTextChars = qsizetype(4) << 20;

// premiere's volume level: 0.1778 is 0 dB and 1.0 is +15 dB
constexpr double kUnityLevel = 0.17782793939113617;

double seconds(qint64 ticks) {
    return static_cast<double>(ticks) / static_cast<double>(kTicksPerSecond);
}

struct Node {
    QString tag;
    QString text;
    QString id;     // ObjectID or ObjectUID
    QString ref;    // ObjectRef or ObjectURef
    int index = -1; // its index attribute
    bool uid = false;
    bool refUid = false;
    std::vector<int> children;
};

class Tree {
public:
    std::vector<Node> nodes;
    QHash<QString, int> byId;
    QHash<QString, int> byUid;
    int version = 0;

    const Node* root() const { return nodes.empty() ? nullptr : &nodes.front(); }

    const Node* child(const Node* node, QLatin1String tag) const {
        if (!node) return nullptr;
        for (int index : node->children) {
            if (nodes[static_cast<size_t>(index)].tag == tag) return &nodes[static_cast<size_t>(index)];
        }
        return nullptr;
    }

    // "A/B/C" from `node`, the first match at every level
    const Node* find(const Node* node, const char* path) const {
        const char* segment = path;
        while (node && *segment) {
            const char* slash = std::strchr(segment, '/');
            const auto length = static_cast<qsizetype>(slash ? slash - segment : std::strlen(segment));
            node = child(node, QLatin1String(segment, length));
            segment += length + (slash ? 1 : 0);
        }
        return node;
    }

    QString text(const Node* node, const char* path) const {
        const Node* found = find(node, path);
        return found ? found->text.trimmed() : QString();
    }

    // children called `tag`, in index order when they have one
    std::vector<const Node*> list(const Node* node, QLatin1String tag) const {
        std::vector<const Node*> out;
        if (!node) return out;
        for (int index : node->children) {
            const Node& item = nodes[static_cast<size_t>(index)];
            if (item.tag == tag) out.push_back(&item);
        }
        std::stable_sort(out.begin(), out.end(), [](const Node* a, const Node* b) { return a->index < b->index; });
        return out;
    }

    const Node* deref(const Node* pointer) const {
        if (!pointer || pointer->ref.isEmpty()) return nullptr;
        const auto& table = pointer->refUid ? byUid : byId;
        const auto found = table.constFind(pointer->ref);
        return found == table.constEnd() ? nullptr : &nodes[static_cast<size_t>(found.value())];
    }

    const Node* follow(const Node* node, const char* path) const { return deref(find(node, path)); }

    std::vector<const Node*> topLevel(QLatin1String tag) const {
        std::vector<const Node*> out;
        if (const Node* top = root()) {
            for (int index : top->children) {
                const Node& item = nodes[static_cast<size_t>(index)];
                if (item.tag == tag && !item.id.isEmpty()) out.push_back(&item);
            }
        }
        return out;
    }

    QString key(const Node* node) const { return node ? node->id : QString(); }
};

bool gunzip(const QByteArray& input, QByteArray& output, QString* error) {
    z_stream stream{};
    // 32 lets zlib take a gzip or a zlib header
    if (inflateInit2(&stream, 15 + 32) != Z_OK) {
        if (error) *error = QStringLiteral("Could not start decompressing the project.");
        return false;
    }
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.constData()));
    stream.avail_in = static_cast<uInt>(input.size());
    output.clear();
    output.reserve(std::min<qint64>(kMaxXmlBytes, static_cast<qint64>(input.size()) * 8));
    std::vector<char> buffer(1 << 18);
    int status = Z_OK;
    while (status != Z_STREAM_END) {
        stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
        stream.avail_out = static_cast<uInt>(buffer.size());
        status = inflate(&stream, Z_NO_FLUSH);
        if (status != Z_OK && status != Z_STREAM_END) {
            inflateEnd(&stream);
            if (error) *error = QStringLiteral("The project file is damaged (it does not decompress).");
            return false;
        }
        output.append(buffer.data(), static_cast<qsizetype>(buffer.size() - stream.avail_out));
        if (output.size() > kMaxXmlBytes) {
            inflateEnd(&stream);
            if (error) *error = QStringLiteral("The project is too large to read.");
            return false;
        }
        if (status == Z_OK && stream.avail_in == 0 && stream.avail_out != 0) {
            inflateEnd(&stream);
            if (error) *error = QStringLiteral("The project file is cut short.");
            return false;
        }
    }
    inflateEnd(&stream);
    return true;
}

bool parse(const QByteArray& xml, Tree& tree, QString* error) {
    QXmlStreamReader reader(xml);
    QSet<QString> names;
    const auto intern = [&names](QStringView name) {
        const auto found = names.constFind(name.toString());
        if (found != names.constEnd()) return *found;
        return *names.insert(name.toString());
    };
    tree.nodes.clear();
    tree.nodes.reserve(static_cast<size_t>(std::max<qsizetype>(1024, xml.size() / 48)));
    std::vector<int> stack;
    while (!reader.atEnd()) {
        switch (reader.readNext()) {
        case QXmlStreamReader::StartElement: {
            // the workspace layout is megabytes of window state
            if (stack.size() == 1 && reader.name() == QLatin1String("WorkspaceSettings")) {
                reader.skipCurrentElement();
                break;
            }
            Node node;
            node.tag = intern(reader.name());
            const QXmlStreamAttributes attributes = reader.attributes();
            for (const QXmlStreamAttribute& attribute : attributes) {
                const QStringView name = attribute.name();
                if (name == QLatin1String("ObjectID")) {
                    node.id = attribute.value().toString();
                } else if (name == QLatin1String("ObjectUID")) {
                    node.id = attribute.value().toString();
                    node.uid = true;
                } else if (name == QLatin1String("ObjectRef")) {
                    node.ref = attribute.value().toString();
                } else if (name == QLatin1String("ObjectURef")) {
                    node.ref = attribute.value().toString();
                    node.refUid = true;
                } else if (name == QLatin1String("Index")) {
                    node.index = attribute.value().toInt();
                } else if (name == QLatin1String("Version") && stack.size() == 1 && node.tag == QLatin1String("Project")) {
                    tree.version = attribute.value().toInt();
                }
            }
            const int at = static_cast<int>(tree.nodes.size());
            tree.nodes.push_back(std::move(node));
            if (!stack.empty()) tree.nodes[static_cast<size_t>(stack.back())].children.push_back(at);
            stack.push_back(at);
            break;
        }
        case QXmlStreamReader::Characters:
            if (!stack.empty() && !reader.isWhitespace()) {
                Node& node = tree.nodes[static_cast<size_t>(stack.back())];
                if (node.text.size() + reader.text().size() <= kMaxTextChars) node.text += reader.text();
                else node.text.clear();
            }
            break;
        case QXmlStreamReader::EndElement:
            if (!stack.empty()) stack.pop_back();
            break;
        default:
            break;
        }
    }
    if (reader.hasError()) {
        if (error) *error = QStringLiteral("The project file is damaged: %1 (line %2).").arg(reader.errorString()).arg(reader.lineNumber());
        return false;
    }
    if (tree.nodes.empty() || tree.nodes.front().tag != QLatin1String("PremiereData")) {
        if (error) *error = QStringLiteral("This is not an Adobe Premiere Pro project.");
        return false;
    }
    // objects nested in other objects number their ids in a space of their
    // own, so an id defined right under PremiereData wins
    const auto add = [&tree](int index, bool override) {
        const Node& node = tree.nodes[static_cast<size_t>(index)];
        if (node.id.isEmpty()) return;
        auto& table = node.uid ? tree.byUid : tree.byId;
        if (override || !table.contains(node.id)) table.insert(node.id, index);
    };
    for (int index : tree.nodes.front().children) add(index, true);
    for (int index = 0; index < static_cast<int>(tree.nodes.size()); ++index) add(index, false);
    return true;
}

std::optional<double> number(const QString& text) {
    const QByteArray latin = text.trimmed().toLatin1();
    if (latin.isEmpty()) return std::nullopt;
    char* end = nullptr;
    const double value = std::strtod(latin.constData(), &end);
    if (end == latin.constData() || !std::isfinite(value)) return std::nullopt;
    return value;
}

qint64 ticksOf(const QString& text) {
    bool ok = false;
    const qint64 value = text.trimmed().toLongLong(&ok);
    if (ok) return value;
    const auto parsed = number(text);
    return parsed && std::abs(*parsed) < 9.0e18 ? static_cast<qint64>(*parsed) : 0;
}

// one parameter of an effect
struct Param {
    int id = 0;
    QString value;   // the static value (CurrentValue, else the StartKeyframe entry)
    QString keys;    // "time,value,interp,0,inSlope,inInfluence,outSlope,outInfluence;..."
};

struct KeyEntry {
    qint64 time = 0;
    QString value;
    int interpolation = 0;
    double inSlope = 0.0;
    double outSlope = 0.0;
};

std::vector<KeyEntry> keyEntries(const QString& keys) {
    std::vector<KeyEntry> out;
    const QStringList entries = keys.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const QString& entry : entries) {
        const QStringList fields = entry.split(QLatin1Char(','));
        if (fields.size() < 2) continue;
        KeyEntry key;
        key.time = ticksOf(fields[0]);
        key.value = fields[1].trimmed();
        if (fields.size() > 2) key.interpolation = fields[2].trimmed().toInt();
        if (fields.size() > 4) key.inSlope = number(fields[4]).value_or(0.0);
        if (fields.size() > 6) key.outSlope = number(fields[6]).value_or(0.0);
        out.push_back(std::move(key));
    }
    std::stable_sort(out.begin(), out.end(), [](const KeyEntry& a, const KeyEntry& b) { return a.time < b.time; });
    return out;
}

// part 0 or 1 of an "x:y" point, or the whole value
std::optional<double> pointPart(const QString& value, int part) {
    if (part < 0) return number(value);
    const QStringList pieces = value.split(QLatin1Char(':'));
    if (pieces.size() != 2) return std::nullopt;
    return number(pieces[part]);
}

// premiere's interpolation codes: 0 linear, 4 hold, 5 bezier, 6 time,
// 1 to 3 old eases, 7 and 8 speed ramps
InterpolationMode modeFor(int code, bool point) {
    if (code == 4) return InterpolationMode::Step;
    if (code == 0 || code == 7 || code == 8) return InterpolationMode::Linear;
    // a point's slope is its speed along the path, not per axis
    return point ? InterpolationMode::AutoBezier : InterpolationMode::Bezier;
}

struct MediaRef {
    enum class Kind { File, Generator, Unsupported };
    Kind kind = Kind::Unsupported;
    std::string id;
    QString path;
    QString title;
    std::string generator;
    QJsonObject settings;
    QString fourcc;
    int width = 0;
    int height = 0;
    bool still = false;
    bool hasVideo = false;
    bool hasAudio = false;
    double duration = 0.0;
    double fps = 0.0;
};

QString fourccOf(qint64 code) {
    QString out;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const char c = static_cast<char>((code >> shift) & 0xff);
        out += QChar::fromLatin1(c >= 32 && c < 127 ? c : '?');
    }
    return out;
}

// "Film Dissolve" -> "film_dissolve"
std::string slug(const QString& name) {
    std::string out;
    for (const QChar c : name.toLower()) {
        if (c.isLetterOrNumber() && c.unicode() < 128) {
            out += static_cast<char>(c.unicode());
        } else if (!out.empty() && out.back() != '_') {
            out += '_';
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out;
}

std::string videoTransitionId(const QString& displayName) {
    static const std::map<std::string, std::string> aliases = {
        {"film_dissolve", "cross_dissolve"},
        {"morph_cut", "cross_dissolve"},
        {"iris_round", "iris"},
        {"iris_box", "iris_shapes"},
        {"iris_cross", "iris_shapes"},
        {"iris_diamond", "iris_shapes"},
        {"wipe", "linear_wipe"},
        {"cross_zoom", "zoom_cross"},
        {"split", "center_split"},
        {"page_turn", "page_peel"},
        {"checkerboard", "checker_wipe"},
        {"random_wipe", "random_blocks"},
        {"gradient_wipe", "luma_fade"},
    };
    const std::string id = slug(displayName);
    const auto alias = aliases.find(id);
    return alias == aliases.end() ? id : alias->second;
}

std::string audioTransitionId(const QString& displayName) {
    if (displayName.contains(QStringLiteral("Gain"), Qt::CaseInsensitive)) return "audio_constant_gain";
    if (displayName.contains(QStringLiteral("Exponential"), Qt::CaseInsensitive)) return "audio_exponential_fade";
    return "audio_constant_power";
}

// premiere's blend mode menu (the Opacity effect's third parameter). gaps are separators
std::optional<BlendMode> blendForMenu(int position, QString* missing) {
    switch (position) {
    case 0: return BlendMode::Normal;
    case 3: return BlendMode::Darken;
    case 4: return BlendMode::Multiply;
    case 5: return BlendMode::ColorBurn;
    case 6: return BlendMode::LinearBurn;
    case 9: return BlendMode::Lighten;
    case 10: return BlendMode::Screen;
    case 11: return BlendMode::ColorDodge;
    case 12: return BlendMode::LinearDodge;
    case 15: return BlendMode::Overlay;
    case 16: return BlendMode::SoftLight;
    case 17: return BlendMode::HardLight;
    case 23: return BlendMode::Difference;
    case 24: return BlendMode::Exclusion;
    case 25: return BlendMode::Subtract;
    case 28: return BlendMode::Hue;
    case 29: return BlendMode::Saturation;
    case 30: return BlendMode::Color;
    case 31: return BlendMode::Luminosity;
    default: break;
    }
    static const QMap<int, QString> names = {
        {1, QStringLiteral("Dissolve")}, {7, QStringLiteral("Darker Color")}, {13, QStringLiteral("Lighter Color")},
        {18, QStringLiteral("Vivid Light")}, {19, QStringLiteral("Linear Light")}, {20, QStringLiteral("Pin Light")},
        {21, QStringLiteral("Hard Mix")}, {26, QStringLiteral("Divide")}};
    if (missing) *missing = names.value(position);
    return std::nullopt;
}

// the same modes by the value premiere's scripting uses (the second parameter)
std::optional<int> menuForScriptValue(int value) {
    static const QMap<int, int> menu = {
        {18, 0}, {6, 1}, {3, 3}, {17, 4}, {1, 5}, {13, 6}, {4, 7}, {11, 9}, {22, 10}, {2, 11}, {14, 12},
        {12, 13}, {19, 15}, {23, 16}, {8, 17}, {24, 18}, {15, 19}, {20, 20}, {9, 21}, {5, 23}, {7, 24},
        {25, 25}, {26, 26}, {10, 28}, {21, 29}, {0, 30}, {16, 31}};
    const auto found = menu.constFind(value);
    if (found == menu.constEnd()) return std::nullopt;
    return found.value();
}

QString markerColor(const QString& type) {
    if (type == QLatin1String("Chapter")) return QStringLiteral("#E5484D");
    if (type == QLatin1String("Segmentation")) return QStringLiteral("#A690E0");
    if (type == QLatin1String("WebLink")) return QStringLiteral("#EDA63B");
    if (type == QLatin1String("FlashCuePoint")) return QStringLiteral("#2FBFDE");
    return QString::fromLatin1(Labels::kDefaultMarker);
}

QString plural(int count, const char* one, const char* many) {
    return QStringLiteral("%1 %2").arg(count).arg(QString::fromLatin1(count == 1 ? one : many));
}

// counts things that did not come across, keeps the order they were first seen
class Tally {
public:
    void add(const QString& name, int count = 1) {
        if (!counts.contains(name)) order << name;
        counts[name] += count;
    }
    bool empty() const { return order.isEmpty(); }
    int total() const {
        int sum = 0;
        for (int count : counts) sum += count;
        return sum;
    }
    QString summary() const {
        QStringList parts;
        for (const QString& name : order) {
            const int count = counts.value(name);
            parts << (count == 1 ? name : QStringLiteral("%1 (%2)").arg(name).arg(count));
        }
        return parts.join(QStringLiteral(", "));
    }

private:
    QStringList order;
    QHash<QString, int> counts;
};

class Importer {
public:
    Importer(const Tree& tree, const QString& folder, const ImportOptions& options, Sequence& out)
        : tree(tree), folder(folder), options(options), out(out) {}

    void run(const Node* sequence);

private:
    struct Placed {
        int track = -1;
        std::string clipId;
    };

    const Tree& tree;
    QString folder;
    const ImportOptions& options;
    Sequence& out;

    QHash<const Node*, MediaRef> mediaRefs;
    std::set<std::string> mediaIds;
    std::set<std::string> clipIds;
    // premiere track item object -> the z clip made from it
    QHash<QString, Placed> placed;

    Tally nested;
    Tally unsupported;
    Tally effects;
    Tally blendModes;
    Tally replacedTransitions;
    int croppedClips = 0;
    int remappedClips = 0;
    int clampedSpeeds = 0;
    int colorMattes = 0;
    int generatorAudio = 0;
    int channelVolumes = 0;
    int orphanTransitions = 0;
    int keyedFades = 0;

    void readSettings(const Node* sequence);
    TimelineTrack makeTrack(const Node* track, TimelineTrackType type, int number);
    void addClip(const Node* item, TimelineTrackType type, int trackIndex);
    MediaRef mediaFor(const Node* media);
    QString resolvePath(const Node* media) const;
    std::string uniqueClipId(const std::string& base);
    void applyComponents(const Node* item, ProjectClip& clip, bool video, qint64 inPoint, double scaleFactor);
    void applyMotion(const std::vector<Param>& params, ProjectClip& clip, qint64 inPoint, double scaleFactor);
    void applyOpacity(const std::vector<Param>& params, ProjectClip& clip, qint64 inPoint);
    void applyVolume(const std::vector<Param>& params, ProjectClip& clip);
    void setProperty(ClipTransform& transform, ClipTransform::Property property, const Param& param, int part,
                     qint64 inPoint, double factor);
    std::vector<Param> params(const Node* component) const;
    void addTransitions(const Node* track, int trackIndex, bool audio);
    void addLinks(const Node* sequence);
    void addMarkers(const Node* sequence);
    void writeNotes();
};

void Importer::readSettings(const Node* sequence) {
    for (const Node* entry : tree.list(tree.find(sequence, "TrackGroups"), QLatin1String("TrackGroup"))) {
        const Node* group = tree.deref(tree.child(entry, QLatin1String("Second")));
        if (!group || group->tag != QLatin1String("VideoTrackGroup")) continue;
        const qint64 frame = ticksOf(tree.text(group, "TrackGroup/FrameRate"));
        if (frame > 0) out.settings.fps = static_cast<double>(kTicksPerSecond) / static_cast<double>(frame);
        const QStringList rect = tree.text(group, "FrameRect").split(QLatin1Char(','));
        if (rect.size() == 4) {
            out.settings.width = std::clamp(rect[2].toInt() - rect[0].toInt(), 0, 16384);
            out.settings.height = std::clamp(rect[3].toInt() - rect[1].toInt(), 0, 16384);
            if (out.settings.width <= 0 || out.settings.height <= 0) out.settings.width = out.settings.height = 0;
        }
        if (!(out.settings.fps > 0.0 && out.settings.fps <= 1000.0)) out.settings.fps = 0.0;
        return;
    }
}

TimelineTrack Importer::makeTrack(const Node* track, TimelineTrackType type, int number) {
    TimelineTrack row;
    row.type = type;
    const Node* header = tree.find(track, "ClipTrack/Track");
    const QString name = tree.text(header, "Name");
    row.name = !name.isEmpty() ? name.toStdString()
                               : (type == TimelineTrackType::Video ? "Video " : "Audio ") + std::to_string(number);
    const bool muted = tree.text(header, "IsMuted") == QLatin1String("true");
    if (type == TimelineTrackType::Video) row.hidden = muted;
    else row.muted = muted;
    row.locked = tree.text(header, "IsLocked") == QLatin1String("true");
    row.syncLocked = tree.text(header, "IsSyncLocked") != QLatin1String("false");
    if (type == TimelineTrackType::Audio) {
        const QString solo = tree.text(track, "AudioTrack/Solo");
        row.solo = !solo.isEmpty() && solo != QLatin1String("0") && solo != QLatin1String("false");
    }
    return row;
}

std::string Importer::uniqueClipId(const std::string& base) {
    std::string id = base.empty() ? std::string("clip") : base;
    for (int n = 2; clipIds.count(id); ++n) id = (base.empty() ? std::string("clip") : base) + "_" + std::to_string(n);
    clipIds.insert(id);
    return id;
}

QString Importer::resolvePath(const Node* media) const {
    const auto local = [](QString path) {
        // premiere on windows writes backslashes; qt takes forward slashes everywhere
        path.replace(QLatin1Char('\\'), QLatin1Char('/'));
        return path;
    };
    QStringList candidates;
    for (const char* field : {"ActualMediaFilePath", "FilePath"}) {
        const QString path = tree.text(media, field);
        if (!path.isEmpty() && !candidates.contains(local(path))) candidates << local(path);
    }
    // relative to the project. the last one is the one premiere wrote for where the project is now
    std::vector<const Node*> relatives;
    for (int index : media->children) {
        const Node& child = tree.nodes[static_cast<size_t>(index)];
        if (child.tag == QLatin1String("RelativePath") && !child.text.trimmed().isEmpty()) relatives.push_back(&child);
    }
    for (auto it = relatives.rbegin(); it != relatives.rend(); ++it) {
        if (folder.isEmpty()) break;
        const QString path = QDir::cleanPath(QDir(folder).absoluteFilePath(local((*it)->text.trimmed())));
        if (!candidates.contains(path)) candidates << path;
    }
    for (const QString& candidate : candidates) {
        if (QFileInfo(candidate).isFile()) return QDir::cleanPath(candidate);
    }
    // offline: keep where premiere had it so relinking can find it again
    return candidates.isEmpty() ? QString() : candidates.front();
}

MediaRef Importer::mediaFor(const Node* media) {
    const auto found = mediaRefs.constFind(media);
    if (found != mediaRefs.constEnd()) return found.value();
    MediaRef ref;
    ref.title = tree.text(media, "Title");
    const QString stored = tree.text(media, "ActualMediaFilePath").isEmpty() ? tree.text(media, "FilePath")
                                                                              : tree.text(media, "ActualMediaFilePath");
    const Node* video = tree.follow(media, "VideoStream");
    const Node* audio = tree.follow(media, "AudioStream");
    ref.hasVideo = video != nullptr;
    ref.hasAudio = audio != nullptr;
    ref.still = tree.text(video, "IsStill") == QLatin1String("true");
    const QStringList rect = tree.text(video, "FrameRect").split(QLatin1Char(','));
    if (rect.size() == 4) {
        ref.width = rect[2].toInt() - rect[0].toInt();
        ref.height = rect[3].toInt() - rect[1].toInt();
    }
    const qint64 frame = ticksOf(tree.text(video, "FrameRate"));
    if (frame > 0 && !ref.still) ref.fps = static_cast<double>(kTicksPerSecond) / static_cast<double>(frame);
    const qint64 length = std::max(ticksOf(tree.text(video, "Duration")), ticksOf(tree.text(audio, "Duration")));
    if (!ref.still && length > 0) ref.duration = seconds(length);

    bool digits = !stored.isEmpty();
    for (const QChar c : stored) digits = digits && c.isDigit();
    if (digits) {
        // synthetic media: the path is a four character code
        ref.fourcc = fourccOf(stored.toLongLong());
        if (ref.fourcc == QLatin1String("BLAK")) {
            ref.kind = MediaRef::Kind::Generator;
            ref.generator = "color";
            ref.settings[QStringLiteral("color")] = QStringLiteral("#000000");
        } else if (ref.fourcc == QLatin1String("COLR")) {
            ref.kind = MediaRef::Kind::Generator;
            ref.generator = "color";
            // the first three bytes of the importer settings hold the colour
            const QByteArray prefs = QByteArray::fromBase64(tree.text(media, "ImporterPrefs").toLatin1());
            QString color = QStringLiteral("#000000");
            if (prefs.size() >= 3) {
                color = QStringLiteral("#%1%2%3")
                            .arg(static_cast<uchar>(prefs[0]), 2, 16, QLatin1Char('0'))
                            .arg(static_cast<uchar>(prefs[1]), 2, 16, QLatin1Char('0'))
                            .arg(static_cast<uchar>(prefs[2]), 2, 16, QLatin1Char('0'))
                            .toUpper();
            }
            ref.settings[QStringLiteral("color")] = color;
        } else if (ref.fourcc == QLatin1String("BARS")) {
            ref.kind = MediaRef::Kind::Generator;
            ref.generator = "bars";
        } else if (ref.fourcc == QLatin1String("LEAD")) {
            ref.kind = MediaRef::Kind::Generator;
            ref.generator = "countdown";
            ref.settings[QStringLiteral("start")] = 8;
        } else if (ref.fourcc == QLatin1String("ADJL") || ref.title.compare(QStringLiteral("Adjustment Layer"), Qt::CaseInsensitive) == 0) {
            ref.kind = MediaRef::Kind::Generator;
            ref.generator = "adjustment";
        }
    } else if (!stored.isEmpty() || !tree.text(media, "RelativePath").isEmpty()) {
        ref.kind = MediaRef::Kind::File;
        ref.path = resolvePath(media);
        const QString base = QFileInfo(ref.path).completeBaseName();
        const std::string wanted = base.isEmpty() ? std::string("media") : base.toStdString();
        ref.id = wanted;
        for (int n = 2; mediaIds.count(ref.id); ++n) ref.id = wanted + "_" + std::to_string(n);
        mediaIds.insert(ref.id);
        MediaItem item;
        item.id = ref.id;
        item.name = (ref.title.isEmpty() ? base : ref.title).toStdString();
        item.filePath = ref.path.toStdString();
        item.duration = ref.duration;
        item.fps = ref.fps;
        item.width = std::max(0, ref.width);
        item.height = std::max(0, ref.height);
        item.hasVideo = ref.hasVideo;
        item.hasAudio = ref.hasAudio;
        item.still = ref.still;
        out.media.push_back(std::move(item));
    }
    mediaRefs.insert(media, ref);
    return ref;
}

std::vector<Param> Importer::params(const Node* component) const {
    std::vector<Param> out;
    const auto pointers = tree.list(tree.find(component, "Component/Params"), QLatin1String("Param"));
    for (size_t position = 0; position < pointers.size(); ++position) {
        const Node* node = tree.deref(pointers[position]);
        if (!node) continue;
        Param param;
        const QString id = tree.text(node, "ParameterID");
        const int index = pointers[position]->index >= 0 ? pointers[position]->index : static_cast<int>(position);
        param.id = id.isEmpty() ? index + 1 : id.toInt();
        param.value = tree.text(node, "CurrentValue");
        if (param.value.isEmpty()) {
            const QStringList fields = tree.text(node, "StartKeyframe").split(QLatin1Char(','));
            if (fields.size() >= 2) param.value = fields[1].trimmed();
        }
        if (tree.text(node, "IsTimeVarying") != QLatin1String("false")) param.keys = tree.text(node, "Keyframes");
        out.push_back(std::move(param));
    }
    return out;
}

void Importer::setProperty(ClipTransform& transform, ClipTransform::Property property, const Param& param, int part,
                           qint64 inPoint, double factor) {
    const auto clamped = [&](double value) {
        return std::clamp(value, ClipTransform::minimum(property), ClipTransform::maximum(property));
    };
    if (const auto value = pointPart(param.value, part)) transform.values[property] = clamped(*value * factor);
    const std::vector<KeyEntry> entries = keyEntries(param.keys);
    if (entries.empty()) return;
    AnimationCurve& curve = transform.curves[property];
    curve.clear();
    for (const KeyEntry& entry : entries) {
        const auto value = pointPart(entry.value, part);
        if (!value) continue;
        Keyframe key;
        // premiere keys sit on the media's clock, z keys on seconds from the in-point
        key.time = seconds(entry.time - inPoint);
        key.value = clamped(*value * factor);
        key.mode = modeFor(entry.interpolation, part >= 0);
        if (entry.interpolation != 4) {
            key.hasInMode = true;
            key.inMode = key.mode;
        }
        // z reads a handle as slope = y / |x|
        key.handleOutX = 0.1;
        key.handleOutY = entry.outSlope * factor * 0.1;
        key.handleInX = -0.1;
        key.handleInY = entry.inSlope * factor * 0.1;
        auto& keys = curve.getKeyframes();
        if (!keys.empty() && std::abs(keys.back().time - key.time) < 0.001) keys.back() = key;
        else keys.push_back(key);
    }
    if (curve.getKeyframes().size() == 1) {
        // a lone key is just the value
        transform.values[property] = curve.getKeyframes().front().value;
        curve.clear();
    }
}

void Importer::applyMotion(const std::vector<Param>& params, ProjectClip& clip, qint64 inPoint, double scaleFactor) {
    ClipTransform& transform = clip.transform;
    bool cropped = false;
    for (const Param& param : params) {
        switch (param.id) {
        case 1:
            setProperty(transform, ClipTransform::PositionX, param, 0, inPoint, 1.0);
            setProperty(transform, ClipTransform::PositionY, param, 1, inPoint, 1.0);
            break;
        case 2:
            setProperty(transform, ClipTransform::Scale, param, -1, inPoint, scaleFactor);
            break;
        case 3:
            setProperty(transform, ClipTransform::ScaleWidth, param, -1, inPoint, scaleFactor);
            break;
        case 4:
            transform.uniformScale = param.value != QLatin1String("false");
            break;
        case 5:
            setProperty(transform, ClipTransform::Rotation, param, -1, inPoint, 1.0);
            break;
        case 6:
            setProperty(transform, ClipTransform::AnchorX, param, 0, inPoint, 1.0);
            setProperty(transform, ClipTransform::AnchorY, param, 1, inPoint, 1.0);
            break;
        case 8:
        case 9:
        case 10:
        case 11:
            cropped = cropped || std::abs(number(param.value).value_or(0.0)) > 1e-6 || !keyEntries(param.keys).empty();
            break;
        default:
            break;
        }
    }
    if (cropped) ++croppedClips;
}

void Importer::applyOpacity(const std::vector<Param>& params, ProjectClip& clip, qint64 inPoint) {
    std::optional<int> menu;
    std::optional<int> script;
    for (const Param& param : params) {
        if (param.id == 1) setProperty(clip.transform, ClipTransform::Opacity, param, -1, inPoint, 1.0);
        else if (param.id == 2) script = param.value.toInt();
        else if (param.id == 3) menu = param.value.toInt();
    }
    if (!menu && script) menu = menuForScriptValue(*script);
    if (!menu) return;
    QString missing;
    if (const auto mode = blendForMenu(*menu, &missing)) {
        clip.transform.blend = *mode;
    } else if (!missing.isEmpty()) {
        blendModes.add(missing);
    }
}

void Importer::applyVolume(const std::vector<Param>& params, ProjectClip& clip) {
    for (const Param& param : params) {
        if (param.id != 2) continue;
        const auto toDb = [](double level) {
            return level <= 0.0 ? kSilenceDb : ClipGain::clampDb(20.0 * std::log10(level / kUnityLevel));
        };
        if (const auto level = number(param.value)) clip.volume = ClipGain::dbToLinear(toDb(*level));
        clip.gainKeys.clear();
        for (const KeyEntry& entry : keyEntries(param.keys)) {
            const auto level = number(entry.value);
            if (!level) continue;
            GainKey key;
            // gain keys are pinned to the footage, which is the clock premiere keys use
            key.sourceTime = seconds(entry.time);
            key.gainDb = toDb(*level);
            key.smooth = entry.interpolation != 0 && entry.interpolation != 4;
            clip.gainKeys.push_back(key);
        }
        if (clip.gainKeys.size() == 1) {
            clip.volume = ClipGain::dbToLinear(clip.gainKeys.front().gainDb);
            clip.gainKeys.clear();
        }
        ClipGain::sortKeys(clip.gainKeys);
        return;
    }
}

void Importer::applyComponents(const Node* item, ProjectClip& clip, bool video, qint64 inPoint, double scaleFactor) {
    if (video) {
        // premiere leaves motion out of the file until it is changed, so the
        // size the picture has at 100 percent still needs converting
        for (const auto property : {ClipTransform::Scale, ClipTransform::ScaleWidth}) {
            clip.transform.values[property] =
                std::clamp(100.0 * scaleFactor, ClipTransform::minimum(property), ClipTransform::maximum(property));
        }
    }
    const Node* chain = tree.follow(item, "ClipTrackItem/ComponentOwner/Components");
    for (const Node* pointer : tree.list(tree.find(chain, "ComponentChain/Components"), QLatin1String("Component"))) {
        const Node* component = tree.deref(pointer);
        if (!component) continue;
        const bool bypassed = tree.text(component, "Component/Bypass") == QLatin1String("true");
        QString match = tree.text(component, "MatchName");
        if (match.isEmpty()) match = tree.text(component, "FilterMatchName");
        QString name = tree.text(component, "Component/DisplayName");
        if (name.isEmpty()) name = match;
        name.remove(QStringLiteral("AE.ADBE "));
        if (match == QLatin1String("AE.ADBE Motion")) {
            if (!bypassed) applyMotion(params(component), clip, inPoint, scaleFactor);
        } else if (match == QLatin1String("AE.ADBE Opacity")) {
            if (!bypassed) applyOpacity(params(component), clip, inPoint);
        } else if (match.startsWith(QStringLiteral("Internal Volume"))) {
            if (!bypassed) applyVolume(params(component), clip);
        } else if (match.startsWith(QStringLiteral("Internal Channel Volume"))) {
            const auto values = params(component);
            const bool changed = std::any_of(values.begin(), values.end(), [](const Param& param) {
                const auto level = number(param.value);
                return (level && std::abs(*level - kUnityLevel) > 1e-6) || !param.keys.isEmpty();
            });
            if (changed && !bypassed) ++channelVolumes;
        } else if (match.contains(QStringLiteral("Time Remap"), Qt::CaseInsensitive)) {
            if (!bypassed) ++remappedClips;
        } else if (match.startsWith(QStringLiteral("Internal "))) {
            // panner and the other built in audio stages
        } else if (!bypassed && !name.isEmpty()) {
            effects.add(name);
        }
    }
}

void Importer::addClip(const Node* item, TimelineTrackType type, int trackIndex) {
    const bool video = type == TimelineTrackType::Video;
    const Node* body = tree.find(item, "ClipTrackItem");
    const qint64 start = ticksOf(tree.text(body, "TrackItem/Start"));
    const qint64 end = ticksOf(tree.text(body, "TrackItem/End"));
    if (end <= start) return;
    const Node* subclip = tree.follow(body, "SubClip");
    const Node* clipObject = tree.follow(subclip, "Clip");
    const Node* clipBody = tree.find(clipObject, "Clip");
    const Node* source = tree.follow(clipBody, "Source");
    const Node* media = tree.follow(source, "MediaSource/Media");
    QString name = tree.text(subclip, "Name");
    if (!media) {
        if (const Node* sequence = tree.follow(source, "SequenceSource/Sequence")) {
            const QString nestedName = tree.text(sequence, "Name");
            nested.add(QStringLiteral("“%1”").arg(nestedName.isEmpty() ? name : nestedName));
        } else {
            unsupported.add(name.isEmpty() ? QStringLiteral("untitled") : QStringLiteral("“%1”").arg(name));
        }
        return;
    }
    const MediaRef ref = mediaFor(media);
    if (name.isEmpty()) name = ref.title;
    if (ref.kind == MediaRef::Kind::Unsupported) {
        unsupported.add(QStringLiteral("“%1”").arg(name.isEmpty() ? ref.fourcc : name));
        return;
    }
    if (ref.kind == MediaRef::Kind::Generator && !video) {
        ++generatorAudio;
        return;
    }

    const qint64 inPoint = ticksOf(tree.text(clipBody, "InPoint"));
    ProjectClip clip;
    clip.name = name.toStdString();
    clip.timelineStart = seconds(start);
    clip.sourceDuration = seconds(end - start);
    clip.enabled = tree.text(body, "IsMuted") != QLatin1String("true");
    const QString label = tree.text(clipBody, "Node/Properties/asl.clip.label.name");
    const QString labelPrefix = QStringLiteral("BE.Prefs.LabelColors.");
    if (label.startsWith(labelPrefix)) {
        bool ok = false;
        const int index = label.mid(labelPrefix.size()).toInt(&ok);
        if (ok && index >= 0 && index < static_cast<int>(Labels::kPalette.size())) {
            clip.label = Labels::kPalette[static_cast<size_t>(index)].hex;
        }
    }

    double scaleFactor = 1.0;
    if (ref.kind == MediaRef::Kind::Generator) {
        clip.id = "gen_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toStdString();
        clipIds.insert(clip.id);
        clip.mediaId = clip.id;
        clip.generator = ref.generator;
        clip.generatorSettings = ref.settings;
        clip.useClipEffects = true;
        clip.sourceStart = 0.0;
        if (ref.fourcc == QLatin1String("COLR")) ++colorMattes;
    } else {
        clip.mediaId = ref.id;
        clip.filePath = ref.path.toStdString();
        clip.id = uniqueClipId(video ? ref.id : ref.id + "_audio");
        clip.sourceStart = ref.still ? 0.0 : std::max(0.0, seconds(inPoint));
        double speed = 1.0;
        if (const auto stored = number(tree.text(clipBody, "PlaybackSpeed"))) speed = *stored;
        clip.speed.reverse = speed < 0.0 || tree.text(clipBody, "PlayBackwards") == QLatin1String("true");
        speed = std::abs(speed);
        if (speed < kMinClipSpeed - 1e-9 || speed > kMaxClipSpeed + 1e-9) ++clampedSpeeds;
        clip.speed.speed = ClipTime::clampSpeed(speed > 0.0 ? speed : 1.0);
        if (tree.find(clipBody, "TimeRemapping")) ++remappedClips;
        if (video) {
            // premiere shows a picture at its own pixel size unless it is set
            // to scale to the frame. z's 100 percent fits it inside the frame
            const QString policy = tree.text(clipObject, "ScaleToFramePolicy");
            const bool fitted = (!policy.isEmpty() && policy != QLatin1String("0")) || tree.text(clipObject, "ScaleToFrameSize") == QLatin1String("true");
            if (!fitted && ref.width > 0 && ref.height > 0 && out.settings.hasFrameSize()) {
                const double fit = std::min(static_cast<double>(out.settings.width) / ref.width,
                                            static_cast<double>(out.settings.height) / ref.height);
                if (fit > 0.0) scaleFactor = 1.0 / fit;
            }
        }
    }
    applyComponents(item, clip, video, inPoint, scaleFactor);
    placed.insert(tree.key(item), Placed{trackIndex, clip.id});
    out.tracks[static_cast<size_t>(trackIndex)].clips.push_back(std::move(clip));
    ++out.clips;
}

void Importer::addTransitions(const Node* track, int trackIndex, bool audio) {
    TimelineTrack& row = out.tracks[static_cast<size_t>(trackIndex)];
    // half a frame at the sequence rate absorbs tick rounding at the cut
    const double tolerance = out.settings.fps > 0.0 ? 0.5 / out.settings.fps : 0.02;
    for (const Node* pointer : tree.list(tree.find(track, "ClipTrack/TransitionItems/TrackItems"), QLatin1String("TrackItem"))) {
        const Node* item = tree.deref(pointer);
        const Node* body = tree.find(item, "TransitionTrackItem");
        if (!body) continue;
        const double start = seconds(ticksOf(tree.text(body, "TrackItem/Start")));
        const double end = seconds(ticksOf(tree.text(body, "TrackItem/End")));
        if (end - start <= 1e-6) continue;
        const double cut = start + seconds(ticksOf(tree.text(body, "Alignment")));
        const bool outgoing = tree.text(body, "HasOutgoingClip") != QLatin1String("false");
        const bool incoming = tree.text(body, "HasIncomingClip") != QLatin1String("false");
        const QString name = tree.text(body, "DisplayName").isEmpty() ? tree.text(body, "MatchName") : tree.text(body, "DisplayName");
        ProjectClip* left = nullptr;
        ProjectClip* right = nullptr;
        for (ProjectClip& clip : row.clips) {
            if (std::abs(clip.timelineStart + clip.sourceDuration - cut) <= tolerance) left = &clip;
            if (std::abs(clip.timelineStart - cut) <= tolerance) right = &clip;
        }
        if (outgoing && incoming && left && right) {
            ProjectTransition transition;
            transition.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
            transition.leftClipId = left->id;
            transition.rightClipId = right->id;
            transition.duration = end - start;
            // z centres the window on cutTime, which may sit off the cut
            transition.cutTime = (start + end) / 2.0;
            if (audio) {
                transition.pluginId = audioTransitionId(name);
            } else {
                transition.pluginId = videoTransitionId(name);
                if (options.hasTransition && !options.hasTransition(transition.pluginId)) {
                    replacedTransitions.add(name);
                    transition.pluginId = "cross_dissolve";
                }
            }
            row.transitions.push_back(std::move(transition));
            continue;
        }
        // a transition with a clip on one side fades that clip to or from nothing
        ProjectClip* clip = outgoing && left ? left : incoming && right ? right : nullptr;
        if (!clip) {
            ++orphanTransitions;
            continue;
        }
        const bool fadeOut = clip == left;
        const double clipStart = clip->timelineStart;
        const double clipEnd = clip->timelineStart + clip->sourceDuration;
        const double from = std::max(start, clipStart);
        const double to = std::min(end, clipEnd);
        if (to - from <= 1e-6) continue;
        if (audio) {
            ClipFade fade;
            fade.length = to - from;
            fade.shape = audioTransitionId(name) == "audio_constant_power" ? FadeShape::EqualPower : FadeShape::Linear;
            if (fadeOut) {
                clip->fadeOut = fade.length;
                clip->fadeOutShape = fade.shape;
            } else {
                clip->fadeIn = fade.length;
                clip->fadeInShape = fade.shape;
            }
            continue;
        }
        // video: ramp the opacity, unless premiere already animated it
        ClipTransform& transform = clip->transform;
        if (transform.animated(ClipTransform::Opacity)) {
            ++keyedFades;
            continue;
        }
        const double level = transform.values[ClipTransform::Opacity];
        auto& keys = transform.curves[ClipTransform::Opacity].getKeyframes();
        Keyframe first;
        first.time = clip->contentAtTimeline(from);
        first.value = fadeOut ? level : 0.0;
        Keyframe last;
        last.time = clip->contentAtTimeline(to);
        last.value = fadeOut ? 0.0 : level;
        if (first.time > last.time) std::swap(first, last);
        keys = {first, last};
    }
}

void Importer::addLinks(const Node* sequence) {
    const Node* container = tree.find(sequence, "PersistentGroupContainer/LinkContainer/Links");
    for (const Node* pointer : tree.list(container, QLatin1String("Link"))) {
        const Node* link = tree.deref(pointer);
        std::vector<std::pair<int, std::string>> members;
        for (const Node* member : tree.list(tree.find(link, "TrackItemGroup/TrackItems"), QLatin1String("TrackItem"))) {
            const auto found = placed.constFind(tree.key(tree.deref(member)));
            if (found != placed.constEnd()) members.emplace_back(found->track, found->clipId);
        }
        if (members.size() < 2) continue;
        const std::string linkId = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        for (const auto& [trackIndex, clipId] : members) {
            for (ProjectClip& clip : out.tracks[static_cast<size_t>(trackIndex)].clips) {
                if (clip.id == clipId) clip.linkId = linkId;
            }
        }
    }
}

void Importer::addMarkers(const Node* sequence) {
    const Node* markers = tree.follow(sequence, "MarkerOwner/Markers");
    int number = 0;
    for (const Node* entry : tree.list(tree.find(markers, "Markers"), QLatin1String("Marker"))) {
        const Node* object = tree.deref(tree.child(entry, QLatin1String("Second")));
        if (!object) continue;
        TimelineMarker marker;
        marker.id = "marker_" + std::to_string(++number);
        const QString json = tree.text(object, "DVAMarker");
        QString type;
        if (!json.isEmpty()) {
            const QJsonObject data = QJsonDocument::fromJson(json.toUtf8()).object().value(QStringLiteral("DVAMarker")).toObject();
            const auto ticksField = [&data](const char* key) {
                const QJsonValue value = data.value(QLatin1String(key)).toObject().value(QStringLiteral("ticks"));
                return value.isString() ? ticksOf(value.toString()) : static_cast<qint64>(value.toDouble());
            };
            marker.name = data.value(QStringLiteral("mName")).toString().toStdString();
            QString comment = data.value(QStringLiteral("mComment")).toString();
            const QString url = data.value(QStringLiteral("mLocation")).toString();
            if (!url.isEmpty()) comment += (comment.isEmpty() ? QString() : QStringLiteral("\n")) + url;
            marker.comment = comment.toStdString();
            marker.time = seconds(ticksField("mStartTime"));
            marker.duration = std::max(0.0, seconds(ticksField("mDuration")));
            type = data.value(QStringLiteral("mType")).toString();
        } else if (tree.find(object, "Start")) {
            // projects before the json markers
            marker.name = tree.text(object, "Name").toStdString();
            marker.comment = tree.text(object, "Comment").toStdString();
            marker.time = seconds(ticksOf(tree.text(object, "Start")));
            marker.duration = std::max(0.0, seconds(ticksOf(tree.text(object, "Duration"))));
            type = tree.text(object, "Type");
        } else {
            continue;
        }
        marker.color = markerColor(type).toStdString();
        out.markers.push_back(std::move(marker));
    }
    std::stable_sort(out.markers.begin(), out.markers.end(),
        [](const TimelineMarker& a, const TimelineMarker& b) { return a.time < b.time; });
}

void Importer::writeNotes() {
    QStringList& notes = out.notes;
    if (!nested.empty()) {
        notes << QStringLiteral("Nested sequences are not supported yet, so %1 left out: %2. Import those sequences on their own.")
                     .arg(plural(nested.total(), "clip was", "clips were"), nested.summary());
    }
    if (!unsupported.empty()) {
        notes << QStringLiteral("Titles, graphics and multicam clips were left out (%1): %2.")
                     .arg(plural(unsupported.total(), "clip", "clips"), unsupported.summary());
    }
    if (generatorAudio > 0) notes << QStringLiteral("The tone of bars and tone and counting leaders was left out (%1).").arg(plural(generatorAudio, "clip", "clips"));
    if (!effects.empty()) notes << QStringLiteral("Effects Z cannot read from Premiere were left out: %1.").arg(effects.summary());
    if (!replacedTransitions.empty()) {
        notes << QStringLiteral("Transitions Z does not have became Cross Dissolve: %1.").arg(replacedTransitions.summary());
    }
    if (orphanTransitions > 0) notes << QStringLiteral("%1 skipped because no clip touches them.").arg(plural(orphanTransitions, "transition was", "transitions were"));
    if (keyedFades > 0) notes << QStringLiteral("%1 on clips with animated opacity kept the opacity animation instead.").arg(plural(keyedFades, "one-sided transition", "one-sided transitions"));
    if (!blendModes.empty()) notes << QStringLiteral("Blend modes Z does not have were set to Normal: %1.").arg(blendModes.summary());
    if (croppedClips > 0) notes << QStringLiteral("Crop was ignored on %1.").arg(plural(croppedClips, "clip", "clips"));
    if (remappedClips > 0) notes << QStringLiteral("Time remapping was ignored on %1; they play at constant speed.").arg(plural(remappedClips, "clip", "clips"));
    if (clampedSpeeds > 0) notes << QStringLiteral("Speeds outside 5%–2000% were limited on %1.").arg(plural(clampedSpeeds, "clip", "clips"));
    if (channelVolumes > 0) notes << QStringLiteral("Channel volume was ignored on %1.").arg(plural(channelVolumes, "clip", "clips"));
    if (colorMattes > 0) notes << QStringLiteral("Check the colour of %1.").arg(plural(colorMattes, "color matte", "color mattes"));
}

void Importer::run(const Node* sequence) {
    out = Sequence{};
    out.name = tree.text(sequence, "Name");
    readSettings(sequence);

    std::vector<std::pair<const Node*, TimelineTrackType>> video;
    std::vector<std::pair<const Node*, TimelineTrackType>> audio;
    for (const Node* entry : tree.list(tree.find(sequence, "TrackGroups"), QLatin1String("TrackGroup"))) {
        const Node* group = tree.deref(tree.child(entry, QLatin1String("Second")));
        if (!group) continue;
        const bool isVideo = group->tag == QLatin1String("VideoTrackGroup");
        if (!isVideo && group->tag != QLatin1String("AudioTrackGroup")) continue;
        for (const Node* pointer : tree.list(tree.find(group, "TrackGroup/Tracks"), QLatin1String("Track"))) {
            if (const Node* track = tree.deref(pointer)) {
                (isVideo ? video : audio).emplace_back(track, isVideo ? TimelineTrackType::Video : TimelineTrackType::Audio);
            }
        }
    }
    // z keeps V1..Vn then A1..An
    std::vector<std::pair<const Node*, TimelineTrackType>> tracks = video;
    tracks.insert(tracks.end(), audio.begin(), audio.end());
    for (size_t i = 0; i < tracks.size(); ++i) {
        const int number = static_cast<int>(tracks[i].second == TimelineTrackType::Video ? i + 1 : i - video.size() + 1);
        TimelineTrack row = makeTrack(tracks[i].first, tracks[i].second, number);
        row.id = static_cast<int>(i) + 1;
        out.tracks.push_back(std::move(row));
    }
    for (size_t i = 0; i < tracks.size(); ++i) {
        const auto& [track, type] = tracks[i];
        for (const Node* pointer : tree.list(tree.find(track, "ClipTrack/ClipItems/TrackItems"), QLatin1String("TrackItem"))) {
            const Node* item = tree.deref(pointer);
            if (item && tree.find(item, "ClipTrackItem")) addClip(item, type, static_cast<int>(i));
        }
        auto& clips = out.tracks[i].clips;
        std::stable_sort(clips.begin(), clips.end(),
            [](const ProjectClip& a, const ProjectClip& b) { return a.timelineStart < b.timelineStart; });
    }
    for (size_t i = 0; i < tracks.size(); ++i) {
        addTransitions(tracks[i].first, static_cast<int>(i), tracks[i].second == TimelineTrackType::Audio);
    }
    addLinks(sequence);
    addMarkers(sequence);
    writeNotes();
}

} // namespace

struct ProjectFile::Data {
    Tree tree;
    QString folder;
};

ProjectFile::ProjectFile() : d(std::make_unique<Data>()) {}
ProjectFile::~ProjectFile() = default;

bool ProjectFile::open(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Could not open the project: %1").arg(file.errorString());
        return false;
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        if (error) *error = QStringLiteral("Could not read the project: %1").arg(file.errorString());
        return false;
    }
    return read(data, QFileInfo(path).absolutePath(), error);
}

bool ProjectFile::read(const QByteArray& data, const QString& folder, QString* error) {
    auto fresh = std::make_unique<Data>();
    fresh->folder = folder;
    bool ok = false;
    if (data.size() >= 2 && static_cast<uchar>(data[0]) == 0x1f && static_cast<uchar>(data[1]) == 0x8b) {
        QByteArray xml;
        ok = gunzip(data, xml, error) && parse(xml, fresh->tree, error);
    } else if (data.size() > kMaxXmlBytes) {
        if (error) *error = QStringLiteral("The project is too large to read.");
    } else {
        ok = parse(data, fresh->tree, error);
    }
    if (!ok) return false;
    d = std::move(fresh);
    return true;
}

int ProjectFile::version() const {
    return d->tree.version;
}

std::vector<SequenceInfo> ProjectFile::sequences() const {
    const Tree& tree = d->tree;
    std::vector<SequenceInfo> out;
    for (const Node* sequence : tree.topLevel(QLatin1String("Sequence"))) {
        SequenceInfo info;
        info.id = sequence->id;
        info.name = tree.text(sequence, "Name");
        qint64 end = 0;
        for (const Node* entry : tree.list(tree.find(sequence, "TrackGroups"), QLatin1String("TrackGroup"))) {
            const Node* group = tree.deref(tree.child(entry, QLatin1String("Second")));
            if (!group) continue;
            if (group->tag == QLatin1String("VideoTrackGroup")) {
                const qint64 frame = ticksOf(tree.text(group, "TrackGroup/FrameRate"));
                if (frame > 0) info.fps = static_cast<double>(kTicksPerSecond) / static_cast<double>(frame);
                const QStringList rect = tree.text(group, "FrameRect").split(QLatin1Char(','));
                if (rect.size() == 4) {
                    info.width = rect[2].toInt() - rect[0].toInt();
                    info.height = rect[3].toInt() - rect[1].toInt();
                }
            } else if (group->tag != QLatin1String("AudioTrackGroup")) {
                continue;
            }
            for (const Node* pointer : tree.list(tree.find(group, "TrackGroup/Tracks"), QLatin1String("Track"))) {
                const Node* track = tree.deref(pointer);
                for (const Node* itemPointer : tree.list(tree.find(track, "ClipTrack/ClipItems/TrackItems"), QLatin1String("TrackItem"))) {
                    const Node* item = tree.deref(itemPointer);
                    if (!item || !tree.find(item, "ClipTrackItem")) continue;
                    ++info.clips;
                    end = std::max(end, ticksOf(tree.text(item, "ClipTrackItem/TrackItem/End")));
                }
            }
        }
        info.duration = seconds(end);
        out.push_back(std::move(info));
    }
    return out;
}

bool ProjectFile::importSequence(const QString& id, Sequence& out, const ImportOptions& options) const {
    const Tree& tree = d->tree;
    for (const Node* sequence : tree.topLevel(QLatin1String("Sequence"))) {
        if (sequence->id != id) continue;
        Importer(tree, d->folder, options, out).run(sequence);
        return true;
    }
    return false;
}

} // namespace Premiere
