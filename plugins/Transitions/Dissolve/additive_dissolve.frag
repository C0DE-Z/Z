#version 330 core
// @name Additive Dissolve
// @category Transitions/Dissolve
// @desc Adds B onto A, so the frame brightens through the middle of the dissolve.
// @param boost Brightness Boost 0.0 1.5 0.7
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float boost;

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
    vec4 a = sampleA(TexCoord);
    vec4 b = sampleB(TexCoord);
    vec4 c = mix(a, b, progress);
    c.rgb += (a.rgb + b.rgb) * 0.5 * boost * sin(progress * 3.14159265);
    FragColor = vec4(clamp(c.rgb, 0.0, 1.0), c.a);
}
