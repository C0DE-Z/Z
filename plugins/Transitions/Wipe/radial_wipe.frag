#version 330 core
// @name Radial Wipe
// @category Transitions/Wipe
// @desc A line pivoting on one corner sweeps across the frame.
// @param corner Corner (0 Top Left 1 Top Right 2 Bottom Right 3 Bottom Left) 0.0 3.0 0.0
// @param softness Edge Softness 0.0 0.2 0.01
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float corner;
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
    int c = int(floor(corner + 0.5));
    if (c == 1) p.x = 1.0 - p.x;
    if (c == 2) p = 1.0 - p;
    if (c == 3) p.y = 1.0 - p.y;
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    float sweep = atan(p.y * aspect.y, p.x * aspect.x) / 1.57079632679;
    FragColor = mix(sampleA(TexCoord), sampleB(TexCoord), reveal(sweep, softness));
}
