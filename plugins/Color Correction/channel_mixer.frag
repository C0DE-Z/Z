#version 330 core
// @name Channel Mixer
// @desc Builds each output channel from a mix of the red, green and blue inputs (percent), optionally in monochrome.
// @param redRed Red-Red -200.0 200.0 100.0
// @param redGreen Red-Green -200.0 200.0 0.0
// @param redBlue Red-Blue -200.0 200.0 0.0
// @param greenRed Green-Red -200.0 200.0 0.0
// @param greenGreen Green-Green -200.0 200.0 100.0
// @param greenBlue Green-Blue -200.0 200.0 0.0
// @param blueRed Blue-Red -200.0 200.0 0.0
// @param blueGreen Blue-Green -200.0 200.0 0.0
// @param blueBlue Blue-Blue -200.0 200.0 100.0
// @param monochrome Monochrome 0.0 1.0 0.0 bool
// @strict
// @identity
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform vec2 resolution;
uniform float time;
uniform float redRed;
uniform float redGreen;
uniform float redBlue;
uniform float greenRed;
uniform float greenGreen;
uniform float greenBlue;
uniform float blueRed;
uniform float blueGreen;
uniform float blueBlue;
uniform float monochrome;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    vec3 c = src.rgb;
    vec3 outColor = vec3(dot(c, vec3(redRed, redGreen, redBlue)),
                         dot(c, vec3(greenRed, greenGreen, greenBlue)),
                         dot(c, vec3(blueRed, blueGreen, blueBlue))) / 100.0;
    if (monochrome > 0.5) outColor = vec3(outColor.r);
    FragColor = vec4(clamp(outColor, 0.0, 1.0), src.a);
}
