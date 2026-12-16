#version 330 core
// @name Glow
// @desc Bright areas bloom into soft light (two passes).
// @param glowThreshold Threshold 0.0 100.0 50.0
// @param glowRadius Radius 1.0 200.0 30.0
// @param intensity Intensity 0.0 400.0 100.0
// @strict
// @passes 2
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float glowThreshold;
uniform float glowRadius;
uniform float intensity;
uniform int passIndex;
uniform sampler2D originalTexture;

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

vec3 brightPart(vec3 c) {
    float l = luma(c);
    float t = glowThreshold / 100.0;
    return c * clamp((l - t) / max(1.0 - t, 0.02), 0.0, 1.0);
}

void main() {
    float sigma = glowRadius * resolution.y / 1080.0 * 0.5;
    float radius = ceil(3.0 * max(sigma, 0.5));
    float stepPx = max(1.0, radius / 32.0);
    vec2 dir = passIndex == 0 ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
    vec2 texel = dir / resolution;
    vec3 sum = vec3(0.0);
    float weightSum = 0.0;
    for (float i = -radius; i <= radius; i += stepPx) {
        float w = exp(-0.5 * i * i / max(sigma * sigma, 0.25));
        vec3 s = texture(videoTexture, TexCoord + texel * i).rgb;
        sum += (passIndex == 0 ? brightPart(s) : s) * w;
        weightSum += w;
    }
    vec3 blurred = sum / max(weightSum, 1e-6);
    if (passIndex == 0) {
        FragColor = vec4(blurred, 1.0);
        return;
    }
    vec4 original = texture(originalTexture, TexCoord);
    vec3 glowLight = blurred * intensity / 100.0;
    FragColor = vec4(clamp(original.rgb + glowLight - original.rgb * glowLight, 0.0, 1.0), original.a);
}
