#version 330 core

// @name Tutorial 1: Color & Time Wobble
// @category Color & FX
// @desc Line-by-line educational shader for color manipulation
// @param wobbleSpeed Wobble Speed 0.1 5.0 1.0
// @param saturation Saturation Boost 0.0 2.0 1.2
// @param active Enable Filter 0.0 1.0 1.0 bool

in vec2 TexCoord;    // 0,0 is top left, 1,1 is bottom right
out vec4 FragColor;  // the pixel you write

uniform sampler2D videoTexture; // the clip's frame
uniform float time;             // seconds on the timeline
uniform vec2 resolution;         // frame size in pixels

uniform float wobbleSpeed;
uniform float saturation;
uniform float active;

void main() {
    vec4 baseColor = texture(videoTexture, TexCoord);

    // toggles arrive as 0 or 1
    if (active < 0.5) {
        FragColor = baseColor;
        return;
    }

    // push each row sideways along a sine that moves with time
    vec2 uv = TexCoord;
    float wave = sin(uv.y * 20.0 + time * wobbleSpeed * 4.0) * 0.01;
    uv.x += wave;

    vec4 color = texture(videoTexture, uv);

    // bt.601 luma
    float luma = dot(color.rgb, vec3(0.299, 0.587, 0.114));

    // 0 is grey, 1 is the original, above 1 oversaturates
    vec3 saturatedColor = mix(vec3(luma), color.rgb, saturation);

    FragColor = vec4(saturatedColor, color.a);
}
