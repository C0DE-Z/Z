#version 330 core
// @name Radial Blur
// @desc Zoom (from the center outward) or spin (around the center) blur.
// @param amount Amount 0.0 100.0 20.0
// @param spin Spin Instead of Zoom 0.0 1.0 0.0 bool
// @param centerX Center X 0.0 1.0 0.5
// @param centerY Center Y 0.0 1.0 0.5
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float amount;
uniform float spin;
uniform float centerX;
uniform float centerY;

void main() {
    vec2 center = vec2(centerX, 1.0 - centerY);
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 offset = (TexCoord - center) * aspect;
    vec4 sum = vec4(0.0);
    const int TAPS = 32;
    for (int i = 0; i < TAPS; ++i) {
        float t = float(i) / float(TAPS - 1) - 0.5;
        vec2 p;
        if (spin > 0.5) {
            float a = t * amount / 100.0 * 0.6;
            p = vec2(offset.x * cos(a) - offset.y * sin(a), offset.x * sin(a) + offset.y * cos(a));
        } else {
            p = offset * (1.0 - t * amount / 100.0 * 0.5);
        }
        vec4 s = texture(videoTexture, center + p / aspect);
        sum += vec4(s.rgb * s.a, s.a);
    }
    vec4 r = sum / float(TAPS);
    FragColor = r.a > 1e-5 ? vec4(r.rgb / r.a, r.a) : vec4(0.0);
}
