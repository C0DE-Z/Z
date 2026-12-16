#version 330 core
// @name Crop
// @desc Cuts the edges away (percent of the frame), with an optional feathered edge.
// @param left Left 0.0 100.0 0.0
// @param top Top 0.0 100.0 0.0
// @param right Right 0.0 100.0 0.0
// @param bottom Bottom 0.0 100.0 0.0
// @param edgeFeather Edge Feather 0.0 100.0 0.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float left;
uniform float top;
uniform float right;
uniform float bottom;
uniform float edgeFeather;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y) * resolution;
    float x0 = left / 100.0 * resolution.x;
    float x1 = (1.0 - right / 100.0) * resolution.x;
    float y0 = top / 100.0 * resolution.y;
    float y1 = (1.0 - bottom / 100.0) * resolution.y;
    float d = min(min(p.x - x0, x1 - p.x), min(p.y - y0, y1 - p.y));
    float feather = edgeFeather * resolution.y / 1080.0;
    float coverage = feather > 0.0 ? clamp(d / feather, 0.0, 1.0) : step(0.0, d);
    FragColor = vec4(src.rgb, src.a * coverage);
}
