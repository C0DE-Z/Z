#version 330 core
// @name Twirl
// @desc Twists the picture around a center, strongest in the middle.
// @param angle Angle -1080.0 1080.0 120.0
// @param twirlRadius Twirl Radius 1.0 100.0 50.0
// @param centerX Center X 0.0 1.0 0.5
// @param centerY Center Y 0.0 1.0 0.5
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float angle;
uniform float twirlRadius;
uniform float centerX;
uniform float centerY;

void main() {
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 center = vec2(centerX, 1.0 - centerY);
    vec2 p = (TexCoord - center) * aspect;
    float radius = twirlRadius / 100.0;
    float d = length(p);
    float falloff = clamp(1.0 - d / max(radius, 1e-4), 0.0, 1.0);
    float a = radians(angle) * falloff * falloff;
    vec2 q = vec2(cos(a) * p.x - sin(a) * p.y, sin(a) * p.x + cos(a) * p.y);
    FragColor = texture(videoTexture, center + q / aspect);
}
