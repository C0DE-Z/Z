#version 330 core
// @name Push
// @category Transitions/Basic
// @desc B pushes A out of the frame; both move together. Direction: 0 left, 1 right, 2 up, 3 down.
// @param direction Direction (0=Left 1=Right 2=Up 3=Down) 0.0 3.0 0.0
// @param smoothness Ease In/Out 0.0 1.0 1.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float direction;
uniform float smoothness;

float easeInOut(float t) { return t * t * (3.0 - 2.0 * t); }

vec2 directionVector(float d) {
    int i = int(floor(d + 0.5));
    if (i == 1) return vec2(1.0, 0.0);   // right
    if (i == 2) return vec2(0.0, 1.0);   // up
    if (i == 3) return vec2(0.0, -1.0);  // down
    return vec2(-1.0, 0.0);              // left
}

void main() {
    float t = mix(progress, easeInOut(progress), smoothness);
    vec2 dir = directionVector(direction);
    vec2 uvA = TexCoord - dir * t;
    vec2 uvB = TexCoord - dir * (t - 1.0);
    bool inA = all(greaterThanEqual(uvA, vec2(0.0))) && all(lessThanEqual(uvA, vec2(1.0)));
    FragColor = inA ? texture(videoTexture, uvA) : texture(videoTexture2, clamp(uvB, 0.0, 1.0));
}
