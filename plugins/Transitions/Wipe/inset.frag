#version 330 core
// @name Inset
// @category Transitions/Wipe
// @desc B grows from a corner as a rectangle until it fills the frame.
// @param corner Corner (0 Top Left 1 Top Right 2 Bottom Right 3 Bottom Left) 0.0 3.0 0.0
// @param border Border Width 0.0 0.05 0.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float corner;
uniform float border;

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
    int c = int(floor(corner + 0.5));
    if (c == 1) p.x = 1.0 - p.x;
    if (c == 2) p = 1.0 - p;
    if (c == 3) p.y = 1.0 - p.y;
    float extent = max(p.x, p.y);
    float inside = 1.0 - step(progress, extent);
    if (progress >= 1.0) inside = 1.0;
    // An optional white frame around the growing picture.
    float edge = step(progress - border, extent) * inside * step(1e-4, border) * step(progress, 0.9999);
    vec4 color = mix(sampleA(TexCoord), sampleB(TexCoord), inside);
    FragColor = mix(color, vec4(1.0), edge);
}
