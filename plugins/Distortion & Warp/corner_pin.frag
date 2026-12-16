#version 330 core
// @name Corner Pin
// @desc Moves the four corners of the picture (fractions of the frame), e.g. to place it on a screen in the shot.
// @param upperLeftX Upper Left X -1.0 2.0 0.0
// @param upperLeftY Upper Left Y -1.0 2.0 0.0
// @param upperRightX Upper Right X -1.0 2.0 1.0
// @param upperRightY Upper Right Y -1.0 2.0 0.0
// @param lowerLeftX Lower Left X -1.0 2.0 0.0
// @param lowerLeftY Lower Left Y -1.0 2.0 1.0
// @param lowerRightX Lower Right X -1.0 2.0 1.0
// @param lowerRightY Lower Right Y -1.0 2.0 1.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float upperLeftX;
uniform float upperLeftY;
uniform float upperRightX;
uniform float upperRightY;
uniform float lowerLeftX;
uniform float lowerLeftY;
uniform float lowerRightX;
uniform float lowerRightY;

float cross2(vec2 a, vec2 b) { return a.x * b.y - a.y * b.x; }

// Inverse bilinear interpolation: where p sits in the quad a-b-c-d
// (a upper left, b upper right, c lower right, d lower left).
vec2 inverseBilinear(vec2 p, vec2 a, vec2 b, vec2 c, vec2 d) {
    vec2 e = b - a;
    vec2 f = d - a;
    vec2 g = a - b + c - d;
    vec2 h = p - a;
    float k2 = cross2(g, f);
    float k1 = cross2(e, f) + cross2(h, g);
    float k0 = cross2(h, e);
    float v;
    if (abs(k2) < 1e-6) {
        v = -k0 / k1;
    } else {
        float w = k1 * k1 - 4.0 * k0 * k2;
        if (w < 0.0) return vec2(-1.0);
        w = sqrt(w);
        v = (-k1 - w) / (2.0 * k2);
        if (v < 0.0 || v > 1.0) v = (-k1 + w) / (2.0 * k2);
    }
    float denom = e.x + g.x * v;
    float u = abs(denom) > 1e-6 ? (h.x - f.x * v) / denom : (h.y - f.y * v) / (e.y + g.y * v);
    return vec2(u, v);
}

void main() {
    vec2 p = vec2(TexCoord.x, 1.0 - TexCoord.y);
    vec2 uv = inverseBilinear(p, vec2(upperLeftX, upperLeftY), vec2(upperRightX, upperRightY),
                              vec2(lowerRightX, lowerRightY), vec2(lowerLeftX, lowerLeftY));
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        FragColor = vec4(0.0);
        return;
    }
    FragColor = texture(videoTexture, vec2(uv.x, 1.0 - uv.y));
}
