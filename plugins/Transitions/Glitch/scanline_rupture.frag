#version 330 core
// @name Digital Tear
// @category Transitions/Glitch
// @desc Bands of the picture tear horizontally with jittering scanlines and a colour fringe; the tear sweeps down the frame as B takes over.
// @param tearCount Tear Bands 1.0 12.0 4.0
// @param intensity Intensity 0.0 1.0 0.6
// @param seed Seed 0.0 100.0 3.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float tearCount;
uniform float intensity;
uniform float seed;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123); }

void main() {
    float burst = sin(progress * 3.14159265) * intensity;
    float band = floor(TexCoord.y * tearCount * 6.0);
    float active = step(0.55, hash(vec2(band, seed + floor(progress * 24.0))));
    float jitter = (hash(vec2(floor(TexCoord.y * resolution.y * 0.5), seed + floor(progress * 60.0))) - 0.5) * 0.02;
    float offset = (active * (hash(vec2(band, seed)) - 0.5) * 0.3 + jitter) * burst;
    // The switch line sweeps from top to bottom.
    float edge = mix(-0.06, 1.06, progress);
    float sweep = smoothstep(edge - 0.05, edge + 0.05, 1.0 - TexCoord.y);
    float fringe = 0.006 * burst;
    vec2 uv = vec2(fract(TexCoord.x + offset), TexCoord.y);
    vec3 a = vec3(texture(videoTexture, uv + vec2(fringe, 0.0)).r, texture(videoTexture, uv).g, texture(videoTexture, uv - vec2(fringe, 0.0)).b);
    vec3 b = vec3(texture(videoTexture2, uv + vec2(fringe, 0.0)).r, texture(videoTexture2, uv).g, texture(videoTexture2, uv - vec2(fringe, 0.0)).b);
    FragColor = vec4(mix(b, a, sweep), 1.0);
}
