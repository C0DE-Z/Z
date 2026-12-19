# Z 1.1.28 · Windows engineering and product audit

**Recommendation: hold public distribution.** The Release build and all 16 CTest suites passed. Keep the source fixes. The packaged application still needs independent clearance of the prior Windows security alert and a clean-machine launch and update test. The editor was exercised through its Qt integration executable, not through a cleared standalone distribution.

## Coverage and change control

- **414 paths accounted for:** 389 current first-party inputs (92,719 lines) inspected by inventory/content scans and 25 removed paths reviewed for cleanup. Current inputs include 173 C++ headers and translation units, 174 shaders, and 42 build, test, site, tooling, configuration and documentation inputs. All 497 distinct local quoted-include edges resolved, with no cycles in that graph. This is not a manual line-by-line review of every file or proof of runtime independence. Generated build trees, distribution binaries, user media, assets, dependencies and reports were excluded from the source scan.
- **70 existing files modified, 4 source/test files added, 25 removed.** A manifest follows. Two source files removed were a superseded alternate application entry point and an unused logging header. The other 23 paths were a debug dump and 22 generated verification artifacts. No project format change was required. No user projects or source media were removed.
- Working branch `dev`, starting and ending revision `7778f9d`. The starting worktree already contained 169 tracked modifications and untracked work. Edits were made in place with snapshots and checks for intervening edits. Independent audio and pacing changes found on resume were kept; one file includes both earlier audit edits and subsequent independent changes. No commit, reset, staging, publication, installer or signing action. The manifest is the change record for this pass, **not** all differences from HEAD. Pre-existing untracked source dependencies must also be present when reproducing the build.
- Dedicated comment cleanup: 56 redundant or stale comment lines selected across 17 files, not counting code removed with dead paths. No defensible count of AI-authored comments; comments were judged by usefulness. Kept public API semantics, thread ownership, clock/coordinate rules and non-obvious constraints.

## Changes with user impact

| Area | Issue and action | Evidence |
|---|---|---|
| Inspector and undo | Removing a key used a 50 ms range that could erase multiple frames. Resolve the specific displayed key, use its index for deletion and interpolation, and skip empty edits before recording history. Key navigation sits beside interpolation. | Reproduced deletion of both adjacent keys at 30 fps. One now remains. Undo restores both; an empty right-click does not alter the project or undo history. Previous/next navigation was exercised. |
| Track locks and masks | Disabled widgets were not enough: duplicate, color, drawing and key commands could still write to locked tracks. Check the owner at edit time, check the destination again when tracking completes, and restore rejected subject changes. Clear stale tracking results on project changes. | Snapshot and history comparisons passed for direct mask commands, saved subject controls and locking a track while point tracking was paused. Feather, opacity and expansion were keyboard-edited and undone. |
| Preview and export | A frame from a dissolve persisted over a gap. Reset transition inputs, textures' source state, layer and mask state together. Clear missing footage, bound repeated diagnostics and retain the filename and next steps. | The gap regression initially exposed stale pixels. Final preview center changed from 241 to 0, and offscreen RGB peak from 255 to 0. Missing and corrupt fixtures remained editable. |
| Media and project switching | Datamosh preparation now runs in a cancellable job. Check source identity and active project before publication, validate cached media and protect unreadable existing files. Avoid stale jobs and automatic retry loops. | Cancel, retry, interrupted project switch, recycled media ID, damaged proxy, export and repeated reopen checks passed. |
| Export safety | Reject unavailable audible sources instead of silently exporting silence. Check output space and protect the existing destination. Make encoder probing cancellable and diagnostic capture bounded. | Injected low-space results before and during preparation, missing soundtrack, cancellation, prior-file preservation, temporary-file cleanup and successful retry were tested. The disk was **not** physically filled. |
| Project compatibility | Consolidate effect and transition value restoration, including unknown effects, boolean values, animation keys, fractional modes and inverted limits. Preserve exact fractional sequence rates instead of rounding the first selection. | Pre-track-band fixtures, effect/mask migrations, saved animated and layered projects, variable timestamps, backup fallback, autosave recovery and failed saves were tested. Not all historical real-world files were available. |
| Layout and appearance | Consistent control spacing, action state colors, legible built-in swatches, scoped typography, shortcut hints, accessible names, keyboard and focus behavior. Compact transport, track buttons, mask actions and inspector fit smaller windows. Saved layout and default recovery account for small or absent displays. Theme preview stays reversible until confirmed. | Large type, seven built-in themes, dark/light, scaled screens, offscreen dock recovery, search and blank states, editable custom theme behavior and cancellation exercised. No sideways scrolling in the tested compact Project, mask or Inspector checks. Long panels still scroll vertically. |
| Product identity | Use Z's multiscale artwork and version information. Clarify source errors, export progress/receipt and recovery choices; bound update requests. | Checked editor UI and recovery behavior in the harness. Installer identity, public update service and standalone shell integration not certified. |

## Engineering changes

- Moved detection and mask editing into dedicated main-window translation units, with the build graph updated. The main translation unit went from 7,317 to 4,558 lines; the window class still coordinates multiple subsystems. Kept related implementation together instead of replacing the architecture.
- Removed duplicate decoder logic and stale cache state. Initialize new decoders with the active preview scale; invalidate old quality generations. Move frame copying outside cache locks. A reused quarter-resolution preview reopened at 160 pixels wide, and a live quality change rejected stale decodes.
- Replaced per-frame profiling bookkeeping with a bounded render-thread window. Each composited layer now owns a single frame/effect/mask payload. Unchanged layer order reuses slots without a new slot array, while reordering retains per-layer history. Preserved the separate preview and export feedback histories. This removes proven redundant copies, not all render or decoder allocation.
- Made 510 checks in nine unit suites active in Release, including operations previously embedded in assertions. Shared the test failure path and repaired benchmark compilation, source selection and invalid-output detection. No tests removed to obtain a pass.

## What ran

- **Build:** CMake/Ninja, Windows x64 Release, Qt 6, tests on, developer mode off. Final incremental all-target build: 74 Ninja actions, 184.84 s, exit 0, no compiler/linker warnings or errors in the captured build output. Linked the editor, both benchmark paths and the tests. This was not a clean checkout, clean-machine install or packaging test.
- **Automated:** 16/16 CTest suites, 175.08 s overall, 146.62 s in EditorTests. Four of four Node release-site tests passed. The log has one explicit subcase skip: `testTrackedMaskModes` requires external footage and model weights. Other optional benchmark/real-media switches are not implied by a green suite. The intentionally invalid shader and bad-media/save/export fixtures produced expected error diagnostics. No unexpected Qt warnings were identified in the final log review.
- **Interaction method:** Actual Z main window and widgets running with OpenGL, FFmpeg, isolated settings and generated test projects. Scripted Qt mouse, drag, menu, keyboard and focus events were mixed with direct harness calls, followed by inspection of captures, project data, history, pixels and output media. Physical listening was muted. No standalone or human manual click-through is claimed.
- **UI coverage:** 13 docks, six settings tabs, 10 top-level menus / 21 menus including submenus, 168 enabled and four disabled action entries observed. The full run recorded 267 visible-button observations including 42 disabled and 30 dropdown openings. Focused scaled runs recorded 270 observations including 42 disabled and 31 dropdowns each. These are observations, not unique actions executed. Menus were opened and keyboard-navigated, not every command fired.
- **Window coverage:** Qt scaling at \(100\%\), \(125\%\), \(150\%\) and \(200\%\). Test sizes included \(834\times462\), \(960\times600\), \(1100\times700\) and \(1400\times850\) logical pixels subject to available work area. Also exercised maximize, full screen, restore, floating docks, invalid layouts and simulated display loss. Tested a 229-pixel mask viewport with zero horizontal overflow. Very short layouts intentionally retain vertical scrolling.

### Workflow checks

1. **Create and reopen.** New project, sequence settings, monitor drop, import errors, filter and clear, project saving, opening older fixtures, autosave, crash recovery, modified status, workspace restoration. Three-file drop: one gesture, no modal, 0.32 ms dispatch in the final interaction trace.
2. **Edit.** Linked video/audio, trim, split, move, reorder, ripple, delete, group, clipboard, adjustment layers, undo/redo, rapid seeks, repeated opens and shutdown while playing/autosaving. Tested 1,000 clips and a 2,000-audio-edit playhead workload separately.
3. **Effects.** Library filtering, explicit clip/layer targeting, parameter input, fractional mode numbers, keyframes and interpolation, bypass, reordering, reset, duplication, deletion, locks, undo and round trip. Sampled rendering, not every parameter on every plugin.
4. **Advanced.** Layer occlusion, transparency and blending, saved subject masks, point tracking, transformations, generated titles, transitions, audio mixing, fades, loudness, denoise and speed changes. Detection panel/model picker checked without downloading model weights.
5. **Export.** Configuration, range, destination, progress, cancellation and failures. NVENC and x264 each returned 135 frames and 4.500 s audio with the synthetic flash and beep both at 0.500 s. Reopened edit yielded 510 frames, audio 16.998 s for a 16.998 s edit. Alpha ProRes produced 12 frames with sample alpha 130. These are fixture checks, not validation of all codecs or devices.

## Performance: measurements, not release guarantees

The baseline column is from the earlier pre-pass run on this workstation, not a controlled repeated A/B comparison. Lower milliseconds are better. GUI dispatch, rendering, and time until a seek settles are different metrics. Repeated runs varied with the system load. The final data below follows the last layer-storage change.

| Fixture | Pre-pass | Final |
|---|---:|---:|
| 1,000 clips · move p95, ms | 0.080 | 0.073 |
| 1,000 clips · drop, ms | 5.821 | 3.365 |
| Delete median · handler / including event processing, ms | 2.732 / 7.592 | 2.184 / 6.499 |
| Reveal next layer after delete, ms | 10.786 | 13.397 |
| 290 clips · input / offscreen paint p95, ms | 0.0399 / 1.451 | 0.0419 / 1.379 |
| Playhead callback p95, 2,000 audio edits, ms | 0.2606 | 0.1963 |
| Source seek dispatch p95, ms | 0.049 | 0.046 |
| Forced blur · full / adaptive, fps | 52.91 / 57.65 | 55.56 / 55.25 (medians of three) |

- No drag-time decode requests or timeline paints in the 1,000-clip move probe. The source monitor's two settled seeks took 77.14 and 11.12 ms. The 4K preview's final seek took 172.57 ms; a fast handler is not an instantaneous decoded picture.
- Preview showed 89/89 distinct frames on each of the one- and two-layer 1080p30 and five- and ten-layer 360p30 probes, and 72/72 on the single-layer 2160p24 probe. No reported backward frames, synchronous decodes or audio underruns in those five short workloads.
- **Under load:** four 1080p60 layers with four blur passes each, not a normal single-clip edit. Before the final storage cleanup, full fps was 50.69, 53.05, 50.62; adaptive 58.15, 51.35, 52.87. Afterward, full was 56.03, 55.56, 54.51; adaptive 57.31, 55.25, 49.68. Full improved in these samples; adaptive could still be slower and both dropped frames. The final three adaptive trials ended at the starting render size. No claim of sustained 60 fps, a causal speedup, or a regression-free release. Repeat on an idle target machine before setting a performance gate.
- **Earlier profiling in this pass, not rerun after the final renderer edit:** median of six opens / ten saves on generated fixtures was 49.28 / 4.51 ms for one clip and 201.88 / 56.20 ms for 240 clips. First small-project open had a 152.95 ms UI gap. A short 185-second soak captured 31 cycles and six samples. Private memory ranged from approximately 1,014 to 1,178 MiB; first/last 1,098/1,133 MiB, handles 2,333/2,267, threads 116/110. No heartbeat gaps above 100 ms during that soak. Not a leak test. The final short integration stress check reported 931.6 MB after warm-up and 941.9 MB at the end.
- Other earlier probes: synthetic 720p warm decode around 0.45 ms hardware / 0.47 ms software; 1080p feather and expansion 5.55 ms. Pipelined x264 benchmark about 130.81 fps, verified 120 frames, 720p and four seconds of AAC. A separate GPU sample measured 1.921 ms p95 across 120 frames. These timings measure different workloads and do not predict an arbitrary edit.

## Outstanding checks and risks

1. **Release blocker:** independently investigate the existing Windows alert affecting `~/OneDrive/Desktop/stuff/Projects/Z/dist/z.exe`. It was not cleared or worked around. The source build is not evidence that the distribution is safe. No packaging, publishing or installer validation. Verify a trusted build on a clean Windows machine, including first run, updates and native dialogs.
2. **Interaction coverage:** not every menu command, slider, destructive action or shortcut was executed by hand. No physical display-hotplug matrix, hardware audio listening, exhaustive historical project library, live network/model downloads or broad GPU/driver matrix. The external tracked-mask model test remains unverified. The compact layout still uses vertical scrolling and tab navigation where necessary.
3. **Performance:** adaptive pressure playback, the next-layer reveal, stacked input latency and cold open/seek times merit controlled follow-up. No long unattended leak test, sanitizer build, real disk exhaustion, power interruption, or exhaustive race/deadlock certification. The passing suite does not rule out other defects.
4. **Code hygiene:** Cppcheck with Qt library, C++20, Win64 and warning/performance/portability checks: 44 diagnostics remaining versus 87 in the earlier scan. 31 are missing member-initializer advisories for aggregates, 12 are return-by-reference suggestions and one is an initializer-list suggestion. No error-category diagnostic. Not all value returns can safely become references. No bulk warning suppression. The Git whitespace check still flags a blank line in the independent audio edit at `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/audiovoice.cpp:196`. Left it intact rather than overwrite concurrent changes.
5. **Handoff:** review the dirty worktree and include the required untracked inputs before publishing. The changes are on disk, not staged. The four paths with independent edits observed across the pause are listed below; the shared audio path is also in the audit manifest for work that preceded the independent edit.

- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/audioengine.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/audiofx.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/audiovoice.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/previewpacing.h`

## Test evidence

Release build output: `~/OneDrive/Desktop/stuff/Projects/Z/build-agent/bin/z.exe`  
Editor harness: `~/OneDrive/Desktop/stuff/Projects/Z/build-agent/tests/test_editor.exe`  
Last complete CTest log (replaced on the next CTest run): `~/OneDrive/Desktop/stuff/Projects/Z/build-agent/Testing/Temporary/LastTest.log`

Snapshot fingerprint of the 389 first-party inputs (SHA-256 of sorted UTF-8 relative paths, a zero byte and each raw SHA-256 digest): `691e138feee264f530b214497b5c020d3a533d982fd59691dc069b195a2623b5`.

### Actual editor captures

![Effects, Inspector, and timeline at 100 percent](<~/OneDrive/Desktop/stuff/Projects/Z/reports/audit/editor.png>)

![Compact workspace at 200 percent](<~/OneDrive/Desktop/stuff/Projects/Z/reports/audit/compact-200.png>)

## Change manifest

### Added to source and tests (4)

- `~/OneDrive/Desktop/stuff/Projects/Z/src/media/ffmpegprocess.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_detection.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_masks.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_checks.h`

### Existing build, application and test files modified (70)

- `~/OneDrive/Desktop/stuff/Projects/Z/CMakeLists.txt`
- `~/OneDrive/Desktop/stuff/Projects/Z/cmake/CompilerOptions.cmake`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/maskpath.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/project.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/core/shortcutmanager.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/audiovoice.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/audiovoice.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/glwidget.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/glwidget.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/pluginmanager.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videodecoder.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videodecoder.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videoengine.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/engine/videoengine.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/main.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/media/datamoshtransition.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/media/exportencoder.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/media/exportencoder.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/media/mediaexporter.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/media/mediaexporter.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/media/mediaimporter.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/media/mediaimporter.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/effectsbrowser.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/generatorpanel.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/inspector.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/inspector.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/mediapool.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/motionpanel.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/timeline.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/timeline.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/components/trackcontrol.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/editorcontrols.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/exportdialog.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/launchscreen.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/launchscreen.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_compositing.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_docks.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_editing.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_import.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_media.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_project.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/mainwindow_workspace.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/preferencesdialog.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/preferencesdialog.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/thememanager.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/ui/thememanager.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/utils/profiler.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/bench/bench_export.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/editor_bench.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/editor_harness.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/editor_harness.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/test_editor.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/editor/test_polish.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_appstate.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_audio.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_cliptime.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_colour.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_cpueffects.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_detector.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_keyframe.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_maskgenerator.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_maskpath.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_mediaimporter.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_plugins.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_project.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_render_masks.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_timelineedit.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/tests/unit/test_transitions.cpp`

### Removed (25)

- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/.qt/QtDeploySupport.cmake`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/.qt/QtDeployTargets.cmake`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/CTestTestfile.cmake`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/Testing/Temporary/CTestCostData.txt`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/CTestTestfile.cmake`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_appstate_autogen/MV7IEL3DTJ/moc_appstate.cpp.d`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_appstate_autogen/deps`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_appstate_autogen/moc_predefs.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_appstate_autogen/mocs_compilation.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_appstate_autogen/timestamp`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_keyframe_autogen/deps`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_keyframe_autogen/moc_predefs.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_keyframe_autogen/mocs_compilation.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_keyframe_autogen/timestamp`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_mediaimporter_autogen/deps`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_mediaimporter_autogen/moc_predefs.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_mediaimporter_autogen/mocs_compilation.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_mediaimporter_autogen/timestamp`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_project_autogen/deps`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_project_autogen/moc_predefs.h`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_project_autogen/mocs_compilation.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/build-verify/tests/test_project_autogen/timestamp`
- `~/OneDrive/Desktop/stuff/Projects/Z/debug_output.txt`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/app/main.cpp`
- `~/OneDrive/Desktop/stuff/Projects/Z/src/utils/logging.h`

### Audit deliverables only (3; not counted as source changes)

- `~/OneDrive/Desktop/stuff/Projects/Z/reports/FINAL_ENGINEERING_AUDIT.md`
- `~/OneDrive/Desktop/stuff/Projects/Z/reports/audit/compact-200.png`
- `~/OneDrive/Desktop/stuff/Projects/Z/reports/audit/editor.png`
