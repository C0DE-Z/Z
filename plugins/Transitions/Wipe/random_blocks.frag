#version 330 core
// @name Random Blocks
// @category Transitions/Wipe
// @desc B appears block by block in random order.
// @param blocks Blocks Across 2.0 64.0 16.0
// @param seed Random Seed 0.0 100.0 7.0
// @param softness Fade Per Block 0.0 0.3 0.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float blocks;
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
void main() {
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y);
    float n = max(1.0, floor(blocks + 0.5));
    vec2 cell = floor(p * vec2(n, max(1.0, floor(n * resolution.y / resolution.x + 0.5))));
    float order = hash12(cell + floor(seed) * 17.0) * 0.9999;
    FragColor = mix(sampleA(TexCoord), sampleB(TexCoord), reveal(order, softness));
}
