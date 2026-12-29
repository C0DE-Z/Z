# Z

Z is an experimental non-linear video editor.

-[![Vibe score](https://isvibecoded.com/api/badge?repo=C0DE-Z/Z)](https://isvibecoded.com/C0DE-Z/Z) 
## Why Z?

- **Performance:** Z is built with performance in mind. Its editing and rendering pipelines aim to make the most of available CPU and GPU resources, keeping playback, effects, and exports as fast as possible.
- **Shaders and effects:** Z supports custom GLSL shaders, allowing users to create their own visual effects rather than relying entirely on built-in ones.
- **Plugins:** Effects can also be written in C++ and compiled to WebAssembly. Z runs them in a sandbox with no access to files, the network or the rest of the editor, under a memory and per-frame time limit, so a broken or hostile plugin can't take your project down with it.
- **Experimentation:** Z isn't just intended for traditional editing. Features like datamoshing, frame manipulation, and custom processing make it possible to explore more unusual approaches to video editing.
- **Open Source:** Z is open source under the GNU General Public License v3.0. You're free to use it, modify it, and share your own versions.
- **Zero cost:** Z is 100% free. Nothing else to it.
- **Your work stays yours:** Z edits your projects locally. You do not need to credit Z for what you make. Your work is not used to train AI models.

Z is in active development. Features and performance can change between builds.

> Keep backups of your project **and** source media. macOS and Linux builds still need user testing. Please report any crashes or issues.

## Pictures, GIFs and sound files

Import or drop pictures (PNG, JPEG, WebP, TIFF, BMP, TGA), animated GIF and APNG, and audio files (WAV, MP3, FLAC, M4A, OGG, Opus, AIFF) the same way as videos. A picture lands as a 5 second clip; change that under **Preferences → Timeline → Still image duration**, and trim it to any length afterwards. Phone photos are turned the right way up from their EXIF orientation.

Double-click anything in the Program Monitor to select the clip on top at that point and show its box: drag inside to move it, drag a handle to resize, the round handle to rotate. Effect Controls opens with it.

## Writing effects

Effects and transitions are GLSL fragment shaders in [`plugins/`](plugins/README.md). That page lists the header tags and the uniforms Z provides, and how to write sandboxed C++ plugins with [`plugins/sdk/z_plugin.h`](plugins/sdk/z_plugin.h).

## Website and releases

- Website: [z.codezey.dev](https://z.codezey.dev)
- Releases: [GitHub Releases](https://github.com/C0DE-Z/Z/releases)
- Issues: [GitHub Issues](https://github.com/C0DE-Z/Z/issues)

* as always made with ❤️ from CodeZ
