#version 330 core
// @name Directional Blur
// @desc Blurs along one direction, as if the camera or subject moved.
// @param direction Direction 0.0 180.0 0.0
// @param blurLength Blur Length 0.0 200.0 30.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float direction;
uniform float blurLength;

void main() {
    float angle = radians(direction);
    vec2 dir = vec2(cos(angle), sin(angle)) / resolution;
    float lengthPx = blurLength * resolution.y / 1080.0;
    vec4 sum = vec4(0.0);
    const int TAPS = 33;
    for (int i = 0; i < TAPS; ++i) {
        float t = (float(i) / float(TAPS - 1) - 0.5) * lengthPx;
        vec4 s = texture(videoTexture, TexCoord + dir * t);
        sum += vec4(s.rgb * s.a, s.a);
    }
    vec4 r = sum / float(TAPS);
    FragColor = r.a > 1e-5 ? vec4(r.rgb / r.a, r.a) : vec4(0.0);
}
