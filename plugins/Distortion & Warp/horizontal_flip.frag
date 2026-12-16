#version 330 core
// @name Horizontal Flip
// @desc Mirrors the picture left to right.
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;

void main() {
    FragColor = texture(videoTexture, vec2(1.0 - TexCoord.x, TexCoord.y));
}
