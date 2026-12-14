#version 330 core
// @name Slice Shift
// @category Transitions/Glitch
// @desc Horizontal slices of A tear sideways by random amounts while B slides in through the gaps. Seed changes the slice pattern.
// @param sliceCount Slices 4.0 120.0 30.0
// @param displacement Displacement 0.0 0.6 0.2
// @param seed Seed 0.0 100.0 7.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float sliceCount;
uniform float displacement;
uniform float seed;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123); }

void main() {
    float slice = floor(TexCoord.y * sliceCount);
    float r = hash(vec2(slice, seed));
    float burst = sin(progress * 3.14159265);
    // Each slice switches to B at its own moment and shifts while switching.
    float switchAt = 0.15 + 0.7 * r;
    float local = smoothstep(switchAt - 0.15, switchAt + 0.15, progress);
    float shift = (r - 0.5) * 2.0 * displacement * burst;
    vec2 uvA = vec2(TexCoord.x + shift, TexCoord.y);
    vec2 uvB = vec2(TexCoord.x - shift * 0.5, TexCoord.y);
    vec4 a = texture(videoTexture, fract(uvA));
    vec4 b = texture(videoTexture2, fract(uvB));
    FragColor = mix(a, b, step(0.5, local));
}
