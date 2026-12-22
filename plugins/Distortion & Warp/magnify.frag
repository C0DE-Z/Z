#version 330 core
// @name Magnify
// @desc A magnifying glass over part of the picture.
// @param centerX Center X 0.0 1.0 0.5
// @param centerY Center Y 0.0 1.0 0.5
// @param magnification Magnification 100.0 600.0 200.0
// @param size Size 1.0 100.0 25.0
// @param feather Feather 0.0 100.0 10.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float centerX;
uniform float centerY;
uniform float magnification;
uniform float size;
uniform float feather;

void main() {
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 center = vec2(centerX, 1.0 - centerY);
    vec2 p = (TexCoord - center) * aspect;
    float radius = size / 100.0 * 0.5;
    float d = length(p);
    float edge = max(feather / 100.0 * radius, 1e-4);
    float inside = 1.0 - smoothstep(radius - edge, radius, d);
    vec2 magnified = center + p / max(magnification / 100.0, 0.01) / aspect;
    FragColor = mix(texture(videoTexture, TexCoord), texture(videoTexture, magnified), inside);
}
