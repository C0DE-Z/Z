#version 330 core
// @name Iris Shapes
// @category Transitions/Iris
// @desc B opens out from the center in a box, cross, star or heart.
// @param shape Shape (0 Box 1 Cross 2 Star 3 Heart) 0.0 3.0 0.0
// @param softness Edge Softness 0.0 0.2 0.01
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float shape;
uniform float softness;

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
float star(vec2 p) {
    float a = atan(p.y, p.x);
    float r = length(p);
    float k = 0.5 + 0.5 * cos(a * 5.0);
    return r / mix(0.45, 1.0, k);
}

float heart(vec2 p) {
    p.y = -p.y + 0.25;
    p *= 1.2;
    float a = p.x * p.x + p.y * p.y - 0.3;
    return clamp((a * a * a - p.x * p.x * p.y * p.y * p.y) * 10.0 + 0.5, 0.0, 2.0);
}

void main() {
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 d = (vec2(TexCoord.x, 1.0 - TexCoord.y) - 0.5) * aspect;
    int s = int(floor(shape + 0.5));
    float size;
    if (s == 1) size = min(max(abs(d.x) * 3.0, abs(d.y)), max(abs(d.x), abs(d.y) * 3.0));
    else if (s == 2) size = star(d);
    else if (s == 3) size = length(d) * 0.6 + 0.4 * heart(d) * length(d);
    else size = max(abs(d.x) / aspect.x, abs(d.y));
    float extent = s == 0 ? 0.5 : 1.3;
    FragColor = mix(sampleA(TexCoord), sampleB(TexCoord), reveal(clamp(size / extent, 0.0, 1.0), softness));
}
