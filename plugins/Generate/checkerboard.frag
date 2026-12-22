#version 330 core
// @name Checkerboard
// @desc A checkerboard pattern over the picture.
// @param cellSize Size 4.0 400.0 60.0
// @param boardOpacity Opacity 0.0 100.0 50.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float cellSize;
uniform float boardOpacity;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y) * resolution / max(cellSize * resolution.y / 1080.0, 1.0);
    float check = mod(floor(p.x) + floor(p.y), 2.0);
    FragColor = vec4(mix(src.rgb, vec3(check), boardOpacity / 100.0), src.a);
}
