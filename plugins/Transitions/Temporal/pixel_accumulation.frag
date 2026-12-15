#version 330 core
// @name Pixel Accumulation
// @category Transitions/Temporal
// @desc Pixels only update where the picture changes a lot; elsewhere the previous frame sticks, so A lingers in still areas while B arrives through motion and edges.
// @param threshold Change Threshold 0.0 0.6 0.15
// @param persistence Stickiness 0.0 1.0 0.9
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;    // outgoing clip (A)
uniform sampler2D videoTexture2;   // incoming clip (B)
uniform sampler2D feedbackTexture; // previous output frame
uniform float progress;
uniform vec2 resolution;
uniform float threshold;
uniform float persistence;

void main() {
    vec4 current = mix(texture(videoTexture, TexCoord), texture(videoTexture2, TexCoord), smoothstep(0.25, 0.75, progress));
    vec3 previous = texture(feedbackTexture, TexCoord).rgb;
    float change = length(current.rgb - previous) / 1.732;
    float stick = (1.0 - smoothstep(threshold, threshold + 0.05, change)) * persistence * sin(progress * 3.14159265);
    FragColor = vec4(mix(current.rgb, previous, stick), 1.0);
}
