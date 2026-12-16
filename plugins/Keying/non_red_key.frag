#version 330 core
// @name Non Red Key
// @desc Keys out blue or green backgrounds by how much the channel exceeds red, with defringing.
// @param keyGreen Key Green (off: Blue) 0.0 1.0 1.0 bool
// @param threshold Threshold 0.0 100.0 20.0
// @param defringe Defringe 0.0 100.0 50.0
// @strict
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float keyGreen;
uniform float threshold;
uniform float defringe;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    float screenChannel = keyGreen > 0.5 ? src.g : src.b;
    float other = max(src.r, keyGreen > 0.5 ? src.b : src.g);
    float excess = screenChannel - other;
    float t = threshold / 100.0 * 0.4;
    float alpha = 1.0 - smoothstep(t, t + 0.15, excess);
    vec3 c = src.rgb;
    float limit = mix(screenChannel, other, defringe / 100.0);
    if (keyGreen > 0.5) c.g = min(c.g, limit); else c.b = min(c.b, limit);
    FragColor = vec4(c, src.a * alpha);
}
