#version 330 core
// @name Ultra Key
// @desc Chroma key: makes a color (green screen by default) transparent, with soft edges and spill suppression.
// @param keyHue Key Color (hue) 0.0 360.0 120.0
// @param tolerance Tolerance 0.0 100.0 30.0
// @param softness Softness 0.0 100.0 20.0
// @param minimumSaturation Minimum Saturation 0.0 100.0 20.0
// @param spillSuppression Spill Suppression 0.0 100.0 50.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float keyHue;
uniform float tolerance;
uniform float softness;
uniform float minimumSaturation;
uniform float spillSuppression;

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
    float hueDistance = abs(fract(hsl.x - keyHue / 360.0 + 0.5) - 0.5) * 360.0;
    float range = tolerance / 100.0 * 60.0;
    float soft = max(softness / 100.0 * 60.0, 0.5);
    float keyed = 1.0 - smoothstep(range, range + soft, hueDistance);
    float chroma = max(max(src.r, src.g), src.b) - min(min(src.r, src.g), src.b);
    keyed *= smoothstep(minimumSaturation / 100.0 * 0.5, minimumSaturation / 100.0 * 0.5 + 0.1, chroma);
    // Spill: pull the key hue out of what remains.
    vec3 keyColor = hsl2rgb(vec3(keyHue / 360.0, 1.0, 0.5));
    float spill = max(0.0, dot(src.rgb, keyColor) / max(dot(keyColor, keyColor), 1e-4) - 0.5 * luma(src.rgb));
    vec3 c = src.rgb - keyColor * spill * spillSuppression / 100.0 * 0.6;
    c = mix(c, vec3(luma(c)), keyed * 0.5);
    FragColor = vec4(clamp(c, 0.0, 1.0), src.a * (1.0 - keyed));
}
