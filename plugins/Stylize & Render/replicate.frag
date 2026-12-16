#version 330 core
// @name Replicate
// @desc Repeats the picture in a grid of tiles.
// @param count Count 1.0 16.0 2.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float count;

void main() {
    float n = max(1.0, floor(count + 0.5));
    FragColor = texture(videoTexture, fract(TexCoord * n));
}
