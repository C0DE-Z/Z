#version 330 core
// @name Circle
// @desc Draws a filled circle (or a hole, when inverted) with a soft edge.
// @param centerX Center X 0.0 1.0 0.5
// @param centerY Center Y 0.0 1.0 0.5
// @param circleRadius Radius 0.0 100.0 25.0
// @param feather Feather 0.0 50.0 2.0
// @param invertCircle Invert Circle 0.0 1.0 0.0 bool
// @param circleLevel Brightness 0.0 100.0 100.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float centerX;
uniform float centerY;
uniform float circleRadius;
uniform float feather;
uniform float invertCircle;
uniform float circleLevel;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 p = (vec2(TexCoord.x, 1.0 - TexCoord.y) - vec2(centerX, centerY)) * aspect;
    float r = circleRadius / 100.0 * 0.5;
    float edge = max(feather / 100.0, 0.002);
    float inside = 1.0 - smoothstep(r - edge, r + edge, length(p));
    if (invertCircle > 0.5) inside = 1.0 - inside;
    FragColor = vec4(mix(src.rgb, vec3(circleLevel / 100.0), inside), max(src.a, inside));
}
