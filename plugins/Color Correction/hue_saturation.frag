#version 330 core
// @name Hue/Saturation
// @desc Rotates hues and changes saturation and lightness; Colorize tints the picture with the Hue.
// @param hue Hue -180.0 180.0 0.0
// @param saturation Saturation -100.0 100.0 0.0
// @param lightness Lightness -100.0 100.0 0.0
// @param colorize Colorize 0.0 1.0 0.0 bool
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float hue;
uniform float saturation;
uniform float lightness;
uniform float colorize;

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
    vec3 hsl = rgb2hsl(clamp(src.rgb, 0.0, 1.0));
    if (colorize > 0.5) {
        hsl.x = fract(hue / 360.0 + 1.0);
        hsl.y = clamp(0.25 + saturation / 100.0 * 0.25, 0.0, 1.0);
    } else {
        hsl.x = fract(hsl.x + hue / 360.0 + 1.0);
        hsl.y = clamp(hsl.y * (1.0 + saturation / 100.0), 0.0, 1.0);
    }
    vec3 c = hsl2rgb(hsl);
    float amount = lightness / 100.0;
    c = amount >= 0.0 ? mix(c, vec3(1.0), amount) : c * (1.0 + amount);
    FragColor = vec4(clamp(c, 0.0, 1.0), src.a);
}
