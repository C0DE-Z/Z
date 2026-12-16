#version 330 core
// @name Page Peel
// @category Transitions/Page Peel
// @desc A peels away from a corner like a page, showing its back, and B underneath.
// @param corner Corner (0 Bottom Right 1 Bottom Left 2 Top Right 3 Top Left) 0.0 3.0 0.0
// @param backShade Back of Page 0.0 1.0 0.6
// @param shadow Shadow 0.0 1.0 0.5
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float corner;
uniform float backShade;
uniform float shadow;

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
    int c = int(floor(corner + 0.5));
    vec2 origin = c == 0 ? vec2(1.0, 1.0) : (c == 1 ? vec2(0.0, 1.0) : (c == 2 ? vec2(1.0, 0.0) : vec2(0.0, 0.0)));
    vec2 dir = normalize(vec2(0.5) - origin);
    float diagonal = 1.4142136;
    float fold = progress * diagonal * 1.02;
    float d = dot(p - origin, dir);
    if (progress >= 1.0 || d < fold) {
        // Lifted: B underneath, with a shadow near the fold.
        float s = shadow * 0.6 * (1.0 - smoothstep(0.0, 0.12, fold - d)) * step(0.0001, progress) * (1.0 - step(1.0, progress));
        vec4 b = sampleB(TexCoord);
        FragColor = vec4(b.rgb * (1.0 - s), b.a);
        if (progress <= 0.0) FragColor = sampleA(TexCoord);
        return;
    }
    // The folded flap lies over A between the fold and twice its distance.
    vec2 flapSource = p - 2.0 * (d - fold) * dir;
    bool onFlap = d < 2.0 * fold && all(greaterThanEqual(flapSource, vec2(0.0))) && all(lessThanEqual(flapSource, vec2(1.0)));
    if (onFlap) {
        vec4 back = sampleA(vec2(flapSource.x, 1.0 - flapSource.y));
        float l = dot(back.rgb, vec3(0.3333));
        FragColor = vec4(mix(back.rgb, vec3(0.9 + 0.1 * l), backShade), 1.0);
        return;
    }
    FragColor = sampleA(TexCoord);
}
