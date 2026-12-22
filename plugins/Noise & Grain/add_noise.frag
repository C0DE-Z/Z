#version 330 core
// @name Noise
// @desc Adds random noise that changes every frame (color or monochrome).
// @param amount Amount of Noise 0.0 100.0 20.0
// @param colorNoise Color Noise 0.0 1.0 1.0 bool
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float amount;
uniform float colorNoise;

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    vec2 cell = floor(TexCoord * resolution) + floor(time * 30.0) * vec2(17.0, 31.0);
    vec3 n = colorNoise > 0.5 ? vec3(hash12(cell), hash12(cell + 7.3), hash12(cell + 13.9)) : vec3(hash12(cell));
    FragColor = vec4(clamp(src.rgb + (n - 0.5) * amount / 100.0, 0.0, 1.0), src.a);
}
