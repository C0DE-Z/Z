#version 330 core
// @name Channel Split
// @category Transitions/Glitch
// @desc The red, green and blue channels separate along an angle, swap from A to B at different moments and snap back together.
// @param amount Split Distance 0.0 0.15 0.04
// @param angle Angle (degrees) 0.0 360.0 0.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float amount;
uniform float angle;

void main() {
    float burst = sin(progress * 3.14159265);
    vec2 dir = vec2(cos(radians(angle)), sin(radians(angle))) * amount * burst;
    // Each channel crosses over at a slightly different time.
    float mr = smoothstep(0.35, 0.50, progress);
    float mg = smoothstep(0.45, 0.60, progress);
    float mb = smoothstep(0.55, 0.70, progress);
    float r = mix(texture(videoTexture, TexCoord + dir).r, texture(videoTexture2, TexCoord + dir).r, mr);
    float g = mix(texture(videoTexture, TexCoord).g, texture(videoTexture2, TexCoord).g, mg);
    float b = mix(texture(videoTexture, TexCoord - dir).b, texture(videoTexture2, TexCoord - dir).b, mb);
    FragColor = vec4(r, g, b, 1.0);
}
