# Editing QA — 18–19 December 2026

**Result: the source build passed the editing checks. Public distribution is still on hold.** The earlier [Windows package alert](FINAL_ENGINEERING_AUDIT.md) has not been independently cleared. This pass did not run, replace or approve that package. The launcher for the existing distribution does not pick up source changes automatically.

[Architecture](../docs/architecture/ARCHITECTURE.md) · [File and storage guide](../docs/architecture/FILE_GUIDE.md) · [Test setup](../docs/building/BUILDING.md) · [Windows runner](../run_tests.bat) · [Keyboard regression cases](../tests/editor/test_shortcuts.cpp)

## Follow-up: cuts, timing and export — 19 December 2026 (UTC)

**The final source build passed. One intermittent Undo failure remains unexplained.** The tests drove Z's Qt editor using isolated settings, temporary media, keyboard and pointer events, dialogs and direct widget access. They did not drive an installed copy by hand. Audio was muted; sound checks below use decoded samples.

### What changed and how to check it

| Editing action | Problem reproduced | Fix and result |
| --- | --- | --- |
| Split an animated clip twice, undo, redo, save and reopen. | Splits changed opacity curves, reset a moving mask or restarted a title or countdown. | Preserve the curve's neighboring keys and outgoing easing, and the original clock for generated media. Before the fix, opacity differed at 4 of 6 positions, countdown at 5, roll at 6 and crawl at 6. All 24 sampled images now match the unsplit render byte for byte. |
| Trim past the beginning of an effect, save, reopen, then extend the clip. | Moving the in-point could discard earlier key times or the effect's offset. | Keep the timing relative to the new in-point, even for keys outside the visible portion. Do not offer hidden keys for navigation. The round-trip tests cover animation, masks, paths and delayed effects. Existing files still open; an older save that already lost timing cannot supply it again. |
| Reverse a clip, cut at a frame boundary and insert a hold over another layer. | The first backward sample could come from the exclusive out-point. The frame held or shown in the strip could belong to the wrong side of the cut. | Sample the last picture strictly before the reverse boundary and honor the selected layer. All 12 sampled reverse pictures now match their forward counterparts, with no wrong preview timestamps. At the two-second boundary, the reverse and forward thumbnail levels changed from 253 and 253 to 0 and 253. Irregular-timestamp tests also passed. |
| Change the speed of adjacent clips or parallel tracks with a shared linked pair following them. | A trailing pair could move twice, leaving a gap, or a valid speed-up could fail. | Plan the entire ripple on the original rows, move each trailing pair once and reject conflicts or locked partners before mutation. Two adjacent two-second clips slowed to half speed now leave three adjoining starts at 0, 4 and 8 seconds. Transitions and effect keys are checked too. |
| Use the speed dialog with independent audio, a locked partner or a frame hold. | An unrelated audio selection could lose its pitch setting. Unlink could affect a locked track. Accepting speed settings could turn a still into motion. | Check actual links and locks, preserve the audio choice, and keep holds fixed. Rejected edits do not consume an undo step. |
| Paste several layers after reordering tracks; trim or retime very short clips. | Placement could depend on clip order, and hard-coded 30 fps limits were wrong for other sequences. | Resolve destinations by track identity and layer, without collapsing layers onto a locked destination. Use the sequence frame interval. The 24 fps test rejects a subframe speed edit, while 60 fps permits a one-frame result. Minimum trims were 41.667 ms and 16.667 ms respectively. |

The [core timing tests](../tests/unit/test_cliptime.cpp) also compare four pieces after three cuts and a JSON round trip in forward, reverse and speed-ramped playback. Across 1,200 sample positions, the maximum errors for opacity, automatic mask tangents, held mask opacity and the sampled path coordinate all printed as zero to nine decimal places. This is a sampled comparison, not a claim about all interpolations.

### Output checks

- **Reverse export:** changed direction in the dialog, made two cuts, reopened and exported with x264. Independent decoding found **180 frames, no mismatches in the expected black/flash pattern and 6.0000 seconds of audio**. The flash appeared at 3.8667 seconds and the beep at 3.9001 seconds, about one video frame apart. This is not sample-accurate sync certification.
- **Real footage:** the linked cuts, ripple delete, inversion and save/reopen workflow below produced 120 frames and 4.000 seconds of audio again. Mean channel errors at one and three seconds were 1.90 and 2.79 on a 255-point scale. The repository original was unchanged.
- **Shortcuts:** the focused cut, continuity and shortcut tests passed at 100%, 125%, 150% and 200% Qt scale. They include fresh C for Razor, Ctrl+K for Split and the older saved C for Split. This is not a full visual survey at those scales.

### Build, performance and remaining risk

- Windows x64 Release, Qt 6, MinGW, Ninja, developer mode off. The all-target build completed with no compiler or linker warnings observed. The final [Windows runner](../run_tests.bat) `all` run exited 0: **16/16 CTest suites in 202.92 seconds**, including 170.96 seconds for EditorTests, and **4/4 Node tests**. The [build guide](../docs/building/BUILDING.md) lists focused runs. CTest overwrites its [latest local log](../build-tests/Testing/Temporary/LastTest.log) on subsequent runs.
- **Open: intermittent Undo after Speed.** An earlier full run passed 15/16 suites. In the failing check one Ctrl+Z after the batch speed dialog did not restore the previous project. Earlier focused runs also showed occasional missed shortcuts. The [new editor tests](../tests/editor/test_continuity.cpp) now verify the action fires once, the history restores once and the whole serialized project matches. They log focus, modal state, undo/redo depths and differing fields on a mismatch. All **80 focused and 16 full-suite repeats** passed. The cause is unknown; this is not a confirmed fix. If it recurs, preserve the log before rerunning and look for `[UNDO]`.
- **Batch retiming:** the median of five runs of the speed-change operation went from 349.690 ms to 5.354 ms on this machine after replacing repeated timeline scans with per-row planning and indexed transition lookup. Fixture: 1,000 linked pairs, 1,000 transitions, midpoint effect keys and an unselected linked tail. Comparison is against the intermediate implementation in this pass, not a released version or end-to-end editor latency.
- **Playback benchmark:** sequential 720p decode including RGB conversion measured 1.45 ms/frame with hardware allowed and 1.48 ms/frame in software. A 1080p mask with feather and expansion measured 8.87 ms. No matched historical run establishes a general performance trend or proves which decoder ran.
- **Limits:** `testTrackedMaskModes` explicitly skipped without `Z_MASK_FOOTAGE` and `Z_TEST_YOLO_MODELS`. Package clearance, physical listening, a real full disk, exhaustive manual controls and a long memory soak remain outstanding. Save failure, simulated insufficient space, cancellation and recovery fixtures are not substitutes for those checks.

<details>
<summary>19 December change record: 31 existing files updated, one regression source added, none removed</summary>

Relative to the working tree at the start of this follow-up on `dev` at `7778f9d`. The list includes this report. Unrelated pending edits and deletions were not counted, staged or reverted.

- `~/OneDrive/Desktop/stuff/Projects/Z/docs/architecture/ARCHITECTURE.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/docs/architecture/FILE_GUIDE.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/docs/building/BUILDING.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/reports/EDITING_QA.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/cliptime.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/maskpath.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/maskpath.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/project.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/project.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/timelineedit.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/timelineedit.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/thumbnailcache.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/thumbnailcache.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videodecoder.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videodecoder.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videoengine.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videoengine.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/motionpanel.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/motionpanel.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/timeline.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_compositing.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_docks.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_editing.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_masks.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_media.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/CMakeLists.txt`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/test_continuity.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/test_editor.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_cliptime.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_timelineedit.cpp`

</details>

---

**Earlier pass — 18 December 2026.** The sections below retain the original keyboard findings, timings and change record. The follow-up above gives the latest results.

## Why C appeared to do nothing

An older profile saved **C** for Split. A new default assigned the same key to Razor. Qt reported an ambiguous shortcut and refused to run either action. The local profile had the old Split assignment and a free **Ctrl+K**. This was reproduced using an isolated test profile, not by editing the user's preferences.

| Profile | Split at the playhead | Select Razor, then click where you want to cut | Back to Selection |
| --- | --- | --- | --- |
| Existing saved Split on C, free Ctrl+K | C | Ctrl+K | V |
| Fresh defaults | Ctrl+K | C | V |

Select a clip and put the playhead **inside** it, not on an existing cut. The shortcut loader resolves the specific collision without resetting settings or writing on startup. If a third command owns Ctrl+K, it keeps it; use the blade button or Tools menu for Razor. Deliberately unbound and custom Razor assignments remain intact. The tooltips and shortcut help follow the active bindings.

Real Qt key and click events exercised all 11 timeline tools. The checks covered typed C in media search, alternate bindings, a cut at two seconds, pressing the same key again, linked versus video-only cuts, one-step undo, redo and reopen. Split now respects Linked Selection being off. With linking on, the new audio and video halves start together and retain their pairing.

## Timeline and startup

The toolbar separates selection and cutting, trims, track selection and navigation. The blade and cursor now match. Tool hit targets, icons, snapping, linking, split and snapshot controls were revised for both themes. The startup panel keeps the product name, version and progress; the generated Z badge and custom application/window icon were removed. Windows can still supply a generic icon.

![Dark and light timeline controls captured from Qt at 200%](audit/timeline-tools.png)

## What broke during editing

| Reproduction | What changed | Verification |
| --- | --- | --- |
| Play near the end of a six-second edit. The clock continued to 7.544 s and looping missed the cut. | Playback now uses actual content or a valid In/Out range, not the ruler's ten-second minimum display. | The playhead stopped at 6.000 s. Restart at the end, whole-edit looping, and looping from 1.0 to 1.5 s passed. |
| Restore an offline source. The bin and timeline could retain blank thumbnails and waveforms. | Retry invalidates failed entries and stale queued work. Decoders refresh on their owning workers, not in the audio callback. | Restored frames, thumbnails and waveform peaks returned. |
| Switch projects or close during background work. Old sources were still locked. | Release old media readers and reject late results. Coalesce mixer invalidation; close thumbnail decoders on the worker. | Renaming the previous test source succeeded. Closing during playback and autosave no longer left locked test media in the final run. |
| Start from a new build directory. Only 40 generated fallbacks appeared; Gaussian Blur and Cross Dissolve were missing. | The build stages the shader library next to the editor and test executable. | All 174 staged files matched the originals in both locations. The render suite checked 132 effect shaders and 41 transitions. |
| Reload the same shader directory four times. Compiled programs accumulated. | A successful reload invalidates old programs under the GL context. An unreadable directory keeps the previous catalog. | In a focused run the program count used to rise from 9 to 13. It stayed at 9 after the fix. The full run started with 17 already loaded and finished at 9. This is not a general leak test. |

## Did the rendered movie match the edit?

The integration executable opened Z's real Qt editor window with isolated preferences and recovery data. The test used keyboard, pointer, widget and dialog automation, not a hand-operated session in an installed package. Audio output was muted.

1. Import a temporary copy of the [repository sample](../media/Example.mp4), H.264/AAC at 1280 × 720, using a filename with accents, spaces, an ampersand and a number sign. Split linked footage at two and six seconds with the default Ctrl+K. Select the middle pair and ripple-delete it with Shift+Delete.
2. Apply Invert to the remaining tail. Save and reopen, compare the stored edit, and export the first four seconds with x264. Probe the streams and decode frames from the output.
3. **Result: 120 video frames and 4.000 seconds of audio.** The one-second image matched the original at one second with mean RGB error 1.90 on a 255-point scale. The three-second image matched the inverted original at seven seconds with mean error 2.79. These samples check both sides of the cut, not every frame or subjective sound quality.
4. A separate three-clip drop, edit, save, reopen and export produced **510 frames and 16.998 seconds of audio**, matching the edit duration. The repository sample was unchanged after testing. SHA-256: `2c72d86a23d591dd68318b24f5e1cb4800880fff00cab82700d1d5fcc7bdcfa8`.

Additional cases covered 50 clips across 20 tracks during playback, generated and adjustment layers, masks, audio crossfades, crash recovery, retained backups on failed saves, simulated insufficient export space and preservation of an existing destination during cancellation. The control survey counted 10 top-level menus, 21 menus including submenus, 270 visible button observations across states (42 disabled), and 31 dropdown openings. Observations are not unique controls or proof that every action was clicked.

## Build and test evidence

Windows x64 Release, Qt 6, MinGW, Ninja and FFmpeg. Tests enabled, developer mode off. The runner uses its own build directory, not the packaged runtime. Run it without arguments for the complete suite; `keys` is the fastest check for this bug. `editor` selects the complete Qt editor suite, which is also included in `all`.

| Run | Result |
| --- | --- |
| All-target Release build | Exit 0, 256.08 s. Editor, tests and benchmark targets linked. No compiler or linker warnings/errors in captured output. |
| `keys` at 200% scale | 1/1 selected suite passed, 5.58 s for the test. |
| `quick` | 14/14 passed in 24.62 s; excludes GPU-labelled suites. |
| `all` | 16/16 CTest suites passed in 192.24 s, including EditorTests in 162.31 s. All 4 Node website tests passed. |
| Runner behavior | Invoked from a subdirectory. Help returned 0; invalid mode returned 2. The editor-only selection was covered through the full suite, not timed separately. |

The final CTest log showed no ambiguous shortcut or temporary-directory removal warnings. Expected diagnostics included deliberately invalid shader code and bad-media, save and export failure fixtures. A green suite does **not** mean every optional subcase ran.

## Still open

- Resolve the earlier Windows alert independently before testing or distributing the packaged executable. Verify a trusted package on a clean Windows machine, including install, startup, update, native dialogs and shell icon. This pass linked the standalone editor but exercised the UI through the test executable.
- `testTrackedMaskModes` explicitly skipped: supply matching footage and model weights via `Z_MASK_FOOTAGE` and `Z_TEST_YOLO_MODELS`. The ordinary mask checks do not cover that mode.
- No listening test, exhaustive hand-click of every control, all-display or hardware matrix, physical full-disk test, long-duration memory soak or fresh benchmark comparison. Build and test times are not playback benchmarks.

## Change record

Working tree on `dev` at `7778f9d`, measured against the state **at the start of this pass**, not against a clean checkout. Existing uncommitted changes were preserved; no staging or commit. The file and storage guide indexes 397 project files including 148 under source and 174 shader resources. This is an inventory, not a claim that every line was manually re-reviewed. Generated builds, dependency archives and local audit reports are not counted in that index.

36 existing project files changed, 3 added, 0 project files removed. Two local evidence files are listed separately. C++ line-comment diff: 18 removed or rewritten lines and 11 added lines; authorship cannot be inferred from style. The scoped Git whitespace check passed. Temporary test samples and redundant review captures were removed after verification; the original media was retained.

### New project files

- `~/OneDrive/Desktop/stuff/Projects/Z/docs/architecture/FILE_GUIDE.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/run_tests.bat`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/test_shortcuts.cpp`

### Modified project files

- `~/OneDrive/Desktop/stuff/Projects/Z/CMakeLists.txt`
- `~/OneDrive/Desktop/stuff/Projects/Z/README.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/docs/architecture/ARCHITECTURE.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/docs/building/BUILDING.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/shortcutmanager.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/audioengine.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/audioengine.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/glwidget.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/glwidget.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/pluginmanager.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/pluginmanager.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/thumbnailcache.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/thumbnailcache.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videoengine.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/waveformcache.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/waveformcache.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/main.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/timeline.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/launchscreen.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/launchscreen.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_docks.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_import.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_media.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_project.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_workspace.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/preferencesdialog.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/thememanager.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/thememanager.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/vector_icons.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/vector_icons.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/CMakeLists.txt`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/test_editor.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/test_interaction.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/test_polish.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_plugins.cpp`

### Local report and screenshot

- `~/OneDrive/Desktop/stuff/Projects/Z/reports/EDITING_QA.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/reports/audit/timeline-tools.png`
