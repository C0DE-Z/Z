#version 330 core
// @name Color Balance
// @desc Shifts red, green and blue separately in the shadows, midtones and highlights.
// @param shadowsRed Shadows Red -100.0 100.0 0.0
// @param shadowsGreen Shadows Green -100.0 100.0 0.0
// @param shadowsBlue Shadows Blue -100.0 100.0 0.0
// @param midtonesRed Midtones Red -100.0 100.0 0.0
// @param midtonesGreen Midtones Green -100.0 100.0 0.0
// @param midtonesBlue Midtones Blue -100.0 100.0 0.0
// @param highlightsRed Highlights Red -100.0 100.0 0.0
// @param highlightsGreen Highlights Green -100.0 100.0 0.0
// @param highlightsBlue Highlights Blue -100.0 100.0 0.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float shadowsRed;
uniform float shadowsGreen;
uniform float shadowsBlue;
uniform float midtonesRed;
uniform float midtonesGreen;
uniform float midtonesBlue;
uniform float highlightsRed;
uniform float highlightsGreen;
uniform float highlightsBlue;

float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

vec3 rgb2hsl(vec3 c) {
    float maxC = max(max(c.r, c.g), c.b);
    float minC = min(min(c.r, c.g), c.b);
    float l = 0.5 * (maxC + minC);
    float d = maxC - minC;
    if (d < 1e-6) return vec3(0.0, 0.0, l);
    float s = l > 0.5 ? d / (2.0 - maxC - minC) : d / (maxC + minC);
    float h;
    if (maxC == c.r) h = (c.g - c.b) / d + (c.g < c.b ? 6.0 : 0.0);
    else if (maxC == c.g) h = (c.b - c.r) / d + 2.0;
    else h = (c.r - c.g) / d + 4.0;
    return vec3(h / 6.0, s, l);
}

float hue2rgb(float p, float q, float t) {
    t = fract(t);
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

vec3 hsl2rgb(vec3 hsl) {
    if (hsl.y < 1e-6) return vec3(hsl.z);
    float q = hsl.z < 0.5 ? hsl.z * (1.0 + hsl.y) : hsl.z + hsl.y - hsl.z * hsl.y;
    float p = 2.0 * hsl.z - q;
    return vec3(hue2rgb(p, q, hsl.x + 1.0 / 3.0), hue2rgb(p, q, hsl.x), hue2rgb(p, q, hsl.x - 1.0 / 3.0));
}

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    float l = luma(clamp(src.rgb, 0.0, 1.0));
    float shadowWeight = 1.0 - smoothstep(0.0, 0.5, l);
    float highlightWeight = smoothstep(0.5, 1.0, l);
    float midWeight = 1.0 - abs(l - 0.5) * 2.0;
    vec3 shift = vec3(shadowsRed, shadowsGreen, shadowsBlue) * shadowWeight
               + vec3(midtonesRed, midtonesGreen, midtonesBlue) * midWeight
               + vec3(highlightsRed, highlightsGreen, highlightsBlue) * highlightWeight;
    FragColor = vec4(clamp(src.rgb + shift / 100.0 * 0.4, 0.0, 1.0), src.a);
}
