#version 330 core
// @name Wave Warp
// @desc Moving waves across the picture (sine, square, triangle or sawtooth).
// @param waveHeight Wave Height 0.0 100.0 10.0
// @param waveWidth Wave Width 1.0 400.0 80.0
// @param direction Direction 0.0 180.0 90.0
// @param waveSpeed Wave Speed 0.0 10.0 1.0
// @param waveType Wave Type (0 Sine 1 Square 2 Triangle 3 Sawtooth) 0.0 3.0 0.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float waveHeight;
uniform float waveWidth;
uniform float direction;
uniform float waveSpeed;
uniform float waveType;

float waveShape(float x, int type) {
    float f = fract(x);
    if (type == 1) return f < 0.5 ? 1.0 : -1.0;
    if (type == 2) return 1.0 - 4.0 * abs(f - 0.5);
    if (type == 3) return 2.0 * f - 1.0;
    return sin(x * 6.28318530718);
}

void main() {
    vec2 px = vec2(TexCoord.x, 1.0 - TexCoord.y) * resolution;
    float scale = resolution.y / 1080.0;
    float a = radians(direction);
    vec2 along = vec2(sin(a), -cos(a));
    vec2 across = vec2(cos(a), sin(a));
    float phase = dot(px, along) / max(waveWidth * scale, 1.0) - time * waveSpeed;
    vec2 offset = across * waveShape(phase, int(floor(waveType + 0.5))) * waveHeight * scale;
    vec2 uv = (px + offset) / resolution;
    FragColor = texture(videoTexture, vec2(uv.x, 1.0 - uv.y));
}
