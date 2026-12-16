#version 330 core
// @name Gaussian Blur
// @desc A smooth blur (two passes). Blurriness is in pixels of a 1080-line frame, so preview and export match.
// @param blurriness Blurriness 0.0 200.0 20.0
// @param dimensions Blur Dimensions (0 Both 1 Horizontal 2 Vertical) 0.0 2.0 0.0
// @strict
// @passes 2
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float blurriness;
uniform float dimensions;
uniform int passIndex;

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
    float sigma = blurriness * resolution.y / 1080.0 * 0.5;
    int mode = int(floor(dimensions + 0.5));
    bool horizontalPass = passIndex == 0;
    bool active = horizontalPass ? mode != 2 : mode != 1;
    FragColor = active ? gaussian1D(videoTexture, TexCoord, horizontalPass ? vec2(1.0, 0.0) : vec2(0.0, 1.0), sigma)
                       : texture(videoTexture, TexCoord);
}
