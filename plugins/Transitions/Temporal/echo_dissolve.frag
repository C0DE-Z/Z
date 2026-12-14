#version 330 core
// @name Echo Dissolve
// @category Transitions/Temporal
// @desc A dissolve that leaves echoes: each frame keeps part of the previous output, so motion in both clips trails behind during the transition.
// @param persistence Echo Persistence 0.0 0.95 0.75
// @param smoothness Ease In/Out 0.0 1.0 1.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;    // outgoing clip (A)
uniform sampler2D videoTexture2;   // incoming clip (B)
uniform sampler2D feedbackTexture; // previous output frame
uniform float progress;
uniform vec2 resolution;
uniform float persistence;
uniform float smoothness;

void main() {
    float t = mix(progress, progress * progress * (3.0 - 2.0 * progress), smoothness);
    vec4 current = mix(texture(videoTexture, TexCoord), texture(videoTexture2, TexCoord), t);
    vec4 previous = texture(feedbackTexture, TexCoord);
    // No history at the ends, so the transition starts on A and lands on B.
    float keep = persistence * sin(progress * 3.14159265);
    FragColor = vec4(mix(current.rgb, previous.rgb, keep), 1.0);
}
