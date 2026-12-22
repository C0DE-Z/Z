#version 330 core
// @name XOR Color Glitch
// @desc Bitwise XOR corruption of color channels
// @param xorR XOR Red Mask 0.0 255.0 128.0
// @param xorG XOR Green Mask 0.0 255.0 64.0
// @param xorB XOR Blue Mask 0.0 255.0 32.0
// @param temporal Temporal Blend 0.0 1.0 0.5
// @param spatial Spatial Offset 0.0 0.05 0.0
// @param chromaShift Chroma Split 0.0 0.05 0.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform sampler2D feedbackTexture;
uniform float xorR;
uniform float xorG;
uniform float xorB;
uniform float temporal;
uniform float spatial;
uniform float chromaShift;

void main() {
    vec2 uv = TexCoord;
    vec4 color = texture(videoTexture, uv);
    vec2 pos = uv + vec2(spatial, 0.0);
    vec2 offset = vec2(chromaShift, 0.0);
    vec3 channels = vec3(texture(videoTexture, pos + offset).r,
                         texture(videoTexture, pos).g,
                         texture(videoTexture, pos - offset).b);
    color.rgb = mix(channels, texture(feedbackTexture, pos).rgb, clamp(temporal, 0.0, 1.0));
    uvec3 iColor = uvec3(round(clamp(color.rgb, 0.0, 1.0) * 255.0));
    uvec3 mask = uvec3(uint(xorR), uint(xorG), uint(xorB));
    iColor = iColor ^ mask;
    FragColor = vec4(vec3(iColor) / 255.0, color.a);
}
