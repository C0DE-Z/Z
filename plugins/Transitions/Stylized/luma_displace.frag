#version 330 core
// @name Displacement Dissolve
// @category Transitions/Stylized
// @desc Each clip is pushed around by the other's brightness as they dissolve, so the shapes of B warp A before it appears.
// @param strength Displacement Strength 0.0 0.3 0.08
// @param angle Angle (degrees) 0.0 360.0 45.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float strength;
uniform float angle;

void main() {
    vec2 dir = vec2(cos(radians(angle)), sin(radians(angle)));
    float lumaB = dot(texture(videoTexture2, TexCoord).rgb, vec3(0.2126, 0.7152, 0.0722));
    float lumaA = dot(texture(videoTexture, TexCoord).rgb, vec3(0.2126, 0.7152, 0.0722));
    vec4 a = texture(videoTexture, clamp(TexCoord + dir * (lumaB - 0.5) * strength * progress, 0.0, 1.0));
    vec4 b = texture(videoTexture2, clamp(TexCoord - dir * (lumaA - 0.5) * strength * (1.0 - progress), 0.0, 1.0));
    FragColor = mix(a, b, smoothstep(0.2, 0.8, progress));
}
