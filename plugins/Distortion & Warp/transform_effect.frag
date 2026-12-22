#version 330 core
// @name Transform
// @desc Position, scale, skew, rotation and opacity as an effect (applied before Motion, so later effects see it).
// @param positionX Position X -1.0 2.0 0.5
// @param positionY Position Y -1.0 2.0 0.5
// @param scale Scale 0.0 500.0 100.0
// @param skew Skew -70.0 70.0 0.0
// @param rotation Rotation -180.0 180.0 0.0
// @param opacity Opacity 0.0 100.0 100.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float positionX;
uniform float positionY;
uniform float scale;
uniform float skew;
uniform float rotation;
uniform float opacity;

void main() {
    vec2 frame = resolution;
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y) * frame - vec2(positionX, positionY) * frame;
    float a = radians(rotation);
    p = vec2(cos(a) * p.x + sin(a) * p.y, -sin(a) * p.x + cos(a) * p.y);
    p.x -= tan(radians(skew)) * p.y;
    vec2 uv = p / max(frame * scale / 100.0, vec2(1e-5)) + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        FragColor = vec4(0.0);
        return;
    }
    vec4 s = texture(videoTexture, vec2(uv.x, 1.0 - uv.y));
    FragColor = vec4(s.rgb, s.a * opacity / 100.0);
}
