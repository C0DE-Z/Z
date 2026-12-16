#version 330 core
// @name Grid
// @desc Draws a grid of lines over the picture.
// @param cellSize Size 4.0 400.0 80.0
// @param lineWidth Border 0.5 20.0 2.0
// @param gridOpacity Opacity 0.0 100.0 100.0
// @param gridLevel Line Brightness 0.0 100.0 100.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float cellSize;
uniform float lineWidth;
uniform float gridOpacity;
uniform float gridLevel;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    float scale = resolution.y / 1080.0;
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y) * resolution;
    vec2 cell = mod(p, max(cellSize * scale, 1.0));
    float halfWidth = max(lineWidth * scale * 0.5, 0.5);
    float onLine = 1.0 - step(halfWidth, min(min(cell.x, cellSize * scale - cell.x), min(cell.y, cellSize * scale - cell.y)));
    FragColor = vec4(mix(src.rgb, vec3(gridLevel / 100.0), onLine * gridOpacity / 100.0), max(src.a, onLine * gridOpacity / 100.0));
}
