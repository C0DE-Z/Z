#version 330 core
// @name Levels
// @desc Input and output levels with gamma, on the 0-255 scale.
// @param inputBlack Input Black 0.0 254.0 0.0
// @param inputWhite Input White 1.0 255.0 255.0
// @param gamma Gamma 0.1 9.99 1.0
// @param outputBlack Output Black 0.0 255.0 0.0
// @param outputWhite Output White 0.0 255.0 255.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float inputBlack;
uniform float inputWhite;
uniform float gamma;
uniform float outputBlack;
uniform float outputWhite;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    float range = max(inputWhite - inputBlack, 1.0);
    vec3 c = clamp((src.rgb * 255.0 - inputBlack) / range, 0.0, 1.0);
    c = pow(c, vec3(1.0 / max(gamma, 0.01)));
    c = (outputBlack + c * (outputWhite - outputBlack)) / 255.0;
    FragColor = vec4(clamp(c, 0.0, 1.0), src.a);
}
