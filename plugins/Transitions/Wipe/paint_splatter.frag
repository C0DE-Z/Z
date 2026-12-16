#version 330 core
// @name Paint Splatter
// @category Transitions/Wipe
// @desc B splashes in as growing blots of paint.
// @param blotSize Blot Size 1.0 20.0 6.0
// @param seed Random Seed 0.0 100.0 3.0
// @param softness Edge Softness 0.0 0.2 0.02
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float blotSize;
uniform float seed;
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
float noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + vec2(1.0, 0.0)), f.x), mix(hash12(i + vec2(0.0, 1.0)), hash12(i + 1.0), f.x), f.y);
}

void main() {
    vec2 p = vec2(TexCoord.x * resolution.x / resolution.y, 1.0 - TexCoord.y) * blotSize + floor(seed) * 3.17;
    float n = noise(p) * 0.6 + noise(p * 2.3) * 0.3 + noise(p * 5.1) * 0.1;
    FragColor = mix(sampleA(TexCoord), sampleB(TexCoord), reveal(clamp((n - 0.15) / 0.7, 0.0, 1.0), softness));
}
