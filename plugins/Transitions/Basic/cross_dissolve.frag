#version 330 core
// @name Cross Dissolve
// @category Transitions/Basic
// @desc Blends A into B. Linear Light mixes in linear light, which avoids the dark dip of a plain sRGB mix.
// @param linearLight Linear Light Blend 0.0 1.0 1.0 bool
// @param smoothness Ease In/Out 0.0 1.0 0.0
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float linearLight;
uniform float smoothness;

float easeInOut(float t) { return t * t * (3.0 - 2.0 * t); }

void main() {
    float t = mix(progress, easeInOut(progress), smoothness);
    vec4 a = texture(videoTexture, TexCoord);
    vec4 b = texture(videoTexture2, TexCoord);
    if (linearLight > 0.5) {
        vec3 la = pow(max(a.rgb, 0.0), vec3(2.2));
        vec3 lb = pow(max(b.rgb, 0.0), vec3(2.2));
        FragColor = vec4(pow(mix(la, lb, t), vec3(1.0 / 2.2)), mix(a.a, b.a, t));
    } else {
        FragColor = mix(a, b, t);
    }
}
