#version 330 core
// @name Lens Distortion
// @desc Barrel (negative) or pincushion (positive) lens curvature.
// @param curvature Curvature -100.0 100.0 0.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float curvature;

void main() {
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 p = (TexCoord - 0.5) * aspect;
    float r2 = dot(p, p);
    float k = curvature / 100.0 * 0.5;
    vec2 q = p * (1.0 + k * r2) / (1.0 + max(k, 0.0) * 0.25);
    vec2 uv = q / aspect + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        FragColor = vec4(0.0);
        return;
    }
    FragColor = texture(videoTexture, uv);
}
