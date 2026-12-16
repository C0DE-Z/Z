#ifndef KEYFRAMEJSON_H
#define KEYFRAMEJSON_H

// Keyframes in project files: time, value, mode, inMode (when set) and the
// Bezier handles. Kept apart from keyframe.h, which has no Qt dependency.

#include "core/keyframe.h"

#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace KeyframeJson {

inline QJsonObject write(const Keyframe& key) {
    QJsonObject object;
    object["time"] = key.time;
    object["value"] = key.value;
    object["mode"] = static_cast<int>(key.mode);
    if (key.hasInMode) object["inMode"] = static_cast<int>(key.inMode);
    object["handleInX"] = key.handleInX;
    object["handleInY"] = key.handleInY;
    object["handleOutX"] = key.handleOutX;
    object["handleOutY"] = key.handleOutY;
    return object;
}

// Adds the keyframe stored in `object` to `curve` (ignored when not finite).
// Without "inMode" (older projects) its incoming side keeps following the
// previous keyframe's outgoing mode.
inline void read(AnimationCurve& curve, const QJsonObject& object) {
    const double time = object.value("time").toDouble();
    const double value = object.value("value").toDouble();
    if (!std::isfinite(time) || !std::isfinite(value)) return;
    const int last = static_cast<int>(InterpolationMode::AutoBezier);
    const auto mode = static_cast<InterpolationMode>(std::clamp(object.value("mode").toInt(0), 0, last));
    curve.insertKeyframe(time, value, mode);
    const int index = curve.indexAt(time, 0.001);
    if (index < 0) return;
    Keyframe& key = curve.getKeyframes()[static_cast<size_t>(index)];
    const auto finite = [&object](const char* name, double fallback) {
        const double v = object.value(name).toDouble(fallback);
        return std::isfinite(v) ? v : fallback;
    };
    key.handleInX = finite("handleInX", key.handleInX);
    key.handleInY = finite("handleInY", key.handleInY);
    key.handleOutX = finite("handleOutX", key.handleOutX);
    key.handleOutY = finite("handleOutY", key.handleOutY);
    if (object.contains("inMode")) {
        key.hasInMode = true;
        key.inMode = static_cast<InterpolationMode>(std::clamp(object.value("inMode").toInt(0), 0, last));
    }
}

} // namespace KeyframeJson

#endif // KEYFRAMEJSON_H
