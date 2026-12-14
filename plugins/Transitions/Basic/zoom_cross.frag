#version 330 core
// @name Zoom Cross
// @category Transitions/Basic
// @desc A zooms in toward the centre while B zooms out from close up, with a radial motion blur that peaks at the cut.
// @param zoomAmount Zoom Amount 0.1 3.0 1.2
// @param blur Motion Blur 0.0 1.0 0.6
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float zoomAmount;
uniform float blur;

float easeInOut(float t) { return t * t * (3.0 - 2.0 * t); }

vec4 radialSample(sampler2D tex, vec2 uv, float scale, float blurAmount) {
    vec2 center = vec2(0.5);
    vec4 sum = vec4(0.0);
    const int samples = 12;
    for (int i = 0; i < samples; ++i) {
        float f = 1.0 - blurAmount * 0.08 * float(i) / float(samples - 1);
        sum += texture(tex, clamp(center + (uv - center) / (scale * f), 0.0, 1.0));
    }
    return sum / float(samples);
}
void main() {
    float t = easeInOut(progress);
    float peak = 1.0 - abs(progress * 2.0 - 1.0);
    vec4 a = radialSample(videoTexture, TexCoord, 1.0 + zoomAmount * t, blur * peak);
    vec4 b = radialSample(videoTexture2, TexCoord, 1.0 + zoomAmount * (1.0 - t) * 0.6, blur * peak);
    FragColor = mix(a, b, smoothstep(0.35, 0.65, progress));
}
