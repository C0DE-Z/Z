# Plugins

Every `.frag` file in this folder is a shader effect or transition, and every `.wasm` file
is a [C++ plugin](#c-plugins). Z reads the folder at startup and again when you choose
**Effects → Reload Plugins**, so you can edit a plugin and see it without rebuilding Z.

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

## C++ plugins

Effects can also be written in C++ (or Rust, Zig, anything that compiles to WebAssembly).
They are built into a `.wasm` file and Z runs them in a sandbox ([wasmtime](https://wasmtime.dev)):

- no files, network, threads or access to Z or the rest of your machine, only the frame
  Z hands over
- at most 512 MB of memory
- a time limit per frame: 1 second in the preview, 15 seconds while exporting

A plugin that crashes, runs out of memory or overruns is switched off with a message in the
status bar, and the frame carries on without it. **Effects → Reload Plugins** gives it
another go.

They run on the CPU at their place in the effect stack, between shaders, masks apply to
them like to any effect. Use them for what a shader can't do well: sorting, looking at a
whole row or frame, keeping state from one frame to the next. `Glitch/span_sort.wasm`
(source in `sdk/examples/span_sort.cpp`) is a real pixel sort.

### Building one

You need clang with the wasm32 target and its linker, wasm-ld:

- MSYS2: `pacman -S mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-lld`
- Ubuntu: `apt install clang lld`
- macOS: `brew install llvm lld` (Apple's clang has no WebAssembly linker)

```sh
bash plugins/sdk/build.sh my_effect.cpp   # or plugins\sdk\build.ps1 my_effect.cpp
```

Copy the `.wasm` into the plugins folder (a sub-folder is the category, like shaders) and
reload plugins. The file name is the plugin id.

```cpp
#include "z_plugin.h"

Z_PLUGIN(R"(
@name Channel Swap
@desc Swaps red and blue.
@param amount Amount 0.0 1.0 1.0
)")

void render(z::Frame& frame, const z::Params& params, double time) {
    const float amount = params[0];
    for (int y = 0; y < frame.height; ++y) {
        z::Pixel* row = frame.row(y);
        for (int x = 0; x < frame.width; ++x) {
            z::Pixel& p = row[x];
            const float red = p.r;
            const float blue = p.b;
            p.r = z::toByte(z::mix(red, blue, amount));
            p.b = z::toByte(z::mix(blue, red, amount));
        }
    }
}
```

- The header uses the same tags as shaders: `@name`, `@desc`, `@category` and `@param`
  (with `bool` for checkboxes). `@passes` and `@lut` don't apply, and C++ plugins can't be
  transitions.
- `frame` is straight RGBA with row 0 at the top, at the size Z renders (the preview can be
  smaller than the sequence). Alpha is passed in, but Z keeps the clip's own alpha.
- `params[i]` follows the order of the `@param` lines, keyframes already applied.
  `params.on(i)` reads a checkbox.
- `time` is seconds from the start of the clip.
- Globals survive from frame to frame. Every clip gets its own copy of the plugin, and an
  export gets another one, so state never leaks between them.
- There's no standard library. `z_plugin.h` has `z::alloc`/`z::release`, `new`/`delete`,
  math (`z::sin`, `cos`, `exp`, `log`, `pow`, `sqrt`, `floor`, `mix`, `clamp`…), `z::luma`,
  `z::hash` and `z::Random`. A plugin built against wasi-libc also loads: `printf` goes to
  the log and other system calls fail.
- Speed: pixels are bytes and bytes can alias anything, so a store through a pixel makes
  the compiler reload every global. Copy globals into locals before hot loops (see the span
  sort example). Expect roughly half the speed of the same code built natively.

### The ABI

For other languages, this is what Z looks for. Everything is 32-bit WebAssembly.

| Export | Signature | |
|---|---|---|
| `memory` | | The plugin's memory. |
| `z_abi_version` | `() -> i32` | Returns 1. |
| `z_describe` | `() -> i32` | Pointer to the header text, UTF-8, NUL-terminated, at most 64 KB. |
| `z_frame` | `(i32 width, i32 height) -> i32` | Pointer to `width * height * 4` bytes where Z writes the frame. 0 if there's no room. |
| `z_set_param` | `(i32 index, f32 value)` | Optional. Called for every parameter before each frame. |
| `z_process` | `(i32 width, i32 height, f64 time) -> i32` | Processes the frame in place. 0 to use the result, anything else to leave the picture alone. |
| `_initialize` | `()` | Optional. Called once after loading (C++ constructors, WASI reactors). |

Modules may not import anything except `wasi_snapshot_preview1` functions, which are stubs.
