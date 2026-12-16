#version 330 core
// @name Ramp
// @desc A linear or radial gradient between two levels, tinted, blended with the picture.
// @param startX Start X 0.0 1.0 0.5
// @param startY Start Y 0.0 1.0 0.0
// @param endX End X 0.0 1.0 0.5
// @param endY End Y 0.0 1.0 1.0
// @param startLevel Start Brightness 0.0 100.0 0.0
// @param endLevel End Brightness 0.0 100.0 100.0
// @param radial Radial Ramp 0.0 1.0 0.0 bool
// @param rampHue Tint Hue 0.0 360.0 200.0
// @param rampSaturation Tint Saturation 0.0 100.0 25.0
// @param blend Blend With Original 0.0 100.0 0.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float startX;
uniform float startY;
uniform float endX;
uniform float endY;
uniform float startLevel;
uniform float endLevel;
uniform float radial;
uniform float rampHue;
uniform float rampSaturation;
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
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y) * aspect;
    vec2 a = vec2(startX, startY) * aspect;
    vec2 b = vec2(endX, endY) * aspect;
    float t;
    if (radial > 0.5) {
        t = length(p - a) / max(length(b - a), 1e-4);
    } else {
        vec2 ab = b - a;
        t = dot(p - a, ab) / max(dot(ab, ab), 1e-6);
    }
    t = clamp(t, 0.0, 1.0);
    float level = mix(startLevel, endLevel, t) / 100.0;
    vec3 ramp = hsl2rgb(vec3(rampHue / 360.0, rampSaturation / 100.0, level));
    FragColor = vec4(mix(ramp, src.rgb, blend / 100.0), 1.0);
}
