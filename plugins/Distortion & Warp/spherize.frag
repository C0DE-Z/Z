#version 330 core
// @name Spherize
// @desc Wraps the picture around a sphere (positive) or pinches it in (negative).
// @param amount Amount -100.0 100.0 60.0
// @param sphereRadius Radius 1.0 100.0 40.0
// @param centerX Center X 0.0 1.0 0.5
// @param centerY Center Y 0.0 1.0 0.5
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float amount;
uniform float sphereRadius;
uniform float centerX;
uniform float centerY;

void main() {
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 center = vec2(centerX, 1.0 - centerY);
    vec2 p = (TexCoord - center) * aspect;
    float radius = sphereRadius / 100.0;
    float d = length(p);
    vec2 q = p;
    if (d < radius && d > 1e-5) {
        float n = d / radius;
        float k = amount / 100.0;
        float bulge = k >= 0.0 ? mix(n, n * n, k) : mix(n, sqrt(n), -k);
        q = p / d * bulge * radius;
    }
    FragColor = texture(videoTexture, center + q / aspect);
}
