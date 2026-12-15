#include "engine/pluginmanager.h"
#include "project.h"
#include "engine/builtintransitions.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDebug>
#include <QSaveFile>
#include <algorithm>

namespace {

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

AppliedEffect effectFromJson(const QJsonObject& effectObj, const std::string& fallbackInstanceId) {
                AppliedEffect effect;
                effect.instanceId = effectObj.value("instanceId").toString().toStdString();
                if (effect.instanceId.empty()) {
                    effect.instanceId = fallbackInstanceId;
                }
                effect.pluginId = effectObj.value("pluginId").toString().toStdString();
                effect.startOffset = std::max(0.0, effectObj.value("startOffset").toDouble(0.0));

                QJsonArray paramsArray = effectObj.value("parameters").toArray();
                for (int k = 0; k < paramsArray.size(); ++k) {
                    QJsonObject paramObj = paramsArray[k].toObject();
                    ShaderParameter param;
                    param.name = paramObj.value("name").toString().toStdString();
                    param.label = paramObj.value("label").toString().toStdString();
                    param.minVal = paramObj.value("min").toDouble();
                    param.maxVal = paramObj.value("max").toDouble();
                    param.defaultVal = paramObj.value("default").toDouble();
                    param.currentVal = paramObj.value("value").toDouble();
                    param.isBool = paramObj.value("isBool").toBool(false);
                    param.curve = AnimationCurve(param.defaultVal);

                    QJsonArray curvesArray = paramObj.value("keyframes").toArray();
                    for (int m = 0; m < curvesArray.size(); ++m) {
                        QJsonObject kfObj = curvesArray[m].toObject();
                        double t = kfObj.value("time").toDouble();
                        double v = kfObj.value("value").toDouble();
                        int modeInt = kfObj.value("mode").toInt(0);
                        param.curve.insertKeyframe(t, v, static_cast<InterpolationMode>(modeInt));
                        auto& key = *std::find_if(param.curve.getKeyframes().begin(), param.curve.getKeyframes().end(), [t](const Keyframe& k) { return std::abs(k.time - t) < 0.001; });
                        key.handleInX = kfObj.value("handleInX").toDouble(key.handleInX);
                        key.handleInY = kfObj.value("handleInY").toDouble(key.handleInY);
                        key.handleOutX = kfObj.value("handleOutX").toDouble(key.handleOutX);
                        key.handleOutY = kfObj.value("handleOutY").toDouble(key.handleOutY);
                    }

                    effect.parameters.push_back(param);
                }

                if (effect.pluginId == "xor") effect.pluginId = "xor_gate";
                if (effect.pluginId == "feedback") effect.pluginId = "temporal_echo";
                auto* plugin = PluginManager::instance().findPlugin(effect.pluginId);

                if (plugin) {
                    if (effect.parameters.empty()) {
                        effect.parameters = plugin->parameters;
                    } else {
                        for (const auto& p : plugin->parameters) {
                            bool found = false;
                            for (auto& ep : effect.parameters) {
                                if (ep.name == p.name) {
                                    ep.isBool = p.isBool;
                                    found = true;
                                    break;
                                }
                            }
                            if (!found) effect.parameters.push_back(p);
                        }
                    }
                }
    return effect;
}

ClipMask maskFromJson(const QJsonObject& mObj) {
                ClipMask mask;
                mask.id = mObj.value("id").toString().toStdString();
                mask.name = mObj.value("name").toString("Mask").toStdString();
                // Unknown values (corrupt or newer files) fall back to safe defaults
                // instead of producing out-of-range enums.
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
                        QJsonObject kfObj = arr[k].toObject();
                        double t = kfObj.value("time").toDouble();
                        double v = kfObj.value("value").toDouble();
                        int modeInt = kfObj.value("mode").toInt(0);
                        curve.insertKeyframe(t, v, static_cast<InterpolationMode>(modeInt));
                        auto& key = *std::find_if(curve.getKeyframes().begin(), curve.getKeyframes().end(), [t](const Keyframe& k) { return std::abs(k.time - t) < 0.001; });
                        key.handleInX = kfObj.value("handleInX").toDouble(key.handleInX);
                        key.handleInY = kfObj.value("handleInY").toDouble(key.handleInY);
                        key.handleOutX = kfObj.value("handleOutX").toDouble(key.handleOutX);
                        key.handleOutY = kfObj.value("handleOutY").toDouble(key.handleOutY);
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
                    if (keyPoints.empty()) continue;
                    const int keyMode = std::clamp(keyObj.value("mode").toInt(0), 0, static_cast<int>(InterpolationMode::Bezier));
                    MaskPath::setKeyframe(mask.pathKeyframes, std::max(0.0, keyObj.value("time").toDouble()),
                        keyPoints, static_cast<InterpolationMode>(keyMode));
                }

                QJsonArray effTargetArr = mObj.value("targetEffectIds").toArray();
                for (int eIdx = 0; eIdx < effTargetArr.size(); ++eIdx) {
                    mask.targetEffectIds.push_back(effTargetArr[eIdx].toString().toStdString());
                }

    return mask;
}

// Older projects stored plugin ids as mask targets; map them to instance ids.
void migrateMaskTargets(std::vector<ClipMask>& masks, const std::vector<AppliedEffect>& effects) {
            for (auto& mask : masks) {
                std::vector<std::string> migratedTargets;
                for (const auto& targetId : mask.targetEffectIds) {
                    const bool isInstanceId = std::any_of(effects.begin(), effects.end(),
                        [&targetId](const AppliedEffect& effect) { return effect.instanceId == targetId; });
                    if (isInstanceId) {
                        migratedTargets.push_back(targetId);
                        continue;
                    }
                    bool foundPlugin = false;
                    for (const auto& effect : effects) {
                        if (effect.pluginId == targetId) migratedTargets.push_back(effect.instanceId);
                        if (effect.pluginId == targetId) foundPlugin = true;
                    }
                    if (!foundPlugin) migratedTargets.push_back(targetId);
                }
                std::sort(migratedTargets.begin(), migratedTargets.end());
                migratedTargets.erase(std::unique(migratedTargets.begin(), migratedTargets.end()), migratedTargets.end());
                mask.targetEffectIds = std::move(migratedTargets);
            }
}

QJsonObject effectToJson(const AppliedEffect& effect) {
                QJsonObject effectObj;
                effectObj["instanceId"] = QString::fromStdString(effect.instanceId);
                effectObj["pluginId"] = QString::fromStdString(effect.pluginId);
                effectObj["startOffset"] = effect.startOffset;

                QJsonArray paramsArray;
                for (const auto& param : effect.parameters) {
                    QJsonObject paramObj;
                    paramObj["name"] = QString::fromStdString(param.name);
                    paramObj["label"] = QString::fromStdString(param.label);
                    paramObj["min"] = param.minVal;
                    paramObj["max"] = param.maxVal;
                    paramObj["default"] = param.defaultVal;
                    paramObj["value"] = param.currentVal;
                    paramObj["isBool"] = param.isBool;

                    QJsonArray keyframesArray;
                    for (const auto& kf : param.curve.getKeyframes()) {
                        QJsonObject kfObj;
                        kfObj["time"] = kf.time;
                        kfObj["value"] = kf.value;
                        kfObj["mode"] = static_cast<int>(kf.mode);
                        kfObj["handleInX"] = kf.handleInX;
                        kfObj["handleInY"] = kf.handleInY;
                        kfObj["handleOutX"] = kf.handleOutX;
                        kfObj["handleOutY"] = kf.handleOutY;
                        keyframesArray.append(kfObj);
                    }
                    paramObj["keyframes"] = keyframesArray;
                    paramsArray.append(paramObj);
                }
                effectObj["parameters"] = paramsArray;
    return effectObj;
}

QJsonObject maskToJson(const ClipMask& mask) {
                QJsonObject mObj;
                mObj["id"] = QString::fromStdString(mask.id);
                mObj["name"] = QString::fromStdString(mask.name);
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
                        QJsonObject kfObj;
                        kfObj["time"] = kf.time;
                        kfObj["value"] = kf.value;
                        kfObj["mode"] = static_cast<int>(kf.mode);
                        kfObj["handleInX"] = kf.handleInX;
                        kfObj["handleInY"] = kf.handleInY;
                        kfObj["handleOutX"] = kf.handleOutX;
                        kfObj["handleOutY"] = kf.handleOutY;
                        arr.append(kfObj);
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

                QJsonArray effTargetArr;
                for (const auto& eId : mask.targetEffectIds) {
                    effTargetArr.append(QString::fromStdString(eId));
                }
                mObj["targetEffectIds"] = effTargetArr;

    return mObj;
}

} // namespace

void retimeMask(ClipMask& mask, double newStart) {
    if (newStart <= 0.0) return;
    for (AnimationCurve* curve : { &mask.posXCurve, &mask.posYCurve, &mask.scaleXCurve, &mask.scaleYCurve,
             &mask.rotationCurve, &mask.featherCurve, &mask.opacityCurve, &mask.expansionCurve }) {
        MaskPath::retime(*curve, newStart);
    }
    MaskPath::retime(mask.pathKeyframes, mask.points, newStart);
}

bool Project::load(const std::string& filePath) {
    QFile file(QString::fromStdString(filePath));
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }

    QByteArray data = file.readAll();
    QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) {
        return false;
    }

    fromJson(doc.object());
    return true;
}

void Project::fromJson(const QJsonObject& root) {
    clear();

    QJsonArray tracksArray = root.value("tracks").toArray();
    for (int i = 0; i < tracksArray.size(); ++i) {
        QJsonObject trackObj = tracksArray[i].toObject();
        TimelineTrack track;
        track.id = trackObj.value("id").toInt();
        track.name = trackObj.value("name").toString().toStdString();
        track.type = trackObj.value("type").toString().compare("audio", Qt::CaseInsensitive) == 0
            ? TimelineTrackType::Audio : TimelineTrackType::Video;
        track.hidden = trackObj.value("hidden").toBool(false);
        track.locked = trackObj.value("locked").toBool(false);
        track.muted = trackObj.value("muted").toBool(false);
        track.volume = std::clamp(trackObj.value("volume").toDouble(1.0), 0.0, 4.0);
        const QJsonArray layerEffectsArray = trackObj.value("layerEffects").toArray();
        for (int e = 0; e < layerEffectsArray.size(); ++e) {
            track.layerEffects.push_back(effectFromJson(layerEffectsArray[e].toObject(),
                "layer_" + std::to_string(track.id) + "_effect_" + std::to_string(e)));
        }
        for (const QJsonValue& value : trackObj.value("layerMasks").toArray()) {
            track.layerMasks.push_back(maskFromJson(value.toObject()));
        }
        migrateMaskTargets(track.layerMasks, track.layerEffects);

        QJsonArray clipsArray = trackObj.value("clips").toArray();
        for (int j = 0; j < clipsArray.size(); ++j) {
            QJsonObject clipObj = clipsArray[j].toObject();
            ProjectClip clip;
            clip.id = clipObj.value("id").toString().toStdString();
            clip.mediaId = clipObj.value("mediaId").toString(QString::fromStdString(clip.id)).toStdString();
            clip.linkId = clipObj.value("linkId").toString().toStdString();
            clip.name = clipObj.value("name").toString(clipObj.value("id").toString()).toStdString();
            clip.filePath = clipObj.value("filePath").toString().toStdString();
            clip.datamoshProxyPath = clipObj.value("datamoshProxyPath").toString().toStdString();
            clip.sourceStart = clipObj.value("sourceStart").toDouble();
            clip.sourceDuration = clipObj.value("sourceDuration").toDouble();
            clip.detectionScan = clipObj.value("detectionScan").toObject();
            clip.timelineStart = clipObj.value("timelineStart").toDouble();
            clip.volume = std::clamp(clipObj.value("volume").toDouble(1.0), 0.0, 4.0);
            clip.fadeIn = std::max(0.0, clipObj.value("fadeIn").toDouble(0.0));
            clip.fadeOut = std::max(0.0, clipObj.value("fadeOut").toDouble(0.0));
            clip.useClipEffects = clipObj.value("useClipEffects").toBool(false);

            QJsonArray clipEffectsArray = clipObj.value("effects").toArray();
            for (int e = 0; e < clipEffectsArray.size(); ++e) {
                clip.effects.push_back(effectFromJson(clipEffectsArray[e].toObject(), clip.id + "_effect_" + std::to_string(e)));
            }
            if (!clipObj.contains("useClipEffects") && !clip.effects.empty()) {
                clip.useClipEffects = true;
            }

            QJsonArray masksArray = clipObj.value("masks").toArray();
            for (int mIdx = 0; mIdx < masksArray.size(); ++mIdx) {
                clip.masks.push_back(maskFromJson(masksArray[mIdx].toObject()));
            }

            migrateMaskTargets(clip.masks, clip.effects);

            track.clips.push_back(clip);
        }

        QJsonArray effectsArray = trackObj.value("effects").toArray();
        for (int j = 0; j < effectsArray.size(); ++j) {
            QJsonObject effectObj = effectsArray[j].toObject();
            AppliedEffect effect;
            effect.instanceId = effectObj.value("instanceId").toString().toStdString();
            if (effect.instanceId.empty()) {
                effect.instanceId = "track_" + std::to_string(track.id) + "_effect_" + std::to_string(j);
            }
            effect.pluginId = effectObj.value("pluginId").toString().toStdString();
            effect.startOffset = std::max(0.0, effectObj.value("startOffset").toDouble(0.0));

            QJsonArray paramsArray = effectObj.value("parameters").toArray();
            for (int k = 0; k < paramsArray.size(); ++k) {
                QJsonObject paramObj = paramsArray[k].toObject();
                ShaderParameter param;
                param.name = paramObj.value("name").toString().toStdString();
                param.label = paramObj.value("label").toString().toStdString();
                param.minVal = paramObj.value("min").toDouble();
                param.maxVal = paramObj.value("max").toDouble();
                param.defaultVal = paramObj.value("default").toDouble();
                param.currentVal = paramObj.value("value").toDouble();
                param.isBool = paramObj.value("isBool").toBool(false);
                param.curve = AnimationCurve(param.defaultVal);
                QJsonArray curvesArray = paramObj.value("keyframes").toArray();
                for (int m = 0; m < curvesArray.size(); ++m) {
                    QJsonObject kfObj = curvesArray[m].toObject();
                    double t = kfObj.value("time").toDouble();
                    double v = kfObj.value("value").toDouble();
                    int modeInt = kfObj.value("mode").toInt(0);
                    param.curve.insertKeyframe(t, v, static_cast<InterpolationMode>(modeInt));
                    auto& key = *std::find_if(param.curve.getKeyframes().begin(), param.curve.getKeyframes().end(), [t](const Keyframe& k) { return std::abs(k.time - t) < 0.001; });
                    key.handleInX = kfObj.value("handleInX").toDouble(key.handleInX);
                    key.handleInY = kfObj.value("handleInY").toDouble(key.handleInY);
                    key.handleOutX = kfObj.value("handleOutX").toDouble(key.handleOutX);
                    key.handleOutY = kfObj.value("handleOutY").toDouble(key.handleOutY);
                }
                effect.parameters.push_back(param);
            }
                if (effect.pluginId == "xor") effect.pluginId = "xor_gate";
                if (effect.pluginId == "feedback") effect.pluginId = "temporal_echo";
                auto* plugin = PluginManager::instance().findPlugin(effect.pluginId);

                if (plugin) {
                    if (effect.parameters.empty()) {
                        effect.parameters = plugin->parameters;
                    } else {
                        for (const auto& p : plugin->parameters) {
                            bool found = false;
                            for (auto& ep : effect.parameters) {
                                if (ep.name == p.name) {
                                    ep.isBool = p.isBool;
                                    found = true;
                                    break;
                                }
                            }
                            if (!found) effect.parameters.push_back(p);
                        }
                    }
                }
                track.effects.push_back(effect);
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

            QJsonArray paramsArray = transObj.value("parameters").toArray();
            for (int k = 0; !migratedDatamosh && k < paramsArray.size(); ++k) {
                QJsonObject paramObj = paramsArray[k].toObject();
                ShaderParameter param;
                param.name = paramObj.value("name").toString().toStdString();
                param.label = paramObj.value("label").toString().toStdString();
                param.minVal = paramObj.value("min").toDouble();
                param.maxVal = paramObj.value("max").toDouble();
                param.defaultVal = paramObj.value("default").toDouble();
                param.currentVal = paramObj.value("value").toDouble();
                param.curve = AnimationCurve(param.defaultVal);
                QJsonArray curvesArray = paramObj.value("keyframes").toArray();
                for (int m = 0; m < curvesArray.size(); ++m) {
                    QJsonObject kfObj = curvesArray[m].toObject();
                    double t = kfObj.value("time").toDouble();
                    double v = kfObj.value("value").toDouble();
                    int modeInt = kfObj.value("mode").toInt(0);
                    param.curve.insertKeyframe(t, v, static_cast<InterpolationMode>(modeInt));
                    auto& key = *std::find_if(param.curve.getKeyframes().begin(), param.curve.getKeyframes().end(), [t](const Keyframe& k) { return std::abs(k.time - t) < 0.001; });
                    key.handleInX = kfObj.value("handleInX").toDouble(key.handleInX);
                    key.handleInY = kfObj.value("handleInY").toDouble(key.handleInY);
                    key.handleOutX = kfObj.value("handleOutX").toDouble(key.handleOutX);
                    key.handleOutY = kfObj.value("handleOutY").toDouble(key.handleOutY);
                }
                transition.parameters.push_back(param);
            }
            auto* plugin = PluginManager::instance().findPlugin(transition.pluginId);
            if (plugin) {
                if (transition.parameters.empty()) {
                    transition.parameters = plugin->parameters;
                } else {
                    for (const auto& p : plugin->parameters) {
                        bool found = false;
                        for (auto& ep : transition.parameters) {
                            if (ep.name == p.name) {
                                ep.isBool = p.isBool;
                                found = true;
                                break;
                            }
                        }
                        if (!found) transition.parameters.push_back(p);
                    }
                }
            }
            track.transitions.push_back(transition);
        }

        tracks.push_back(track);
    }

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
}

bool Project::save(const std::string& filePath, QString* error) {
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
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

QJsonObject Project::toJson() const {
    QJsonObject root;

    QJsonArray tracksArray;
    for (const auto& track : tracks) {
        QJsonObject trackObj;
        trackObj["id"] = track.id;
        trackObj["name"] = QString::fromStdString(track.name);
        trackObj["type"] = track.type == TimelineTrackType::Audio ? "audio" : "video";
        if (track.hidden) trackObj["hidden"] = true;
        if (track.locked) trackObj["locked"] = true;
        if (track.muted) trackObj["muted"] = true;
        if (std::abs(track.volume - 1.0) > 1e-9) trackObj["volume"] = track.volume;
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
            clipObj["name"] = QString::fromStdString(clip.name);
            clipObj["filePath"] = QString::fromStdString(clip.filePath);
            clipObj["datamoshProxyPath"] = QString::fromStdString(clip.datamoshProxyPath);
            clipObj["sourceStart"] = clip.sourceStart;
            clipObj["sourceDuration"] = clip.sourceDuration;
            if (!clip.detectionScan.isEmpty()) clipObj["detectionScan"] = clip.detectionScan;
            clipObj["timelineStart"] = clip.timelineStart;
            if (std::abs(clip.volume - 1.0) > 1e-9) clipObj["volume"] = clip.volume;
            if (clip.fadeIn > 0.0) clipObj["fadeIn"] = clip.fadeIn;
            if (clip.fadeOut > 0.0) clipObj["fadeOut"] = clip.fadeOut;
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
        for (const auto& effect : track.effects) {
            QJsonObject effectObj;
            effectObj["instanceId"] = QString::fromStdString(effect.instanceId);
            effectObj["pluginId"] = QString::fromStdString(effect.pluginId);
            effectObj["startOffset"] = effect.startOffset;

            QJsonArray paramsArray;
            for (const auto& param : effect.parameters) {
                QJsonObject paramObj;
                paramObj["name"] = QString::fromStdString(param.name);
                paramObj["label"] = QString::fromStdString(param.label);
                paramObj["min"] = param.minVal;
                paramObj["max"] = param.maxVal;
                paramObj["default"] = param.defaultVal;
                paramObj["value"] = param.currentVal;
                paramObj["isBool"] = param.isBool;

                QJsonArray keyframesArray;
                for (const auto& kf : param.curve.getKeyframes()) {
                    QJsonObject kfObj;
                    kfObj["time"] = kf.time;
                    kfObj["value"] = kf.value;
                    kfObj["mode"] = static_cast<int>(kf.mode);
                    kfObj["handleInX"] = kf.handleInX;
                    kfObj["handleInY"] = kf.handleInY;
                    kfObj["handleOutX"] = kf.handleOutX;
                    kfObj["handleOutY"] = kf.handleOutY;
                    keyframesArray.append(kfObj);
                }
                paramObj["keyframes"] = keyframesArray;
                paramsArray.append(paramObj);
            }
            effectObj["parameters"] = paramsArray;
            effectsArray.append(effectObj);
        }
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

            QJsonArray paramsArray;
            for (const auto& param : transition.parameters) {
                QJsonObject paramObj;
                paramObj["name"] = QString::fromStdString(param.name);
                paramObj["label"] = QString::fromStdString(param.label);
                paramObj["min"] = param.minVal;
                paramObj["max"] = param.maxVal;
                paramObj["default"] = param.defaultVal;
                paramObj["value"] = param.currentVal;
                paramObj["isBool"] = param.isBool;

                QJsonArray keyframesArray;
                for (const auto& kf : param.curve.getKeyframes()) {
                    QJsonObject kfObj;
                    kfObj["time"] = kf.time;
                    kfObj["value"] = kf.value;
                    kfObj["mode"] = static_cast<int>(kf.mode);
                    kfObj["handleInX"] = kf.handleInX;
                    kfObj["handleInY"] = kf.handleInY;
                    kfObj["handleOutX"] = kf.handleOutX;
                    kfObj["handleOutY"] = kf.handleOutY;
                    keyframesArray.append(kfObj);
                }
                paramObj["keyframes"] = keyframesArray;
                paramsArray.append(paramObj);
            }
            transObj["parameters"] = paramsArray;
            transitionsArray.append(transObj);
        }
        trackObj["transitions"] = transitionsArray;

        tracksArray.append(trackObj);
    }
    root["tracks"] = tracksArray;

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

    return root;
}

void Project::clear() {
    tracks.clear();
    nodes.clear();
    connections.clear();
    modulations.clear();
}

bool splitLinkedClips(std::vector<TimelineTrack>& tracks, const std::string& clipId, double cutTime) {
    constexpr double kEps = 0.001;
    const auto spans = [&](const ProjectClip& c) {
        return cutTime > c.timelineStart + kEps && cutTime < c.timelineStart + c.sourceDuration - kEps;
    };

    const ProjectClip* primary = nullptr;
    for (const auto& track : tracks) {
        for (const auto& c : track.clips) {
            if (c.id == clipId) primary = &c;
        }
    }
    if (!primary || !spans(*primary)) return false;

    const std::string linkId = primary->linkId;
    const std::string suffix = "_cut_" + QString::number(cutTime, 'f', 3).replace('.', '_').toStdString();
    const std::string rightLinkId = linkId.empty() ? std::string() : linkId + suffix;

    for (auto& track : tracks) {
        std::vector<ProjectClip> rights;
        for (auto& c : track.clips) {
            const bool isTarget = c.id == clipId || (!linkId.empty() && c.linkId == linkId);
            if (!isTarget || !spans(c)) continue;

            if (!c.useClipEffects) {
                c.effects = track.effects;
                c.useClipEffects = true;
            }
            const double leftDuration = cutTime - c.timelineStart;
            ProjectClip right = c;
            right.id = c.id + suffix;
            right.linkId = rightLinkId;
            right.sourceStart = c.sourceStart + leftDuration;
            right.sourceDuration = c.sourceDuration - leftDuration;
            right.timelineStart = cutTime;
            right.effects.clear();
            right.useClipEffects = true;
            // Mask keys are clip-local; shift them so the right half continues
            // the animation from the cut instead of restarting it.
            for (auto& mask : right.masks) retimeMask(mask, leftDuration);
            c.sourceDuration = leftDuration;
            rights.push_back(std::move(right));
        }
        for (auto& r : rights) {
            track.clips.insert(std::upper_bound(track.clips.begin(), track.clips.end(), r.timelineStart,
                [](double t, const ProjectClip& c) { return t < c.timelineStart; }), std::move(r));
        }
    }
    return true;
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
