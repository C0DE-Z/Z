#version 330 core
// @name Basic Correction
// @desc Lumetri-style basic correction: white balance (temperature, tint), exposure, contrast, highlights, shadows, whites, blacks, saturation and vibrance.
// @param temperature Temperature -100.0 100.0 0.0
// @param tint Tint -100.0 100.0 0.0
// @param exposure Exposure -4.0 4.0 0.0
// @param contrast Contrast -100.0 100.0 0.0
// @param highlights Highlights -100.0 100.0 0.0
// @param shadows Shadows -100.0 100.0 0.0
// @param whites Whites -100.0 100.0 0.0
// @param blacks Blacks -100.0 100.0 0.0
// @param saturation Saturation 0.0 200.0 100.0
// @param vibrance Vibrance -100.0 100.0 0.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float temperature;
uniform float tint;
uniform float exposure;
uniform float contrast;
uniform float highlights;
uniform float shadows;
uniform float whites;
uniform float blacks;
uniform float saturation;
uniform float vibrance;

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
    // White balance and exposure in linear light.
    vec3 lin = pow(max(src.rgb, 0.0), vec3(2.2));
    float warm = temperature / 100.0;
    float magenta = tint / 100.0;
    lin *= vec3(1.0 + 0.3 * warm, 1.0 - 0.3 * magenta, 1.0 - 0.3 * warm);
    lin *= exp2(exposure);
    vec3 c = pow(max(lin, 0.0), vec3(1.0 / 2.2));
    // Whites and blacks move the end points; highlights and shadows bend the curve.
    float whitePoint = 1.0 - whites / 100.0 * 0.3;
    float blackPoint = -blacks / 100.0 * 0.15;
    c = (c - blackPoint) / max(whitePoint - blackPoint, 0.05);
    float l = luma(clamp(c, 0.0, 1.0));
    float shadowWeight = 1.0 - smoothstep(0.0, 0.65, l);
    float highlightWeight = smoothstep(0.35, 1.0, l);
    c += shadows / 100.0 * 0.35 * shadowWeight;
    c += highlights / 100.0 * 0.35 * highlightWeight;
    // Contrast about mid grey.
    c = (c - 0.5) * (1.0 + contrast / 100.0) + 0.5;
    // Saturation, then vibrance (stronger on muted colors).
    float grey = luma(c);
    c = mix(vec3(grey), c, saturation / 100.0);
    float chroma = clamp(max(max(c.r, c.g), c.b) - min(min(c.r, c.g), c.b), 0.0, 1.0);
    c = mix(vec3(grey), c, 1.0 + vibrance / 100.0 * (1.0 - chroma));
    FragColor = vec4(clamp(c, 0.0, 1.0), src.a);
}
