#version 330 core
// @name Iris
// @category Transitions/Basic
// @desc A circular (or diamond) opening reveals B from a chosen centre point. Close inverts it: A shrinks away into a closing iris.
// @param centerX Center X 0.0 1.0 0.5
// @param centerY Center Y 0.0 1.0 0.5
// @param shape Diamond Shape 0.0 1.0 0.0 bool
// @param softness Edge Softness 0.0 0.3 0.02
// @param closing Close Instead of Open 0.0 1.0 0.0 bool
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float centerX;
uniform float centerY;
uniform float shape;
uniform float softness;
uniform float closing;

float easeInOut(float t) { return t * t * (3.0 - 2.0 * t); }

void main() {
    float aspect = resolution.x / max(resolution.y, 1.0);
    vec2 p = (TexCoord - vec2(centerX, 1.0 - centerY)) * vec2(aspect, 1.0);
    float d = shape > 0.5 ? (abs(p.x) + abs(p.y)) : length(p);
    // Radius that covers the whole frame from this centre.
    vec2 farCorner = max(vec2(centerX, 1.0 - centerY), 1.0 - vec2(centerX, 1.0 - centerY)) * vec2(aspect, 1.0);
    float maxRadius = shape > 0.5 ? (farCorner.x + farCorner.y) : length(farCorner);
    float t = easeInOut(progress);
    vec4 a = texture(videoTexture, TexCoord);
    vec4 b = texture(videoTexture2, TexCoord);
    if (closing > 0.5) {
        float r = (1.0 - t) * (maxRadius + softness);
        float inside = 1.0 - smoothstep(r - softness, r + 1e-4, d);
        FragColor = mix(b, a, inside);
    } else {
        float r = t * (maxRadius + softness);
        float inside = 1.0 - smoothstep(r - softness, r + 1e-4, d);
        FragColor = mix(a, b, inside);
    }
}
