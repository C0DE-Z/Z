#version 330 core
// @name Invert
// @desc Inverts the colors (or one channel, or the luminance), blended with the original.
// @param channel Channel (0 RGB 1 Red 2 Green 3 Blue 4 Luminance) 0.0 4.0 0.0
// @param blend Blend With Original 0.0 100.0 0.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float channel;
uniform float blend;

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
    vec3 c = src.rgb;
    int which = int(floor(channel + 0.5));
    vec3 inverted = c;
    if (which == 0) inverted = 1.0 - c;
    else if (which == 1) inverted.r = 1.0 - c.r;
    else if (which == 2) inverted.g = 1.0 - c.g;
    else if (which == 3) inverted.b = 1.0 - c.b;
    else inverted = c + ((1.0 - luma(c)) - luma(c));
    FragColor = vec4(mix(clamp(inverted, 0.0, 1.0), c, blend / 100.0), src.a);
}
