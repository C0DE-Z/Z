#version 330 core
// @name Zig-Zag Blocks
// @category Transitions/Wipe
// @desc Blocks fill in row by row, back and forth.
// @param columns Columns 2.0 32.0 8.0
// @param rows Rows 1.0 24.0 5.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float columns;
uniform float rows;

// Weight of B for a reveal driven by `value` (0..1 over the frame): B where
// value is below the moving edge. Exactly A at progress 0, B at progress 1.
float reveal(float value, float soft) {
    float s = max(soft, 1e-4);
    float edge = mix(-s, 1.0 + s, progress);
    return 1.0 - smoothstep(edge - s, edge + s, clamp(value, 0.0, 1.0));
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec4 sampleA(vec2 uv) { return texture(videoTexture, uv); }
vec4 sampleB(vec2 uv) { return texture(videoTexture2, uv); }
void main() {
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y);
    float cols = max(1.0, floor(columns + 0.5));
    float rowCount = max(1.0, floor(rows + 0.5));
    vec2 cell = floor(p * vec2(cols, rowCount));
    float column = mod(cell.y, 2.0) < 0.5 ? cell.x : cols - 1.0 - cell.x;
    float order = (cell.y * cols + column + 0.5) / (cols * rowCount);
    FragColor = mix(sampleA(TexCoord), sampleB(TexCoord), reveal(order, 0.0));
}
