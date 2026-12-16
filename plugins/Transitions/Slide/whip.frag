#version 330 core
// @name Whip
// @category Transitions/Slide
// @desc A fast pan: A whips out and B in, with motion blur at the peak.
// @param direction Direction (0 Left 1 Right 2 Up 3 Down) 0.0 3.0 0.0
// @param motionBlur Motion Blur 0.0 1.0 0.6
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float time;
uniform float direction;
uniform float motionBlur;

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
vec2 dirVector(int d) {
    if (d == 1) return vec2(1.0, 0.0);
    if (d == 2) return vec2(0.0, -1.0);
    if (d == 3) return vec2(0.0, 1.0);
    return vec2(-1.0, 0.0);
}

vec4 strip(vec2 p) {
    // A followed by B along the pan: p in A's frame, beyond it B's.
    if (p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0) {
        vec2 q = p - floor(p);
        return sampleB(vec2(q.x, 1.0 - q.y));
    }
    return sampleA(vec2(p.x, 1.0 - p.y));
}

void main() {
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y);
    vec2 dir = dirVector(int(floor(direction + 0.5)));
    float eased = progress * progress * progress * (progress * (progress * 6.0 - 15.0) + 10.0);
    float blur = motionBlur * sin(progress * 3.14159265) * 0.25;
    vec4 sum = vec4(0.0);
    const int TAPS = 24;
    for (int i = 0; i < TAPS; ++i) {
        float t = (float(i) / float(TAPS - 1) - 0.5) * blur;
        sum += strip(p - dir * (eased + t));
    }
    FragColor = progress >= 1.0 ? sampleB(TexCoord) : sum / float(TAPS);
}
