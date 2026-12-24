#include "engine/pluginmanager.h"
#include "project.h"
#include "core/effectmasks.h"
#include "core/keyframejson.h"
#include "core/labels.h"
#include "engine/builtintransitions.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDebug>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>
#include <optional>
#include <limits>
#include <set>

namespace TrackLayout {

int indexOf(const std::vector<TimelineTrack>& tracks, int id) {
    const auto it = std::find_if(tracks.begin(), tracks.end(), [id](const auto& t) { return t.id == id; });
    return it == tracks.end() ? -1 : static_cast<int>(it - tracks.begin());
}

int nextId(const std::vector<TimelineTrack>& tracks) {
    int id = 1;
    for (const auto& track : tracks) {
        if (track.id >= id && track.id < std::numeric_limits<int>::max()) id = track.id + 1;
    }
    if (id == std::numeric_limits<int>::max()) {
        id = 1;
        while (indexOf(tracks, id) >= 0) ++id;
    }
    return id;
}

int videoCount(const std::vector<TimelineTrack>& tracks) {
    return static_cast<int>(std::count_if(tracks.begin(), tracks.end(), [](const auto& t) {
        return t.type == TimelineTrackType::Video;
    }));
}

void group(std::vector<TimelineTrack>& tracks) {
    const auto video = [](const auto& t) { return t.type == TimelineTrackType::Video; };
    if (!std::is_partitioned(tracks.begin(), tracks.end(), video)) {
        std::stable_partition(tracks.begin(), tracks.end(), video);
    }
}

int add(std::vector<TimelineTrack>& tracks, TimelineTrackType type, std::string name) {
    group(tracks);
    const bool audio = type == TimelineTrackType::Audio;
    const int videos = videoCount(tracks);
    const int row = audio ? static_cast<int>(tracks.size()) : videos;
    if (name.empty()) {
        int number = audio ? row - videos : videos;
        do {
            name = (audio ? "Audio " : "Video ") + std::to_string(++number);
        } while (std::any_of(tracks.begin(), tracks.end(), [&](const auto& t) { return t.name == name; }));
    }
    TimelineTrack track;
    track.id = nextId(tracks);
    track.name = std::move(name);
    track.type = type;
    tracks.insert(tracks.begin() + row, std::move(track));
    return row;
}

} // namespace TrackLayout

namespace {

QString fadeShapeName(FadeShape shape) {
    return shape == FadeShape::EqualPower ? QStringLiteral("equalPower") : QStringLiteral("linear");
}

FadeShape fadeShapeFromName(const QString& name) {
    return name == QLatin1String("equalPower") ? FadeShape::EqualPower : FadeShape::Linear;
}

// speed is stored only when it differs from normal forward 1x playback
QJsonObject speedToJson(const ClipSpeed& speed) {
    QJsonObject obj;
    obj["rate"] = speed.speed;
    if (speed.reverse) obj["reverse"] = true;
    if (speed.hold) obj["hold"] = true;
    QJsonArray points;
    for (const SpeedPoint& point : speed.points) {
        points.append(QJsonObject{{"t", point.sourceTime}, {"speed", point.speed}});
    }
    if (!points.isEmpty()) obj["points"] = points;
    return obj;
}

ClipSpeed speedFromJson(const QJsonObject& obj) {
    ClipSpeed speed;
    speed.speed = obj.value("rate").toDouble(1.0);
    speed.reverse = obj.value("reverse").toBool(false);
    speed.hold = obj.value("hold").toBool(false);
    for (const QJsonValue& value : obj.value("points").toArray()) {
        const QJsonObject point = value.toObject();
        speed.points.push_back({point.value("t").toDouble(), point.value("speed").toDouble(1.0)});
    }
    return ClipTime::sanitized(speed);
}

QJsonArray gainKeysToJson(const std::vector<GainKey>& keys) {
    QJsonArray array;
    for (const GainKey& key : keys) {
        QJsonObject obj{{"t", key.sourceTime}, {"db", key.gainDb}};
        if (key.smooth) obj["smooth"] = true;
        array.append(obj);
    }
    return array;
}

std::vector<GainKey> gainKeysFromJson(const QJsonArray& array) {
    std::vector<GainKey> keys;
    for (const QJsonValue& value : array) {
        const QJsonObject obj = value.toObject();
        if (!obj.contains("t")) continue;
        keys.push_back({obj.value("t").toDouble(), ClipGain::clampDb(obj.value("db").toDouble()), obj.value("smooth").toBool(false)});
    }
    ClipGain::sortKeys(keys);
    return keys;
}

std::vector<MaskPoint> pointsFromJson(const QJsonArray& array) {
    std::vector<MaskPoint> points;
    points.reserve(static_cast<size_t>(array.size()));
    for (const QJsonValue& value : array) {
        const QJsonObject pObj = value.toObject();
        MaskPoint pt;
        pt.x = static_cast<float>(pObj.value("x").toDouble(0.5));
        pt.y = static_cast<float>(pObj.value("y").toDouble(0.5));
        pt.inHandleX = static_cast<float>(pObj.value("inHandleX").toDouble(0.0));
        pt.inHandleY = static_cast<float>(pObj.value("inHandleY").toDouble(0.0));
        pt.outHandleX = static_cast<float>(pObj.value("outHandleX").toDouble(0.0));
        pt.outHandleY = static_cast<float>(pObj.value("outHandleY").toDouble(0.0));
        points.push_back(pt);
    }
    return points;
}

QJsonArray pointsToJson(const std::vector<MaskPoint>& points) {
    QJsonArray array;
    for (const auto& pt : points) {
        QJsonObject pObj;
        pObj["x"] = pt.x;
        pObj["y"] = pt.y;
        pObj["inHandleX"] = pt.inHandleX;
        pObj["inHandleY"] = pt.inHandleY;
        pObj["outHandleX"] = pt.outHandleX;
        pObj["outHandleY"] = pt.outHandleY;
        array.append(pObj);
    }
    return array;
}

std::vector<ShaderParameter> readParameters(const QJsonArray& array, const std::string& pluginId) {
    const auto* plugin = PluginManager::instance().findPlugin(pluginId);
    if (array.isEmpty() && plugin) return plugin->parameters;

    std::vector<ShaderParameter> parameters;
    parameters.reserve(array.size());
    for (const auto& item : array) {
        const auto data = item.toObject();
        auto& parameter = parameters.emplace_back();
        parameter.name = data.value("name").toString().toStdString();
        parameter.label = data.value("label").toString().toStdString();
        parameter.minVal = data.value("min").toDouble();
        parameter.maxVal = data.value("max").toDouble();
        if (parameter.maxVal < parameter.minVal) std::swap(parameter.minVal, parameter.maxVal);
        parameter.defaultVal = data.value("default").toDouble();
        parameter.currentVal = data.value("value").toDouble(parameter.defaultVal);
        parameter.isBool = data.value("isBool").toBool();
        parameter.curve = AnimationCurve(parameter.defaultVal);
        for (const auto& key : data.value("keyframes").toArray()) {
            KeyframeJson::read(parameter.curve, key.toObject());
        }
    }
    // preserve edits and unavailable plug-ins; newer versions may add controls
    if (plugin) {
        for (const auto& definition : plugin->parameters) {
            const auto saved = std::find_if(parameters.begin(), parameters.end(), [&](const auto& parameter) {
                return parameter.name == definition.name;
            });
            if (saved == parameters.end()) parameters.push_back(definition);
            else saved->isBool = definition.isBool;
        }
    }
    return parameters;
}

QJsonArray writeParameters(const std::vector<ShaderParameter>& parameters) {
    QJsonArray array;
    for (const auto& param : parameters) {
        QJsonArray keys;
        for (const auto& key : param.curve.getKeyframes()) keys.append(KeyframeJson::write(key));
        array.append(QJsonObject{
            {"name", QString::fromStdString(param.name)}, {"label", QString::fromStdString(param.label)},
            {"min", param.minVal}, {"max", param.maxVal}, {"default", param.defaultVal},
            {"value", param.currentVal}, {"isBool", param.isBool}, {"keyframes", keys}
        });
    }
    return array;
}

AppliedEffect effectFromJson(const QJsonObject& effectObj, const std::string& fallbackInstanceId) {
    AppliedEffect effect;
    effect.instanceId = effectObj.value("instanceId").toString().toStdString();
    if (effect.instanceId.empty()) {
        effect.instanceId = fallbackInstanceId;
    }
    effect.pluginId = effectObj.value("pluginId").toString().toStdString();
    effect.startOffset = std::max(0.0, effectObj.value("startOffset").toDouble(0.0));
    const auto beforeIn = effectObj.value("startBeforeIn");
    if (effect.startOffset == 0.0 && beforeIn.isDouble() && beforeIn.toDouble() >= 0.0) {
        effect.startBeforeIn = beforeIn.toDouble();
    }
    effect.resource = effectObj.value("file").toString().toStdString();

    if (effect.pluginId == "xor") effect.pluginId = "xor_gate";
    if (effect.pluginId == "feedback") effect.pluginId = "temporal_echo";
    effect.parameters = readParameters(effectObj.value("parameters").toArray(), effect.pluginId);
    effect.enabled = effectObj.value("enabled").toBool(true);
    effect.name = effectObj.value("name").toString().toStdString();
    for (const QJsonValue& value : effectObj.value("masks").toArray()) {
        const QJsonObject refObj = value.toObject();
        const std::string maskId = refObj.value("id").toString().toStdString();
        if (!maskId.empty()) EffectMasks::setRef(effect, maskId, true, refObj.value("outside").toBool(false));
    }
    return effect;
}

// `legacyTargets` receives the effect targets of a mask saved before effects
// referenced masks; null when the mask has none (a newer file)
ClipMask maskFromJson(const QJsonObject& mObj, std::optional<std::vector<std::string>>* legacyTargets = nullptr) {
                ClipMask mask;
                mask.id = mObj.value("id").toString().toStdString();
                mask.name = mObj.value("name").toString("Mask").toStdString();
                mask.color = Labels::normalized(mObj.value("color").toString().toStdString());
                // unknown values (corrupt or newer files) fall back to safe defaults
                // instead of producing out-of-range enums
                const int shapeValue = mObj.value("shapeType").toInt(0);
                mask.shapeType = shapeValue >= 0 && shapeValue <= static_cast<int>(MaskShapeType::Bezier)
                    ? static_cast<MaskShapeType>(shapeValue) : MaskShapeType::Polygon;
                const int modeValue = mObj.value("mode").toInt(0);
                mask.mode = modeValue >= 0 && modeValue <= static_cast<int>(MaskMode::Difference)
                    ? static_cast<MaskMode>(modeValue) : MaskMode::Add;
                mask.enabled = mObj.value("enabled").toBool(true);
                mask.inverted = mObj.value("inverted").toBool(false);
                mask.closed = mObj.value("closed").toBool(true);
                mask.posX = mObj.value("posX").toDouble(0.5);
                mask.posY = mObj.value("posY").toDouble(0.5);
                mask.scaleX = mObj.value("scaleX").toDouble(1.0);
                mask.scaleY = mObj.value("scaleY").toDouble(1.0);
                mask.rotation = mObj.value("rotation").toDouble(0.0);
                mask.feather = mObj.value("feather").toDouble(6.0);
                mask.opacity = mObj.value("opacity").toDouble(1.0);
                mask.expansion = mObj.value("expansion").toDouble(0.0);
                mask.maskSourceClip = mObj.value("maskSourceClip").toBool(false);
                mask.excludeRegion = mObj.value("excludeRegion").toBool(false);

                auto deserializeCurve = [](AnimationCurve& curve, const QJsonArray& arr) {
                    for (int k = 0; k < arr.size(); ++k) {
                        KeyframeJson::read(curve, arr[k].toObject());
                    }
                };

                deserializeCurve(mask.posXCurve, mObj.value("posXCurve").toArray());
                deserializeCurve(mask.posYCurve, mObj.value("posYCurve").toArray());
                deserializeCurve(mask.scaleXCurve, mObj.value("scaleXCurve").toArray());
                deserializeCurve(mask.scaleYCurve, mObj.value("scaleYCurve").toArray());
                deserializeCurve(mask.rotationCurve, mObj.value("rotationCurve").toArray());
                deserializeCurve(mask.featherCurve, mObj.value("featherCurve").toArray());
                deserializeCurve(mask.opacityCurve, mObj.value("opacityCurve").toArray());
                deserializeCurve(mask.expansionCurve, mObj.value("expansionCurve").toArray());

                mask.points = pointsFromJson(mObj.value("points").toArray());
                const QJsonArray pathKeysArr = mObj.value("pathKeyframes").toArray();
                for (const QJsonValue& keyValue : pathKeysArr) {
                    const QJsonObject keyObj = keyValue.toObject();
                    std::vector<MaskPoint> keyPoints = pointsFromJson(keyObj.value("points").toArray());
                    // an explicitly empty path is a visibility key (subject lost)
                    if (!keyObj.value("points").isArray()) continue;
                    const int keyMode = std::clamp(keyObj.value("mode").toInt(0), 0, static_cast<int>(InterpolationMode::AutoBezier));
                    MaskPath::setKeyframe(mask.pathKeyframes, keyObj.value("time").toDouble(),
                        keyPoints, static_cast<InterpolationMode>(keyMode));
                }

                if (legacyTargets) {
                    legacyTargets->reset();
                    if (mObj.contains("targetEffectIds")) {
                        std::vector<std::string> targets;
                        for (const QJsonValue& target : mObj.value("targetEffectIds").toArray()) {
                            targets.push_back(target.toString().toStdString());
                        }
                        *legacyTargets = std::move(targets);
                    }
                }

    return mask;
}

// loads a clip's or layer's masks. masks from files saved before effects
// referenced masks carry their targets; those become effect references
std::vector<ClipMask> masksFromJson(const QJsonArray& array, std::vector<AppliedEffect>& effects) {
    std::vector<ClipMask> masks;
    for (const QJsonValue& value : array) {
        std::optional<std::vector<std::string>> legacyTargets;
        masks.push_back(maskFromJson(value.toObject(), &legacyTargets));
        if (legacyTargets) EffectMasks::migrateLegacyTargets(effects, masks.back(), *legacyTargets);
    }
    return masks;
}

QJsonObject effectToJson(const AppliedEffect& effect) {
    QJsonObject effectObj;
    effectObj["instanceId"] = QString::fromStdString(effect.instanceId);
    effectObj["pluginId"] = QString::fromStdString(effect.pluginId);
    effectObj["startOffset"] = effect.startOffset;
    if (effect.startBeforeIn) effectObj["startBeforeIn"] = *effect.startBeforeIn;

    effectObj["parameters"] = writeParameters(effect.parameters);
    if (!effect.enabled) effectObj["enabled"] = false;
    if (!effect.name.empty()) effectObj["name"] = QString::fromStdString(effect.name);
    if (!effect.resource.empty()) effectObj["file"] = QString::fromStdString(effect.resource);
    if (!effect.maskRefs.empty()) {
        QJsonArray refs;
        for (const EffectMaskRef& ref : effect.maskRefs) {
            QJsonObject refObj{{"id", QString::fromStdString(ref.maskId)}};
            if (ref.outside) refObj["outside"] = true;
            refs.append(refObj);
        }
        effectObj["masks"] = refs;
    }
    return effectObj;
}

QJsonObject maskToJson(const ClipMask& mask) {
                QJsonObject mObj;
                mObj["id"] = QString::fromStdString(mask.id);
                mObj["name"] = QString::fromStdString(mask.name);
                if (!mask.color.empty()) mObj["color"] = QString::fromStdString(mask.color);
                mObj["shapeType"] = static_cast<int>(mask.shapeType);
                mObj["mode"] = static_cast<int>(mask.mode);
                mObj["enabled"] = mask.enabled;
                mObj["inverted"] = mask.inverted;
                mObj["closed"] = mask.closed;
                mObj["posX"] = mask.posX;
                mObj["posY"] = mask.posY;
                mObj["scaleX"] = mask.scaleX;
                mObj["scaleY"] = mask.scaleY;
                mObj["rotation"] = mask.rotation;
                mObj["feather"] = mask.feather;
                mObj["opacity"] = mask.opacity;
                mObj["expansion"] = mask.expansion;
                mObj["maskSourceClip"] = mask.maskSourceClip;
                if (mask.excludeRegion) mObj["excludeRegion"] = true;

                auto serializeCurve = [](const AnimationCurve& curve) {
                    QJsonArray arr;
                    for (const auto& kf : curve.getKeyframes()) {
                        arr.append(KeyframeJson::write(kf));
                    }
                    return arr;
                };

                mObj["posXCurve"] = serializeCurve(mask.posXCurve);
                mObj["posYCurve"] = serializeCurve(mask.posYCurve);
                mObj["scaleXCurve"] = serializeCurve(mask.scaleXCurve);
                mObj["scaleYCurve"] = serializeCurve(mask.scaleYCurve);
                mObj["rotationCurve"] = serializeCurve(mask.rotationCurve);
                mObj["featherCurve"] = serializeCurve(mask.featherCurve);
                mObj["opacityCurve"] = serializeCurve(mask.opacityCurve);
                mObj["expansionCurve"] = serializeCurve(mask.expansionCurve);

                mObj["points"] = pointsToJson(mask.points);
                if (!mask.pathKeyframes.empty()) {
                    QJsonArray pathKeysArr;
                    for (const auto& key : mask.pathKeyframes) {
                        QJsonObject keyObj;
                        keyObj["time"] = key.time;
                        keyObj["mode"] = static_cast<int>(key.mode);
                        keyObj["points"] = pointsToJson(key.points);
                        pathKeysArr.append(keyObj);
                    }
                    mObj["pathKeyframes"] = pathKeysArr;
                }

    return mObj;
}

} // namespace

QJsonObject EffectPreset::toJson() const {
    QJsonArray stack, shapes;
    std::set<std::string> used;
    for (const auto& effect : effects) {
        stack.append(effectToJson(effect));
        for (const auto& ref : effect.maskRefs) used.insert(ref.maskId);
    }
    for (const auto& mask : masks) {
        if (used.contains(mask.id)) shapes.append(maskToJson(mask));
    }
    return {{"type", "Z.EffectStack"}, {"version", 1}, {"scope", layer ? "layer" : "clip"},
            {"origin", origin}, {"effects", stack}, {"masks", shapes}};
}

QString EffectPreset::read(const QJsonObject& object, EffectPreset& preset) {
    const auto scope = object.value("scope").toString();
    if (object.value("type").toString() != "Z.EffectStack" || object.value("version").toInt() != 1 ||
        (scope != "clip" && scope != "layer") || !object.value("origin").isDouble() ||
        object.value("effects").toArray().isEmpty() || !object.value("masks").isArray()) {
        return "Not a supported Z effect preset.";
    }
    EffectPreset parsed;
    parsed.layer = scope == "layer";
    parsed.origin = object.value("origin").toDouble();
    std::set<std::string> maskIds, instanceIds, used;
    for (const auto& shape : object.value("masks").toArray()) {
        auto mask = maskFromJson(shape.toObject());
        if (mask.id.empty() || mask.id == EffectMasks::kTrackedSubjects || !maskIds.insert(mask.id).second || mask.maskSourceClip) {
            return "Only manual effect masks can travel with a preset.";
        }
        parsed.masks.push_back(std::move(mask));
    }
    for (const auto& entry : object.value("effects").toArray()) {
        const auto data = entry.toObject();
        if (!data.value("parameters").isArray() || (data.contains("masks") && !data.value("masks").isArray())) {
            return "Missing preset parameters or malformed masks.";
        }
        auto effect = effectFromJson(data, {});
        if (effect.pluginId.empty() || effect.instanceId.empty() || !instanceIds.insert(effect.instanceId).second ||
            effect.maskRefs.size() != size_t(data.value("masks").toArray().size())) {
            return "Invalid effect or duplicate ID in preset.";
        }
        for (const auto& ref : effect.maskRefs) {
            if (ref.maskId == EffectMasks::kTrackedSubjects) return "Subject scans belong to their footage. Remove tracked targets first.";
            if (!maskIds.contains(ref.maskId)) return "A mask used by the preset is missing.";
            used.insert(ref.maskId);
        }
        parsed.effects.push_back(std::move(effect));
    }
    if (used != maskIds) return "Unexpected mask in effect preset.";
    preset = std::move(parsed);
    return {};
}

void AppliedEffect::rebaseStart(double shift) {
    if (startOffset == 0.0 && !startBeforeIn) return;
    const double offset = (startBeforeIn ? -*startBeforeIn : startOffset) - shift;
    startOffset = std::max(0.0, offset);
    if (offset <= 0.0) startBeforeIn = -offset;
    else startBeforeIn.reset();
}

void ProjectClip::pinGeneratorTiming() {
    if (generator.empty() || generatorSpan > 0.0) return;
    generatorOrigin = sourceStart;
    generatorSpan = sourceSpan();
}

ProjectClip::GeneratorTime ProjectClip::generatorTimeAt(double timelineTime) const {
    const auto map = timeMap();
    const double source = map.sourceAt(std::clamp(timelineTime - timelineStart, 0.0, map.duration()));
    if (generatorSpan > 0.0) return {std::max(0.0, source - generatorOrigin), generatorSpan};
    return {std::max(0.0, source - sourceStart), map.sourceSpan()};
}

void retimeClipContent(ProjectClip& clip, double shift, InPointEdit edit) {
    if (std::abs(shift) < 1e-12) return;
    const bool split = edit == InPointEdit::Split;
    for (auto& mask : clip.masks) {
        for (AnimationCurve* curve : { &mask.posXCurve, &mask.posYCurve, &mask.scaleXCurve, &mask.scaleYCurve,
                 &mask.rotationCurve, &mask.featherCurve, &mask.opacityCurve, &mask.expansionCurve }) {
            if (split) {
                MaskPath::retime(*curve, shift);
            } else {
                for (auto& key : curve->getKeyframes()) key.time -= shift;
            }
        }
        if (split) {
            MaskPath::retime(mask.pathKeyframes, mask.points, shift);
        } else {
            for (auto& key : mask.pathKeyframes) key.time -= shift;
        }
    }
    if (split) {
        for (auto& curve : clip.transform.curves) MaskPath::retime(curve, shift);
    } else {
        clip.transform.shiftKeys(-shift);
    }
    for (auto& effect : clip.effects) effect.rebaseStart(shift);
}

namespace {
bool isProjectDocument(const QJsonObject& root) {
    const auto rows = root.value("tracks");
    const bool legacyGraph = rows.isUndefined() && root.value("nodes").isArray() && root.value("connections").isArray();
    if (!rows.isArray() && !legacyGraph) return false;
    for (const auto& row : rows.toArray()) {
        if (!row.isObject()) return false;
        const auto clips = row.toObject().value("clips");
        if (!clips.isUndefined() && !clips.isArray()) return false;
        for (const auto& clip : clips.toArray()) if (!clip.isObject()) return false;
    }
    return true;
}

bool preservePreviousSave(const QString& path, QString* error) {
    const auto fail = [error](const QString& reason) {
        if (error) *error = reason;
        return false;
    };
    QFile previous(path);
    if (!previous.exists()) return true;
    if (!previous.open(QIODevice::ReadOnly)) return fail(previous.errorString());
    const QByteArray data = previous.readAll();
    if (previous.error() != QFileDevice::NoError) return fail(previous.errorString());
    previous.close();
    if (!isProjectDocument(QJsonDocument::fromJson(data).object())) {
        return fail("The destination is not a readable Z project. Save under a different name to keep both files.");
    }
    const QString backupPath = path + ".bak";
    const QFileInfo destination(backupPath);
    if (destination.isSymLink() || (destination.exists() && !destination.isFile())) {
        return fail("The backup location is not a regular file. Choose a different project name.");
    }
    if (destination.exists()) {
        QFile existing(backupPath);
        if (!existing.open(QIODevice::ReadOnly) || !isProjectDocument(QJsonDocument::fromJson(existing.readAll()).object()) ||
            existing.error() != QFileDevice::NoError) {
            return fail("The backup name is already in use by an unreadable or unrelated file. "
                        "Use Save As to keep both files.");
        }
    }
    // never remove the last backup to make room for a replacement
    QSaveFile backup(backupPath);
    if (!backup.open(QIODevice::WriteOnly) || backup.write(data) != data.size() || !backup.commit()) {
        return fail(QString("Could not update the project backup: %1").arg(backup.errorString()));
    }
    return true;
}
} // namespace

bool Project::load(const std::string& filePath) {
    QFile file(QString::fromStdString(filePath));
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }

    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) {
        return false;
    }

    const auto root = doc.object();
    if (!isProjectDocument(root)) return false;
    fromJson(root);
    return true;
}

void Project::fromJson(const QJsonObject& root) {
    clear();
    setMasterVolume(root.value("masterVolume").toDouble(1.0));
    masterEffects = AudioEffects::fromJson(root.value("masterAudioEffects").toArray());
    {
        const QJsonObject seq = root.value("sequence").toObject();
        sequenceSettings.width = std::clamp(seq.value("width").toInt(0), 0, 16384);
        sequenceSettings.height = std::clamp(seq.value("height").toInt(0), 0, 16384);
        if (sequenceSettings.width <= 0 || sequenceSettings.height <= 0) sequenceSettings.width = sequenceSettings.height = 0;
        const double fps = seq.value("fps").toDouble(0.0);
        sequenceSettings.fps = std::isfinite(fps) && fps > 0.0 && fps <= 1000.0 ? fps : 0.0;
    }

    QJsonArray tracksArray = root.value("tracks").toArray();
    for (int i = 0; i < tracksArray.size(); ++i) {
        QJsonObject trackObj = tracksArray[i].toObject();
        TimelineTrack track;
        track.id = trackObj.value("id").toInt();
        track.name = trackObj.value("name").toString().toStdString();
        track.color = Labels::normalized(trackObj.value("color").toString().toStdString());
        track.type = trackObj.value("type").toString().compare("audio", Qt::CaseInsensitive) == 0
            ? TimelineTrackType::Audio : TimelineTrackType::Video;
        track.hidden = trackObj.value("hidden").toBool(false);
        track.locked = trackObj.value("locked").toBool(false);
        track.syncLocked = trackObj.value("syncLocked").toBool(true);
        track.targeted = trackObj.value("targeted").toBool();
        track.collapsed = trackObj.value("collapsed").toBool();
        track.opacity = std::clamp(trackObj.value("trackOpacity").toDouble(1.0), 0.0, 1.0);
        track.blend = Blend::fromKey(trackObj.value("trackBlend").toString());
        track.muted = trackObj.value("muted").toBool(false);
        track.solo = trackObj.value("solo").toBool(false);
        track.volume = std::clamp(trackObj.value("volume").toDouble(1.0), 0.0, 4.0);
        {
            const double pan = trackObj.value("pan").toDouble(0.0);
            track.pan = std::isfinite(pan) ? std::clamp(pan, -1.0, 1.0) : 0.0;
        }
        track.height = std::clamp(trackObj.value("height").toInt(0), 0, 400);
        track.audioEffects = AudioEffects::fromJson(trackObj.value("audioEffects").toArray());
        const QJsonArray layerEffectsArray = trackObj.value("layerEffects").toArray();
        for (int e = 0; e < layerEffectsArray.size(); ++e) {
            track.layerEffects.push_back(effectFromJson(layerEffectsArray[e].toObject(),
                "layer_" + std::to_string(track.id) + "_effect_" + std::to_string(e)));
        }
        track.layerMasks = masksFromJson(trackObj.value("layerMasks").toArray(), track.layerEffects);

        QJsonArray clipsArray = trackObj.value("clips").toArray();
        for (int j = 0; j < clipsArray.size(); ++j) {
            QJsonObject clipObj = clipsArray[j].toObject();
            ProjectClip clip;
            clip.id = clipObj.value("id").toString().toStdString();
            clip.mediaId = clipObj.value("mediaId").toString(QString::fromStdString(clip.id)).toStdString();
            clip.linkId = clipObj.value("linkId").toString().toStdString();
            clip.groupId = clipObj.value("groupId").toString().toStdString();
            clip.name = clipObj.value("name").toString(clipObj.value("id").toString()).toStdString();
            clip.label = Labels::normalized(clipObj.value("label").toString().toStdString());
            clip.enabled = clipObj.value("enabled").toBool(true);
            clip.premultipliedAlpha = clipObj.value("premultipliedAlpha").toBool();
            clip.generator = clipObj.value("generator").toString().toStdString();
            clip.generatorSettings = clipObj.value("generatorSettings").toObject();
            if (!clip.generator.empty()) {
                clip.generatorOrigin = clipObj.value("generatorOrigin").toDouble();
                clip.generatorSpan = std::max(0.0, clipObj.value("generatorSpan").toDouble());
            }
            clip.filePath = clipObj.value("filePath").toString().toStdString();
            clip.datamoshProxyPath = clipObj.value("datamoshProxyPath").toString().toStdString();
            clip.sourceStart = clipObj.value("sourceStart").toDouble();
            clip.sourceDuration = clipObj.value("sourceDuration").toDouble();
            clip.detectionScan = clipObj.value("detectionScan").toObject();
            clip.timelineStart = clipObj.value("timelineStart").toDouble();
            clip.volume = std::clamp(clipObj.value("volume").toDouble(1.0), 0.0, 4.0);
            clip.fadeIn = std::max(0.0, clipObj.value("fadeIn").toDouble(0.0));
            clip.fadeOut = std::max(0.0, clipObj.value("fadeOut").toDouble(0.0));
            clip.fadeInShape = fadeShapeFromName(clipObj.value("fadeInShape").toString());
            clip.fadeOutShape = fadeShapeFromName(clipObj.value("fadeOutShape").toString());
            clip.fadeInOutside = std::max(0.0, clipObj.value("fadeInOutside").toDouble(0.0));
            clip.fadeOutOutside = std::max(0.0, clipObj.value("fadeOutOutside").toDouble(0.0));
            clip.gainKeys = gainKeysFromJson(clipObj.value("gainKeys").toArray());
            if (clipObj.contains("speed")) clip.speed = speedFromJson(clipObj.value("speed").toObject());
            clip.preservePitch = clipObj.value("preservePitch").toBool(false);
            {
                const QString channels = clipObj.value("audioChannels").toString();
                clip.audioChannels = channels == "left" ? AudioChannelMode::LeftToBoth
                                   : channels == "right" ? AudioChannelMode::RightToBoth
                                   : channels == "swap" ? AudioChannelMode::Swap
                                   : channels == "mono" ? AudioChannelMode::Mono : AudioChannelMode::Stereo;
                const double clipPan = clipObj.value("pan").toDouble(0.0);
                clip.pan = std::isfinite(clipPan) ? std::clamp(clipPan, -1.0, 1.0) : 0.0;
            }
            if (clipObj.contains("transform")) clip.transform = ClipTransform::fromJson(clipObj.value("transform").toObject());
            clip.useClipEffects = clipObj.value("useClipEffects").toBool(false);

            QJsonArray clipEffectsArray = clipObj.value("effects").toArray();
            for (int e = 0; e < clipEffectsArray.size(); ++e) {
                clip.effects.push_back(effectFromJson(clipEffectsArray[e].toObject(), clip.id + "_effect_" + std::to_string(e)));
            }
            if (!clip.effects.empty()) {
                clip.useClipEffects = true;
            }

            clip.masks = masksFromJson(clipObj.value("masks").toArray(), clip.effects);
            // before effects referenced it, a clip's tracked-subject mask
            // limited all of its effects whenever it was on
            if (!root.contains("maskReferences") &&
                clip.detectionScan.value("effectMask").toObject().value("enabled").toBool(false)) {
                for (auto& effect : clip.effects) EffectMasks::setRef(effect, EffectMasks::kTrackedSubjects, true, false);
            }

            track.clips.push_back(clip);
        }

        const auto effectsArray = trackObj.value("effects").toArray();
        for (int j = 0; j < effectsArray.size(); ++j) {
            track.effects.push_back(effectFromJson(effectsArray[j].toObject(),
                "track_" + std::to_string(track.id) + "_effect_" + std::to_string(j)));
        }

        QJsonArray transitionsArray = trackObj.value("transitions").toArray();
        for (int j = 0; j < transitionsArray.size(); ++j) {
            QJsonObject transObj = transitionsArray[j].toObject();
            ProjectTransition transition;
            transition.id = transObj.value("id").toString().toStdString();
            transition.pluginId = transObj.value("pluginId").toString().toStdString();
            transition.leftClipId = transObj.value("leftClipId").toString().toStdString();
            transition.rightClipId = transObj.value("rightClipId").toString().toStdString();
            transition.duration = transObj.value("duration").toDouble(1.0);
            transition.cutTime = transObj.value("cutTime").toDouble(0.0);
            transition.alignment = transObj.value("alignment").toString("center").toStdString();
            const bool migratedDatamosh = BuiltinTransitions::isRetiredPluginId(transition.pluginId);
            if (migratedDatamosh) transition.pluginId = "datamosh_melt";

            const auto parameters = migratedDatamosh ? QJsonArray{} : transObj.value("parameters").toArray();
            transition.parameters = readParameters(parameters, transition.pluginId);
            track.transitions.push_back(std::move(transition));
        }

        tracks.push_back(std::move(track));
    }
    // older projects interleaved A/V pairs and could reuse an id after deleting a track
    std::set<int> trackIds;
    for (auto& track : tracks) {
        if (!trackIds.insert(track.id).second) {
            track.id = TrackLayout::nextId(tracks);
            trackIds.insert(track.id);
        }
    }
    TrackLayout::group(tracks);

    QJsonArray nodesArray = root.value("nodes").toArray();
    for (int i = 0; i < nodesArray.size(); ++i) {
        QJsonObject nodeObj = nodesArray[i].toObject();
        PatchNode node;
        node.id = nodeObj.value("id").toString().toStdString();
        node.type = nodeObj.value("type").toString().toStdString();
        node.posX = nodeObj.value("posX").toDouble();
        node.posY = nodeObj.value("posY").toDouble();
        nodes.push_back(node);
    }

    QJsonArray connArray = root.value("connections").toArray();
    for (int i = 0; i < connArray.size(); ++i) {
        QJsonObject connObj = connArray[i].toObject();
        PatchConnection conn;
        conn.fromNodeId = connObj.value("fromNodeId").toString().toStdString();
        conn.fromPinIdx = connObj.value("fromPinIdx").toInt();
        conn.toNodeId = connObj.value("toNodeId").toString().toStdString();
        conn.toPinIdx = connObj.value("toPinIdx").toInt();
        connections.push_back(conn);
    }

    QJsonArray modArray = root.value("modulations").toArray();
    for (int i = 0; i < modArray.size(); ++i) {
        QJsonObject modObj = modArray[i].toObject();
        ModulationBinding binding;
        binding.targetEffectIdx = modObj.value("targetEffectIdx").toString().toStdString();
        binding.targetParamName = modObj.value("targetParamName").toString().toStdString();
        binding.sourceName = modObj.value("sourceName").toString().toStdString();
        binding.scale = modObj.value("scale").toDouble(1.0);
        modulations.push_back(binding);
    }

    int markerNumber = 0;
    for (const QJsonValue& value : root.value("markers").toArray()) {
        const QJsonObject markerObj = value.toObject();
        TimelineMarker marker;
        marker.id = markerObj.value("id").toString().toStdString();
        if (marker.id.empty()) marker.id = "marker_" + std::to_string(++markerNumber);
        marker.time = std::max(0.0, markerObj.value("time").toDouble());
        marker.duration = std::max(0.0, markerObj.value("duration").toDouble());
        marker.name = markerObj.value("name").toString().toStdString();
        marker.comment = markerObj.value("comment").toString().toStdString();
        marker.color = Labels::normalized(markerObj.value("color").toString().toStdString());
        markers.push_back(std::move(marker));
    }
    sortMarkers();

    for (const QJsonValue& value : root.value("media").toArray()) {
        const QJsonObject obj = value.toObject();
        MediaItem item;
        item.id = obj.value("id").toString().toStdString();
        if (item.id.empty() || findMedia(item.id)) continue;
        item.name = obj.value("name").toString(QString::fromStdString(item.id)).toStdString();
        item.filePath = obj.value("file").toString().toStdString();
        item.datamoshProxyPath = obj.value("datamoshProxy").toString().toStdString();
        const auto finite = [](double v, double fallback) { return std::isfinite(v) ? v : fallback; };
        item.duration = std::max(0.0, finite(obj.value("duration").toDouble(0.0), 0.0));
        item.fps = std::max(0.0, finite(obj.value("fps").toDouble(0.0), 0.0));
        item.width = std::max(0, obj.value("width").toInt(0));
        item.height = std::max(0, obj.value("height").toInt(0));
        item.hasVideo = obj.value("video").toBool(true);
        item.hasAudio = obj.value("audio").toBool(false);
        item.still = obj.value("still").toBool(false);
        item.markIn = finite(obj.value("in").toDouble(-1.0), -1.0);
        item.markOut = finite(obj.value("out").toDouble(-1.0), -1.0);
        if (item.markIn < 0.0) item.markIn = -1.0;
        if (item.markOut < 0.0 || (item.markIn >= 0.0 && item.markOut <= item.markIn)) item.markOut = -1.0;
        item.label = Labels::normalized(obj.value("label").toString().toStdString());
        mediaItems.push_back(std::move(item));
    }
    addMissingMediaFromClips();
}

MediaItem* Project::findMedia(const std::string& id) {
    for (auto& item : mediaItems) {
        if (item.id == id) return &item;
    }
    return nullptr;
}

const MediaItem* Project::findMedia(const std::string& id) const {
    for (const auto& item : mediaItems) {
        if (item.id == id) return &item;
    }
    return nullptr;
}

int Project::addMissingMediaFromClips() {
    int added = 0;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (!clip.generator.empty() || clip.filePath.empty()) continue;
            const std::string id = clip.mediaId.empty() ? clip.id : clip.mediaId;
            if (findMedia(id)) continue;
            MediaItem item;
            item.id = id;
            item.name = id;
            item.filePath = clip.filePath;
            item.datamoshProxyPath = clip.datamoshProxyPath;
            item.hasAudio = track.type == TimelineTrackType::Audio;
            mediaItems.push_back(std::move(item));
            ++added;
        }
    }
    // a file used on both a video and an audio track has both streams
    for (auto& item : mediaItems) {
        for (const auto& track : tracks) {
            if (track.type != TimelineTrackType::Audio) continue;
            for (const auto& clip : track.clips) {
                if ((clip.mediaId.empty() ? clip.id : clip.mediaId) == item.id) item.hasAudio = true;
            }
        }
    }
    return added;
}

bool Project::save(const std::string& filePath, QString* error, bool keepBackup) {
    QSaveFile file(QString::fromStdString(filePath));
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }

    const QByteArray data = QJsonDocument(toJson()).toJson();
    if (file.write(data) != data.size()) {
        if (error) *error = file.errorString();
        file.cancelWriting();
        return false;
    }
    if (keepBackup && !preservePreviousSave(QString::fromStdString(filePath), error)) {
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

QJsonObject Project::toJson() const {
    QJsonObject root;
    // effects reference their masks and the tracked-subject mask (see
    // EffectMasks); files without this key predate that
    root["maskReferences"] = 1;

    QJsonArray tracksArray;
    for (const auto& track : tracks) {
        QJsonObject trackObj;
        trackObj["id"] = track.id;
        trackObj["name"] = QString::fromStdString(track.name);
        if (!track.color.empty()) trackObj["color"] = QString::fromStdString(track.color);
        trackObj["type"] = track.type == TimelineTrackType::Audio ? "audio" : "video";
        if (track.hidden) trackObj["hidden"] = true;
        if (track.locked) trackObj["locked"] = true;
        if (!track.syncLocked) trackObj["syncLocked"] = false;
        if (track.targeted) trackObj["targeted"] = true;
        if (track.collapsed) trackObj["collapsed"] = true;
        if (track.opacity != 1.0) trackObj["trackOpacity"] = track.opacity;
        if (track.blend != BlendMode::Normal) trackObj["trackBlend"] = QString::fromLatin1(Blend::key(track.blend));
        if (track.muted) trackObj["muted"] = true;
        if (track.solo) trackObj["solo"] = true;
        if (std::abs(track.volume - 1.0) > 1e-9) trackObj["volume"] = track.volume;
        if (std::abs(track.pan) > 1e-9) trackObj["pan"] = track.pan;
        if (track.height > 0) trackObj["height"] = track.height;
        if (!track.audioEffects.empty()) trackObj["audioEffects"] = AudioEffects::toJson(track.audioEffects);
        if (!track.layerEffects.empty()) {
            QJsonArray layerEffectsArray;
            for (const auto& effect : track.layerEffects) layerEffectsArray.append(effectToJson(effect));
            trackObj["layerEffects"] = layerEffectsArray;
        }
        if (!track.layerMasks.empty()) {
            QJsonArray layerMasksArray;
            for (const auto& mask : track.layerMasks) layerMasksArray.append(maskToJson(mask));
            trackObj["layerMasks"] = layerMasksArray;
        }

        QJsonArray clipsArray;
        for (const auto& clip : track.clips) {
            QJsonObject clipObj;
            clipObj["id"] = QString::fromStdString(clip.id);
            clipObj["mediaId"] = QString::fromStdString(clip.mediaId.empty() ? clip.id : clip.mediaId);
            if (!clip.linkId.empty()) clipObj["linkId"] = QString::fromStdString(clip.linkId);
            if (!clip.groupId.empty()) clipObj["groupId"] = QString::fromStdString(clip.groupId);
            clipObj["name"] = QString::fromStdString(clip.name);
            if (!clip.label.empty()) clipObj["label"] = QString::fromStdString(clip.label);
            if (!clip.enabled) clipObj["enabled"] = false;
            if (clip.premultipliedAlpha) clipObj["premultipliedAlpha"] = true;
            if (!clip.generator.empty()) {
                clipObj["generator"] = QString::fromStdString(clip.generator);
                clipObj["generatorSettings"] = clip.generatorSettings;
                if (clip.generatorSpan > 0.0) {
                    clipObj["generatorOrigin"] = clip.generatorOrigin;
                    clipObj["generatorSpan"] = clip.generatorSpan;
                }
            }
            clipObj["filePath"] = QString::fromStdString(clip.filePath);
            clipObj["datamoshProxyPath"] = QString::fromStdString(clip.datamoshProxyPath);
            clipObj["sourceStart"] = clip.sourceStart;
            clipObj["sourceDuration"] = clip.sourceDuration;
            if (!clip.detectionScan.isEmpty()) clipObj["detectionScan"] = clip.detectionScan;
            clipObj["timelineStart"] = clip.timelineStart;
            if (std::abs(clip.volume - 1.0) > 1e-9) clipObj["volume"] = clip.volume;
            if (clip.fadeIn > 0.0) clipObj["fadeIn"] = clip.fadeIn;
            if (clip.fadeOut > 0.0) clipObj["fadeOut"] = clip.fadeOut;
            if (clip.fadeInShape != FadeShape::Linear) clipObj["fadeInShape"] = fadeShapeName(clip.fadeInShape);
            if (clip.fadeOutShape != FadeShape::Linear) clipObj["fadeOutShape"] = fadeShapeName(clip.fadeOutShape);
            if (clip.fadeInOutside > 0.0) clipObj["fadeInOutside"] = clip.fadeInOutside;
            if (clip.fadeOutOutside > 0.0) clipObj["fadeOutOutside"] = clip.fadeOutOutside;
            if (!clip.gainKeys.empty()) clipObj["gainKeys"] = gainKeysToJson(clip.gainKeys);
            if (!clip.speed.isIdentity()) clipObj["speed"] = speedToJson(clip.speed);
            if (clip.preservePitch) clipObj["preservePitch"] = true;
            if (clip.audioChannels != AudioChannelMode::Stereo) {
                clipObj["audioChannels"] = clip.audioChannels == AudioChannelMode::LeftToBoth ? "left"
                                         : clip.audioChannels == AudioChannelMode::RightToBoth ? "right"
                                         : clip.audioChannels == AudioChannelMode::Swap ? "swap" : "mono";
            }
            if (std::abs(clip.pan) > 1e-9) clipObj["pan"] = clip.pan;
            if (!clip.transform.isDefault()) clipObj["transform"] = clip.transform.toJson();
            clipObj["useClipEffects"] = clip.useClipEffects;

            QJsonArray clipEffectsArray;
            for (const auto& effect : clip.effects) clipEffectsArray.append(effectToJson(effect));
            clipObj["effects"] = clipEffectsArray;

            QJsonArray masksArray;
            for (const auto& mask : clip.masks) masksArray.append(maskToJson(mask));
            clipObj["masks"] = masksArray;

            clipsArray.append(clipObj);
        }
        trackObj["clips"] = clipsArray;

        QJsonArray effectsArray;
        for (const auto& effect : track.effects) effectsArray.append(effectToJson(effect));
        trackObj["effects"] = effectsArray;

        QJsonArray transitionsArray;
        for (const auto& transition : track.transitions) {
            QJsonObject transObj;
            transObj["id"] = QString::fromStdString(transition.id);
            transObj["pluginId"] = QString::fromStdString(transition.pluginId);
            transObj["leftClipId"] = QString::fromStdString(transition.leftClipId);
            transObj["rightClipId"] = QString::fromStdString(transition.rightClipId);
            transObj["duration"] = transition.duration;
            transObj["cutTime"] = transition.cutTime;
            transObj["alignment"] = QString::fromStdString(transition.alignment);

            transObj["parameters"] = writeParameters(transition.parameters);
            transitionsArray.append(transObj);
        }
        trackObj["transitions"] = transitionsArray;

        tracksArray.append(trackObj);
    }
    root["tracks"] = tracksArray;
    if (std::abs(masterVolume - 1.0) > 1e-9) root["masterVolume"] = masterVolume;
    if (!masterEffects.empty()) root["masterAudioEffects"] = AudioEffects::toJson(masterEffects);
    if (!sequenceSettings.isAutomatic()) {
        QJsonObject seq;
        if (sequenceSettings.hasFrameSize()) {
            seq["width"] = sequenceSettings.width;
            seq["height"] = sequenceSettings.height;
        }
        if (sequenceSettings.fps > 0.0) seq["fps"] = sequenceSettings.fps;
        root["sequence"] = seq;
    }

    QJsonArray nodesArray;
    for (const auto& node : nodes) {
        QJsonObject nodeObj;
        nodeObj["id"] = QString::fromStdString(node.id);
        nodeObj["type"] = QString::fromStdString(node.type);
        nodeObj["posX"] = node.posX;
        nodeObj["posY"] = node.posY;
        nodesArray.append(nodeObj);
    }
    root["nodes"] = nodesArray;

    QJsonArray connArray;
    for (const auto& conn : connections) {
        QJsonObject connObj;
        connObj["fromNodeId"] = QString::fromStdString(conn.fromNodeId);
        connObj["fromPinIdx"] = conn.fromPinIdx;
        connObj["toNodeId"] = QString::fromStdString(conn.toNodeId);
        connObj["toPinIdx"] = conn.toPinIdx;
        connArray.append(connObj);
    }
    root["connections"] = connArray;

    QJsonArray modulationsArray;
    for (const auto& mod : modulations) {
        QJsonObject modObj;
        modObj["targetEffectIdx"] = QString::fromStdString(mod.targetEffectIdx);
        modObj["targetParamName"] = QString::fromStdString(mod.targetParamName);
        modObj["sourceName"] = QString::fromStdString(mod.sourceName);
        modObj["scale"] = mod.scale;
        modulationsArray.append(modObj);
    }
    root["modulations"] = modulationsArray;

    if (!markers.empty()) {
        QJsonArray markersArray;
        for (const auto& marker : markers) {
            QJsonObject markerObj;
            markerObj["id"] = QString::fromStdString(marker.id);
            markerObj["time"] = marker.time;
            if (marker.duration > 0.0) markerObj["duration"] = marker.duration;
            if (!marker.name.empty()) markerObj["name"] = QString::fromStdString(marker.name);
            if (!marker.comment.empty()) markerObj["comment"] = QString::fromStdString(marker.comment);
            if (!marker.color.empty()) markerObj["color"] = QString::fromStdString(marker.color);
            markersArray.append(markerObj);
        }
        root["markers"] = markersArray;
    }

    if (!mediaItems.empty()) {
        QJsonArray mediaArray;
        for (const auto& item : mediaItems) {
            QJsonObject obj;
            obj["id"] = QString::fromStdString(item.id);
            if (item.name != item.id) obj["name"] = QString::fromStdString(item.name);
            obj["file"] = QString::fromStdString(item.filePath);
            if (!item.datamoshProxyPath.empty()) obj["datamoshProxy"] = QString::fromStdString(item.datamoshProxyPath);
            if (item.duration > 0.0) obj["duration"] = item.duration;
            if (item.fps > 0.0) obj["fps"] = item.fps;
            if (item.width > 0 && item.height > 0) {
                obj["width"] = item.width;
                obj["height"] = item.height;
            }
            if (!item.hasVideo) obj["video"] = false;
            if (item.hasAudio) obj["audio"] = true;
            if (item.still) obj["still"] = true;
            if (item.markIn >= 0.0) obj["in"] = item.markIn;
            if (item.markOut >= 0.0) obj["out"] = item.markOut;
            if (!item.label.empty()) obj["label"] = QString::fromStdString(item.label);
            mediaArray.append(obj);
        }
        root["media"] = mediaArray;
    }

    return root;
}

void Project::sortMarkers() {
    std::stable_sort(markers.begin(), markers.end(),
        [](const TimelineMarker& a, const TimelineMarker& b) { return a.time < b.time; });
}

void Project::clear() {
    tracks.clear();
    markers.clear();
    nodes.clear();
    connections.clear();
    modulations.clear();
    masterVolume = 1.0;
    masterEffects.clear();
    sequenceSettings = SequenceSettings{};
    mediaItems.clear();
}

namespace {
// keep the original fade phase on both sides of a split
void keepFadeRemnant(double& length, double& outside, double distance) {
    if (length <= 0.0) return;
    outside += distance;
    if (outside >= length - 1e-9) {
        length = 0.0;
        outside = 0.0;
    }
}

constexpr double kSplitEps = 0.001;

std::string freshId(const char* kind) {
    return kind + QUuid::createUuid().toString(QUuid::Id128).toStdString();
}

ProjectClip splitOne(ProjectClip& c, const TimelineTrack& track, double cutTime, const std::string& rightLinkId) {
    if (!c.useClipEffects) {
        if (c.effects.empty()) c.effects = track.effects;
        c.useClipEffects = true;
    }
    const double leftDuration = cutTime - c.timelineStart;
    const ClipTimeMap map = c.timeMap();
    const double cutSource = map.sourceAt(leftDuration);
    if (c.mediaId.empty()) c.mediaId = c.id;
    c.pinGeneratorTiming();
    ProjectClip right = c;
    right.id = freshId("clip_");
    right.linkId = rightLinkId;
    right.sourceDuration = c.sourceDuration - leftDuration;
    right.timelineStart = cutTime;
    // on reversed clips the right half keeps the original source in-point
    double leftShift = 0.0;
    double rightShift = 0.0;
    if (map.reversed()) {
        leftShift = cutSource - c.sourceStart;
        c.sourceStart = cutSource;
    } else {
        rightShift = cutSource - c.sourceStart;
        right.sourceStart = cutSource;
    }
    // rebase content-relative keys only. effect keys use timeline time
    retimeClipContent(right, rightShift, InPointEdit::Split);
    retimeClipContent(c, leftShift, InPointEdit::Split);
    std::map<std::string, std::string> maskIds;
    for (auto& mask : right.masks) {
        const auto id = freshId("mask_");
        maskIds.emplace(mask.id, id);
        mask.id = id;
    }
    EffectMasks::renameMasks(right.effects, maskIds);
    for (size_t index = 0; index < right.effects.size(); ++index) {
        auto& effect = right.effects[index];
        if (effect.instanceId.empty()) c.effects[index].instanceId = freshId("effect_");
        effect.instanceId = freshId("effect_");
    }
    // fades stay on their edges; a cut inside a fade leaves the other
    // half continuing the same ramp, so the audible result is unchanged
    keepFadeRemnant(c.fadeOut, c.fadeOutOutside, c.sourceDuration - leftDuration);
    keepFadeRemnant(right.fadeIn, right.fadeInOutside, leftDuration);
    c.sourceDuration = leftDuration;
    return right;
}

void insertSorted(TimelineTrack& track, ProjectClip clip) {
    track.clips.insert(std::upper_bound(track.clips.begin(), track.clips.end(), clip.timelineStart,
        [](double t, const ProjectClip& c) { return t < c.timelineStart; }), std::move(clip));
}

void followSplit(TimelineTrack& track, double cutTime, const SplitIds& ids) {
    for (auto& transition : track.transitions) {
        if (transition.cutTime <= cutTime + kSplitEps) continue;
        const auto it = ids.find(transition.leftClipId);
        if (it != ids.end()) transition.leftClipId = it->second;
    }
}
} // namespace

bool ProjectClip::canSplitAt(double time) const {
    return time > timelineStart + kSplitEps && time < timelineStart + sourceDuration - kSplitEps;
}

bool splitLinkedClips(std::vector<TimelineTrack>& tracks, const std::string& clipId, double cutTime,
                      SplitIds* rightIds) {
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (clip.id != clipId) continue;
            if (!clip.canSplitAt(cutTime)) return false;
            const auto linked = [id = clipId, link = clip.linkId](const ProjectClip& c) {
                return c.id == id || (!link.empty() && c.linkId == link);
            };
            return !splitClipsAt(tracks, cutTime, {}, rightIds, linked).empty();
        }
    }
    return false;
}

std::vector<std::string> splitClipsAt(std::vector<TimelineTrack>& tracks, double cutTime,
                                      const std::function<bool(int trackIndex)>& include, SplitIds* rightIds,
                                      const std::function<bool(const ProjectClip&)>& includeClip) {
    std::vector<std::string> created;
    SplitIds ids, linkIds;
    for (int t = 0; t < static_cast<int>(tracks.size()); ++t) {
        if (include && !include(t)) continue;
        TimelineTrack& track = tracks[static_cast<size_t>(t)];
        std::vector<ProjectClip> rights;
        for (auto& c : track.clips) {
            if (!c.canSplitAt(cutTime) || (includeClip && !includeClip(c))) continue;
            std::string rightLinkId;
            if (!c.linkId.empty()) {
                auto& linked = linkIds[c.linkId];
                if (linked.empty()) linked = freshId("link_");
                rightLinkId = linked;
            }
            rights.push_back(splitOne(c, track, cutTime, rightLinkId));
            ids[c.id] = rights.back().id;
            created.push_back(rights.back().id);
        }
        for (auto& r : rights) insertSorted(track, std::move(r));
        if (!rights.empty()) followSplit(track, cutTime, ids);
    }
    if (rightIds) rightIds->insert(ids.begin(), ids.end());
    return created;
}

double Project::getDuration() const {
    double maxDur = 0.0; 
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            maxDur = std::max(maxDur, clip.timelineStart + clip.sourceDuration);
        }
    }
    return maxDur;
}
