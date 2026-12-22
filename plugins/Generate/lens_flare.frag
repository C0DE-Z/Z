#version 330 core
// @name Lens Flare
// @desc A bright light source with a halo and reflections across the frame.
// @param flareX Flare Center X 0.0 1.0 0.3
// @param flareY Flare Center Y 0.0 1.0 0.3
// @param flareBrightness Flare Brightness 0.0 300.0 100.0
// @param blend Blend With Original 0.0 100.0 0.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float flareX;
uniform float flareY;
uniform float flareBrightness;
uniform float blend;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    vec2 aspect = vec2(resolution.x / resolution.y, 1.0);
    vec2 p = (vec2(TexCoord.x, 1.0 - TexCoord.y) - 0.5) * aspect;
    vec2 light = (vec2(flareX, flareY) - 0.5) * aspect;
    float d = length(p - light);
    float b = flareBrightness / 100.0;
    vec3 flare = vec3(1.0, 0.95, 0.85) * (0.02 / max(d * d * 8.0 + 0.004, 1e-4)) * 0.08;
    flare += vec3(1.0, 0.6, 0.3) * smoothstep(0.32, 0.28, abs(d - 0.3)) * 0.15;
    for (int i = 1; i <= 4; ++i) {
        vec2 ghost = -light * (0.4 * float(i));
        float g = length(p - ghost);
        flare += vec3(0.4, 0.7, 1.0) * (1.0 - smoothstep(0.02, 0.05 + 0.02 * float(i), g)) * 0.25 / float(i);
    }
    vec3 lit = src.rgb + flare * b;
    FragColor = vec4(mix(clamp(lit, 0.0, 1.0), src.rgb, blend / 100.0), src.a);
}
