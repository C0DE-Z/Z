#version 330 core
// @name Cube Spin
// @category Transitions/3D Motion
// @desc A and B sit on two sides of a cube that turns.
// @param perspective Perspective 1.2 8.0 2.5
// @param shading Shading 0.0 1.0 0.4
// @param vertical Spin Vertically 0.0 1.0 0.0 bool
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float perspective;
uniform float shading;
uniform float vertical;

// Weight of B for a reveal driven by `value` (0..1 over the frame): B where
// value is below the moving edge. Exactly A at progress 0, B at progress 1.
float reveal(float value, float soft) {
    float s = max(soft, 1e-4);
    float edge = mix(-s, 1.0 + s, progress);
    return 1.0 - smoothstep(edge - s, edge + s, clamp(value, 0.0, 1.0));
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec4 sampleA(vec2 uv) { return texture(videoTexture, uv); }
vec4 sampleB(vec2 uv) { return texture(videoTexture2, uv); }
// Ray against the two rotated faces of a unit cube centered at z = 0.5 (the
// front face at rest fills the frame exactly).
bool face(vec3 origin, vec3 ray, vec3 center, vec3 normal, vec3 axisU, vec3 axisV, out vec2 uv, out float t) {
    float denom = dot(ray, normal);
    if (denom >= -1e-5) return false;
    t = dot(center - origin, normal) / denom;
    if (t <= 0.0) return false;
    vec3 hit = origin + ray * t - center;
    uv = vec2(dot(hit, axisU), dot(hit, axisV)) + 0.5;
    return all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0)));
}

vec3 rotateY(vec3 v, float a) { return vec3(v.x * cos(a) + v.z * sin(a), v.y, -v.x * sin(a) + v.z * cos(a)); }

void main() {
    if (progress <= 0.0) { FragColor = sampleA(TexCoord); return; }
    if (progress >= 1.0) { FragColor = sampleB(TexCoord); return; }
    vec2 s = TexCoord - 0.5;
    bool vert = vertical > 0.5;
    if (vert) s = s.yx;
    float eased = progress * progress * (3.0 - 2.0 * progress);
    float angle = eased * 1.57079632679;
    vec3 origin = vec3(0.0, 0.0, -perspective);
    vec3 ray = normalize(vec3(s, perspective));
    vec3 cubeCenter = vec3(0.0, 0.0, 0.5);
    vec2 uvA;
    vec2 uvB;
    float tA = 1e9;
    float tB = 1e9;
    bool hitA = face(origin, ray, cubeCenter + rotateY(vec3(0.0, 0.0, -0.5), angle), rotateY(vec3(0.0, 0.0, -1.0), angle),
                     rotateY(vec3(1.0, 0.0, 0.0), angle), vec3(0.0, 1.0, 0.0), uvA, tA);
    bool hitB = face(origin, ray, cubeCenter + rotateY(vec3(0.5, 0.0, 0.0), angle), rotateY(vec3(1.0, 0.0, 0.0), angle),
                     rotateY(vec3(0.0, 0.0, 1.0), angle), vec3(0.0, 1.0, 0.0), uvB, tB);
    vec4 color = vec4(0.0, 0.0, 0.0, 1.0);
    if (hitA && (!hitB || tA < tB)) {
        vec2 uv = vert ? uvA.yx : uvA;
        color = sampleA(uv) * vec4(vec3(1.0 - shading * sin(angle)), 1.0);
    } else if (hitB) {
        vec2 uv = vert ? uvB.yx : uvB;
        color = sampleB(uv) * vec4(vec3(1.0 - shading * cos(angle)), 1.0);
    }
    FragColor = color;
}
