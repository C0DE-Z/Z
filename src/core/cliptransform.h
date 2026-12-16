#ifndef CLIPTRANSFORM_H
#define CLIPTRANSFORM_H

// Premiere's Motion and Opacity for a video clip: where its picture sits in
// the sequence frame and how it combines with the tracks below it.
//
// Geometry: the picture is first fitted into the sequence frame keeping its
// aspect ratio (Scale 100% = fit), then scaled about its anchor point,
// rotated (clockwise, degrees) and placed with the anchor at Position.
// Position is a fraction of the frame (0.5, 0.5 = centre) and Anchor a
// fraction of the picture, so the same values work at any preview or export
// size. Keyframes use the clip's content time (footage seconds from the
// in-point), like masks, so they stay on the footage when the clip is
// trimmed, split or retimed.

#include "core/keyframe.h"
#include "core/keyframejson.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <algorithm>
#include <array>
#include <cmath>

enum class BlendMode {
    Normal = 0,
    Darken,
    Multiply,
    ColorBurn,
    LinearBurn,
    Lighten,
    Screen,
    ColorDodge,
    LinearDodge,
    Overlay,
    SoftLight,
    HardLight,
    Difference,
    Exclusion,
    Subtract,
    Hue,
    Saturation,
    Color,
    Luminosity,
    Count
};

namespace Blend {

struct Info {
    BlendMode mode;
    const char* key;   // project file
    const char* name;  // menus (Premiere's names)
    bool groupStart;   // separator before it in menus
};

inline const std::array<Info, static_cast<size_t>(BlendMode::Count)>& all() {
    static const std::array<Info, static_cast<size_t>(BlendMode::Count)> modes{{
        {BlendMode::Normal, "normal", "Normal", false},
        {BlendMode::Darken, "darken", "Darken", true},
        {BlendMode::Multiply, "multiply", "Multiply", false},
        {BlendMode::ColorBurn, "colorBurn", "Color Burn", false},
        {BlendMode::LinearBurn, "linearBurn", "Linear Burn", false},
        {BlendMode::Lighten, "lighten", "Lighten", true},
        {BlendMode::Screen, "screen", "Screen", false},
        {BlendMode::ColorDodge, "colorDodge", "Color Dodge", false},
        {BlendMode::LinearDodge, "linearDodge", "Linear Dodge (Add)", false},
        {BlendMode::Overlay, "overlay", "Overlay", true},
        {BlendMode::SoftLight, "softLight", "Soft Light", false},
        {BlendMode::HardLight, "hardLight", "Hard Light", false},
        {BlendMode::Difference, "difference", "Difference", true},
        {BlendMode::Exclusion, "exclusion", "Exclusion", false},
        {BlendMode::Subtract, "subtract", "Subtract", false},
        {BlendMode::Hue, "hue", "Hue", true},
        {BlendMode::Saturation, "saturation", "Saturation", false},
        {BlendMode::Color, "color", "Color", false},
        {BlendMode::Luminosity, "luminosity", "Luminosity", false},
    }};
    return modes;
}

inline const char* name(BlendMode mode) {
    const auto index = static_cast<size_t>(mode);
    return index < all().size() ? all()[index].name : "Normal";
}

inline const char* key(BlendMode mode) {
    const auto index = static_cast<size_t>(mode);
    return index < all().size() ? all()[index].key : "normal";
}

inline BlendMode fromKey(const QString& text) {
    for (const Info& info : all()) {
        if (text == QLatin1String(info.key)) return info.mode;
    }
    return BlendMode::Normal;
}

} // namespace Blend

struct ClipTransform {
    enum Property {
        PositionX,
        PositionY,
        Scale,       // percent of "fit to frame"; the height when not uniform
        ScaleWidth,  // percent; used when uniformScale is off
        Rotation,    // degrees, clockwise
        AnchorX,
        AnchorY,
        Opacity,     // percent
        PropertyCount
    };

    std::array<double, PropertyCount> values{0.5, 0.5, 100.0, 100.0, 0.0, 0.5, 0.5, 100.0};
    std::array<AnimationCurve, PropertyCount> curves;
    bool uniformScale = true;
    BlendMode blend = BlendMode::Normal;

    // A transform evaluated at one moment.
    struct Sample {
        double positionX = 0.5;
        double positionY = 0.5;
        double scaleX = 1.0;   // factors (1 = fit)
        double scaleY = 1.0;
        double rotation = 0.0; // degrees
        double anchorX = 0.5;
        double anchorY = 0.5;
        double opacity = 1.0;  // 0..1
        BlendMode blend = BlendMode::Normal;
        bool isIdentity() const {
            return std::abs(positionX - 0.5) < 1e-9 && std::abs(positionY - 0.5) < 1e-9 &&
                   std::abs(scaleX - 1.0) < 1e-9 && std::abs(scaleY - 1.0) < 1e-9 && std::abs(rotation) < 1e-9 &&
                   std::abs(opacity - 1.0) < 1e-9 && blend == BlendMode::Normal;
        }
    };

    static double defaultValue(Property property) {
        static const std::array<double, PropertyCount> defaults{0.5, 0.5, 100.0, 100.0, 0.0, 0.5, 0.5, 100.0};
        return defaults[property];
    }
    static const char* key(Property property) {
        static const char* keys[PropertyCount] = {"positionX", "positionY", "scale", "scaleWidth",
                                                  "rotation", "anchorX", "anchorY", "opacity"};
        return keys[property];
    }
    static const char* label(Property property) {
        static const char* labels[PropertyCount] = {"Position X", "Position Y", "Scale", "Scale Width",
                                                    "Rotation", "Anchor X", "Anchor Y", "Opacity"};
        return labels[property];
    }
    static double minimum(Property property) {
        static const std::array<double, PropertyCount> lows{-2.0, -2.0, 0.0, 0.0, -3600.0, -2.0, -2.0, 0.0};
        return lows[property];
    }
    static double maximum(Property property) {
        static const std::array<double, PropertyCount> highs{3.0, 3.0, 1000.0, 1000.0, 3600.0, 3.0, 3.0, 100.0};
        return highs[property];
    }

    bool animated(Property property) const { return !curves[property].getKeyframes().empty(); }
    double at(Property property, double contentTime) const {
        const double value = animated(property) ? curves[property].evaluate(contentTime) : values[property];
        return std::clamp(value, minimum(property), maximum(property));
    }

    Sample sample(double contentTime) const {
        Sample s;
        s.positionX = at(PositionX, contentTime);
        s.positionY = at(PositionY, contentTime);
        s.scaleY = at(Scale, contentTime) / 100.0;
        s.scaleX = uniformScale ? s.scaleY : at(ScaleWidth, contentTime) / 100.0;
        s.rotation = at(Rotation, contentTime);
        s.anchorX = at(AnchorX, contentTime);
        s.anchorY = at(AnchorY, contentTime);
        s.opacity = at(Opacity, contentTime) / 100.0;
        s.blend = blend;
        return s;
    }

    bool hasKeyframes() const {
        return std::any_of(curves.begin(), curves.end(), [](const AnimationCurve& c) { return !c.getKeyframes().empty(); });
    }
    bool hasMotion() const {
        for (Property p : {PositionX, PositionY, Scale, ScaleWidth, Rotation, AnchorX, AnchorY}) {
            if (animated(p) || std::abs(values[p] - defaultValue(p)) > 1e-9) return true;
        }
        return !uniformScale;
    }
    bool isDefault() const {
        for (int p = 0; p < PropertyCount; ++p) {
            if (animated(static_cast<Property>(p)) || std::abs(values[p] - defaultValue(static_cast<Property>(p))) > 1e-9) {
                return false;
            }
        }
        return uniformScale && blend == BlendMode::Normal;
    }

    // Sets a value: at `contentTime` as a keyframe when the property is
    // animated, else the static value.
    void set(Property property, double value, double contentTime) {
        value = std::clamp(value, minimum(property), maximum(property));
        if (animated(property)) {
            curves[property].insertKeyframe(contentTime, value);
        } else {
            values[property] = value;
        }
    }
    // The stopwatch: on adds a first key with the current value, off drops
    // the keys and keeps the value at `contentTime`.
    void setAnimated(Property property, bool on, double contentTime) {
        if (on == animated(property)) return;
        if (on) {
            curves[property].insertKeyframe(contentTime, values[property]);
        } else {
            values[property] = at(property, contentTime);
            curves[property].clear();
        }
    }

    // Moves every key by `delta` content seconds (a split's right half starts
    // later in the footage: its keys move back by the split offset).
    void shiftKeys(double delta) {
        for (auto& curve : curves) {
            for (auto& key : curve.getKeyframes()) key.time += delta;
        }
    }

    QJsonObject toJson() const {
        QJsonObject obj;
        for (int p = 0; p < PropertyCount; ++p) {
            const auto property = static_cast<Property>(p);
            if (std::abs(values[p] - defaultValue(property)) > 1e-9) obj[key(property)] = values[p];
            if (animated(property)) {
                QJsonArray keys;
                for (const Keyframe& k : curves[p].getKeyframes()) {
                    // Compact: only what differs from a linear keyframe.
                    const QJsonObject full = KeyframeJson::write(k);
                    QJsonObject keyObj;
                    keyObj["time"] = k.time;
                    keyObj["value"] = k.value;
                    if (k.mode != InterpolationMode::Linear) keyObj["mode"] = static_cast<int>(k.mode);
                    if (k.hasInMode) keyObj["inMode"] = static_cast<int>(k.inMode);
                    const Keyframe plain;
                    if (k.handleInX != plain.handleInX || k.handleInY != plain.handleInY || k.handleOutX != plain.handleOutX ||
                        k.handleOutY != plain.handleOutY) {
                        for (const char* handle : {"handleInX", "handleInY", "handleOutX", "handleOutY"}) keyObj[handle] = full.value(handle);
                    }
                    keys.append(keyObj);
                }
                obj[QString(key(property)) + "Keys"] = keys;
            }
        }
        if (!uniformScale) obj["uniformScale"] = false;
        if (blend != BlendMode::Normal) obj["blend"] = QString::fromLatin1(Blend::key(blend));
        return obj;
    }

    static ClipTransform fromJson(const QJsonObject& obj) {
        ClipTransform t;
        for (int p = 0; p < PropertyCount; ++p) {
            const auto property = static_cast<Property>(p);
            const double value = obj.value(key(property)).toDouble(defaultValue(property));
            t.values[p] = std::isfinite(value) ? std::clamp(value, minimum(property), maximum(property)) : defaultValue(property);
            for (const QJsonValue& keyValue : obj.value(QString(key(property)) + "Keys").toArray()) {
                QJsonObject keyObj = keyValue.toObject();
                const double keyed = keyObj.value("value").toDouble(t.values[p]);
                if (!std::isfinite(keyed)) continue;
                keyObj["value"] = std::clamp(keyed, minimum(property), maximum(property));
                KeyframeJson::read(t.curves[p], keyObj);
            }
        }
        t.uniformScale = obj.value("uniformScale").toBool(true);
        t.blend = Blend::fromKey(obj.value("blend").toString());
        return t;
    }
};

#endif // CLIPTRANSFORM_H
