#version 330 core
// @name Brightness & Contrast
// @desc Raises or lowers the brightness and stretches or flattens the contrast about mid grey.
// @param brightness Brightness -100.0 100.0 0.0
// @param contrast Contrast -100.0 100.0 0.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float brightness;
uniform float contrast;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    vec3 c = (src.rgb - 0.5) * exp2(contrast / 50.0) + 0.5 + brightness / 200.0;
    FragColor = vec4(clamp(c, 0.0, 1.0), src.a);
}
