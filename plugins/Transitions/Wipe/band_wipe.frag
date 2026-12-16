#version 330 core
// @name Band Wipe
// @category Transitions/Wipe
// @desc Bands wipe across from alternating sides.
// @param bands Bands 2.0 24.0 8.0
// @param vertical Vertical Bands 0.0 1.0 0.0 bool
// @param softness Edge Softness 0.0 0.3 0.02
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float bands;
uniform float vertical;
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
    if (vertical > 0.5) p = p.yx;
    float n = max(1.0, floor(bands + 0.5));
    float band = floor(p.y * n);
    float along = mod(band, 2.0) < 0.5 ? p.x : 1.0 - p.x;
    FragColor = mix(sampleA(TexCoord), sampleB(TexCoord), reveal(along, softness));
}
