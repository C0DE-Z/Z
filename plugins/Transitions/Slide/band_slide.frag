#version 330 core
// @name Band Slide
// @category Transitions/Slide
// @desc B slides in as bands from alternating sides.
// @param bands Bands 2.0 24.0 6.0
// @param vertical Vertical Bands 0.0 1.0 0.0 bool
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float bands;
uniform float vertical;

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
    vec2 q = vertical > 0.5 ? p.yx : p;
    float band = floor(q.y * max(1.0, floor(bands + 0.5)));
    float direction = mod(band, 2.0) < 0.5 ? 1.0 : -1.0;
    float eased = progress * progress * (3.0 - 2.0 * progress);
    float x = q.x + direction * (1.0 - eased);
    vec2 bq = vec2(x, q.y);
    vec2 bp = vertical > 0.5 ? bq.yx : bq;
    bool inB = x >= 0.0 && x <= 1.0 && progress > 0.0;
    FragColor = inB ? sampleB(vec2(bp.x, 1.0 - bp.y)) : sampleA(TexCoord);
}
