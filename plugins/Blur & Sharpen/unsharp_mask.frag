#version 330 core
// @name Unsharp Mask
// @desc Sharpens by adding back the difference from a blurred copy (two passes); Threshold leaves flat areas alone.
// @param amount Amount 0.0 500.0 100.0
// @param radius Radius 0.1 30.0 4.0
// @param threshold Threshold 0.0 255.0 0.0
// @strict
// @passes 2
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float amount;
uniform float radius;
uniform float threshold;
uniform int passIndex;
uniform sampler2D originalTexture;

// One Gaussian pass along `direction` (pixels), premultiplied so transparent
// pixels do not darken the edges. Sigma is in render pixels.
vec4 gaussian1D(sampler2D image, vec2 uv, vec2 direction, float sigma) {
    if (sigma < 0.3) return texture(image, uv);
    float radius = ceil(3.0 * sigma);
    float stepPx = max(1.0, radius / 32.0);
    vec2 texel = direction / resolution;
    vec4 sum = vec4(0.0);
    float weightSum = 0.0;
    for (float i = -radius; i <= radius; i += stepPx) {
        float w = exp(-0.5 * i * i / (sigma * sigma));
        vec4 s = texture(image, uv + texel * i);
        sum += vec4(s.rgb * s.a, s.a) * w;
        weightSum += w;
    }
    vec4 r = sum / max(weightSum, 1e-6);
    return r.a > 1e-5 ? vec4(r.rgb / r.a, r.a) : vec4(0.0);
}

void main() {
    float sigma = radius * resolution.y / 1080.0;
    if (passIndex == 0) {
        FragColor = gaussian1D(videoTexture, TexCoord, vec2(1.0, 0.0), sigma);
        return;
    }
    vec4 blurred = gaussian1D(videoTexture, TexCoord, vec2(0.0, 1.0), sigma);
    vec4 original = texture(originalTexture, TexCoord);
    vec3 detail = original.rgb - blurred.rgb;
    float strength = abs(dot(detail, vec3(0.2126, 0.7152, 0.0722))) * 255.0 >= threshold ? amount / 100.0 : 0.0;
    FragColor = vec4(clamp(original.rgb + detail * strength, 0.0, 1.0), original.a);
}
