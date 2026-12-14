#version 330 core
// @name Spiral Twist
// @category Transitions/Stylized
// @desc A twists into a spiral that unwinds into B, with a chroma bleed on the outgoing clip.
// @param twist Twist 0.0 12.0 3.0
// @param bleed Chroma Bleed 0.0 0.03 0.01
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float twist;
uniform float bleed;

vec2 swirl(vec2 uv, float amount) {
    vec2 d = uv - 0.5;
    float r = length(d);
    float a = atan(d.y, d.x) + amount * smoothstep(0.7, 0.0, r);
    return 0.5 + vec2(cos(a), sin(a)) * r;
}
void main() {
    float peak = sin(progress * 3.14159265);
    vec2 uvA = swirl(TexCoord, twist * progress);
    vec2 uvB = swirl(TexCoord, -twist * (1.0 - progress));
    float b = bleed * peak;
    vec3 a = vec3(texture(videoTexture, uvA + vec2(b, 0.0)).r, texture(videoTexture, uvA).g, texture(videoTexture, uvA - vec2(b, 0.0)).b);
    vec3 c2 = texture(videoTexture2, uvB).rgb;
    float r = length(TexCoord - 0.5);
    float m = smoothstep(0.15, 0.85, progress + (0.5 - r) * 0.4);
    FragColor = vec4(mix(a, c2, m), 1.0);
}
