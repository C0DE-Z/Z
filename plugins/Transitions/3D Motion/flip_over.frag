#version 330 core
// @name Flip Over
// @category Transitions/3D Motion
// @desc The frame flips over like a card: A on the front, B on the back.
// @param perspective Perspective 1.2 8.0 2.5
// @param vertical Flip Vertically 0.0 1.0 0.0 bool
// @param backgroundLevel Background Brightness 0.0 1.0 0.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float perspective;
uniform float vertical;
uniform float backgroundLevel;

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
void main() {
    if (progress <= 0.0) { FragColor = sampleA(TexCoord); return; }
    if (progress >= 1.0) { FragColor = sampleB(TexCoord); return; }
    vec2 s = TexCoord - 0.5;
    bool vert = vertical > 0.5;
    if (vert) s = s.yx;
    float eased = progress * progress * (3.0 - 2.0 * progress);
    float angle = eased * 3.14159265359;
    vec3 origin = vec3(0.0, 0.0, -perspective);
    vec3 ray = normalize(vec3(s, perspective));
    vec3 normal = vec3(sin(angle), 0.0, -cos(angle));
    vec3 axisU = vec3(cos(angle), 0.0, sin(angle));
    float denom = dot(ray, normal);
    vec4 color = vec4(vec3(backgroundLevel), 1.0);
    if (abs(denom) > 1e-5) {
        float t = dot(-origin, normal) / denom;
        vec3 hit = origin + ray * t;
        vec2 uv = vec2(dot(hit, axisU), hit.y) + 0.5;
        if (t > 0.0 && all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0)))) {
            bool front = angle < 1.57079632679;
            vec2 local = front ? uv : vec2(1.0 - uv.x, uv.y);
            vec2 sampleUv = vert ? local.yx : local;
            color = front ? sampleA(sampleUv) : sampleB(sampleUv);
        }
    }
    FragColor = color;
}
