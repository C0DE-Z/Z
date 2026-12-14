#version 330 core
// @name Luma Fade
// @category Transitions/Basic
// @desc B appears through A's brightness: bright areas of A switch to B first (or dark areas, when inverted).
// @param softness Softness 0.01 0.5 0.15
// @param invert Dark Areas First 0.0 1.0 0.0 bool
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float softness;
uniform float invert;

void main() {
    vec4 a = texture(videoTexture, TexCoord);
    vec4 b = texture(videoTexture2, TexCoord);
    float luma = dot(a.rgb, vec3(0.2126, 0.7152, 0.0722));
    if (invert > 0.5) luma = 1.0 - luma;
    float threshold = mix(1.0 + softness, -softness, progress);
    float m = smoothstep(threshold - softness, threshold + softness, luma);
    FragColor = mix(a, b, m);
}
