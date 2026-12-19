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

## Documentation and tests

- [Build and run tests](docs/building/BUILDING.md) · [Windows test runner](run_tests.bat) — use `keys` for the focused shortcut check or no arguments for the full suite.
- [Architecture](docs/architecture/ARCHITECTURE.md) · [File index and project storage](docs/architecture/FILE_GUIDE.md)
- [Masking and layers](docs/MASKING_AND_LAYERS.md) · [Shader plugin developer guide](https://z.codezey.dev/docs/shader_plugin_guide.html)

## Website and releases

- Website: [z.codezey.dev](https://z.codezey.dev)
- Releases: [GitHub Releases](https://github.com/C0DE-Z/Z/releases)
- Issues: [GitHub Issues](https://github.com/C0DE-Z/Z/issues)

* as always made with ❤️ from CodeZ
