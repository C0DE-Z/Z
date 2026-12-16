#version 330 core
// @name Clock Wipe
// @category Transitions/Wipe
// @desc A hand sweeps around the center like a clock, revealing B.
// @param startAngle Start Angle 0.0 180.0 0.0
// @param clockwise Clockwise 0.0 1.0 1.0 bool
// @param softness Edge Softness 0.0 0.2 0.01
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float startAngle;
uniform float clockwise;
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
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 d = (vec2(TexCoord.x, 1.0 - TexCoord.y) - 0.5) * aspect;
    float angle = atan(d.x, -d.y) / 6.28318530718;
    if (clockwise < 0.5) angle = -angle;
    float sweep = fract(angle - startAngle / 360.0 + 1.0);
    FragColor = mix(sampleA(TexCoord), sampleB(TexCoord), reveal(sweep, softness));
}
