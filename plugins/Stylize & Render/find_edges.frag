#version 330 core
// @name Find Edges
// @desc Dark lines on white where the picture has edges (or light on black when inverted).
// @param invertEdges Invert 0.0 1.0 0.0 bool
// @param blend Blend With Original 0.0 100.0 0.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float invertEdges;
uniform float blend;

void main() {
    vec2 px = 1.0 / resolution;
    vec4 src = texture(videoTexture, TexCoord);
    vec3 gx = vec3(0.0);
    vec3 gy = vec3(0.0);
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            vec3 s = texture(videoTexture, TexCoord + vec2(i, j) * px).rgb;
            float wx = float(i) * (j == 0 ? 2.0 : 1.0);
            float wy = float(j) * (i == 0 ? 2.0 : 1.0);
            gx += s * wx;
            gy += s * wy;
        }
    }
    vec3 edges = clamp(sqrt(gx * gx + gy * gy), 0.0, 1.0);
    vec3 result = invertEdges > 0.5 ? edges : 1.0 - edges;
    FragColor = vec4(mix(result, src.rgb, blend / 100.0), src.a);
}
