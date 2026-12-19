# Building and testing Z

[Architecture](../architecture/ARCHITECTURE.md) · [File and storage guide](../architecture/FILE_GUIDE.md) · [Test targets](../../tests/CMakeLists.txt)

## Launch the current source on Windows

Save your edits and close the previous editor, then double-click the [source launcher](../../run.bat) or run `.\run.bat`. It uses the same MinGW prefix, Qt plugin path and Release build directory as the test runner below. It configures Ninja on first use and incrementally builds `z` before starting `build-tests\bin\z.exe`. A failed build stops the launch. This does **not** refresh an existing window, an installed shortcut or the separate portable package. Avoid running builds and tests concurrently in this directory.

For a startup check, `.\run.bat --smoke-test` waits for the built editor to initialize OpenGL, show a window with a separate test identity and quit. It returns the process exit code. This is not a packaging or editing test. The `keyinterp` group in `EditorTests` checks the Effect Controls layout, key selection, navigation and editing at narrow and wide dock sizes.

## Test on Windows

From the repository root in PowerShell or Command Prompt, use the [Windows test runner](../../run_tests.bat). Pick **one** of these commands. Running it without arguments is the same as `all`.

```powershell
.\run_tests.bat
.\run_tests.bat keys
.\run_tests.bat quick
.\run_tests.bat editor
.\run_tests.bat --help
```

| Mode | Runs | Use it for |
| --- | --- | --- |
| `keys` | `EditorTests` restricted to `cutkeys,shortcuts` | Actual Qt key dispatch, tool buttons, upgrading an older shortcut profile, linked cuts, undo and short-sequence playback. |
| `quick` | CTest except suites labelled `gpu` | Core and media checks without running the editor and OpenGL mask suite. This filters execution, not compilation. |
| `editor` | The full `EditorTests` integration executable | Real Qt windows, keyboard and pointer input, projects, recovery, audio, effects, media and export. |
| `all` | All registered CTest suites plus Node release-selector tests when Node is available | Regression pass. This does not build an installer or run performance benchmarks. |

The editor suite includes `continuity` (cuts and reopening, reverse preview, thumbnail pixels, holds, motion keys, locked partners and 24/60 fps edit limits), `intervals` (variable frame timing), `reversemovie` (linked cuts, reversed flash and beep through the export dialog) and `footage` (a copy of the repository sample). For a focused rerun after building, use a PowerShell session with the same MinGW, Qt and FFmpeg tools on `PATH`:

```powershell
$previous = $env:Z_EDITOR_TESTS
try {
    $env:Z_EDITOR_TESTS = 'cutkeys,continuity,intervals,reversemovie,footage,audiotimeline'
    ctest --test-dir build-tests -R '^EditorTests$' --no-tests=error --output-on-failure -V
} finally {
    $env:Z_EDITOR_TESTS = $previous
}
```

For the long speed-edit regression, run `ctest --test-dir build-tests -R ^ClipTimeTests$ -V` after `quick` or `all`. The `[RIPPLE]` timing covers only the operation on the track model, not setup, repainting or decoding. Correct positions, transitions and key times are assertions; elapsed time is diagnostic.

The runner changes to its own directory and restores the caller’s directory. It configures a Release Ninja tree in `build-tests/`. `keys` and `editor` build `test_editor`; `quick` and `all` build `z_tests`. Tests use the compiler/Qt environment, not DLLs copied from a previous package. The script scopes its environment changes to this run. Avoid simultaneous test runs sharing this directory and recovery profile.

* Set `Z_TEST_PREFIX` to your MSYS2 MinGW prefix if it is not `C:\msys64\mingw64`. Set `Z_TEST_JOBS` to a positive number for build parallelism (default 4). Use a single consistent toolchain and Qt installation.
* `EditorTests` uses a separate application identity, temporary preferences, muted output, test-generated projects and media. It opens windows and requires a usable graphical desktop. Keep a working audio device available for playback checks. The recovery test deliberately terminates its own child process.
* When the repository demo is present at configuration, the suite edits a temporary copy, saves and reopens the edit, exports a marked range, then checks the decoded frames and sound duration. Optional tracked-mask checks need matching footage in `Z_MASK_FOOTAGE` and one or more model paths in `Z_TEST_YOLO_MODELS` (semicolon-separated). A missing optional fixture is not a pass for that case.
* Exit status `0` means the requested run or help succeeded, `1` indicates a setup/build/test failure and `2` is an invalid argument. Run from a terminal to keep the output. `build-tests/Testing/Temporary/LastTest.log` contains the most recent CTest run; check for `[SKIP]` and `[FAIL]` as well as the summary. Setup, compiler and Node messages are in the terminal, not the CTest log. Copy the log before a rerun if needed.
* If CMake reports a different generator or toolchain, use a fresh build tree. Confirm the old one contains only generated output before moving it aside. Do not delete projects, media or the runtime cache as a build fix.

## Dependencies

- C++20 compiler, CMake 3.20 or newer, `pkg-config`, and a supported generator. Use Ninja with the Windows runner.
- Qt 6 Core, Widgets, Gui, Network, OpenGL and OpenGLWidgets. Qt Test is additionally required when `Z_BUILD_TESTS=ON`.
- Desktop OpenGL 3.3 or newer for interactive rendering; PortAudio, SQLite 3 and FFmpeg development libraries (`libavformat`, `libavcodec`, `libavutil`, `libswscale`, `libswresample`).
- FFmpeg and FFprobe **executables** on `PATH` for media fixtures, conversion and verification. The batch runner checks for the `libx264` encoder. DLLs alone are insufficient.
- Optional: OpenCV with core, dnn and imgproc for model-backed detection. On supported x64 Windows builds with OpenCV, `Z_DIRECTML` enables the ONNX Runtime DirectML backend. This is separate from installing model weights.
- Optional: Node.js 20 or newer for `node --test js/releases.test.js`. The test does not require building the website. If Node is unavailable the batch runner reports a skip.

### Windows toolchain (MSYS2 MinGW64)

Run the package installation in a **MinGW64 MSYS2 shell**, not in PowerShell:

```bash
pacman -S --needed mingw-w64-x86_64-toolchain mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja mingw-w64-x86_64-pkgconf mingw-w64-x86_64-qt6-base mingw-w64-x86_64-ffmpeg mingw-w64-x86_64-portaudio mingw-w64-x86_64-sqlite3
```

For the runner, the DirectML option is enabled only if both `microsoft.ai.directml.zip` and `microsoft.ml.onnxruntime.directml.zip` are present in `build-dependencies/directml/`. [DirectML configuration](../../cmake/DirectML.cmake) validates pinned hashes when that backend is used. Without the two archives, the runner configures it off rather than requesting a download. Manual Windows configurations with DirectML on can fetch archives during configure.

For manual PowerShell builds, expose the same prefix to the process:

```powershell
$env:PATH = "C:\msys64\mingw64\bin;C:\msys64\usr\bin;$env:PATH"
$env:QT_PLUGIN_PATH = 'C:\msys64\mingw64\share\qt6\plugins'
```

### macOS (Homebrew)

```bash
brew install qt@6 ffmpeg portaudio sqlite pkgconf cmake ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$(brew --prefix qt@6)"
```

### Linux (Ubuntu / Debian)

```bash
sudo apt-get update
sudo apt-get install build-essential cmake ninja-build pkg-config qt6-base-dev libqt6opengl6-dev ffmpeg libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev portaudio19-dev libsqlite3-dev libgl1-mesa-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

## Manual build targets

If the platform step did not configure the project, run `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release` first. On eligible Windows configurations append `-DZ_DIRECTML=OFF` for an offline build without DirectML. Then:

```bash
cmake --build build --target z_tests --parallel 4
ctest --test-dir build --output-on-failure --no-tests=error
```

`z` is the desktop application. `test_editor` compiles the same application sources except the desktop entry point and drives the window through a test harness. A complete default build (`cmake --build build --parallel 4`) also builds `bench_playback`, `bench_export` and `editor_bench`; CTest does not run those benchmarks. Shader files are staged beside the editor executables on build. Rebuild after editing a shader, even if no C++ file changed.

For the desktop application only, without Qt Test or benchmark targets:

```bash
cmake -S . -B build-app -G Ninja -DCMAKE_BUILD_TYPE=Release -DZ_BUILD_TESTS=OFF -DZ_DEVELOPER_BUILD=OFF
cmake --build build-app --target z --parallel 4
```

`Z_DEVELOPER_BUILD` controls developer presentation and behaviour separately from the CMake optimization level. An ordinary single-configuration build places the desktop target in the build tree’s `bin/` directory, not the portable distribution. Packaging is separate: Windows deployment recreates its own build and staging directories. It is not required to run tests and should not be used as a substitute for them.
