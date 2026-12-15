#version 330 core
// @name Neon Edge Wipe
// @category Transitions/Stylized
// @desc A wavy wipe whose edge glows neon. Hue picks the glow colour; Waviness bends the edge.
// @param angle Angle (degrees) 0.0 360.0 0.0
// @param glowHue Glow Hue 0.0 1.0 0.85
// @param glowWidth Glow Width 0.0 1.0 0.4
// @param waviness Waviness 0.0 0.2 0.03
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float angle;
uniform float glowHue;
uniform float glowWidth;
uniform float waviness;

vec3 hue(float h) {
    return clamp(abs(mod(h * 6.0 + vec3(0.0, 4.0, 2.0), 6.0) - 3.0) - 1.0, 0.0, 1.0);
}
void main() {
    vec2 dir = vec2(cos(radians(angle)), sin(radians(angle)));
    vec2 perp = vec2(-dir.y, dir.x);
    float along = dot(TexCoord - 0.5, dir) / (abs(dir.x) + abs(dir.y)) + 0.5;
    float across = dot(TexCoord - 0.5, perp);
    float edge = mix(-0.1, 1.1, progress) + sin(across * 18.0 + progress * 9.0) * waviness;
    float m = smoothstep(edge - 0.01, edge + 0.01, along);
    float glow = exp(-abs(along - edge) * mix(200.0, 25.0, glowWidth));
    vec3 color = mix(texture(videoTexture2, TexCoord).rgb, texture(videoTexture, TexCoord).rgb, m);
    FragColor = vec4(color + hue(glowHue) * glow * 1.2, 1.0);
}
