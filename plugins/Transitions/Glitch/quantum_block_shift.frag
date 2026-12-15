#version 330 core
// @name Block Displacement
// @category Transitions/Glitch
// @desc Macroblock-sized tiles jump to wrong positions and flip from A to B in random order, like a corrupted stream recovering. Seed changes the pattern.
// @param blockSize Block Size (px) 4.0 128.0 32.0
// @param scatter Scatter 0.0 1.0 0.4
// @param seed Seed 0.0 100.0 11.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float blockSize;
uniform float scatter;
uniform float seed;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123); }

void main() {
    vec2 blocks = max(resolution / blockSize, vec2(1.0));
    vec2 cell = floor(TexCoord * blocks);
    float r = hash(cell + seed);
    float burst = sin(progress * 3.14159265);
    vec2 jump = (vec2(hash(cell + seed + 13.0), hash(cell + seed + 29.0)) - 0.5) * scatter * burst * 0.25;
    // Jumps happen in whole blocks, as with corrupted macroblocks.
    jump = floor(jump * blocks + 0.5) / blocks;
    float flip = step(r, progress);
    vec2 uv = clamp(TexCoord + jump * step(0.3, hash(cell + seed + 5.0)), 0.0, 1.0);
    FragColor = mix(texture(videoTexture, uv), texture(videoTexture2, uv), flip);
}
