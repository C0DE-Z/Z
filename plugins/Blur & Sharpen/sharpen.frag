#version 330 core
// @name Sharpen
// @desc Increases contrast at edges.
// @param amount Sharpen Amount 0.0 500.0 0.0
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float amount;

void main() {
    vec2 px = 1.0 / resolution;
    vec4 src = texture(videoTexture, TexCoord);
    vec3 neighbors = texture(videoTexture, TexCoord + vec2(px.x, 0.0)).rgb + texture(videoTexture, TexCoord - vec2(px.x, 0.0)).rgb
                   + texture(videoTexture, TexCoord + vec2(0.0, px.y)).rgb + texture(videoTexture, TexCoord - vec2(0.0, px.y)).rgb;
    vec3 c = src.rgb + (src.rgb - neighbors * 0.25) * amount / 100.0;
    FragColor = vec4(clamp(c, 0.0, 1.0), src.a);
}
