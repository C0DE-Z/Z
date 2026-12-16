#version 330 core
// @name Apply LUT
// @desc Grades the picture with a 3D look-up table (.cube), as Lumetri's Input LUT and Creative Look. Choose the file in Active Effects (right-click > Choose LUT File).
// @param intensity Intensity 0.0 100.0 100.0
// @lut
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform sampler3D lutTexture;
uniform int hasLut;
uniform float lutSize;
uniform vec3 lutDomainMin;
uniform vec3 lutDomainMax;
uniform float intensity;

void main() {
    vec4 c = texture(videoTexture, TexCoord);
    if (hasLut == 0 || lutSize < 2.0) {
        FragColor = c;
        return;
    }
    vec3 x = clamp((c.rgb - lutDomainMin) / max(lutDomainMax - lutDomainMin, vec3(1e-6)), 0.0, 1.0);
    // Sample at the centres of the first and last entries.
    vec3 coord = x * ((lutSize - 1.0) / lutSize) + 0.5 / lutSize;
    vec3 graded = texture(lutTexture, coord).rgb;
    FragColor = vec4(mix(c.rgb, graded, clamp(intensity / 100.0, 0.0, 1.0)), c.a);
}
