#include "spatial/presets.h"

#include <algorithm>

namespace Spatial::Presets {
namespace {

void paint(Object& o, double r, double g, double b) {
    o.values[Red] = r;
    o.values[Green] = g;
    o.values[Blue] = b;
}

Object& title(Scene& s, const QString& words) {
    Object& o = s.add(ObjectType::Mesh, "text", "Title");
    o.text = words;
    o.values[PositionY] = 1.2;
    for (int p : {ScaleX, ScaleY, ScaleZ}) o.values[size_t(p)] = 1.5;
    return o;
}

void ease(Object& o, Property p, double from, double to, double start, double end) {
    o.curves[p].insertKeyframe(start, from);
    o.curves[p].insertKeyframe(end, to);
    o.curves[p].applyInterpolationAt(start, KeyframeInterpolation::Bezier);
    o.curves[p].applyInterpolationAt(end, KeyframeInterpolation::Bezier);
}

Object& weather(Scene& s, const QString& kind, const QString& name, int count, double size) {
    Object& o = s.add(ObjectType::Particles, {}, name);
    o.particles = kind;
    o.count = count;
    o.size = size;
    o.values[PositionY] = 3;
    for (int p : {ScaleX, ScaleY, ScaleZ}) o.values[size_t(p)] = 7;
    paint(o, 1, 1, 1);
    return o;
}

} // namespace

const std::vector<Info>& all() {
    static const std::vector<Info> list = {
        {"spatial:metal-title", "Metal Title", "Extruded gold text that turns into place", false},
        {"spatial:neon-title", "Neon Title", "Glowing tube letters that flicker on", false},
        {"spatial:title-behind", "Title Behind Subject", "Large text that goes behind whoever stands in front", true},
        {"spatial:snow", "Snowfall", "Snow with real depth, behind and in front of the subject", true},
        {"spatial:rain", "Rain", "Streaks of rain that stop at the ground", true},
        {"spatial:dust", "Floating Dust", "Slow specks that catch the light", true},
        {"spatial:sparks", "Sparks", "A fountain of sparks that bounce off the ground", false},
        {"spatial:portal", "Portal", "A swirling gate that opens", false},
        {"spatial:hologram", "Hologram", "A turning projection with scan lines", false},
        {"spatial:wire-globe", "Wireframe Globe", "A turning globe of lines", false},
        {"spatial:fog", "Depth Fog", "Fog that gets thicker with distance", true},
        {"spatial:depth-blur", "Depth Blur", "Blurs what is not at the focus distance", true},
        {"spatial:parallax", "Depth Parallax", "Shifts near things against far ones for a slow 3D sway", true},
    };
    return list;
}

const Info* find(const QString& id) {
    for (const Info& i : all()) if (id == QLatin1String(i.id)) return &i;
    return nullptr;
}

Scene build(const QString& id, double length) {
    Scene s = Scene::starter();
    const QString kind = id.section(':', 1);
    const double in = std::min(1.0, length * 0.3);
    if (kind == "metal-title") {
        Object& o = title(s, "TITLE");
        o.depth = 0.3;
        paint(o, 1.0, 0.8, 0.42);
        o.values[Metallic] = 1;
        o.values[Roughness] = 0.24;
        ease(o, RotationY, -70, -8, 0, in);
        ease(o, Opacity, 0, 1, 0, in * 0.4);
        s.world.sky = QColor("#C9CDD6");
        s.world.reflections = 1.1;
    } else if (kind == "neon-title") {
        Object& o = title(s, "NEON");
        o.depth = 0.05;
        o.shading = Shading::Unlit;
        paint(o, 1.0, 0.18, 0.55);
        o.glow = 1.2;
        o.castShadow = false;
        const double on[] = {0, 0.08, 0.16, 0.22, 0.4, 0.46};
        for (int i = 0; i < 6; ++i) {
            o.curves[Emission].insertKeyframe(on[i] * in * 2, i % 2 ? 0.9 : 0.0, InterpolationMode::Step);
            o.curves[Opacity].insertKeyframe(on[i] * in * 2, i % 2 ? 1.0 : 0.15, InterpolationMode::Step);
        }
    } else if (kind == "title-behind") {
        Object& o = title(s, "BEHIND");
        o.depth = 0.25;
        paint(o, 0.96, 0.96, 0.94);
        o.values[Roughness] = 0.5;
        for (int p : {ScaleX, ScaleY, ScaleZ}) o.values[size_t(p)] = 1.9;
        o.values[PositionZ] = -2;
        o.values[PositionY] = 1.6;
    } else if (kind == "snow") {
        weather(s, "snow", "Snow", 1400, 0.03);
    } else if (kind == "rain") {
        Object& o = weather(s, "rain", "Rain", 2600, 0.014);
        o.values[Opacity] = 0.8;
        o.values[Emission] = 0.4;
    } else if (kind == "dust") {
        Object& o = weather(s, "dust", "Dust", 700, 0.02);
        o.values[PositionY] = 1.5;
        o.values[Opacity] = 0.8;
        o.values[Emission] = 0.5;
    } else if (kind == "sparks") {
        Object& o = s.add(ObjectType::Particles, {}, "Sparks");
        o.particles = "sparks";
        o.count = 400;
        o.size = 0.02;
        o.values[PositionY] = 0.6;
        paint(o, 1.0, 0.62, 0.22);
        o.values[Emission] = 2;
        o.glow = 0.6;
    } else if (kind == "portal") {
        Object& o = s.add(ObjectType::Mesh, "plane", "Portal");
        o.shading = Shading::Portal;
        o.glow = 0.7;
        o.castShadow = false;
        paint(o, 0.95, 0.5, 0.15);
        o.values[PositionY] = 1.3;
        ease(o, ScaleX, 0.01, 2.4, 0, in);
        ease(o, ScaleY, 0.01, 2.4, 0, in);
        const QString gate = o.id;
        // it lights up what is around it
        Object& light = s.add(ObjectType::Light, {}, "Portal light");
        light.light = LightKind::Point;
        light.castShadow = false;
        paint(light, 1.0, 0.55, 0.2);
        light.values[PositionY] = 1.3;
        light.values[PositionZ] = 0.6;
        light.values[Intensity] = 2;
    } else if (kind == "hologram") {
        Object& o = s.add(ObjectType::Mesh, "torus", "Hologram");
        o.shading = Shading::Hologram;
        o.glow = 0.6;
        o.segments = 48;
        o.castShadow = false;
        paint(o, 0.2, 0.8, 1.0);
        o.values[PositionY] = 1.3;
        o.values[RotationX] = 65;
        for (int p : {ScaleX, ScaleY, ScaleZ}) o.values[size_t(p)] = 1.6;
        o.curves[RotationY].insertKeyframe(0, 0);
        o.curves[RotationY].insertKeyframe(length, 60 * length);
    } else if (kind == "wire-globe") {
        Object& o = s.add(ObjectType::Mesh, "sphere", "Globe");
        o.shading = Shading::Wireframe;
        o.segments = 24;
        o.castShadow = false;
        o.glow = 0.3;
        paint(o, 0.75, 0.9, 1.0);
        o.values[PositionY] = 1.2;
        for (int p : {ScaleX, ScaleY, ScaleZ}) o.values[size_t(p)] = 2.4;
        o.curves[RotationY].insertKeyframe(0, 0);
        o.curves[RotationY].insertKeyframe(length, 30 * length);
    } else if (kind == "fog") {
        s.world.fog = true;
        s.world.fogStart = 3;
        s.world.fogDensity = 0.12;
    } else if (kind == "depth-blur") {
        s.footage = FootageEffect::Blur;
        s.footageAmount = 0.5;
        s.focus = 3;
    } else if (kind == "parallax") {
        s.footage = FootageEffect::Displace;
        s.footageAmount = 0.4;
        s.focus = 6;
    }
    return s;
}

} // namespace Spatial::Presets
