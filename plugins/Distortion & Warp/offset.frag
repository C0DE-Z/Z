#version 330 core
// @name Offset
// @desc Shifts the picture, wrapping what leaves one edge in at the other.
// @param shiftX Shift X 0.0 1.0 0.0
// @param shiftY Shift Y 0.0 1.0 0.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float shiftX;
uniform float shiftY;

void main() {
    FragColor = texture(videoTexture, fract(TexCoord - vec2(shiftX, -shiftY) + 1.0));
}
