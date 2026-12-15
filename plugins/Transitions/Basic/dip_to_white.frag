#version 330 core
// @name Dip to White
// @category Transitions/Basic
// @desc Fades A out to white, then B in from white (a flash). Hold keeps the screen fully dipped for part of the transition.
// @param hold Hold at Full Dip 0.0 0.8 0.0
// @param smoothness Ease In/Out 0.0 1.0 1.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float hold;
uniform float smoothness;

float easeInOut(float t) { return t * t * (3.0 - 2.0 * t); }

void main() {
    vec3 dipColor = vec3(1.0);
    float halfSpan = (1.0 - hold) * 0.5;
    float outAmount = clamp(progress / max(halfSpan, 1e-4), 0.0, 1.0);
    float inAmount = clamp((progress - (1.0 - halfSpan)) / max(halfSpan, 1e-4), 0.0, 1.0);
    outAmount = mix(outAmount, easeInOut(outAmount), smoothness);
    inAmount = mix(inAmount, easeInOut(inAmount), smoothness);
    vec4 a = texture(videoTexture, TexCoord);
    vec4 b = texture(videoTexture2, TexCoord);
    vec3 color = progress < 0.5 ? mix(a.rgb, dipColor, outAmount) : mix(dipColor, b.rgb, inAmount);
    FragColor = vec4(color, 1.0);
}
