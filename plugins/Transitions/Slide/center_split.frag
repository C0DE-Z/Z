#version 330 core
// @name Center Split
// @category Transitions/Slide
// @desc A splits into quarters (or halves) that slide out to the corners, revealing B.
// @param splitMode Split (0 Quarters 1 Left-Right 2 Top-Bottom) 0.0 2.0 0.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float splitMode;

// Weight of B for a reveal driven by `value` (0..1 over the frame): B where
// value is below the moving edge. Exactly A at progress 0, B at progress 1.
float reveal(float value, float soft) {
    float s = max(soft, 1e-4);
    float edge = mix(-s, 1.0 + s, progress);
    return 1.0 - smoothstep(edge - s, edge + s, clamp(value, 0.0, 1.0));
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec4 sampleA(vec2 uv) { return texture(videoTexture, uv); }
vec4 sampleB(vec2 uv) { return texture(videoTexture2, uv); }
void main() {
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y);
    int mode = int(floor(splitMode + 0.5));
    vec2 side = sign(p - 0.5);
    vec2 moveAxis = mode == 0 ? vec2(1.0) : (mode == 1 ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
    float eased = progress * progress * (3.0 - 2.0 * progress);
    vec2 source = p - side * moveAxis * eased * 0.5;
    // Still on its own side of the split (and inside the frame): part of A.
    bool stillA = all(greaterThanEqual((source - 0.5) * side * moveAxis, vec2(0.0))) &&
                  all(greaterThanEqual(source, vec2(0.0))) && all(lessThanEqual(source, vec2(1.0)));
    if (progress >= 1.0) stillA = false;
    FragColor = stillA ? sampleA(vec2(source.x, 1.0 - source.y)) : sampleB(TexCoord);
}
