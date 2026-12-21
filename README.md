# Z

Z is an experimental non-linear video editor.

## Why Z?

- **Performance:** Z is built with performance in mind. Its editing and rendering pipelines aim to make the most of available CPU and GPU resources, keeping playback, effects, and exports as fast as possible.
- **Shaders and effects:** Z supports custom GLSL shaders, allowing users to create their own visual effects rather than relying entirely on built-in ones.
- **Plugins:** The plugin system is designed to make Z more extensible, giving developers room to create and share new effects and tools.
- **Experimentation:** Z isn't just intended for traditional editing. Features like datamoshing, frame manipulation, and custom processing make it possible to explore more unusual approaches to video editing.
- **Open Source:** Z is open source under the GNU General Public License v3.0. You're free to use it, modify it, and share your own versions.
- **Zero cost:** Z is 100% free. Nothing else to it.
- **Your work stays yours:** Z edits your projects locally. You do not need to credit Z for what you make. Your work is not used to train AI models.

Z is in active development. Features and performance can change between builds.

> Keep backups of your project **and** source media. macOS and Linux builds still need user testing. Please report any crashes or issues.

## Cutting a clip

Select an unlocked clip and place the playhead **inside** it. On a new profile, press **Ctrl+K** to split immediately, or **C** to select Razor and click where to cut. **V** returns to Selection. When Linked Selection is on, linked sound follows the picture.

If your previous setup used **C** for Split, Z keeps that binding and uses **Ctrl+K** for Razor if free. Check **Help → Keyboard Shortcuts** and search for `C` to see the active assignments. There is no need to reset other shortcuts.

## Building

Z needs a C++20 compiler, CMake 3.20+, Ninja, Qt 6, FFmpeg (the libraries and the `ffmpeg` command), PortAudio and SQLite. OpenCV is optional and enables object detection.

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure -LE gpu   # leave out -LE gpu to include the tests that need OpenGL 3.3
```

- **Windows:** install [MSYS2](https://www.msys2.org) and, from its MINGW64 or UCRT64 shell, the `toolchain`, `cmake`, `ninja`, `qt6-base`, `qt6-tools`, `ffmpeg`, `opencv`, `portaudio` and `sqlite3` packages of that environment. `run.bat` builds and starts the editor, `run_tests.bat` runs the tests (`run_tests.bat keys` for the shortcut checks only) and `build_installer.bat` makes the installer. They look for MSYS2 in `C:\msys64\mingw64`; set `Z_TEST_PREFIX` to use another environment.
- **Linux (Ubuntu 24.04):** `sudo apt install build-essential cmake ninja-build pkg-config qt6-base-dev libgl1-mesa-dev libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev ffmpeg portaudio19-dev libsqlite3-dev libopencv-dev`
- **macOS:** `brew install qt6 ffmpeg opencv portaudio sqlite3 pkg-config ninja cmake`

`cmake --install build --prefix <dir>` stages the editor with its shaders. Benchmarks are described in [PERFORMANCE_REPORT.md](PERFORMANCE_REPORT.md).

## Writing effects

Effects and transitions are GLSL fragment shaders in [`plugins/`](plugins/README.md). That page lists the header tags and the uniforms Z provides.

## Website and releases

- Website: [z.codezey.dev](https://z.codezey.dev)
- Releases: [GitHub Releases](https://github.com/C0DE-Z/Z/releases)
- Issues: [GitHub Issues](https://github.com/C0DE-Z/Z/issues)

* as always made with ❤️ from CodeZ
