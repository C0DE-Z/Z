#version 330 core
// @name Luma Streak
// @category Transitions/Glitch
// @desc Bright pixels of A smear into long streaks along a direction (a pixel-sort look) while B emerges underneath. A single-pass streak, not a true sort.
// @param threshold Brightness Threshold 0.0 1.0 0.5
// @param streakLength Streak Length 0.0 0.5 0.2
// @param angle Angle (degrees) 0.0 360.0 270.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float threshold;
uniform float streakLength;
uniform float angle;

void main() {
    float burst = sin(progress * 3.14159265);
    vec2 dir = vec2(cos(radians(angle)), sin(radians(angle)));
    vec4 a = texture(videoTexture, TexCoord);
    vec3 streak = a.rgb;
    const int samples = 24;
    for (int i = 1; i <= samples; ++i) {
        vec2 uv = TexCoord - dir * streakLength * burst * float(i) / float(samples);
        vec3 c = texture(videoTexture, clamp(uv, 0.0, 1.0)).rgb;
        float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
        float w = step(threshold, l);
        // Bright pixels leave a fading trail behind them.
        float fade = 1.0 - float(i) / float(samples + 1);
        streak = max(streak, c * w * fade);
    }
    vec4 b = texture(videoTexture2, TexCoord);
    float reveal = smoothstep(0.3, 0.8, progress);
    FragColor = vec4(mix(streak, b.rgb, reveal), 1.0);
}
