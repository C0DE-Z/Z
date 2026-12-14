#version 330 core
// @name Linear Wipe
// @category Transitions/Basic
// @desc A straight edge sweeps across the frame revealing B, at any angle with an adjustable soft edge.
// @param angle Angle (degrees) 0.0 360.0 0.0
// @param softness Edge Softness 0.0 0.5 0.05
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;   // outgoing clip (A)
uniform sampler2D videoTexture2;  // incoming clip (B)
uniform float progress;           // 0 at the transition start, 1 at its end
uniform vec2 resolution;
uniform float angle;
uniform float softness;

void main() {
    float rad = radians(angle);
    vec2 dir = vec2(cos(rad), sin(rad));
    vec2 p = (TexCoord - 0.5) * vec2(resolution.x / max(resolution.y, 1.0), 1.0);
    // Project onto the wipe direction and normalise so 0..1 spans the frame.
    vec2 corner = 0.5 * vec2(resolution.x / max(resolution.y, 1.0), 1.0);
    float extent = abs(dir.x) * corner.x + abs(dir.y) * corner.y;
    float d = dot(p, dir) / max(extent, 1e-4) * 0.5 + 0.5;
    float edge = mix(-softness, 1.0 + softness, progress);
    float m = smoothstep(edge - softness - 1e-4, edge + softness + 1e-4, d);
    FragColor = mix(texture(videoTexture2, TexCoord), texture(videoTexture, TexCoord), m);
}
