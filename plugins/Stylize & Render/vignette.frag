#version 330 core
// @name Vignette
// @desc Darkens (negative) or lightens (positive) the edges of the frame.
// @param amount Amount -100.0 100.0 -50.0
// @param midpoint Midpoint 0.0 100.0 50.0
// @param roundness Roundness -100.0 100.0 0.0
// @param feather Feather 0.0 100.0 50.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float amount;
uniform float midpoint;
uniform float roundness;
uniform float feather;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    vec2 p = (TexCoord - 0.5) * 2.0;
    float aspect = resolution.x / resolution.y;
    // Roundness: 100 a circle, 0 the frame's own shape, -100 a rounded rectangle.
    if (roundness > 0.0) p.x *= mix(1.0, aspect, roundness / 100.0);
    float power = roundness < 0.0 ? mix(2.0, 8.0, -roundness / 100.0) : 2.0;
    float d = pow(pow(abs(p.x), power) + pow(abs(p.y), power), 1.0 / power);
    float inner = mix(0.2, 1.4, midpoint / 100.0);
    float softness = mix(0.02, 1.2, feather / 100.0);
    float v = smoothstep(inner - softness * 0.5, inner + softness * 0.5, d);
    vec3 c = amount < 0.0 ? src.rgb * (1.0 + v * amount / 100.0) : mix(src.rgb, vec3(1.0), v * amount / 100.0);
    FragColor = vec4(c, src.a);
}
