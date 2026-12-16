#version 330 core
// @name Median
// @desc Removes speckle noise with a 3x3 median, blended with the original.
// @param amount Amount 0.0 100.0 100.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float amount;

void sort2(inout vec3 a, inout vec3 b) {
    vec3 lo = min(a, b);
    b = max(a, b);
    a = lo;
}

void main() {
    vec2 px = 1.0 / resolution;
    vec4 src = texture(videoTexture, TexCoord);
    vec3 v[9];
    int k = 0;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) v[k++] = texture(videoTexture, TexCoord + vec2(i, j) * px).rgb;
    }
    // Partial sorting network for the median of nine (per channel).
    sort2(v[1], v[2]); sort2(v[4], v[5]); sort2(v[7], v[8]);
    sort2(v[0], v[1]); sort2(v[3], v[4]); sort2(v[6], v[7]);
    sort2(v[1], v[2]); sort2(v[4], v[5]); sort2(v[7], v[8]);
    sort2(v[0], v[3]); sort2(v[5], v[8]); sort2(v[4], v[7]);
    sort2(v[3], v[6]); sort2(v[1], v[4]); sort2(v[2], v[5]);
    sort2(v[4], v[7]); sort2(v[4], v[2]); sort2(v[6], v[4]);
    sort2(v[4], v[2]);
    FragColor = vec4(mix(src.rgb, v[4], amount / 100.0), src.a);
}
