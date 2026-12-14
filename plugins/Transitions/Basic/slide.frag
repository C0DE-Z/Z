#version 330 core
// @name Slide
// @category Transitions/Basic
// @desc B slides in over A, which stays still, with an optional soft shadow on A. Direction: 0 left, 1 right, 2 up, 3 down.
// @param direction Direction (0=Left 1=Right 2=Up 3=Down) 0.0 3.0 0.0
// @param shadow Edge Shadow 0.0 1.0 0.4
// @param smoothness Ease In/Out 0.0 1.0 1.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float direction;
uniform float shadow;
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
    vec2 uvB = TexCoord - dir * (t - 1.0);
    bool inB = all(greaterThanEqual(uvB, vec2(0.0))) && all(lessThanEqual(uvB, vec2(1.0)));
    if (inB) {
        FragColor = texture(videoTexture2, uvB);
        return;
    }
    // Distance from B's leading edge, for the shadow it casts on A.
    float edgePos = dir.x + dir.y < 0.0 ? 1.0 - t : t;
    float distanceToEdge = abs((dir.x != 0.0 ? TexCoord.x : TexCoord.y) - edgePos);
    float shade = 1.0 - shadow * 0.6 * exp(-distanceToEdge * 30.0) * step(0.001, t);
    FragColor = vec4(texture(videoTexture, TexCoord).rgb * shade, 1.0);
}
