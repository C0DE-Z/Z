#pragma once

// glsl 330 sources of the scene renderer
namespace Spatial::Shaders {

inline constexpr const char* kFull = R"(#version 330 core
out vec2 vUv;
void main() {
    vUv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(vUv * 2.0 - 1.0, 0.0, 1.0);
}
)";

// shared by everything that has to know how far away the footage is
inline constexpr const char* kFootage = R"(
uniform bool uDepthOn;
uniform sampler2D uDepth;
uniform vec4 uFootageRect; // left top width height of the canvas
uniform vec4 uDepthRange;  // 1/far 1/near low high
uniform vec2 uDepthShape;  // gamma bias
uniform vec2 uCanvas;
vec2 footageUv() {
    vec2 p = vec2(gl_FragCoord.x / uCanvas.x, 1.0 - gl_FragCoord.y / uCanvas.y);
    return (p - uFootageRect.xy) / uFootageRect.zw;
}
uniform sampler2D uSubjects; // how much of a cut out subject, times its value, the value behind
uniform int uCutOut;         // 0 no, 1 whole subjects, 2 nothing else hides anything
float distanceFor(float value) {
    float v = clamp((value - uDepthRange.z) / max(1e-6, uDepthRange.w - uDepthRange.z), 0.0, 1.0);
    return 1.0 / mix(uDepthRange.x, uDepthRange.y, pow(v, uDepthShape.x)) + uDepthShape.y;
}
float footageDistance(vec2 uv) { return distanceFor(texture(uDepth, uv).r); }
// what is left of something this far away. a subject is compared to the object as a whole, and
// its distance is good enough to go without the offset
float uncovered(vec2 uv, float mine, float whole, float softness) {
    float open = 1.0;
    if (uCutOut < 2) {
        float wall = uCutOut == 1 ? distanceFor(texture(uSubjects, uv).b) : footageDistance(uv), edge = max(1e-4, wall * softness);
        open = 1.0 - smoothstep(wall - edge, wall + edge, mine);
    }
    if (uCutOut > 0) {
        vec3 s = texture(uSubjects, uv).rgb;
        if (s.r > 0.004) {
            // nobody stands inside the object, so a close call goes to the subject
            float there = distanceFor(s.g / s.r) * 0.92, edge = max(1e-4, there * softness);
            open *= 1.0 - clamp(s.r, 0.0, 1.0) * smoothstep(there - edge, there + edge, whole);
        }
    }
    return open;
}
bool onFootage(vec2 uv) { return all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0))); }
vec3 toLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)); }
vec3 toScreen(vec3 c) { return mix(c * 12.92, 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c)); }
)";

inline constexpr const char* kMeshVertex = R"(#version 330 core
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aColor;
uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProjection;
uniform mat3 uNormal;
uniform float uPointSize;
out Varying { vec3 world; vec3 normal; vec2 uv; vec4 color; float distance; } o;
void main() {
    vec4 world = uModel * vec4(aPosition, 1.0);
    vec4 eye = uView * world;
    o.world = world.xyz;
    o.normal = uNormal * aNormal;
    o.uv = aUv;
    o.color = aColor;
    o.distance = -eye.z;
    gl_Position = uProjection * eye;
    gl_PointSize = clamp(uPointSize / max(0.01, gl_Position.w), 1.0, 64.0);
}
)";

inline constexpr const char* kWireGeometry = R"(#version 330 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in Varying { vec3 world; vec3 normal; vec2 uv; vec4 color; float distance; } i[];
out Varying { vec3 world; vec3 normal; vec2 uv; vec4 color; float distance; } o;
out vec3 vEdge;
void main() {
    for (int k = 0; k < 3; ++k) {
        o.world = i[k].world; o.normal = i[k].normal; o.uv = i[k].uv; o.color = i[k].color; o.distance = i[k].distance;
        vEdge = vec3(k == 0, k == 1, k == 2);
        gl_Position = gl_in[k].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
}
)";

inline constexpr const char* kMeshFragment = R"(
in Varying { vec3 world; vec3 normal; vec2 uv; vec4 color; float distance; } i;
#ifdef WIRE
in vec3 vEdge;
#endif
layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oGlow;
uniform int uShading;
uniform vec4 uBase;
uniform float uMetallic;
uniform float uRoughness;
uniform vec3 uEmission;
uniform float uGlow;
uniform bool uTextured;
uniform sampler2D uTexture;
uniform vec3 uTexturePlace; // offset scale
uniform vec3 uEye;
uniform float uTime;
uniform bool uOccluded;
uniform float uOcclusionBias;
uniform float uMiddle; // distance of the whole object, 0 when it is too deep for one
uniform float uDepthSoftness;
uniform bool uReceive;
uniform int uLights;
uniform vec4 uLightPosition[8];  // w: 0 sun, 1 point, 2 spot, 3 area
uniform vec4 uLightDirection[8]; // w: cosine of the outer cone
uniform vec4 uLightColor[8];     // w: cosine of the inner cone
uniform vec4 uLightShape[8];     // range, size, shadow layer or -1, texel of blur
uniform mat4 uLightMatrix[4];
uniform sampler2DArrayShadow uShadow;
uniform float uShadowStrength;
uniform int uShadowTaps;
uniform vec3 uSky;
uniform vec3 uGround;
uniform float uAmbient;
uniform bool uEnvironmentOn;
uniform sampler2D uEnvironment;
uniform vec3 uEnvironmentShape; // turn, last mip, reflection strength
uniform vec4 uFog;              // colour, on
uniform vec2 uFogShape;
uniform vec3 uShadowColor;
const float PI = 3.14159265;

float hash(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
float noise(vec2 p) {
    vec2 c = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    vec4 k = vec4(dot(c, vec2(127.1, 311.7)), dot(c + vec2(1, 0), vec2(127.1, 311.7)), dot(c + vec2(0, 1), vec2(127.1, 311.7)), dot(c + vec2(1, 1), vec2(127.1, 311.7)));
    vec4 h = fract(sin(k) * 43758.5453);
    return mix(mix(h.x, h.y, f.x), mix(h.z, h.w, f.x), f.y);
}

vec3 environment(vec3 d, float lod, float rough) {
    if (!uEnvironmentOn) {
        vec3 c = mix(uGround, uSky, smoothstep(-0.35, 0.35, d.y));
        if (rough > 0.99) return c;
        // two soft boxes and a dark horizon, metal looks dead without something to mirror
        float blur = 0.08 + rough * 0.6, keep = 1.0 - rough * 0.8;
        float over = smoothstep(0.45 - blur, 0.45 + blur, d.y) * (1.0 - smoothstep(0.85 - blur, 0.85 + blur, d.y));
        float side = smoothstep(0.72 - blur, 0.72 + blur, dot(d, normalize(vec3(-0.5, 0.3, 0.8))));
        float dark = 1.0 - smoothstep(0.0, 0.22 + blur, abs(d.y + 0.22));
        float front = smoothstep(0.55, 0.98, d.z) * smoothstep(-0.35, 0.3, d.y);
        return mix(c, uSky * (1.0 - 0.75 * dark) + uSky * 2.2 * over + uSky * 1.6 * side + uSky * 1.1 * front, keep);
    }
    vec2 uv = vec2(atan(d.x, -d.z) / (2.0 * PI) + 0.5 + uEnvironmentShape.x, acos(clamp(d.y, -1.0, 1.0)) / PI);
    return textureLod(uEnvironment, uv, lod).rgb;
}

float shadow(int light, vec3 n, vec3 l) {
    int layer = int(uLightShape[light].z);
    if (layer < 0 || !uReceive) return 1.0;
    float slope = 1.0 - clamp(dot(n, l), 0.0, 1.0);
    vec4 p = uLightMatrix[layer] * vec4(i.world + n * uLightShape[light].w * (1.0 + 3.0 * slope), 1.0);
    vec3 s = p.xyz / p.w * 0.5 + 0.5;
    if (any(lessThan(s, vec3(0.0))) || any(greaterThan(s, vec3(1.0)))) return 1.0;
    float turn = hash(gl_FragCoord.xy) * 2.0 * PI, lit = 0.0;
    float radius = uLightShape[light].y;
    for (int k = 0; k < uShadowTaps; ++k) {
        float r = sqrt((float(k) + 0.5) / float(uShadowTaps)) * radius, a = float(k) * 2.39996 + turn;
        lit += texture(uShadow, vec4(s.xy + vec2(cos(a), sin(a)) * r, float(layer), s.z - 0.0004));
    }
    return mix(1.0, lit / float(uShadowTaps), uShadowStrength);
}

vec3 softClip(vec3 c) {
    vec3 over = max(c - 0.8, vec3(0.0));
    return min(c, vec3(0.8)) + 0.2 * (1.0 - exp(-over * 5.0));
}

void main() {
    float cover = 1.0;
    vec2 seen = footageUv();
    if (uDepthOn && uOccluded && onFootage(seen)) {
        // a catcher lies on the footage itself so only things well in front of it count
        float mine = uShading == 5 ? i.distance * 0.82 : i.distance;
        cover = uncovered(seen, mine - uOcclusionBias, uMiddle > 0.0 ? uMiddle : i.distance, uDepthSoftness);
        if (cover < 0.004) discard;
    }
    oGlow = vec4(0.0);
    if (uShading == 6) { oColor = vec4(0.0); return; }
    vec3 n = normalize(i.normal);
    if (!gl_FrontFacing) n = -n;
    vec3 v = normalize(uEye - i.world);
    vec4 base = vec4(toLinear(uBase.rgb), uBase.a) * vec4(toLinear(i.color.rgb), i.color.a);
    vec2 uv = i.uv * uTexturePlace.z + uTexturePlace.xy;
    if (uTextured) {
        vec4 t = texture(uTexture, uv);
        base *= vec4(t.rgb, t.a);
    }
    vec3 emitted = toLinear(uEmission);
    float alpha = base.a * cover;

    if (uShading == 5) {
        // only the light that is missing
        float lost = 0.0, total = 0.0;
        for (int k = 0; k < uLights; ++k) {
            if (uLightShape[k].z < 0.0) continue;
            vec3 l = uLightPosition[k].w < 0.5 ? -uLightDirection[k].xyz : normalize(uLightPosition[k].xyz - i.world);
            float facing = max(0.0, dot(n, l)), weight = max(max(uLightColor[k].r, uLightColor[k].g), uLightColor[k].b) * facing;
            if (uLightPosition[k].w > 1.5) weight *= smoothstep(uLightDirection[k].w, uLightColor[k].w, dot(-l, uLightDirection[k].xyz));
            lost += (1.0 - shadow(k, n, l)) * weight;
            total += weight;
        }
        float a = total > 0.0 ? clamp(lost / total, 0.0, 1.0) * alpha : 0.0;
        oColor = vec4(uShadowColor * a, a);
        return;
    }

    vec3 lit = vec3(0.0);
#ifdef WIRE
    vec3 width = fwidth(vEdge);
    vec3 near = smoothstep(vec3(0.0), width * 1.6, vEdge);
    float line = 1.0 - min(near.x, min(near.y, near.z));
    if (line < 0.02) discard;
    alpha *= line;
    lit = base.rgb;
#else
    if (uShading == 1) {
        lit = base.rgb;
    } else if (uShading == 3) {
        // hologram: rim light, moving scan lines, a bit of flicker
        float rim = pow(1.0 - abs(dot(n, v)), 2.0);
        float scan = 0.55 + 0.45 * sin(i.world.y * 90.0 - uTime * 6.0);
        float sweep = smoothstep(0.92, 1.0, fract(i.world.y * 0.35 - uTime * 0.4));
        float flicker = 0.9 + 0.1 * noise(vec2(uTime * 24.0, 3.0));
        float strength = (0.15 + 0.85 * rim) * scan * flicker + sweep * 0.8;
        lit = base.rgb * (0.6 + strength * 1.4);
        alpha *= clamp(strength, 0.0, 1.0);
        emitted += base.rgb * strength;
    } else if (uShading == 4) {
        // portal: a swirl that pulls towards the middle and burns at the rim
        vec2 p = i.uv * 2.0 - 1.0;
        float r = length(p), a = atan(p.y, p.x);
        if (r > 1.0) discard;
        float swirl = a + 3.5 * (1.0 - r) + uTime * 0.7;
        float smoke = noise(vec2(cos(swirl), sin(swirl)) * (2.5 + r * 3.0) + uTime * 0.35) * 0.65 + noise(vec2(cos(swirl * 2.0), sin(swirl * 2.0)) * 5.0 - uTime * 0.6) * 0.35;
        float ragged = 0.93 + 0.05 * noise(vec2(a * 4.0, uTime * 2.0));
        float rim = smoothstep(0.6, ragged, r) * (1.0 - smoothstep(ragged, ragged + 0.05, r));
        vec3 inside = uTextured ? texture(uTexture, uv + (smoke - 0.5) * 0.08 * (1.0 - r)).rgb : base.rgb * smoke * smoke * (0.2 + r);
        lit = inside + base.rgb * rim * 1.2;
        emitted += base.rgb * rim * 0.8;
        alpha *= 1.0 - smoothstep(ragged, ragged + 0.05, r);
    } else {
        float rough = clamp(uRoughness, 0.03, 1.0), a2 = pow(rough, 4.0);
        vec3 f0 = mix(vec3(0.04), base.rgb, uMetallic), diffuse = base.rgb * (1.0 - uMetallic);
        float nv = max(1e-3, dot(n, v));
        for (int k = 0; k < uLights; ++k) {
            float kind = uLightPosition[k].w, fade = 1.0, spread = a2;
            vec3 l = -uLightDirection[k].xyz;
            if (kind > 0.5) {
                vec3 to = uLightPosition[k].xyz - i.world;
                float d2 = max(1e-4, dot(to, to)), d = sqrt(d2);
                l = to / d;
                float edge = clamp(1.0 - pow(d / uLightShape[k].x, 4.0), 0.0, 1.0);
                fade = edge * edge / max(d2, 0.01);
                if (kind > 1.5) fade *= smoothstep(uLightDirection[k].w, uLightColor[k].w, dot(-l, uLightDirection[k].xyz));
                if (kind > 2.5) spread = clamp(a2 + uLightShape[k].y * 0.5, 0.0, 1.0);
            }
            float nl = dot(n, l);
            if (nl <= 0.0 || fade <= 0.0) continue;
            vec3 h = normalize(l + v);
            float nh = max(0.0, dot(n, h)), vh = max(0.0, dot(v, h)), q = nh * nh * (spread - 1.0) + 1.0;
            float gv = nl * sqrt(nv * nv * (1.0 - spread) + spread) + nv * sqrt(nl * nl * (1.0 - spread) + spread);
            vec3 f = f0 + (1.0 - f0) * pow(1.0 - vh, 5.0);
            vec3 specular = f * (spread / (PI * q * q)) * 0.5 / max(1e-4, gv);
            lit += ((1.0 - f) * diffuse / PI + specular) * uLightColor[k].rgb * fade * nl * shadow(k, n, l);
        }
        vec3 f = f0 + (max(vec3(1.0 - rough), f0) - f0) * pow(1.0 - nv, 5.0);
        lit += uAmbient * (diffuse * environment(n, uEnvironmentShape.y - 1.5, 1.0) + f * uEnvironmentShape.z * environment(reflect(-v, n), rough * (uEnvironmentShape.y - 1.0), rough * 0.98));
        lit = softClip(lit);
    }
#endif
    lit += emitted;
    if (uFog.a > 0.5) {
        float f = 1.0 - exp(-max(0.0, i.distance - uFogShape.x) * uFogShape.y);
        lit = mix(lit, toLinear(uFog.rgb), f);
        emitted *= 1.0 - f;
    }
    oColor = vec4(lit * alpha, alpha);
    oGlow = vec4((emitted + lit * 0.25) * uGlow * alpha, 1.0);
}
)";

inline constexpr const char* kShadowFragment = R"(#version 330 core
void main() {}
)";

inline constexpr const char* kPointFragment = R"(
in Varying { vec3 world; vec3 normal; vec2 uv; vec4 color; float distance; } i;
layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oGlow;
uniform vec4 uBase;
uniform float uGlow;
void main() {
    vec2 p = gl_PointCoord * 2.0 - 1.0;
    if (dot(p, p) > 1.0) discard;
    vec3 c = toLinear(i.color.rgb) * toLinear(uBase.rgb);
    oColor = vec4(c, 1.0) * uBase.a;
    oGlow = vec4(c * uGlow, 1.0);
}
)";

inline constexpr const char* kParticleVertex = R"(#version 330 core
layout(location = 0) in vec4 aPlace;  // position size
layout(location = 1) in vec4 aStreak; // streak alpha
uniform mat4 uView;
uniform mat4 uProjection;
out vec2 vAt;
out float vAlpha;
out float vDistance;
void main() {
    vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0 - 1.0;
    vec4 eye = uView * vec4(aPlace.xyz, 1.0);
    vec3 streak = mat3(uView) * aStreak.xyz;
    vec2 along = length(streak.xy) > 1e-5 ? normalize(streak.xy) : vec2(0.0, 1.0);
    eye.xy += (vec2(along.y, -along.x) * c.x + along * c.y) * aPlace.w * 0.5;
    if (c.y > 0.0) eye.xyz += streak;
    vAt = c;
    vAlpha = aStreak.w;
    vDistance = -eye.z;
    gl_Position = uProjection * eye;
}
)";

inline constexpr const char* kParticleFragment = R"(
in vec2 vAt;
in float vAlpha;
in float vDistance;
layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oGlow;
uniform vec4 uBase;
uniform float uGlow;
uniform float uEmissionPower;
uniform bool uAdd;
uniform bool uOccluded;
uniform float uOcclusionBias;
uniform float uDepthSoftness;
uniform vec4 uFog;
uniform vec2 uFogShape;
void main() {
    float a = exp(-dot(vAt, vAt) * 3.0) * vAlpha * uBase.a;
    if (dot(vAt, vAt) > 1.0) a *= max(0.0, 1.0 - (dot(vAt, vAt) - 1.0) * 4.0);
    vec2 seen = footageUv();
    if (uDepthOn && uOccluded && onFootage(seen)) {
        a *= uncovered(seen, vDistance - uOcclusionBias, vDistance, uDepthSoftness);
    }
    // dont slap a particle in the lens
    a *= smoothstep(0.05, 0.4, vDistance);
    if (a < 0.002) discard;
    vec3 c = toLinear(uBase.rgb) * (1.0 + uEmissionPower);
    if (uFog.a > 0.5) c = mix(c, toLinear(uFog.rgb), 1.0 - exp(-max(0.0, vDistance - uFogShape.x) * uFogShape.y));
    oColor = vec4(c * a, uAdd ? 0.0 : a);
    oGlow = vec4(c * a * uGlow, 1.0);
}
)";

inline constexpr const char* kGridVertex = R"(#version 330 core
uniform mat4 uView;
uniform mat4 uProjection;
uniform vec3 uCentre;
uniform float uExtent;
out vec3 vWorld;
void main() {
    vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0 - 1.0;
    vWorld = vec3(uCentre.x + c.x * uExtent, 0.0, uCentre.z + c.y * uExtent);
    gl_Position = uProjection * uView * vec4(vWorld, 1.0);
}
)";

inline constexpr const char* kGridFragment = R"(#version 330 core
in vec3 vWorld;
layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oGlow;
uniform vec3 uCentre;
uniform float uExtent;
uniform vec3 uLine;
float lines(vec2 p, float step) {
    vec2 q = p / step, w = fwidth(q);
    vec2 d = abs(fract(q - 0.5) - 0.5) / max(w, vec2(1e-6));
    return (1.0 - min(min(d.x, d.y), 1.0)) * clamp(1.0 - max(w.x, w.y) * 1.5, 0.0, 1.0);
}
void main() {
    float fade = 1.0 - smoothstep(0.2, 1.0, length(vWorld.xz - uCentre.xz) / uExtent);
    float a = max(lines(vWorld.xz, 1.0) * 0.35, lines(vWorld.xz, 10.0) * 0.6);
    vec3 c = uLine;
    vec2 w = fwidth(vWorld.xz);
    if (abs(vWorld.z) < w.y * 1.2) { c = vec3(0.75, 0.12, 0.14); a = 0.9; }
    if (abs(vWorld.x) < w.x * 1.2) { c = vec3(0.12, 0.3, 0.85); a = 0.9; }
    a *= fade;
    if (a < 0.004) discard;
    oColor = vec4(c * a, a);
    oGlow = vec4(0.0);
}
)";

inline constexpr const char* kBackdropFragment = R"(
in vec2 vUv;
layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oGlow;
uniform sampler2D uPicture;
uniform bool uPictureOn;
uniform int uEffect; // none blur displace grey colour
uniform float uAmount;
uniform float uFocus;
uniform float uTime;
uniform vec4 uFog;
uniform vec2 uFogShape;
uniform int uTaps;
vec3 look(vec2 uv) { return toLinear(texture(uPicture, vec2(uv.x, 1.0 - uv.y)).rgb); }
float blurAt(vec2 uv) { return clamp(abs(1.0 / footageDistance(uv) - 1.0 / uFocus) * uFocus, 0.0, 1.0); }
vec3 warm(float v) {
    return clamp(vec3(1.5 - abs(4.0 * v - 3.0), 1.5 - abs(4.0 * v - 2.0), 1.5 - abs(4.0 * v - 1.0)), 0.0, 1.0);
}
void main() {
    oGlow = vec4(0.0);
    oColor = vec4(0.0);
    vec2 uv = footageUv();
    if (!onFootage(uv)) return;
    if (uPictureOn) {
        vec3 c = look(uv);
        if (uDepthOn && uEffect == 1) {
            float here = blurAt(uv), mine = footageDistance(uv);
            vec2 reach = vec2(uCanvas.y / uCanvas.x, 1.0) * uAmount * 0.045;
            float turn = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 6.2831853, sum = 1.0;
            for (int k = 0; k < uTaps; ++k) {
                float r = sqrt((float(k) + 0.5) / float(uTaps)), a = float(k) * 2.39996 + turn;
                vec2 at = clamp(uv + vec2(cos(a), sin(a)) * r * reach, vec2(0.001), vec2(0.999));
                float b = blurAt(at);
                // something sharp in front must not bleed into the blur behind it
                float w = footageDistance(at) < mine ? smoothstep(r - 0.1, r + 0.1, b) : smoothstep(r - 0.1, r + 0.1, min(b, here));
                c += look(at) * w;
                sum += w;
            }
            c /= sum;
        } else if (uDepthOn && uEffect == 2) {
            vec2 sway = vec2(sin(uTime * 0.9), 0.5 * cos(uTime * 0.7)) * uAmount * 0.05, at = uv;
            for (int k = 0; k < 8; ++k) at = uv - sway * clamp((1.0 / footageDistance(at) - 1.0 / uFocus) * uFocus, -1.0, 1.0);
            c = look(clamp(at, vec2(0.0), vec2(1.0)));
        } else if (uDepthOn && uEffect >= 3) {
            float v = texture(uDepth, uv).r;
            v = clamp((v - uDepthRange.z) / max(1e-6, uDepthRange.w - uDepthRange.z), 0.0, 1.0);
            c = mix(c, toLinear(uEffect == 3 ? vec3(v) : warm(v)), uAmount);
        }
        oColor = vec4(c, 1.0);
    }
    if (uDepthOn && uFog.a > 0.5) {
        float f = 1.0 - exp(-max(0.0, footageDistance(uv) - uFogShape.x) * uFogShape.y);
        oColor = oColor * (1.0 - f) + vec4(toLinear(uFog.rgb), 1.0) * f;
    }
}
)";

inline constexpr const char* kOcclusionFragment = R"(#version 330 core
in vec2 vUv;
out vec4 oColor;
uniform sampler2D uSceneDepth;
uniform mat4 uProjection;
uniform mat4 uInverse;
uniform float uRadius;
uniform int uTaps;
vec3 eyeAt(vec2 uv, float d) {
    vec4 p = uInverse * vec4(vec3(uv, d) * 2.0 - 1.0, 1.0);
    return p.xyz / p.w;
}
void main() {
    float d = texture(uSceneDepth, vUv).r;
    oColor = vec4(1.0);
    if (d >= 1.0) return;
    vec3 p = eyeAt(vUv, d);
    vec2 texel = 1.0 / vec2(textureSize(uSceneDepth, 0));
    // the closer neighbour on each side keeps normals clean at silhouettes
    vec3 l = p - eyeAt(vUv - vec2(texel.x, 0), texture(uSceneDepth, vUv - vec2(texel.x, 0)).r), r = eyeAt(vUv + vec2(texel.x, 0), texture(uSceneDepth, vUv + vec2(texel.x, 0)).r) - p;
    vec3 b = p - eyeAt(vUv - vec2(0, texel.y), texture(uSceneDepth, vUv - vec2(0, texel.y)).r), t = eyeAt(vUv + vec2(0, texel.y), texture(uSceneDepth, vUv + vec2(0, texel.y)).r) - p;
    vec3 n = normalize(cross(abs(l.z) < abs(r.z) ? l : r, abs(b.z) < abs(t.z) ? b : t));
    float turn = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 6.2831853, dark = 0.0;
    for (int k = 0; k < uTaps; ++k) {
        float f = (float(k) + 0.5) / float(uTaps), a = float(k) * 2.39996 + turn, z = 1.0 - f;
        vec3 q = vec3(cos(a) * sqrt(1.0 - z * z), sin(a) * sqrt(1.0 - z * z), z);
        vec3 side = normalize(abs(n.y) < 0.9 ? cross(n, vec3(0, 1, 0)) : cross(n, vec3(1, 0, 0)));
        vec3 s = p + n * uRadius * 0.03 + mat3(side, cross(n, side), n) * q * uRadius * mix(0.1, 1.0, fract(float(k) * 0.618));
        vec4 c = uProjection * vec4(s, 1.0);
        vec2 uv = c.xy / c.w * 0.5 + 0.5;
        float there = eyeAt(uv, texture(uSceneDepth, uv).r).z;
        dark += step(s.z + uRadius * 0.02, there) * smoothstep(0.0, 1.0, uRadius / max(1e-4, abs(p.z - there)));
    }
    oColor = vec4(1.0 - dark / float(uTaps));
}
)";

inline constexpr const char* kOcclusionApply = R"(#version 330 core
in vec2 vUv;
out vec4 oColor;
uniform sampler2D uOcclusion;
uniform sampler2D uSceneDepth;
uniform float uStrength;
void main() {
    vec2 texel = 1.0 / vec2(textureSize(uOcclusion, 0));
    float here = texture(uSceneDepth, vUv).r;
    if (here >= 1.0) discard;
    float mine = 1.0 / max(1e-6, 1.0 - here), sum = 0.0, total = 0.0;
    for (int y = -2; y <= 1; ++y) for (int x = -2; x <= 1; ++x) {
        vec2 uv = vUv + (vec2(x, y) + 0.5) * texel;
        float w = exp(-abs(1.0 / max(1e-6, 1.0 - texture(uSceneDepth, uv).r) - mine) / mine * 40.0) + 1e-4;
        sum += texture(uOcclusion, uv).r * w;
        total += w;
    }
    oColor = vec4(vec3(clamp(1.0 - (1.0 - sum / total) * uStrength, 0.0, 1.0)), 1.0);
}
)";

inline constexpr const char* kBlurFragment = R"(#version 330 core
in vec2 vUv;
out vec4 oColor;
uniform sampler2D uPicture;
uniform vec2 uStep;
void main() {
    vec3 c = texture(uPicture, vUv).rgb * 0.1964826;
    c += (texture(uPicture, vUv + uStep * 1.4117647).rgb + texture(uPicture, vUv - uStep * 1.4117647).rgb) * 0.2969069;
    c += (texture(uPicture, vUv + uStep * 3.2941176).rgb + texture(uPicture, vUv - uStep * 3.2941176).rgb) * 0.0944704;
    c += (texture(uPicture, vUv + uStep * 5.1764706).rgb + texture(uPicture, vUv - uStep * 5.1764706).rgb) * 0.0103813;
    oColor = vec4(c, 1.0);
}
)";

inline constexpr const char* kMaskFragment = R"(
in Varying { vec3 world; vec3 normal; vec2 uv; vec4 color; float distance; } i;
layout(location = 0) out vec4 oColor;
uniform bool uOccluded;
uniform float uOcclusionBias;
uniform float uDepthSoftness;
void main() {
    float cover = 1.0;
    vec2 seen = footageUv();
    if (uDepthOn && uOccluded && onFootage(seen)) {
        cover = uncovered(seen, i.distance - uOcclusionBias, i.distance, 1e-4);
        if (cover < 0.5) discard;
    }
    oColor = vec4(1.0);
}
)";

inline constexpr const char* kOutlineFragment = R"(#version 330 core
in vec2 vUv;
out vec4 oColor;
uniform sampler2D uMask;
uniform vec4 uColor;
uniform float uWidth;
void main() {
    vec2 texel = 1.0 / vec2(textureSize(uMask, 0));
    float inside = texture(uMask, vUv).r, most = 0.0;
    for (int ring = 1; ring <= 3; ++ring) for (int k = 0; k < 16; ++k) {
        float a = float(k) * 0.3926991;
        most = max(most, texture(uMask, vUv + vec2(cos(a), sin(a)) * texel * uWidth * float(ring) / 3.0).r);
    }
    float a = clamp(most - inside, 0.0, 1.0) * uColor.a;
    if (a < 0.004) discard;
    oColor = vec4(uColor.rgb * a, a);
}
)";

inline constexpr const char* kFinishFragment = R"(#version 330 core
in vec2 vUv;
out vec4 oColor;
uniform sampler2D uScene;
uniform bool uGlowOn;
uniform sampler2D uGlowNear;
uniform sampler2D uGlowMid;
uniform sampler2D uGlowFar;
vec3 toScreen(vec3 c) { return mix(c * 12.92, 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c)); }
void main() {
    vec4 c = texture(uScene, vUv);
    if (uGlowOn) {
        vec3 g = texture(uGlowNear, vUv).rgb * 0.5 + texture(uGlowMid, vUv).rgb * 0.3 + texture(uGlowFar, vUv).rgb * 0.15;
        c.rgb += max(g - 0.003, vec3(0.0)); // or the tail of it tints the whole layer
    }
    // light that adds up needs some coverage to survive as a layer
    float a = clamp(max(c.a, max(c.r, max(c.g, c.b))), 0.0, 1.0);
    vec3 rgb = a > 0.0 ? toScreen(clamp(c.rgb / a, 0.0, 1.0)) : vec3(0.0);
    oColor = vec4(rgb, a);
}
)";

} // namespace Spatial::Shaders
