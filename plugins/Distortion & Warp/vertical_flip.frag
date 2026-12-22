#version 330 core
// @name Vertical Flip
// @desc Turns the picture upside down.
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;

void main() {
    FragColor = texture(videoTexture, vec2(TexCoord.x, 1.0 - TexCoord.y));
}
