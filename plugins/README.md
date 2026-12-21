# Shader plugins

Every `.frag` file in this folder is an effect or a transition. Z reads the folder at
startup and again when you choose **Effects → Reload Plugins**, so you can edit a shader
and see it without rebuilding anything.

- The file name without `.frag` is the plugin id that projects store. Keep it unique and
  don't rename a shader that is already used in a project.
- Sub-folders are the categories in the Effects panel: `Glitch/my_glitch.frag` shows up
  under Glitch. Anything under `Transitions/` is a transition.
- Shaders are GLSL 3.30 core fragment shaders. Z supplies the vertex shader.

## Minimal effect

```glsl
#version 330 core
// @name Tint
// @desc Pushes the picture towards red.
// @param amount Amount 0.0 1.0 0.5
in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D videoTexture;
uniform float amount;

void main() {
    vec4 src = texture(videoTexture, TexCoord);
    FragColor = vec4(mix(src.rgb, src.rgb * vec3(1.0, 0.6, 0.6), amount), src.a);
}
```

Keep the alpha of the source pixel unless the effect is meant to change it.

## Header tags

Tags are `//` comment lines. Put them at the top of the file.

| Tag | Meaning |
|---|---|
| `// @name Display Name` | Name shown in the Effects panel. Defaults to the file name. |
| `// @desc Text` | Tooltip. |
| `// @category A/B` | Category. Overrides the folder the file sits in. |
| `// @param uniform Label min max default` | A slider bound to `uniform float uniform`. The label may contain spaces. Sliders can be keyframed. |
| `// @param uniform Label 0.0 1.0 1.0 bool` | A checkbox. The uniform is `1.0` when checked and `0.0` when not. |
| `// @passes N` | Runs the shader N times (1 to 8), each pass reading the previous one. |
| `// @lut` | The effect takes a `.cube` LUT file, see `Color Correction/apply_lut.frag`. |

## Uniforms Z sets

Declare only the ones you use.

| Uniform | Type | Value |
|---|---|---|
| `videoTexture` | `sampler2D` | The picture so far: the clip after the effects above this one. In a transition, the outgoing clip. |
| `videoTexture2` | `sampler2D` | Transitions only: the incoming clip. |
| `progress` | `float` | Transitions only: 0 at the start, 1 at the end. |
| `originalTexture` | `sampler2D` | Input of the first pass. Stays the same across `@passes`. |
| `passIndex`, `passCount` | `int` | Current pass, counted from 0, and the number of passes. |
| `feedbackTexture` | `sampler2D` | The previous output frame, for trails and other temporal effects. |
| `maskTexture`, `hasMask`, `invertMask` | `sampler2D`, `int`, `float` | The effect's mask. A shader that declares `maskTexture` applies the mask itself. Otherwise Z composites the effect through the mask. |
| `lutTexture`, `hasLut`, `lutSize`, `lutDomainMin`, `lutDomainMax` | `sampler3D`, `int`, `float`, `vec3`, `vec3` | The LUT chosen for an `@lut` effect. |
| `resolution` | `vec2` | Render size in pixels. |
| `aspect` | `float` | Width divided by height. |
| `time` | `float` | Seconds from the start of the clip. |
| `audioBass`, `audioMid`, `audioTreble`, `audioVolume` | `float` | Levels of the sound that is playing, 0 to 1. |
| `mouse`, `mouseX`, `mouseY`, `mousePressed` | `vec2`, `float`, `float`, `int` | Pointer position over the preview, 0 to 1 with the origin at the bottom left. |

`TexCoord` runs from (0, 0) at the bottom left to (1, 1) at the top right.

## Things to know

- A shader that fails to compile is skipped. The compiler message is in the log
  (**Help → Open Log Folder**, or the console of a developer build).
- When two files share a name, the newest one wins and the log says which was ignored.
- `audio*` and `mouse*` follow live playback and the pointer. They are not recorded, so
  an export does not reproduce them frame for frame.
