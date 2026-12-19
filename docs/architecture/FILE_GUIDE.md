# Z file and storage guide

[Architecture](ARCHITECTURE.md) · [Build and test](../building/BUILDING.md) · [Runtime storage](#runtime-storage) · [Source index](#source-index) · [Shader index](#shader-index)

**If you are moving an edit, copy the project and the media.** The project records decisions and references. It does not contain your footage. Neither a rendered movie nor a backup of just the project can recreate the source material.

## Find the right system

| Symptom or question | Start here | Then check |
| --- | --- | --- |
| C does nothing, picks a tool or cuts unexpectedly | Shortcuts preferences and `ShortcutManager` | The shared menu action, focus, timeline selection, playhead position and track locks. A text box must still accept C. |
| A cut moves one track but not another | Timeline selection, links and sync locks | `TimelineEdit`, source-time mapping, and whether the command edits selected clips or all tracks. |
| A movie plays but a thumbnail or waveform is missing | The Project bin’s offline state | Source retry, thumbnail and waveform caches. Open the source, not the exported file, to test a relink. |
| A filter is missing after a source build | The plugin tree beside the running program | Check the actual executable directory, shader metadata, reload result and GL compile log. |
| Preview and output differ | In/Out, preview resolution and monitor zoom | Preview can adapt or hold a frame. Compare the same presentation time at export quality, with the intended alpha and colour settings. |
| There is a save warning or recovery prompt | The project, its sibling backup and the session record | Keep all three until the edit reopens correctly. Save recovered work under a new name. |
| The website offers the wrong download | The release-channel selector and its tests | CI packaging and published assets. The website is not the desktop application. |

## Runtime storage

Windows examples below use the application identity `Z-Creative` / `Z`. The authoritative locations come from Qt. Local means `QStandardPaths::AppLocalDataLocation` (normally `%LOCALAPPDATA%\Z-Creative\Z`); roaming means `AppDataLocation` (normally `%APPDATA%\Z-Creative\Z`). Other operating systems resolve those locations differently. The test editor uses a separate application name and temporary preferences.

| What | Where and why | What to preserve |
| --- | --- | --- |
| Project | A JSON document at the name chosen in Save As. Tracks, clip timing, media references, effects, masks, keys and sequence settings belong here. | Keep versioned copies outside build and cache folders. Save is not a media archive. |
| Previous save | A sibling with `.bak` appended to the project name, for example `Interview.json.bak`. The editor preserves the previous valid save before replacing it. | Keep it if the newest file is damaged. Opening a backup through the recovery prompt should leave you with an unsaved edit, not overwrite the original. |
| Original media | External paths stored in the bin and clip data. Unused bin entries can still be part of a project. | Back up footage and sound. If the original is restored to its old path, open the offline bin entry again. Removing unused entries does not delete media from disk. |
| Presets and dependencies | User-chosen effect stacks (`.zfx`), LUTs (`.cube`), custom shaders, fonts and optional model files. Captions and EDLs are interchange files, not project replacements. | Keep the versions used in the edit. A preset is reusable configuration; a referenced LUT is still needed by the effect. |
| Recovery | Local `recovery/` contains `session-*.lock` and `autosave-*.json`. Session IDs distinguish live editors from abandoned work. | Let Z offer recovery. Do not remove locks while Z is open. Save recovered work separately and check the timeline before discarding snapshots. |
| Preferences and layouts | Native `QSettings` (normally `HKEY_CURRENT_USER\Software\Z-Creative\Z` on Windows). Includes `Shortcuts`, `Layout`, `Workspaces`, monitor and timeline choices. | Change these in Preferences and Window. Resetting shortcuts is not a project repair and can remove intentional remaps. |
| Themes | Custom theme files live in roaming `themes/`; the selected theme name lives in settings. | Export or copy custom themes. The built-in palettes are defined in code. |
| Analysis models | Downloads go in local `models/`. Z also searches roaming `models/`, a `models/` directory beside the program and registered user folders. | Preserve non-downloadable weights, class metadata and the model version needed to repeat a scan. A build with a backend does not include model weights. |
| Converted media | Roaming `standardized_imports/` unless `Z_MEDIA_CACHE_DIR` overrides it. Cache names include a source fingerprint. Some paths identify converted media or `_datamosh.mp4` proxies. | Confirm the project does not depend on these files before clearing anything. Keep the originals. |
| Codec transitions | `transitions/` under that media cache holds rendered transitions and in-progress bridge/partial work. | Do not clean during playback, analysis or export. Keep originals and enough free space for regeneration. |
| In-memory state | Undo snapshots, decoded frames, GPU textures, thumbnail images, waveform peaks, open readers and pending jobs. | Not backed up by copying the project. A new project releases prior source caches; a retry invalidates failed reads. Undo and autosave serve different purposes. |
| Export | The selected output folder also holds the staged `name.partial.ext`, temporary `z-sound-*.f32` audio and, when needed, `z-chapters-*.txt` metadata. | Leave room for staging. Do not remove an active partial. If final publication fails, check the message and preserve any completed partial before retrying. |
| Diagnostics | Local `logs/` contains `z.log`, `z.previous.log` and size-rotated logs. | Logs can contain media names and paths. Review them before sharing and collect them before repeated restarts rotate earlier evidence. |

### Generated and local directories

* `build/` and `build-*/` are separate CMake work trees. `build-tests/` is used by the test runner; `Testing/Temporary/LastTest.log` inside it describes only the most recent CTest invocation. `build-dependencies/` can contain verified runtime archives for offline builds.
* `dist/` and `release_pkg/` are packaging outputs. The deployment scripts can replace them. They are not the source, and ordinary tests do not need a packaged binary.
* `node_modules/` and `_site/` belong to the website. Source changes go in the web sources, not generated bundles.
* `reports/` holds local audit notes and visual evidence, not executable dependencies. `.git/` is version history and metadata; `.vscode/` and `.idea/` can hold personal settings. None of these should be treated as disposable media caches.

## Source index

The index pairs headers and implementations that own the same responsibility. Typically the header defines the contract and types, and the implementation contains the behaviour. Header-only utilities and controller fragments are listed separately. Links are relative to the source checkout. The index covers the first-party working tree, not generated output, dependency contents, private settings or audit artifacts.

[Root and build configuration](#root-and-build-configuration) · [Application entry and timing](#application-entry-and-timing) · [Project and editing rules](#project-and-editing-rules) · [Playback, rendering and analysis](#playback-rendering-and-analysis) · [Import and export](#import-and-export) · [Editor window and dialogs](#editor-window-and-dialogs) · [Panels and controls](#panels-and-controls) · [Unit and render checks](#unit-and-render-checks) · [Editor scenarios and benchmarks](#editor-scenarios-and-benchmarks) · [Utilities, packaging and automation](#utilities-packaging-and-automation) · [Website and sample media](#website-and-sample-media) · [Documentation](#documentation)

### Root and build configuration

| File or pair | Responsibility |
| --- | --- |
| [`README.md`](../../README.md) | Start here for the editor, project status, documentation, downloads and issue links. |
| [`LICENSE`](../../LICENSE) | Distribution and modification terms for Z. Third-party dependencies retain their own licences. |
| [`.gitignore`](../../.gitignore) | Excludes generated binaries, build folders, site packages, editor settings and logs from ordinary Git adds. It does not remove already tracked files. |
| [`default.project.json`](../../default.project.json) | A separate DataModel configuration with client/server mappings. It is not a Z video project or a desktop startup template. Confirm its owner before removing it. |
| [`CMakeLists.txt`](../../CMakeLists.txt) | Defines the application version, source lists, desktop target, shader staging, build switches and entry to the test tree. |
| [`cmake/CompilerOptions.cmake`](../../cmake/CompilerOptions.cmake) | Sets warnings, optimization and the optional nonportable native-CPU build flag. |
| [`cmake/Dependencies.cmake`](../../cmake/Dependencies.cmake) | Resolves Qt, desktop OpenGL, FFmpeg components, PortAudio and SQLite. Build dependencies are not a list of project file formats. |
| [`cmake/DirectML.cmake`](../../cmake/DirectML.cmake) | Checks hashes of pinned runtime archives for eligible Windows builds, prepares headers, licences and staged runtime libraries. |
| [`cmake/Platform.cmake`](../../cmake/Platform.cmake) | Selects compiler-specific search paths, platform definitions and macOS Homebrew locations. |
| [`run_tests.bat`](../../run_tests.bat) | Windows test entry point. Configures a separate Release tree, builds the tests, runs the selected CTest suites and can run the release-site checks. |
| [`tests/CMakeLists.txt`](../../tests/CMakeLists.txt) | Defines native test executables, Qt Test support, GPU labels, timeouts, environment, benchmark executables and the z_tests aggregate target. |
| [`run.bat`](../../run.bat) | Windows source launcher. Incrementally builds the `z` target in `build-tests` and starts that exact editor with its MinGW and Qt paths. `--smoke-test` opens it briefly under a test profile. Does not package, update or launch `dist`. |

### Application entry and timing

| File or pair | Responsibility |
| --- | --- |
| [`src/main.cpp`](../../src/main.cpp) | Desktop entry point. Sets the Qt identity and version, installs logging, checks desktop OpenGL, starts themes, splash and the editor, and dispatches smoke modes. |
| [`src/utils/profiler.h`](../../src/utils/profiler.h) | Tracks a rolling average of frame times on the render thread. It is not a background profiler or a telemetry service. |

### Project and editing rules

| File or pair | Responsibility |
| --- | --- |
| [`src/core/project.h`](../../src/core/project.h) · [`src/core/project.cpp`](../../src/core/project.cpp) | Defines clips, media, tracks, effects, transitions and sequence state. Reads and writes project JSON, including compatibility defaults, backups and effect-stack data. |
| [`src/core/appstate.h`](../../src/core/appstate.h) · [`src/core/appstate.cpp`](../../src/core/appstate.cpp) | Holds the undo and redo snapshots, history labels and restoration notifications for the current project. Not persistent recovery storage. |
| [`src/core/timelineedit.h`](../../src/core/timelineedit.h) · [`src/core/timelineedit.cpp`](../../src/core/timelineedit.cpp) | Validates and performs edits on track data: trims, splits, ripples, insert/overwrite, selection expansion and clipboard routing. Works in timeline and source units, not pixels. |
| [`src/core/cliptime.h`](../../src/core/cliptime.h) | Maps between a clip’s local timeline position and source media time, including speed changes, reverse and holds. |
| [`src/core/cliptransform.h`](../../src/core/cliptransform.h) | Stores and evaluates Motion (position, anchor, scale, rotation and opacity) and defines blend modes. |
| [`src/core/timecode.h`](../../src/core/timecode.h) | Converts sequence time into frame slots and formats/parses timecode. Check this before changing a frame boundary at fractional rates. |
| [`src/core/keyframe.h`](../../src/core/keyframe.h) · [`src/core/keyframe.cpp`](../../src/core/keyframe.cpp) | Defines animation keys and interpolation. Evaluates a curve at a requested time. |
| [`src/core/keyframejson.h`](../../src/core/keyframejson.h) | Reads and writes curve data without duplicating serialization inside each effect or transform. |
| [`src/core/clipenvelope.h`](../../src/core/clipenvelope.h) | Combines source-time gain keys with fades measured from clip edges. Tracks partial fades when an edit splits one. |
| [`src/core/audiotimeline.h`](../../src/core/audiotimeline.h) · [`src/core/audiotimeline.cpp`](../../src/core/audiotimeline.cpp) | Builds playable sound segments, track and master buses and transition handles from the project. Limits an offline mix to a selected range. |
| [`src/core/audioeffects.h`](../../src/core/audioeffects.h) | Stores audio effect settings and the parameter definitions used by editing and processing. |
| [`src/core/audiotransitions.h`](../../src/core/audiotransitions.h) | Identifies supported audio crossfades and how the outgoing and incoming gains change. |
| [`src/core/autoduck.h`](../../src/core/autoduck.h) · [`src/core/autoduck.cpp`](../../src/core/autoduck.cpp) | Finds speech intervals from level measurements and constructs automation that lowers music under speech. |
| [`src/core/silence.h`](../../src/core/silence.h) | Finds quiet intervals using threshold and duration rules for silence removal. The editor decides which tracks to move. |
| [`src/core/captions.h`](../../src/core/captions.h) | Parses and formats SubRip captions, including cue times and multiline text. |
| [`src/core/edl.h`](../../src/core/edl.h) · [`src/core/edl.cpp`](../../src/core/edl.cpp) | Converts sequence edits to CMX 3600 edit decision lists. Effects are not baked in; some timing and transitions require approximation. |
| [`src/core/effectmasks.h`](../../src/core/effectmasks.h) | Resolves effect-to-mask assignments, disabled references and the fallback to tracked subjects. |
| [`src/core/maskpath.h`](../../src/core/maskpath.h) · [`src/core/maskpath.cpp`](../../src/core/maskpath.cpp) | Represents editable mask points and curves and evaluates their geometry for previews and masks. |
| [`src/core/scanpages.h`](../../src/core/scanpages.h) | Stores tracked detection rows in pages, looks up samples and replaces ranges while sharing unchanged pages with history. |
| [`src/core/labels.h`](../../src/core/labels.h) | Defines label colours, normalization and default cycling. Widget swatches and menus live in the UI. |
| [`src/core/shortcutmanager.h`](../../src/core/shortcutmanager.h) · [`src/core/shortcutmanager.cpp`](../../src/core/shortcutmanager.cpp) | Owns action IDs, key defaults and user overrides. Reports conflicts and resolves the old Split/Razor collision on load. |
| [`src/core/recovery.h`](../../src/core/recovery.h) · [`src/core/recovery.cpp`](../../src/core/recovery.cpp) | Writes autosave records and session locks, detects abandoned sessions and handles recovery decisions separately from Save. |
| [`src/core/logging.h`](../../src/core/logging.h) | Installs the Qt log handler, formats messages and rotates the current log. Review paths before sharing logs. |
| [`src/core/logging_platform.cpp`](../../src/core/logging_platform.cpp) | Writes the log stream to standard error using platform-specific handling. |
| [`src/core/parallel.h`](../../src/core/parallel.h) | Schedules work in ranges on a bounded thread pool for computational loops. It does not own the playback clock. |

### Playback, rendering and analysis

| File or pair | Responsibility |
| --- | --- |
| [`src/engine/videoengine.h`](../../src/engine/videoengine.h) · [`src/engine/videoengine.cpp`](../../src/engine/videoengine.cpp) | Installs decoders by media ID, handles ahead-of-playhead requests and cache limits, and invalidates stale results. Separate normal, asynchronous and packet sources. |
| [`src/engine/videodecoder.h`](../../src/engine/videodecoder.h) · [`src/engine/videodecoder.cpp`](../../src/engine/videodecoder.cpp) | Wraps FFmpeg demux, seek, stream choice, hardware/software decoding, presentation timestamps and packet-level effects for one source. |
| [`src/engine/videoframe.h`](../../src/engine/videoframe.h) | Describes decoded pixels, dimensions, presentation time and interval. Frames cross the decoder/renderer boundary here. |
| [`src/engine/previewdecode.cpp`](../../src/engine/previewdecode.cpp) | Implements the multi-source preview batches of VideoEngine. Cancels superseded jobs and publishes matching results, not the next frame in the file. |
| [`src/engine/previewpacing.h`](../../src/engine/previewpacing.h) | Chooses timer cadence and adjusts adaptive preview resolution from measured costs and skipped frames. Does not set export dimensions. |
| [`src/engine/thumbnailcache.h`](../../src/engine/thumbnailcache.h) · [`src/engine/thumbnailcache.cpp`](../../src/engine/thumbnailcache.cpp) | Decodes timeline and bin images on a separate worker with bounded queues and cache. Distinguishes the two sides of a cut for reversed thumbnails. |
| [`src/engine/waveformcache.h`](../../src/engine/waveformcache.h) · [`src/engine/waveformcache.cpp`](../../src/engine/waveformcache.cpp) | Builds per-channel peaks at multiple scales off the UI thread. A source retry detaches failed results; project changes drop the previous peak tables. |
| [`src/engine/ffmpeglock.h`](../../src/engine/ffmpeglock.h) | Coordinates concurrent FFmpeg opens. Keep this lock out of steady-state rendering and the device callback. |
| [`src/engine/colourspace.h`](../../src/engine/colourspace.h) · [`src/engine/colourspace.cpp`](../../src/engine/colourspace.cpp) | Interprets colour matrix and range metadata, chooses fallbacks and records unsupported transfers. Not an HDR tone mapper. |
| [`src/engine/glwidget.h`](../../src/engine/glwidget.h) · [`src/engine/glwidget.cpp`](../../src/engine/glwidget.cpp) | Owns the OpenGL context resources, texture upload, layer and shader passes, mask application and monitor/export readback. Dispose of GL programs in the right context. |
| [`src/engine/renderbackend.h`](../../src/engine/renderbackend.h) | Names compatibility and pipelined OpenGL readback and selects pixel-buffer use. Both paths require desktop OpenGL. |
| [`src/engine/shaders.h`](../../src/engine/shaders.h) · [`src/engine/shaders.cpp`](../../src/engine/shaders.cpp) | Contains the built-in GPU shader sources used by the renderer, distinct from the editable plugin tree. |
| [`src/engine/compositing.h`](../../src/engine/compositing.h) | Provides CPU-side RGBA flattening and I420 conversion consistent with the GPU export path. |
| [`src/engine/pluginmanager.h`](../../src/engine/pluginmanager.h) · [`src/engine/pluginmanager.cpp`](../../src/engine/pluginmanager.cpp) | Scans and parses shader metadata, associates IDs and categories, registers built-in transitions and reloads the selected library. Does not execute GPU code. |
| [`src/engine/builtineffects.h`](../../src/engine/builtineffects.h) | Defines identifiers and parameters for internal effects and classifies decoder and temporal effects not handled by a normal shader pass. |
| [`src/engine/builtintransitions.h`](../../src/engine/builtintransitions.h) | Defines codec-driven transitions, persistent IDs and compatibility rules for superseded shader IDs. |
| [`src/engine/cpueffects.h`](../../src/engine/cpueffects.h) · [`src/engine/cpueffects.cpp`](../../src/engine/cpueffects.cpp) | Implements temporal frame blending and bitwise operations on CPU pixel buffers. |
| [`src/engine/generators.h`](../../src/engine/generators.h) · [`src/engine/generators.cpp`](../../src/engine/generators.cpp) | Creates source frames for generated clips, such as text, shapes and colour, without a media decoder. |
| [`src/engine/lut.h`](../../src/engine/lut.h) · [`src/engine/lut.cpp`](../../src/engine/lut.cpp) | Reads colour lookup tables and their domains for the LUT shader. External tables must remain available. |
| [`src/engine/maskgenerator.h`](../../src/engine/maskgenerator.h) · [`src/engine/maskgenerator.cpp`](../../src/engine/maskgenerator.cpp) | Turns evaluated shape, path and subject masks into coverage values. Handles feather, expansion, inversion and combination order. |
| [`src/engine/detector.h`](../../src/engine/detector.h) · [`src/engine/detector.cpp`](../../src/engine/detector.cpp) | Performs detection, postprocessing, box/subject tracking and inference routing, depending on compiled backends and loaded models. |
| [`src/engine/detectionworker.h`](../../src/engine/detectionworker.h) · [`src/engine/detectionworker.cpp`](../../src/engine/detectionworker.cpp) | Runs model loading, frame detection, mask jobs and clip scans away from widgets. Owns job scheduling, cancellation and result delivery. |
| [`src/engine/yolomodel.h`](../../src/engine/yolomodel.h) · [`src/engine/yolomodel.cpp`](../../src/engine/yolomodel.cpp) | Inspects ONNX metadata and model structure, including class labels. A recognized file alone is not a successful inference. |
| [`src/engine/yolodirectml.h`](../../src/engine/yolodirectml.h) | Optional Windows ONNX Runtime/DirectML graph execution. Hardware, runtime files and a compatible model are separate requirements. |
| [`src/engine/scenedetect.h`](../../src/engine/scenedetect.h) · [`src/engine/scenedetect.cpp`](../../src/engine/scenedetect.cpp) | Analyzes picture changes to propose scene boundaries; the editor decides whether to cut. |
| [`src/engine/stabilizer.h`](../../src/engine/stabilizer.h) · [`src/engine/stabilizer.cpp`](../../src/engine/stabilizer.cpp) | Estimates camera motion from source frames and derives corrections used to stabilize a shot. |
| [`src/engine/stackpreview.h`](../../src/engine/stackpreview.h) · [`src/engine/stackpreview.cpp`](../../src/engine/stackpreview.cpp) | Finds stacked video intervals and manages a bounded, lossless, seekable preview cache. |
| [`src/engine/audioengine.h`](../../src/engine/audioengine.h) · [`src/engine/audioengine.cpp`](../../src/engine/audioengine.cpp) | Connects PortAudio playback, the mixer thread, ring buffer, playhead clock, meters and offline rendering. Device callbacks must not open files. |
| [`src/engine/audiosource.h`](../../src/engine/audiosource.h) · [`src/engine/audiosource.cpp`](../../src/engine/audiosource.cpp) | Decodes and resamples a source into audio frames for readers, waveforms and analysis. |
| [`src/engine/audiovoice.h`](../../src/engine/audiovoice.h) · [`src/engine/audiovoice.cpp`](../../src/engine/audiovoice.cpp) | Maintains clip readers, time stretching, pan, gain and fades. Mixes segments through buses and renders the offline soundtrack. |
| [`src/engine/audiofx.h`](../../src/engine/audiofx.h) · [`src/engine/audiofx.cpp`](../../src/engine/audiofx.cpp) | Implements audio processors, their ordered chains and latency handling. |
| [`src/engine/loudness.h`](../../src/engine/loudness.h) · [`src/engine/loudness.cpp`](../../src/engine/loudness.cpp) | Measures programme loudness and peaks for analysis and export decisions; not the live fader display. |

### Import and export

| File or pair | Responsibility |
| --- | --- |
| [`src/media/mediaimporter.h`](../../src/media/mediaimporter.h) · [`src/media/mediaimporter.cpp`](../../src/media/mediaimporter.cpp) | Probes readable sources, derives cache names from file identity and prepares compatible Datamosh proxy media with cancellation. |
| [`src/media/datamoshtransition.h`](../../src/media/datamoshtransition.h) · [`src/media/datamoshtransition.cpp`](../../src/media/datamoshtransition.cpp) | Builds a codec transition between two source ranges and caches the result. This is a media job, not an ordinary two-texture wipe. |
| [`src/media/mediaexporter.h`](../../src/media/mediaexporter.h) · [`src/media/mediaexporter.cpp`](../../src/media/mediaexporter.cpp) | Validates the destination and source timeline, coordinates exact rendering, audio mixdown, chapters, cancellation and final file publication. |
| [`src/media/exportencoder.h`](../../src/media/exportencoder.h) · [`src/media/exportencoder.cpp`](../../src/media/exportencoder.cpp) | Builds encoder settings and FFmpeg arguments, probes supported encoders and handles input pixel format and alpha options. |
| [`src/media/ffmpegprocess.h`](../../src/media/ffmpegprocess.h) | Chooses the FFmpeg executable and process search path for external encoder and conversion jobs. |

### Editor window and dialogs

| File or pair | Responsibility |
| --- | --- |
| [`src/ui/mainwindow.h`](../../src/ui/mainwindow.h) · [`src/ui/mainwindow.cpp`](../../src/ui/mainwindow.cpp) | Central controller, menu and toolbar setup, command routing, timeline playback clock, audio synchronization, preview presentation and application lifetime. The header declares the shared state used by all related window sources. |
| [`src/ui/mainwindow_docks.cpp`](../../src/ui/mainwindow_docks.cpp) | Constructs and connects dock widgets, detection and mask controls, the audio mixer and audio effect dialog. |
| [`src/ui/mainwindow_workspace.cpp`](../../src/ui/mainwindow_workspace.cpp) | Restores layouts, names and groups panels, creates the start surface, Quick Start and command search, and handles close requests. |
| [`src/ui/mainwindow_project.cpp`](../../src/ui/mainwindow_project.cpp) | Opens, checks, saves and switches projects. Manages dirty state, backup prompts, serialized autosave work and recovery. |
| [`src/ui/mainwindow_import.cpp`](../../src/ui/mainwindow_import.cpp) | Prepares and commits import batches and cross-project paste. Handles duplicates, target conflicts and cancellation before changing the edit. |
| [`src/ui/mainwindow_media.cpp`](../../src/ui/mainwindow_media.cpp) | Handles bin metadata, offline retry, proxy jobs, Source Monitor edits, scene detection, stabilization, captions, LUT and related media commands. |
| [`src/ui/mainwindow_editing.cpp`](../../src/ui/mainwindow_editing.cpp) | Implements timeline commands including Razor, trims, ripple operations, timecode navigation, markers, attributes and history tools on top of model operations. |
| [`src/ui/mainwindow_selection.cpp`](../../src/ui/mainwindow_selection.cpp) | Resolves the current clip or audio selection and updates its properties, channel routing and volume controls. |
| [`src/ui/mainwindow_compositing.cpp`](../../src/ui/mainwindow_compositing.cpp) | Resolves sequence dimensions, visible layers, frame requests, Motion controls, scopes and transitions before handing frames to the renderer. |
| [`src/ui/mainwindow_prerender.cpp`](../../src/ui/mainwindow_prerender.cpp) | Pre-renders stacked clips, reports progress and routes cached pictures to playback. |
| [`src/ui/mainwindow_effectstack.cpp`](../../src/ui/mainwindow_effectstack.cpp) | Handles stack ordering, per-instance edits, context actions and stack presets. Do not identify an effect solely by its display name. |
| [`src/ui/mainwindow_masks.cpp`](../../src/ui/mainwindow_masks.cpp) | Resolves the owner of a custom mask and synchronizes shape, path, animation, colour and tracking edits with the preview. |
| [`src/ui/mainwindow_detection.cpp`](../../src/ui/mainwindow_detection.cpp) | Connects model management and worker results to the Detect panel, class filters, scans, tracked subjects and automatic masks. |
| [`src/ui/exportdialog.cpp`](../../src/ui/exportdialog.cpp) | Implements the export UI, settings, presets, progress and cancellation. Actual encoding and file publication are in the media subsystem. |
| [`src/ui/preferencesdialog.h`](../../src/ui/preferencesdialog.h) · [`src/ui/preferencesdialog.cpp`](../../src/ui/preferencesdialog.cpp) | Edits general, theme, playback, timeline, export and shortcut settings. Handles drafts and conflicting keys before applying them. |
| [`src/ui/launchscreen.h`](../../src/ui/launchscreen.h) · [`src/ui/launchscreen.cpp`](../../src/ui/launchscreen.cpp) | Draws the text-only startup screen, version, status and progress and exposes the startup reporting hook. |
| [`src/ui/thememanager.h`](../../src/ui/thememanager.h) · [`src/ui/thememanager.cpp`](../../src/ui/thememanager.cpp) | Loads built-in and custom palettes and applies consistent widget styling, text sizing, corner radius and reduced motion. |
| [`src/ui/vector_icons.h`](../../src/ui/vector_icons.h) · [`src/ui/vector_icons.cpp`](../../src/ui/vector_icons.cpp) | Draws tool symbols at the requested display scale and provides cursor art. These are control glyphs, not an application logo. |
| [`src/ui/dialoglayout.h`](../../src/ui/dialoglayout.h) | Sizes dialogs against the correct screen’s available area and supplies scrollable pages for compact layouts. |
| [`src/ui/editorcontrols.h`](../../src/ui/editorcontrols.h) | Provides shared widget behaviour, such as scroll-wheel protection for unfocused inputs and named clear buttons. |
| [`src/ui/labelui.h`](../../src/ui/labelui.h) | Draws readable label colours and swatches and builds colour menus using the model palette. |

### Panels and controls

| File or pair | Responsibility |
| --- | --- |
| [`src/ui/components/timeline.h`](../../src/ui/components/timeline.h) · [`src/ui/components/timeline.cpp`](../../src/ui/components/timeline.cpp) | Paints the ruler, tracks, clips, keys, thumbnails and waveforms; translates pointer and keyboard gestures to selections and edit requests. |
| [`src/ui/components/trackcontrol.h`](../../src/ui/components/trackcontrol.h) · [`src/ui/components/trackcontrol.cpp`](../../src/ui/components/trackcontrol.cpp) | Manages the Project panel’s track list and track operations, including the target row and lock controls. |
| [`src/ui/components/mediapool.h`](../../src/ui/components/mediapool.h) · [`src/ui/components/mediapool.cpp`](../../src/ui/components/mediapool.cpp) | Displays the media bin, file status, artwork and search. Sends import, activation and drag/drop requests to the window. |
| [`src/ui/components/sourcemonitor.h`](../../src/ui/components/sourcemonitor.h) · [`src/ui/components/sourcemonitor.cpp`](../../src/ui/components/sourcemonitor.cpp) | Previews one media item independently, including source In/Out, seek jobs, playback, Insert and Overwrite. |
| [`src/ui/components/programmonitor.h`](../../src/ui/components/programmonitor.h) · [`src/ui/components/programmonitor.cpp`](../../src/ui/components/programmonitor.cpp) | Hosts the sequence preview and handles scrollable viewing, zoom and fit. Changing monitor zoom is not a clip transform. |
| [`src/ui/components/transformoverlay.h`](../../src/ui/components/transformoverlay.h) · [`src/ui/components/transformoverlay.cpp`](../../src/ui/components/transformoverlay.cpp) | Maps on-screen transform handles and drags back to the selected layer’s motion controls. |
| [`src/ui/components/effectsbrowser.h`](../../src/ui/components/effectsbrowser.h) · [`src/ui/components/effectsbrowser.cpp`](../../src/ui/components/effectsbrowser.cpp) | Lists and filters effects and transitions. Emits an apply or drag request for a chosen target. |
| [`src/ui/components/inspector.h`](../../src/ui/components/inspector.h) · [`src/ui/components/inspector.cpp`](../../src/ui/components/inspector.cpp) | Builds parameter editors for the selected effect instance and keeps displayed values, animation controls and time in sync. |
| [`src/ui/components/motionpanel.h`](../../src/ui/components/motionpanel.h) · [`src/ui/components/motionpanel.cpp`](../../src/ui/components/motionpanel.cpp) | Exposes animated transform properties and key navigation for a clip. |
| [`src/ui/components/generatorpanel.h`](../../src/ui/components/generatorpanel.h) · [`src/ui/components/generatorpanel.cpp`](../../src/ui/components/generatorpanel.cpp) | Edits the content and style of a generated clip. |
| [`src/ui/components/scopespanel.h`](../../src/ui/components/scopespanel.h) · [`src/ui/components/scopespanel.cpp`](../../src/ui/components/scopespanel.cpp) | Displays waveform, RGB parade, vectorscope and histogram measurements from the composited picture. |
| [`src/ui/components/audiomixerpanel.h`](../../src/ui/components/audiomixerpanel.h) · [`src/ui/components/audiomixerpanel.cpp`](../../src/ui/components/audiomixerpanel.cpp) | Displays track and master strips, meters, gain, pan, mute, solo and effect controls. It does not mix samples itself. |

### Unit and render checks

| File or pair | Responsibility |
| --- | --- |
| [`tests/unit/test_checks.h`](../../tests/unit/test_checks.h) | Shared checks and error reporting used by native tests. This header is not a standalone test target. |
| [`tests/unit/test_appstate.cpp`](../../tests/unit/test_appstate.cpp) | Validates snapshot restoration, history labels and undo/redo branching. |
| [`tests/unit/test_audio.cpp`](../../tests/unit/test_audio.cpp) | Exercises audio reading, playback, mixing, resampling, envelopes, processing, timing and waveform behaviour. |
| [`tests/unit/test_cliptime.cpp`](../../tests/unit/test_cliptime.cpp) | Checks clip clocks, reversible trims, mask and opacity continuity, and envelopes. Retimes 1,000 linked pairs with transitions and effect keys and checks the following pair. |
| [`tests/unit/test_colour.cpp`](../../tests/unit/test_colour.cpp) | Checks interpretation and conversion of source colour metadata and pixel values. |
| [`tests/unit/test_cpueffects.cpp`](../../tests/unit/test_cpueffects.cpp) | Checks CPU temporal and bitwise effects against known pixel results. |
| [`tests/unit/test_detector.cpp`](../../tests/unit/test_detector.cpp) | Covers detection, association and tracking logic, with optional model-dependent paths. |
| [`tests/unit/test_keyframe.cpp`](../../tests/unit/test_keyframe.cpp) | Checks interpolation, ordering and evaluation of animation keys. |
| [`tests/unit/test_maskgenerator.cpp`](../../tests/unit/test_maskgenerator.cpp) | Tests mask construction, composition, feathering and expansion against expected coverage. |
| [`tests/unit/test_maskpath.cpp`](../../tests/unit/test_maskpath.cpp) | Exercises path geometry, shape conversion and animated path behaviour. |
| [`tests/unit/test_mediaimporter.cpp`](../../tests/unit/test_mediaimporter.cpp) | Tests source validation, path and cache handling and media preparation. |
| [`tests/unit/test_plugins.cpp`](../../tests/unit/test_plugins.cpp) | Tests discovery and parsing of plugin metadata and preservation of the existing library on a failed reload. |
| [`tests/unit/test_project.cpp`](../../tests/unit/test_project.cpp) | Covers JSON round trips, compatibility, validation, project resources and safe project writes. |
| [`tests/unit/test_stackpreview.cpp`](../../tests/unit/test_stackpreview.cpp) | Checks stack intervals, frame clocks, incremental reads, error rollback and cancellation. |
| [`tests/unit/test_render_masks.cpp`](../../tests/unit/test_render_masks.cpp) | Uses a real OpenGL context to check rendered masks, shader behaviour and transition endpoints. Labelled `gpu`. |
| [`tests/unit/test_timelineedit.cpp`](../../tests/unit/test_timelineedit.cpp) | Exercises edits, track constraints, clipboard operations, source positions, links and selection rules without widget hit-testing. |
| [`tests/unit/test_transitions.cpp`](../../tests/unit/test_transitions.cpp) | Checks transition behaviour, including media-backed codec cases requiring FFmpeg. |

### Editor scenarios and benchmarks

| File or pair | Responsibility |
| --- | --- |
| [`tests/editor/editor_harness.h`](../../tests/editor/editor_harness.h) · [`tests/editor/editor_harness.cpp`](../../tests/editor/editor_harness.cpp) | Controls the real MainWindow for integration checks. Provides event dispatch, dialog handling, scrubbing, timing and render observations. |
| [`tests/editor/test_editor.cpp`](../../tests/editor/test_editor.cpp) | Entry point of EditorTests. Makes disposable media/projects, coordinates scenarios, simulates recovery, verifies exports and checks teardown. |
| [`tests/editor/test_continuity.cpp`](../../tests/editor/test_continuity.cpp) | Compares rendered frames after edits and reopening. Exercises the timeline thumbnails, reverse preview, holds, motion keys, speed dialog, track locks and per-sequence frame limits. |
| [`tests/editor/test_interaction.cpp`](../../tests/editor/test_interaction.cpp) | Drives drops, commands, menus, workspace and preference changes, save/reopen, cross-project paste and editing through real widgets. |
| [`tests/editor/test_polish.cpp`](../../tests/editor/test_polish.cpp) | Checks compact and large layouts, control behaviour, themes, settings, focus, effect editing, plugin reload and optional widget captures. |
| [`tests/editor/test_shortcuts.cpp`](../../tests/editor/test_shortcuts.cpp) | Sends actual Qt key events for eleven timeline tools, upgrades, linked cuts, short playback and a full edit of a copy of the demo. |
| [`tests/editor/editor_bench.cpp`](../../tests/editor/editor_bench.cpp) | Measures editing workflows in an instrumented window. A separate executable rather than a pass/fail CTest suite. |
| [`tests/editor/make_test_media.py`](../../tests/editor/make_test_media.py) | Generates repeatable media inputs for performance measurements. |
| [`tests/editor/analyze_editor_bench.py`](../../tests/editor/analyze_editor_bench.py) | Summarizes measurements produced by the editor benchmark. |
| [`tests/editor/stack_sampler.h`](../../tests/editor/stack_sampler.h) | Collects sample stacks for performance investigation on supported platforms. |
| [`tests/editor/symbolize_samples.py`](../../tests/editor/symbolize_samples.py) | Maps sampled instruction addresses to function and source information when matching symbols are available. |
| [`tests/bench/bench_export.cpp`](../../tests/bench/bench_export.cpp) | Measures export throughput, individual effects and render/readback options with instrumented workloads. |
| [`tests/bench/bench_playback.cpp`](../../tests/bench/bench_playback.cpp) | Measures the playback/decode path and frame timing outside the main editor. |
| [`tests/bench/monitor_process.ps1`](../../tests/bench/monitor_process.ps1) | PowerShell helper for recording process resource measurements during a benchmark. |
| [`tests/bench/run_export_bench.py`](../../tests/bench/run_export_bench.py) | Python driver for repeated export benchmark runs and collecting their results. |

### Utilities, packaging and automation

| File or pair | Responsibility |
| --- | --- |
| [`deploy.bat`](../../deploy.bat) | Rebuilds an app-only Windows tree and replaces the portable staging folder. This is a packaging task, not a test command. |
| [`build_installer.bat`](../../build_installer.bat) | Runs Windows deployment, reads the project version, stages release files and invokes Inno Setup. |
| [`installer/Z.iss`](../../installer/Z.iss) | Inno Setup definition for the installed Windows app, its files, shortcuts and uninstaller. |
| [`installer/package-windows.sh`](../../installer/package-windows.sh) | Collects the executable, runtime libraries, plugins and other files into an empty Windows package folder. |
| [`installer/smoke-test-windows.ps1`](../../installer/smoke-test-windows.ps1) | Launch check for the staged package in an isolated working location. This is not an editing or installer verification suite. |
| [`.github/workflows/auto_release.yml`](../../.github/workflows/auto_release.yml) | Automates platform builds and GitHub release publication. The release channel depends on the triggering branch or tag. |
| [`.github/workflows/multiplatform_build.yml`](../../.github/workflows/multiplatform_build.yml) | CI build matrix for Windows, Linux and macOS. Check the workflow and its run logs rather than assuming all tests run on each platform. |
| [`.github/workflows/deploy_pages.yml`](../../.github/workflows/deploy_pages.yml) | Builds and publishes the website to GitHub Pages, independently of the desktop binaries. |
| [`tools/export_yolo26x_seg.py`](../../tools/export_yolo26x_seg.py) | Optional Ultralytics conversion from the specified segmentation weights to ONNX. Not part of app startup or ordinary builds. |
| [`tools/run_maskmodes_test.ps1`](../../tools/run_maskmodes_test.ps1) | Local tracked-mask scenario runner with machine-specific footage and model paths. Review those inputs first; the ordinary suite does not supply them. |

### Website and sample media

| File or pair | Responsibility |
| --- | --- |
| [`index.html`](../../index.html) | Website document and mount point for the front-end application. |
| [`js/app.jsx`](../../js/app.jsx) | Renders the website and connects product previews and platform download choices to release data. Not the Qt editor UI. |
| [`js/releases.js`](../../js/releases.js) | Reads available GitHub releases, chooses stable and beta channels and filters package links. |
| [`js/releases.test.js`](../../js/releases.test.js) | Node tests for release selection, incomplete uploads and API failure handling. |
| [`css/styles.css`](../../css/styles.css) | Layout, typography and responsive rules for the public website, not the desktop theme. |
| [`package.json`](../../package.json) | Node dependencies and Vite scripts for site development, testing, building, post-build copies and preview. |
| [`package-lock.json`](../../package-lock.json) | Pins the exact website dependency tree used by reproducible npm installs. |
| [`CNAME`](../../CNAME) | Custom domain copied into the published website by the site build. |
| [`.nojekyll`](../../.nojekyll) | Tells Pages to serve the built site without Jekyll processing. |
| [`media/Example.mp4`](../../media/Example.mp4) | Website demonstration video. When available, the editor suite edits a disposable copy and checks the exported picture and audio length. |
| [`media/demo.webp`](../../media/demo.webp) | Poster for the demonstration video, so the site can show a still before playback. |
| [`media/editor-1919.webp`](../../media/editor-1919.webp) | Large website screenshot of the editor. |
| [`media/editor-800.webp`](../../media/editor-800.webp) | Smaller responsive variant of the editor screenshot. |
| [`media/image.png`](../../media/image.png) | Additional repository image asset. Not the executable icon. Verify documentation and external references before replacing or deleting it. |

### Documentation

| File or pair | Responsibility |
| --- | --- |
| [`docs/CNAME`](../../docs/CNAME) | Domain marker inside the documentation tree, distinct from the website root marker. |
| [`docs/docs.css`](../../docs/docs.css) | Styling for the standalone shader-authoring guide. |
| [`docs/docs.js`](../../docs/docs.js) | Browser helpers for the guide, including copying example code. |
| [`docs/shader_plugin_guide.html`](../../docs/shader_plugin_guide.html) | Developer reference for plugin files, metadata, parameters and shader examples. |
| [`docs/MASKING_AND_LAYERS.md`](../../docs/MASKING_AND_LAYERS.md) | Editing and rendering behaviour for layers, mask ownership, tracking and effect scope. |
| [`docs/architecture/ARCHITECTURE.md`](../../docs/architecture/ARCHITECTURE.md) | Control flow, threading, persistence and editing invariants. Use this for why systems interact. |
| [`docs/architecture/FILE_GUIDE.md`](../../docs/architecture/FILE_GUIDE.md) | This path index and storage reference. Use it to find the implementation or decide which files to back up. |
| [`docs/building/BUILDING.md`](../../docs/building/BUILDING.md) | Environment setup, app-only and test builds, test modes, prerequisites and packaging boundaries. |

## Shader index

A fragment shader is one visual operation, not a C++ subsystem. The library scanner reads its metadata; the renderer compiles it when needed. Folder names group effects in the browser. For a transition, the inputs are outgoing and incoming pictures. For authored parameters, passes, textures and progress, see the [shader guide](../shader_plugin_guide.html).

Each row links to the actual source. Names and short descriptions below come from the plugin metadata; they describe intent, not a claim that every setting was visually verified.

### Analog & FPV (7)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`analog_reception.frag`](../../plugins/Analog%20%26%20FPV/analog_reception.frag) | Analog TV Reception | Authentic over-the-air analog television reception simulation with multipath ghosting, Gaussian static, and sync instability |
| [`fpv_analog_feed.frag`](../../plugins/Analog%20%26%20FPV/fpv_analog_feed.frag) | FPV Analog Video Feed | 5.8GHz analog drone video feed simulation with RF multipath and motion smear |
| [`fpv_osd.frag`](../../plugins/Analog%20%26%20FPV/fpv_osd.frag) | FPV Drone OSD | Realistic Betaflight/INAV analog drone OSD overlay with MAX7456 bitmap font |
| [`ntsc_composite.frag`](../../plugins/Analog%20%26%20FPV/ntsc_composite.frag) | NTSC Composite Artifacts | Authentic NTSC composite video artifacts including dot crawl, cross-color rainbows, and chroma bandwidth limiting |
| [`rf_interference.frag`](../../plugins/Analog%20%26%20FPV/rf_interference.frag) | RF Interference | Realistic radio frequency interference including herringbone patterns, power line hum bars, motor whine, and ignition noise |
| [`signal_loss.frag`](../../plugins/Analog%20%26%20FPV/signal_loss.frag) | Progressive Signal Loss | Progressive analog signal degradation from subtle grain to total static loss |
| [`tape_dropout.frag`](../../plugins/Analog%20%26%20FPV/tape_dropout.frag) | Analog Tape Dropout | Magnetic tape oxide loss, helical scan dropouts, edge damage, and head clog |

### Bitwise Logic (8)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`bit_rotate.frag`](../../plugins/Bitwise%20Logic/bit_rotate.frag) | Bit Rotate | Bitwise rotation corruption on color channels |
| [`feedback_xor.frag`](../../plugins/Bitwise%20Logic/feedback_xor.frag) | Feedback XOR | XOR against the previous source frame, with drift and decay |
| [`gpu_and.frag`](../../plugins/Bitwise%20Logic/gpu_and.frag) | AND (Modern GPU) | Modern GPU logic: ANDs every pixel with a fixed RGB bitmask (no frame history) |
| [`gpu_nand.frag`](../../plugins/Bitwise%20Logic/gpu_nand.frag) | NAND (Modern GPU) | Modern GPU logic: NAND of every pixel with a fixed RGB bitmask (no frame history) |
| [`gpu_or.frag`](../../plugins/Bitwise%20Logic/gpu_or.frag) | OR (Modern GPU) | Modern GPU logic: ORs every pixel with a fixed RGB bitmask (no frame history) |
| [`gpu_xnor.frag`](../../plugins/Bitwise%20Logic/gpu_xnor.frag) | XNOR (Modern GPU) | Modern GPU logic: XNOR of every pixel with a fixed RGB bitmask (no frame history) |
| [`gpu_xor.frag`](../../plugins/Bitwise%20Logic/gpu_xor.frag) | XOR (Modern GPU) | Modern GPU logic: XORs every pixel with a fixed RGB bitmask (no frame history) |
| [`xor_gate.frag`](../../plugins/Bitwise%20Logic/xor_gate.frag) | XOR Color Glitch | Bitwise XOR corruption of color channels |

### Blur & Sharpen (5)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`directional_blur.frag`](../../plugins/Blur%20%26%20Sharpen/directional_blur.frag) | Directional Blur | Blurs along one direction, as if the camera or subject moved. |
| [`gaussian_blur.frag`](../../plugins/Blur%20%26%20Sharpen/gaussian_blur.frag) | Gaussian Blur | A smooth blur (two passes). Blurriness is in pixels of a 1080-line frame, so preview and export match. |
| [`radial_blur.frag`](../../plugins/Blur%20%26%20Sharpen/radial_blur.frag) | Radial Blur | Zoom (from the center outward) or spin (around the center) blur. |
| [`sharpen.frag`](../../plugins/Blur%20%26%20Sharpen/sharpen.frag) | Sharpen | Increases contrast at edges. |
| [`unsharp_mask.frag`](../../plugins/Blur%20%26%20Sharpen/unsharp_mask.frag) | Unsharp Mask | Sharpens by adding back the difference from a blurred copy (two passes); Threshold leaves flat areas alone. |

### CRT & VHS (8)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`analog_bleed.frag`](../../plugins/CRT%20%26%20VHS/analog_bleed.frag) | Analog Bleed | Horizontal phosphor smear and brightness bleed |
| [`bad_signal.frag`](../../plugins/CRT%20%26%20VHS/bad_signal.frag) | Bad Signal | TV signal loss, static bars, and rolling noise |
| [`chroma_420.frag`](../../plugins/CRT%20%26%20VHS/chroma_420.frag) | Chroma 4:2:0 Glitch | YUV subsampling bleed — color smears across luma blocks |
| [`crt.frag`](../../plugins/CRT%20%26%20VHS/crt.frag) | CRT Simulation | Phosphor grid, bloom, and barrel curvature |
| [`interlace.frag`](../../plugins/CRT%20%26%20VHS/interlace.frag) | Interlace Comb | CRT interlacing with field combing artifacts |
| [`rolling_shutter.frag`](../../plugins/CRT%20%26%20VHS/rolling_shutter.frag) | Rolling Shutter | CMOS rolling shutter skew and wobble |
| [`security_cam.frag`](../../plugins/CRT%20%26%20VHS/security_cam.frag) | Security Cam | Low-res surveillance camera degradation |
| [`vhs.frag`](../../plugins/CRT%20%26%20VHS/vhs.frag) | VHS Degradation | Authentic tape wear and chroma bleed |

### Color & FX (10)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`anaglyph_3d.frag`](../../plugins/Color%20%26%20FX/anaglyph_3d.frag) | Anaglyph 3D | Red/cyan anaglyph with depth offset |
| [`chromatic_aberration.frag`](../../plugins/Color%20%26%20FX/chromatic_aberration.frag) | Chromatic Aberration | Radial lens chromatic aberration |
| [`color_cycle.frag`](../../plugins/Color%20%26%20FX/color_cycle.frag) | Color Cycle | Cycling hue shift with audio reactivity |
| [`cyberpunk_neon.frag`](../../plugins/Color%20%26%20FX/cyberpunk_neon.frag) | Cyberpunk Neon Glow | Edge detection neon glow with synthwave palette grading |
| [`edge_glow.frag`](../../plugins/Color%20%26%20FX/edge_glow.frag) | Edge Glow Glitch | Sobel edge detection with neon bleed |
| [`posterize.frag`](../../plugins/Color%20%26%20FX/posterize.frag) | Posterize | Crush color levels into bands |
| [`rgb_split.frag`](../../plugins/Color%20%26%20FX/rgb_split.frag) | RGB Split | Aggressive chromatic channel separation |
| [`solarize.frag`](../../plugins/Color%20%26%20FX/solarize.frag) | Solarize | Sabattier solarization with threshold inversion |
| [`thermal_vision.frag`](../../plugins/Color%20%26%20FX/thermal_vision.frag) | Thermal Vision | Infrared heat map color palette simulation |
| [`tutorial_color_wobble.frag`](../../plugins/Color%20%26%20FX/tutorial_color_wobble.frag) | Tutorial 1: Color & Time Wobble | Line-by-line educational shader for color manipulation |

### Color Correction (11)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`apply_lut.frag`](../../plugins/Color%20Correction/apply_lut.frag) | Apply LUT | Grades the picture with a 3D look-up table (.cube), as Lumetri's Input LUT and Creative Look. Choose the file in Active Effects (right-click > Choose LUT File). |
| [`black_white.frag`](../../plugins/Color%20Correction/black_white.frag) | Black & White | Converts to grayscale using Rec. 709 luminance. |
| [`brightness_contrast.frag`](../../plugins/Color%20Correction/brightness_contrast.frag) | Brightness & Contrast | Raises or lowers the brightness and stretches or flattens the contrast about mid grey. |
| [`channel_mixer.frag`](../../plugins/Color%20Correction/channel_mixer.frag) | Channel Mixer | Builds each output channel from a mix of the red, green and blue inputs (percent), optionally in monochrome. |
| [`color_balance.frag`](../../plugins/Color%20Correction/color_balance.frag) | Color Balance | Shifts red, green and blue separately in the shadows, midtones and highlights. |
| [`hue_saturation.frag`](../../plugins/Color%20Correction/hue_saturation.frag) | Hue/Saturation | Rotates hues and changes saturation and lightness; Colorize tints the picture with the Hue. |
| [`invert.frag`](../../plugins/Color%20Correction/invert.frag) | Invert | Inverts the colors (or one channel, or the luminance), blended with the original. |
| [`leave_color.frag`](../../plugins/Color%20Correction/leave_color.frag) | Leave Color | Keeps one hue and drains the color from everything else. |
| [`levels.frag`](../../plugins/Color%20Correction/levels.frag) | Levels | Input and output levels with gamma, on the 0-255 scale. |
| [`lumetri_basic.frag`](../../plugins/Color%20Correction/lumetri_basic.frag) | Basic Correction | Lumetri-style basic correction: white balance (temperature, tint), exposure, contrast, highlights, shadows, whites, blacks, saturation and vibrance. |
| [`tint.frag`](../../plugins/Color%20Correction/tint.frag) | Tint | Maps the picture to a two-tone gradient: black to the tint color to white, mixed with the original by Amount. |

### Datamosh (2)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`block_smear.frag`](../../plugins/Datamosh/block_smear.frag) | Block Smear | Motion-vector style block trailing smear |
| [`macroblock.frag`](../../plugins/Datamosh/macroblock.frag) | Macroblock Corruption | H.264-style macroblock displacement and smear (Supermosh vibes) |

### Distortion & Warp (20)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`barrel_roll.frag`](../../plugins/Distortion%20%26%20Warp/barrel_roll.frag) | Barrel Roll | Full-frame rotation with edge smear |
| [`corner_pin.frag`](../../plugins/Distortion%20%26%20Warp/corner_pin.frag) | Corner Pin | Moves the four corners of the picture (fractions of the frame), e.g. to place it on a screen in the shot. |
| [`crop.frag`](../../plugins/Distortion%20%26%20Warp/crop.frag) | Crop | Cuts the edges away (percent of the frame), with an optional feathered edge. |
| [`fisheye.frag`](../../plugins/Distortion%20%26%20Warp/fisheye.frag) | Fisheye | Extreme barrel fisheye lens distortion |
| [`horizontal_flip.frag`](../../plugins/Distortion%20%26%20Warp/horizontal_flip.frag) | Horizontal Flip | Mirrors the picture left to right. |
| [`kaleidoscope.frag`](../../plugins/Distortion%20%26%20Warp/kaleidoscope.frag) | Kaleidoscope | Mirror-fold kaleidoscope (Rock Band visualizer style) |
| [`lens_distortion.frag`](../../plugins/Distortion%20%26%20Warp/lens_distortion.frag) | Lens Distortion | Barrel (negative) or pincushion (positive) lens curvature. |
| [`magnify.frag`](../../plugins/Distortion%20%26%20Warp/magnify.frag) | Magnify | A magnifying glass over part of the picture. |
| [`melt_clock.frag`](../../plugins/Distortion%20%26%20Warp/melt_clock.frag) | Melt Clock | Dripping melt distortion (Salvador Dali clock vibes) |
| [`mirror_flip.frag`](../../plugins/Distortion%20%26%20Warp/mirror_flip.frag) | Mirror Flip | Random mirror and flip segments |
| [`offset.frag`](../../plugins/Distortion%20%26%20Warp/offset.frag) | Offset | Shifts the picture, wrapping what leaves one edge in at the other. |
| [`spherize.frag`](../../plugins/Distortion%20%26%20Warp/spherize.frag) | Spherize | Wraps the picture around a sphere (positive) or pinches it in (negative). |
| [`spin_tunnel.frag`](../../plugins/Distortion%20%26%20Warp/spin_tunnel.frag) | Spin Tunnel | Rotating vortex warp with audio drive |
| [`transform_effect.frag`](../../plugins/Distortion%20%26%20Warp/transform_effect.frag) | Transform | Position, scale, skew, rotation and opacity as an effect (applied before Motion, so later effects see it). |
| [`tunnel_warp.frag`](../../plugins/Distortion%20%26%20Warp/tunnel_warp.frag) | Tunnel Warp | Zooming tunnel distortion (classic music visualizer) |
| [`twirl.frag`](../../plugins/Distortion%20%26%20Warp/twirl.frag) | Twirl | Twists the picture around a center, strongest in the middle. |
| [`vertical_flip.frag`](../../plugins/Distortion%20%26%20Warp/vertical_flip.frag) | Vertical Flip | Turns the picture upside down. |
| [`vertigo.frag`](../../plugins/Distortion%20%26%20Warp/vertigo.frag) | Vertigo | Radial zoom blur / dolly zoom disorientation |
| [`wave_rider.frag`](../../plugins/Distortion%20%26%20Warp/wave_rider.frag) | Wave Rider | Sine wave horizontal displacement |
| [`wave_warp.frag`](../../plugins/Distortion%20%26%20Warp/wave_warp.frag) | Wave Warp | Moving waves across the picture (sine, square, triangle or sawtooth). |

### Generate (5)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`checkerboard.frag`](../../plugins/Generate/checkerboard.frag) | Checkerboard | A checkerboard pattern over the picture. |
| [`circle.frag`](../../plugins/Generate/circle.frag) | Circle | Draws a filled circle (or a hole, when inverted) with a soft edge. |
| [`grid.frag`](../../plugins/Generate/grid.frag) | Grid | Draws a grid of lines over the picture. |
| [`lens_flare.frag`](../../plugins/Generate/lens_flare.frag) | Lens Flare | A bright light source with a halo and reflections across the frame. |
| [`ramp.frag`](../../plugins/Generate/ramp.frag) | Ramp | A linear or radial gradient between two levels, tinted, blended with the picture. |

### Glitch (16)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`bent.frag`](../../plugins/Glitch/bent.frag) | Circuit Bent Camera | Hardware failure simulation |
| [`bloom_glitch.frag`](../../plugins/Glitch/bloom_glitch.frag) | Bloom Glitch | Threshold bloom with glitchy bright bleed |
| [`buffer_underrun.frag`](../../plugins/Glitch/buffer_underrun.frag) | Buffer Underrun | Frozen frame stutter with partial buffer fills |
| [`digital_noise.frag`](../../plugins/Glitch/digital_noise.frag) | Digital Noise Glitch | Custom color displacement and horizontal line slicing |
| [`feedback_trail.frag`](../../plugins/Glitch/feedback_trail.frag) | Feedback Trail | Long ghosting trails with color decay |
| [`glitch_blocks.frag`](../../plugins/Glitch/glitch_blocks.frag) | Glitch Blocks | Random colored block insertions |
| [`jpeg_soup.frag`](../../plugins/Glitch/jpeg_soup.frag) | JPEG Soup | DCT block artifacts and mosquito noise around edges |
| [`noise_displace.frag`](../../plugins/Glitch/noise_displace.frag) | Noise Displace | Organic noise-based UV warping |
| [`pixel_sort.frag`](../../plugins/Glitch/pixel_sort.frag) | Pixel Sort | Threshold-based horizontal pixel sorting melt |
| [`pixel_sorter.frag`](../../plugins/Glitch/pixel_sorter.frag) | Pixel Sorter | Luma-based directional pixel sorting glitch |
| [`ribbon_melt.frag`](../../plugins/Glitch/ribbon_melt.frag) | Ribbon Melt | Vertical ribbon melting and liquify |
| [`scanline_tear.frag`](../../plugins/Glitch/scanline_tear.frag) | Scanline Tear | Horizontal scanline displacement and tearing |
| [`signal_scramble.frag`](../../plugins/Glitch/signal_scramble.frag) | Signal Scramble | Analog signal frequency interference |
| [`slice_shuffle.frag`](../../plugins/Glitch/slice_shuffle.frag) | Slice Shuffle | Random horizontal slice reordering |
| [`uv_scramble.frag`](../../plugins/Glitch/uv_scramble.frag) | UV Scramble | Random UV tile scrambling (circuit bent framebuffer) |
| [`voltage_drop.frag`](../../plugins/Glitch/voltage_drop.frag) | Voltage Drop | Circuit bent power rail brownout and line collapse |

### Keying (3)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`luma_key.frag`](../../plugins/Keying/luma_key.frag) | Luma Key | Makes dark areas (or bright areas when inverted) transparent. |
| [`non_red_key.frag`](../../plugins/Keying/non_red_key.frag) | Non Red Key | Keys out blue or green backgrounds by how much the channel exceeds red, with defringing. |
| [`ultra_key.frag`](../../plugins/Keying/ultra_key.frag) | Ultra Key | Chroma key: makes a color (green screen by default) transparent, with soft edges and spill suppression. |

### Masking (1)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`object_mask.frag`](../../plugins/Masking/object_mask.frag) | Object Mask | Cut out / isolate detected regions using the ML mask texture |

### Motion & Audio (7)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`beat_flash.frag`](../../plugins/Motion%20%26%20Audio/beat_flash.frag) | Beat Flash | Color burst on audio transients |
| [`frame_ghost.frag`](../../plugins/Motion%20%26%20Audio/frame_ghost.frag) | Frame Ghost | Multi-offset frame ghosting with color fringing |
| [`milkdrop.frag`](../../plugins/Motion%20%26%20Audio/milkdrop.frag) | Milkdrop Visualizer | Audio reactive fractal warping |
| [`pulse_zoom.frag`](../../plugins/Motion%20%26%20Audio/pulse_zoom.frag) | Pulse Zoom | Audio-reactive zoom pulse (Rock Band energy bursts) |
| [`spectrum_bars.frag`](../../plugins/Motion%20%26%20Audio/spectrum_bars.frag) | Spectrum Bars | Audio-reactive frequency bars overlay (Rock Band style) |
| [`strobe.frag`](../../plugins/Motion%20%26%20Audio/strobe.frag) | Strobe Flash | Hard strobe cuts and beat-synced flashes |
| [`temporal_echo.frag`](../../plugins/Motion%20%26%20Audio/temporal_echo.frag) | Temporal Echo | Blends previous frames to create a ghosting trail |

### Noise & Grain (3)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`add_noise.frag`](../../plugins/Noise%20%26%20Grain/add_noise.frag) | Noise | Adds random noise that changes every frame (color or monochrome). |
| [`film_grain.frag`](../../plugins/Noise%20%26%20Grain/film_grain.frag) | Film Grain | Soft, luminance-weighted film grain; Size scales the grain with the frame. |
| [`median.frag`](../../plugins/Noise%20%26%20Grain/median.frag) | Median | Removes speckle noise with a 3x3 median, blended with the original. |

### Retro Gaming (14)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`Rock Band/rockband1_venue_lights.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband1_venue_lights.frag) | Rock Band 1 Venue Lighting | Stage spotlights, smoke haze, and pulse strobes from Rock Band 1 |
| [`Rock Band/rockband2_multiplier_streak.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband2_multiplier_streak.frag) | Rock Band 2 4x Multiplier Streak | Signature 4x score streak gold/purple aura border flare from Rock Band 2 |
| [`Rock Band/rockband3_keys_harmonies.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband3_keys_harmonies.frag) | Rock Band 3 Keyboard & Vocal Harmonies | 25-key keyboard track highway and triple vocal harmony lines from Rock Band 3 |
| [`Rock Band/rockband_acid_wash.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_acid_wash.frag) | Rock Band Acid Wash & Solarization | Psychedelic solarized color inversion and neon halo edge bleed |
| [`Rock Band/rockband_bw_ink.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_bw_ink.frag) | Rock Band B&W Ink & XOR | High-contrast B&W ink threshold with bitwise XOR channel inversion from Rock Band music videos |
| [`Rock Band/rockband_duotone.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_duotone.frag) | Rock Band Duotone Video | Maps video luminance onto a 2-color rock venue gradient (Midnight Blue/Gold, Crimson/Cyan, Purple/Lime) |
| [`Rock Band/rockband_fail_screen.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_fail_screen.frag) | Rock Band Track Fail | Red fail warning vignette and amp feedback static distortion |
| [`Rock Band/rockband_highway.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_highway.frag) | Rock Band Note Highway | 3D perspective scrolling note track with 5 colorful lanes |
| [`Rock Band/rockband_overdrive.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_overdrive.frag) | Rock Band Overdrive | Electric lightning bolts and golden energy aura pulse |
| [`Rock Band/rockband_pop_art.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_pop_art.frag) | Rock Band Pop-Art & Ink Outlines | Posterized color palette reduction with heavy black ink outlines |
| [`Rock Band/rockband_sepia_film.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_sepia_film.frag) | Rock Band Sepia 16mm Film | Vintage 16mm warm sepia film filter with vertical scratches and gate flicker |
| [`Rock Band/rockband_solo_button_masher.frag`](../../plugins/Retro%20Gaming/Rock%20Band/rockband_solo_button_masher.frag) | Rock Band Solo & Big Rock Ending | Solo section spotlight aura and Big Rock Ending (BRE) pyro explosions |
| [`Xbox 360/xbox360_blades.frag`](../../plugins/Retro%20Gaming/Xbox%20360/xbox360_blades.frag) | Xbox 360 Blades Dashboard | Authentic 2005 Xbox 360 Xenon curved blades dashboard UI |
| [`Xbox 360/xbox360_ring_of_death.frag`](../../plugins/Retro%20Gaming/Xbox%20360/xbox360_ring_of_death.frag) | Xbox 360 Red Ring of Death | 3-Quadrant Red Ring glow overlay with hardware failure overheat distortion |

### Stylize & Render (13)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`ascii_art.frag`](../../plugins/Stylize%20%26%20Render/ascii_art.frag) | ASCII Art | Renders the video as text symbols, Watch Dogs style. Pick a symbol set, or set Symbol Set to 5 and choose one glyph: 1 . 2 : 3 - 4 = 5 + 6 * 7 # 8 % 9 @ 10 zero 11 one 12 X 13 slash 14 backslash 15 pipe 16 O 17 light 18 mid 19 full block |
| [`dither_boy_still.frag`](../../plugins/Stylize%20%26%20Render/dither_boy_still.frag) | Dither Boy (Still) | Ordered Bayer dither with a limited retro palette, like a handheld-console still |
| [`emboss.frag`](../../plugins/Stylize%20%26%20Render/emboss.frag) | Emboss | Raised relief from the picture's edges, lit from a direction. |
| [`find_edges.frag`](../../plugins/Stylize%20%26%20Render/find_edges.frag) | Find Edges | Dark lines on white where the picture has edges (or light on black when inverted). |
| [`glow.frag`](../../plugins/Stylize%20%26%20Render/glow.frag) | Glow | Bright areas bloom into soft light (two passes). |
| [`halftone.frag`](../../plugins/Stylize%20%26%20Render/halftone.frag) | Halftone | Comic book halftone dot pattern |
| [`hex_grid.frag`](../../plugins/Stylize%20%26%20Render/hex_grid.frag) | Hex Grid | Hexagonal pixel grid displacement |
| [`pixelation.frag`](../../plugins/Stylize%20%26%20Render/pixelation.frag) | Pixelation | Pixelates the video screen to simulate low-res retro rendering |
| [`raymarch_box.frag`](../../plugins/Stylize%20%26%20Render/raymarch_box.frag) | Raymarched Box Field | A generative raymarching 3D box scene blended with video |
| [`replicate.frag`](../../plugins/Stylize%20%26%20Render/replicate.frag) | Replicate | Repeats the picture in a grid of tiles. |
| [`threshold.frag`](../../plugins/Stylize%20%26%20Render/threshold.frag) | Threshold | Pure black and white: pixels above the level become white. |
| [`vignette.frag`](../../plugins/Stylize%20%26%20Render/vignette.frag) | Vignette | Darkens (negative) or lightens (positive) the edges of the frame. |
| [`watch_dogs_2_still.frag`](../../plugins/Stylize%20%26%20Render/watch_dogs_2_still.frag) | Watch Dogs 2 (Still) | ctOS-style hacked-feed still: block displacement, RGB split, scanlines and data grid |

### Transitions (41)

| Shader | Browser name | Purpose |
| --- | --- | --- |
| [`3D Motion/cube_spin.frag`](../../plugins/Transitions/3D%20Motion/cube_spin.frag) | Cube Spin | A and B sit on two sides of a cube that turns. |
| [`3D Motion/flip_over.frag`](../../plugins/Transitions/3D%20Motion/flip_over.frag) | Flip Over | The frame flips over like a card: A on the front, B on the back. |
| [`Basic/cross_dissolve.frag`](../../plugins/Transitions/Basic/cross_dissolve.frag) | Cross Dissolve | Blends A into B. Linear Light mixes in linear light, which avoids the dark dip of a plain sRGB mix. |
| [`Basic/dip_to_black.frag`](../../plugins/Transitions/Basic/dip_to_black.frag) | Dip to Black | Fades A out to black, then B in from black. Hold keeps the screen fully dipped for part of the transition. |
| [`Basic/dip_to_white.frag`](../../plugins/Transitions/Basic/dip_to_white.frag) | Dip to White | Fades A out to white, then B in from white (a flash). Hold keeps the screen fully dipped for part of the transition. |
| [`Basic/iris.frag`](../../plugins/Transitions/Basic/iris.frag) | Iris | A circular (or diamond) opening reveals B from a chosen centre point. Close inverts it: A shrinks away into a closing iris. |
| [`Basic/linear_wipe.frag`](../../plugins/Transitions/Basic/linear_wipe.frag) | Linear Wipe | A straight edge sweeps across the frame revealing B, at any angle with an adjustable soft edge. |
| [`Basic/luma_fade.frag`](../../plugins/Transitions/Basic/luma_fade.frag) | Luma Fade | B appears through A's brightness: bright areas of A switch to B first (or dark areas, when inverted). |
| [`Basic/push.frag`](../../plugins/Transitions/Basic/push.frag) | Push | B pushes A out of the frame; both move together. Direction: 0 left, 1 right, 2 up, 3 down. |
| [`Basic/slide.frag`](../../plugins/Transitions/Basic/slide.frag) | Slide | B slides in over A, which stays still, with an optional soft shadow on A. Direction: 0 left, 1 right, 2 up, 3 down. |
| [`Basic/zoom_cross.frag`](../../plugins/Transitions/Basic/zoom_cross.frag) | Zoom Cross | A zooms in toward the centre while B zooms out from close up, with a radial motion blur that peaks at the cut. |
| [`Dissolve/additive_dissolve.frag`](../../plugins/Transitions/Dissolve/additive_dissolve.frag) | Additive Dissolve | Adds B onto A, so the frame brightens through the middle of the dissolve. |
| [`Dissolve/non_additive_dissolve.frag`](../../plugins/Transitions/Dissolve/non_additive_dissolve.frag) | Non-Additive Dissolve | B appears first where it is brighter than A, then everywhere. |
| [`Glitch/channel_split.frag`](../../plugins/Transitions/Glitch/channel_split.frag) | Channel Split | The red, green and blue channels separate along an angle, swap from A to B at different moments and snap back together. |
| [`Glitch/glitch_slide.frag`](../../plugins/Transitions/Glitch/glitch_slide.frag) | Slice Shift | Horizontal slices of A tear sideways by random amounts while B slides in through the gaps. Seed changes the slice pattern. |
| [`Glitch/luma_streak.frag`](../../plugins/Transitions/Glitch/luma_streak.frag) | Luma Streak | Bright pixels of A smear into long streaks along a direction (a pixel-sort look) while B emerges underneath. A single-pass streak, not a true sort. |
| [`Glitch/quantum_block_shift.frag`](../../plugins/Transitions/Glitch/quantum_block_shift.frag) | Block Displacement | Macroblock-sized tiles jump to wrong positions and flip from A to B in random order, like a corrupted stream recovering. Seed changes the pattern. |
| [`Glitch/scanline_rupture.frag`](../../plugins/Transitions/Glitch/scanline_rupture.frag) | Digital Tear | Bands of the picture tear horizontally with jittering scanlines and a colour fringe; the tear sweeps down the frame as B takes over. |
| [`Iris/iris_shapes.frag`](../../plugins/Transitions/Iris/iris_shapes.frag) | Iris Shapes | B opens out from the center in a box, cross, star or heart. |
| [`Page Peel/page_peel.frag`](../../plugins/Transitions/Page%20Peel/page_peel.frag) | Page Peel | A peels away from a corner like a page, showing its back, and B underneath. |
| [`Slide/band_slide.frag`](../../plugins/Transitions/Slide/band_slide.frag) | Band Slide | B slides in as bands from alternating sides. |
| [`Slide/center_split.frag`](../../plugins/Transitions/Slide/center_split.frag) | Center Split | A splits into quarters (or halves) that slide out to the corners, revealing B. |
| [`Slide/whip.frag`](../../plugins/Transitions/Slide/whip.frag) | Whip | A fast pan: A whips out and B in, with motion blur at the peak. |
| [`Stylized/luma_displace.frag`](../../plugins/Transitions/Stylized/luma_displace.frag) | Displacement Dissolve | Each clip is pushed around by the other's brightness as they dissolve, so the shapes of B warp A before it appears. |
| [`Stylized/neon_bloom_wipe.frag`](../../plugins/Transitions/Stylized/neon_bloom_wipe.frag) | Neon Edge Wipe | A wavy wipe whose edge glows neon. Hue picks the glow colour; Waviness bends the edge. |
| [`Stylized/vortex_bleed.frag`](../../plugins/Transitions/Stylized/vortex_bleed.frag) | Spiral Twist | A twists into a spiral that unwinds into B, with a chroma bleed on the outgoing clip. |
| [`Temporal/echo_dissolve.frag`](../../plugins/Transitions/Temporal/echo_dissolve.frag) | Echo Dissolve | A dissolve that leaves echoes: each frame keeps part of the previous output, so motion in both clips trails behind during the transition. |
| [`Temporal/feedback_tunnel.frag`](../../plugins/Transitions/Temporal/feedback_tunnel.frag) | Feedback Tunnel | The previous output is fed back slightly zoomed and rotated, building a video-feedback tunnel that swallows A and releases B. |
| [`Temporal/pixel_accumulation.frag`](../../plugins/Transitions/Temporal/pixel_accumulation.frag) | Pixel Accumulation | Pixels only update where the picture changes a lot; elsewhere the previous frame sticks, so A lingers in still areas while B arrives through motion and edges. |
| [`Wipe/band_wipe.frag`](../../plugins/Transitions/Wipe/band_wipe.frag) | Band Wipe | Bands wipe across from alternating sides. |
| [`Wipe/barn_doors.frag`](../../plugins/Transitions/Wipe/barn_doors.frag) | Barn Doors | B opens from the center line outward like a pair of doors. |
| [`Wipe/checker_wipe.frag`](../../plugins/Transitions/Wipe/checker_wipe.frag) | Checker Wipe | Squares wipe in a checkerboard: one color of squares, then the other. |
| [`Wipe/clock_wipe.frag`](../../plugins/Transitions/Wipe/clock_wipe.frag) | Clock Wipe | A hand sweeps around the center like a clock, revealing B. |
| [`Wipe/inset.frag`](../../plugins/Transitions/Wipe/inset.frag) | Inset | B grows from a corner as a rectangle until it fills the frame. |
| [`Wipe/paint_splatter.frag`](../../plugins/Transitions/Wipe/paint_splatter.frag) | Paint Splatter | B splashes in as growing blots of paint. |
| [`Wipe/pinwheel.frag`](../../plugins/Transitions/Wipe/pinwheel.frag) | Pinwheel | Pinwheel blades turn around the center, revealing B. |
| [`Wipe/radial_wipe.frag`](../../plugins/Transitions/Wipe/radial_wipe.frag) | Radial Wipe | A line pivoting on one corner sweeps across the frame. |
| [`Wipe/random_blocks.frag`](../../plugins/Transitions/Wipe/random_blocks.frag) | Random Blocks | B appears block by block in random order. |
| [`Wipe/venetian_blinds.frag`](../../plugins/Transitions/Wipe/venetian_blinds.frag) | Venetian Blinds | B shows through opening slats. |
| [`Wipe/wedge_wipe.frag`](../../plugins/Transitions/Wipe/wedge_wipe.frag) | Wedge Wipe | A wedge opens from the center, from the top. |
| [`Wipe/zig_zag_blocks.frag`](../../plugins/Transitions/Wipe/zig_zag_blocks.frag) | Zig-Zag Blocks | Blocks fill in row by row, back and forth. |
