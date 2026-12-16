#version 330 core
// @name Non-Additive Dissolve
// @category Transitions/Dissolve
// @desc B appears first where it is brighter than A, then everywhere.
// @param contrast Contrast 0.0 4.0 2.0
// @param softness Softness 0.0 1.0 0.3
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float contrast;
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
float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

void main() {
    vec4 a = sampleA(TexCoord);
    vec4 b = sampleB(TexCoord);
    float lead = (luma(b.rgb) - luma(a.rgb)) * contrast;
    float t = clamp(progress * 2.0 - 0.5 + lead * progress * (1.0 - progress) * 4.0, 0.0, 1.0);
    float w = mix(step(0.5, t), smoothstep(0.0, 1.0, t), softness);
    if (progress <= 0.0) w = 0.0;
    if (progress >= 1.0) w = 1.0;
    FragColor = mix(a, b, w);
}
