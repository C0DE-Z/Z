#version 330 core
// @name Feedback Tunnel
// @category Transitions/Temporal
// @desc The previous output is fed back slightly zoomed and rotated, building a video-feedback tunnel that swallows A and releases B.
// @param zoom Feedback Zoom -0.1 0.1 0.03
// @param rotation Feedback Rotation (degrees) -10.0 10.0 2.0
// @param persistence Persistence 0.0 0.95 0.8
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;    // outgoing clip (A)
uniform sampler2D videoTexture2;   // incoming clip (B)
uniform sampler2D feedbackTexture; // previous output frame
uniform float progress;
uniform vec2 resolution;
uniform float zoom;
uniform float rotation;
uniform float persistence;

void main() {
    float aspect = resolution.x / max(resolution.y, 1.0);
    vec2 p = (TexCoord - 0.5) * vec2(aspect, 1.0);
    float a = radians(rotation);
    p = mat2(cos(a), -sin(a), sin(a), cos(a)) * p / (1.0 + zoom);
    vec2 uv = p / vec2(aspect, 1.0) + 0.5;
    vec4 current = mix(texture(videoTexture, TexCoord), texture(videoTexture2, TexCoord), smoothstep(0.3, 0.7, progress));
    vec3 fed = texture(feedbackTexture, clamp(uv, 0.0, 1.0)).rgb;
    float keep = persistence * sin(progress * 3.14159265);
    FragColor = vec4(mix(current.rgb, fed, keep), 1.0);
}
