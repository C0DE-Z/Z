# Project Z — Reliability, Editing Experience & Validation Report

*Session date: 2026-12-13 (one working session, not an overnight run). All numbers were measured on the machine described in section 2 during this session unless labelled otherwise. Raw data: `reports/bench/reliability_*` (CSV/JSON).*

> **Scope and stopping point.** Testing was stopped on request before the final validation pass was complete. In particular: the end-to-end editor benchmark was last run *before* the final group of fixes (sections 5, 7.9–7.13 were measured separately), the full `ctest` suite was last run before the final four changes, and the long-session soak ran **7.7 of a planned 12 minutes**. Section 16 lists exactly what ran after which change.

![Summary of measured changes](reliability_summary.png)

Status labels used throughout:

- **Implemented + tested** — code changed and a test or measurement in this session verifies it.
- **Implemented, not fully tested** — code changed; verification partial or indirect.
- **Investigated, not implemented** — measured/understood, no code change.
- **Proposed** — future work only.

---

## 1. Executive summary

Z's editing experience was measured for the first time (preview playback, seeking, scrubbing, timeline operations, project open/save, export through the real dialog) with a new in-process harness that drives the real `MainWindow`. The baseline showed real problems, most of them correctness problems rather than raw speed:

- **Preview playback showed roughly half of the source frames** (720p30: 13.8 distinct frames/s, 54 % dropped, about half of all paints showing an older frame than the playhead; 1080p60: 12 fps). Root causes were cache eviction relative to the wrong frame, a decoder off-by-one, and duplicate work on the UI thread. **Final: 29.9 fps (0.3 % dropped, 0 stale paints) for 720p30 and 59.1 fps (1.7 % dropped) for 1080p60.** 4K30 improved from 10.7 to 21.9 fps but is still decode/convert-bound (27 % dropped, counted and reported, never hidden).
- **Seeking, scrubbing and preview-quality changes blocked the UI** for up to 0.3 s (720p) and 1.1 s (4K). These now run in the background with a deliberate "Loading frame…" state; the UI thread is blocked for **≤ 2 ms (p95) on seeks and scrubs and ≤ 14 ms on quality changes**. The time until the *correct* frame appears is decode-bound: about 20 % slower at the median for random seeks (the background hand-off), faster for nearby seeks and frame steps, and up to ~1 s for a 4K quality change (section 4).
- **Work could be lost**: there was no autosave or crash recovery, and undo did not record effect-parameter edits. Z now has interval autosave (default 2 min, configurable), crash detection with a Recover / Not Now / Discard prompt, atomic saves with a `.bak` last-known-good copy, export to a `.partial` file that never touches an existing file, and undo steps for parameter edits. A test kills a running editor process and verifies the recovered project is identical to the pre-crash state.
- **Colour**: the decoder ignored stream colour metadata (BT.601 for everything). Interpretation now follows matrix/range tags with documented fallbacks, preview and export use the same matrix, and exports are tagged. Max error on known RGB patches: 2–3 code values for all conventional cases (one documented limitation: untagged HD material that was actually encoded as BT.601).
- **Export through the real dialog**: a full 21:57 export (39,510 frames, NVENC + audio) is frame-exact against the source (luma PSNR min 34.7 dB, no frame below 30 dB, offset 0 beats ±1 at three positions) with sample-aligned audio (0.0 ms lag at five positions). Validation found three new problems in this session, all fixed: (a) the colour tags added earlier made FFmpeg insert a per-frame conversion (−9–10 % throughput; fixed, A/B parity confirmed), (b) the dialog path repainted the whole window every third frame, and (c) **preview and export shared GPU render targets, so a preview repaint during an export cleared the feedback history used by feedback/trail effects — exported frames depended on UI timing.** The full-length dialog export went from **306.8 s to 105.6 s** (129 → 374 fps).
- **Timeline** operations on a 240-clip project take 25–92 ms from input to repaint (unchanged in total); profiling shows this is now mostly window repainting, not editing logic. The timeline now skips off-screen clips (pixel-identical, verified), which cut its paint time by 20–55 %, but this was not re-measured end-to-end.

**Not achieved / open** (section 17): the 7.7-minute soak showed **198 UI stalls > 100 ms (max 1.24 s)** that were not yet attributed; memory over the soak rose from ~900 MB to a 1,061 MB peak and fell back to 929 MB — too short to rule a leak in or out. GPU device loss, low memory and real low-disk conditions were not tested. Z is not claimed to be crash- or freeze-proof.

---

## 2. Initial state and test environment

| Item | Value |
|---|---|
| Machine | Windows 11 Pro (build 26300), Intel Core i9-13900HX (24 C / 32 T, AVX2), 32 GB RAM |
| GPU | NVIDIA GeForce RTX 4070 Laptop 8 GB, driver 621.40 (OpenGL context on the NVIDIA GPU); Intel UHD present; 165 Hz panel |
| Toolchain | MSYS2 MinGW64 GCC 15.2, Qt 6.10.0, FFmpeg 8.0 (libx264, libx265, h264_nvenc), CMake + Ninja, Release (`-O3`, asserts kept for tests) |
| Build dir | `build-agent` (`cmake --build build-agent -j 8`) |
| Background load | The machine was in normal use: Minecraft (`javaw`) during early runs (not running in the final editor benchmark, mean system CPU 16.7 %); Opera playing YouTube and Discord during the export validation and soak. A/B comparisons were interleaved so both builds saw the same conditions. |
| Test footage | `C:\Users\melon\Videos\2026-11-06 16-42-25.mp4` (read only): H.264 1280×720 30 fps, BT.709 limited, 39,515 packets / 39,514 displayable frames (the final packet is flagged *discard*), AAC 48 kHz stereo |
| Generated media | `tests/editor/make_test_media.py` → `build-agent/editor_media`: 30 s 720p30 (stream copy of the footage), 15 s 4K30, 10 s 1080p60, losslessly encoded colour-patch clips (BT.601/BT.709, full/limited range, untagged, 10-bit HEVC) |

**Git state at start:** `HEAD 0bfb72e`, with the previous performance session's work uncommitted (18 modified tracked files, 8 untracked files). Nothing was reset, reverted or committed. Before any change it was preserved as:

- `reports/checkpoints/2026-12-13_before_reliability_tracked.patch` — note: written by PowerShell as **UTF-16**, which `git apply` rejects; a UTF-8 copy is `..._tracked.utf8.patch`.
- `reports/checkpoints/2026-12-13_before_reliability_untracked.zip` — files are stored **without folders**. Restore map: `LICENSE` → repo root; `parallel.h` → `src/core/`; `exportencoder.cpp/.h` → `src/media/`; `bench_export.cpp`, `monitor_process.ps1`, `run_export_bench.py` → `tests/bench/`; `test_cpueffects.cpp` → `tests/unit/`.
- The restore procedure was verified this session (section 14): `git archive HEAD` into an empty folder, `git init` there (otherwise `git apply` resolves paths against the enclosing repository and silently applies nothing), apply the UTF-8 patch, place the untracked files.

**Baseline tests:** 9/9 ctest suites passed. The previous report was read; the export path and frame-matching fixes it introduced (exact presentation-interval cache matching, GPU RGB→YUV, NVENC selection, decode-ahead prefetch, pipelined readback) were kept intact and re-benchmarked (section 14).

**New measurement tooling** (all in `tests/editor/`):

- `editor_harness.{h,cpp}` — drives the real `MainWindow` (friend access, same slots/actions as the UI), observes every preview paint (source PTS, timeline time, playhead), runs a 2 ms UI-thread heartbeat to measure stalls, and auto-answers modal dialogs.
- `editor_bench.cpp` — scenarios `open playback seek scrub params quality timeline save` plus opt-in `soak`, `fullexport`, `paintcensus`, `timelinegrab`; times every UI-thread event and records slow ones.
- `stack_sampler.h` + `symbolize_samples.py` — a diagnostic 1 kHz stack sampler of the UI thread (`Z_BENCH_SAMPLE=1`), used to attribute stalls to functions; sampled runs are never used for headline numbers.
- `test_editor.cpp` — functional tests (ctest `EditorTests`).

---

## 3. Colour management — investigation and fixes

**Finding.** The decoder converted every source with swscale's default (BT.601) coefficients and treated all input as limited range; export tagged nothing. BT.709 sources (most HD material, including the test footage) therefore had slightly wrong hues in preview and export, and players had to guess the export's colour space.

**Implemented + tested:**

- `src/engine/colourspace.{h,cpp}` interprets each stream from its tags:
  - Matrix from `color_space` (BT.709, BT.601 = SMPTE 170M / BT.470BG, FCC, SMPTE 240M, BT.2020 NCL/CL → BT.2020 coefficients).
  - Range from `color_range`; deprecated `yuvj*` formats are full range by definition.
  - **Fallback when untagged:** frames at least 1280 wide or 720 tall → BT.709, smaller → BT.601; limited range. This is the common convention, not a guarantee (see limitations).
  - PQ/HLG transfer is detected and logged as a warning (HDR is displayed without tone mapping).
- The decoder applies the interpretation with `sws_setColorspaceDetails` and logs it once per clip, e.g. `Colour: BT.709 (tagged), limited range (tagged)`.
- Export uses one matrix end to end: the GPU YUV shader takes the matrix coefficients as uniforms, the CPU fallback (`rgbaToI420`) uses the same coefficients, the RGBA path uses FFmpeg `scale=out_color_matrix=…:out_range=tv`, and every output is tagged (`-colorspace/-color_primaries/-color_trc/-color_range`). SD exports are BT.601 (`smpte170m`), HD exports BT.709.
- Fixed during validation: tagging only the *output* made FFmpeg insert an automatic `unknown → bt709/tv` scale pass on every frame (confirmed with `-v verbose`: `auto-inserting filter 'auto_scale_0'`). The raw YUV input is now tagged as what the GPU produced, so no conversion runs (section 14).

**Verification** (`tests/unit/test_colour.cpp`, ctest `ColourTests`): clips encoded losslessly from a PNG of known RGB patches are decoded by Z and compared with the known RGB values — an independent reference, not a PSNR proxy. Max absolute error 2–3 code values for BT.601 and BT.709, limited and full range, 8-bit H.264 and 10-bit HEVC, tagged and correctly-guessed untagged material. Export round trip (RGB → YUV with the export matrix → RGB) is within the same bound for both matrices. Preview and export were checked against each other in `RenderMaskTests` (GPU vs CPU I420 max difference 1). The full-length export's chroma PSNR against the source is 48.6 dB mean (section 12); a matrix mismatch would show up as a systematic chroma error.

**Remaining limitations (documented, not fixed):**

- Untagged HD material that was really encoded with BT.601 is decoded as BT.709 (measured max error 26 code values on saturated patches). There is no per-clip override in the UI yet (**proposed**).
- No primaries or transfer conversion: BT.2020 / HDR sources are shown with their own primaries and PQ/HLG curves untouched (warned in the log).

---

## 4. Preview and playback measurements

Method: the harness opens a one-clip project, presses play for 8–10 s, and records every preview paint with the source PTS it showed and the playhead at that moment. Three runs each; medians shown. Audio output was muted for the benchmark (`Z_AUDIO_MUTED=1`), the audio clock still runs. Window 1600×900, preview ≈ 1000×560.

**Playback** (`reports/bench/reliability_key_metrics.csv`)

| Source | Distinct frames/s (baseline → final) | Dropped | Paints showing an older frame than due | Pacing jitter | Play → first new frame | Max UI stall during playback | CPU (% of one core) |
|---|---|---|---|---|---|---|---|
| 720p30 (30 s) | 13.8 → **29.9** | 53.7 % → 0.3 % | 51.2 % → 0.0 % | 36.4 → 5.2 ms | 47 → 84 ms | 142 → 21 ms | 106 → 101 % |
| 720p30, 21:57 clip at 10 min | 13.8 → **29.9** | 53.7 % → 0.3 % | 49.7 % → 0.0 % | 39.8 → 5.8 ms | 295 → 85 ms | 236 → 19 ms | 119 → 110 % |
| 1080p60 | 12.1 → **59.1** | 79.7 % → 1.7 % | 58.6 % → 0.0 % | 33.2 → 4.5 ms | 58 → 85 ms | 38 → 23 ms | 151 → 117 % |
| 2160p30 | 10.7 → **21.9** | 64.2 % → 27.0 % | 76.4 % → 26.7 % | 36.4 → 17.4 ms | 369 → 88 ms | 242 → 24 ms | 305 → 213 % |

Notes:

- Baseline 720p30 managed 28.8 fps on the *first* play and 13.8 on every replay — the cache evicted exactly the frames ahead of the playhead once it held frames from an earlier pass.
- "Play → first new frame" is slightly higher for 720p/1080p because the video clock now follows the audio clock including the device's output latency (209 ms on the MME device here), so picture and sound start together instead of the picture leading.
- 4K30 remains decode/convert-bound (CPU decode + RGB conversion ≈ 15 ms/frame plus upload). Frames that miss their slot are **dropped and counted**; a late frame is never replaced by a future one. Quality is not lowered automatically — the user's quality setting (Full/Half/Quarter) is the only adaptive mechanism and it is explicit.
- GPU utilisation during preview playback was **not measured** (system-level GPU sampling was only done during exports).
- Preview A/V sync: implemented (audio-clock interpolation + output-latency compensation) but **not measured acoustically** (no loopback capture). Export A/V sync was measured (section 12).
- Preview audio is skipped for clips longer than ~6 minutes to bound memory (pre-existing behaviour, logged as a warning) — the 21:57 clip plays silently in preview; export audio is unaffected.

**Seek** (paused, `seek` scenario; "UI blocked" = time the UI thread spent in the seek; "correct frame" = until a paint shows the frame covering the new playhead)

| Case | UI blocked, median / p95 | Correct frame, median / p95 |
|---|---|---|
| 21:57 clip, random | 122 / 294 ms → **0.06 / 0.20 ms** | 129 / 300 → 153 / 329 ms |
| 21:57 clip, +1 s | 78 / 299 ms → **0.06 / 0.22 ms** | 84 / 307 → **15 / 30 ms** |
| 21:57 clip, frame step | 1.65 / 4.3 ms → 0.04 / 0.06 ms | 6.5 / 13 → 4.4 / 6.1 ms |
| 4K, random | 495 / 1114 ms → **0.06 / 1.85 ms** | 453 / 1122 → 556 / 1267 ms |
| 4K, +1 s | 5 / 839 ms → 0.03 / 0.06 ms | 10 / 847 → 3 / 944 ms |
| 4K, frame step | 14.3 / 16.0 ms → 0.05 / 0.07 ms | 20 / 22 → 5.4 / 8.3 ms |

Random seeks into long-GOP footage are decode-bound (decode from the previous keyframe); moving that work off the UI thread adds a hand-off, so the correct frame arrives ~20 % (720p) to ~23 % (4K) later at the median, while the UI stays responsive and shows "Loading frame…" (only after a short delay, so fast decodes never flash it). A 1.5 s watchdog falls back to a direct decode if the background frame never arrives; it fired **0 times** in the final run and in the soak.

**Scrub** (ruler drag): UI handling 1.7–17.7 ms → **0.06–0.11 ms** (median); correct frame after the drag stops 4.8 ms (720p), 6.0 ms (21:57 clip), 27 ms (4K) median.

**Effect-parameter change → next preview paint:** 3.8 → 2.8 ms paused, 6.1 → 5.2 ms playing (median). Before this session a parameter change while paused could stall the UI 200–300 ms when an optical-smear setting was re-applied unchanged (fixed: settings are compared before invalidating).

**Preview-quality switch** (single switches, `reliability_quality_switch_after_epoch_fix.csv`)

| Switch | UI blocked (baseline → final) | Until the new-resolution frame is shown (baseline → final) |
|---|---|---|
| 720p 1→4, 2→1, 2→4 | 86–113 ms → **2.2–3.6 ms** | 101–123 ms → 113–128 ms |
| 720p 1→2, 4→1, 4→2 | 1.2–1.6 ms → 0.3–3.3 ms | 8–10 ms → 112–136 ms |
| 4K 1→4, 2→1, 2→4 | 811–870 ms → **5.7–13.3 ms** | 822–884 ms → 933–976 ms |
| 4K 1→2, 4→1, 4→2 | 9–13 ms → 2.6–9.9 ms | 24–30 ms → 915–965 ms |

The final build re-decodes the *exact current frame* at the new scale (in the background; decode-bound with long GOPs). The baseline switches that showed a new-resolution frame within 8–30 ms did not re-decode the current frame: with the decoder off-by-one (section 7.5) a repeated request read forward and returned the *next* frame, which is fast but wrong. That is a real latency cost of the fix for these switches. **Proposed:** keep the last decoded YUV frame so a scale change only re-runs the conversion (~15 ms at 4K) instead of a re-decode from the keyframe.

---

## 5. Timeline responsiveness

Method: `timeline` scenario on a large project (6 video tracks × 40 clips, 2 effects per clip, one clip with 20 effects, masks with keyframes every fifth clip). "Total" = from the synthetic input event until all resulting events are processed and the timeline and preview have repainted. Baseline "handle" times were recorded incorrectly (an argument-evaluation-order bug in the first harness version, since fixed), so only totals are compared.

| Operation | Total, median / p95 (baseline → final) | Final: handler time only (median) |
|---|---|---|
| Click to select a clip | 41 / 48 → 38 / 48 ms | 4.4 ms |
| Select the clip with 20 effects | 43 / 51 → 39 / 43 ms | 4.9 ms |
| Open an effect in the inspector | 47 / 72 → 44 / 56 ms | 6.2 ms |
| Drag clip: press / move / release | 56 / 20 / 25 → 51 / 23 / 26 ms | 2.1 / 0.04 / 1.9 ms |
| Split at playhead | 91 / 96 → 91 / 126 ms | 18 ms |
| Undo / redo | 89 / 87 → 92 / 91 ms (one redo 1,466 ms) | 20 / 19 ms |
| Zoom / wheel scroll | 21 / 12 → 26 / 12 ms | 0.04 / 0.01 ms |

**Attribution (investigated).** The stack sampler and a paint census (which widgets repaint after each operation, `reliability_paint_census_before_culling.csv`) show the remaining time is mostly repainting, not editing logic:

- Selecting, splitting, undoing and scrubbing each cause about 4 window repaints totalling 25–31 ms (a 6-step drag: 11 repaints, 85 ms; zoom and opening an inspector: 1–2 repaints, ~9 ms). The timeline's own `paintEvent` is 7–10 ms per repaint on this project; the inspector and effects docks 2–4 ms; the preview ~1 ms.
- Because the window contains a `QOpenGLWidget`, every window update is composited through OpenGL and presented; the flush/compose/present overhead is ~3–4 ms per update, and the first paint after opening a project waited 203–231 ms inside the NVIDIA driver (`QRhi::endFrame`).
- Undo/redo/split cost (~20 ms in the handler) is full-project JSON snapshots plus a full JSON comparison for the modified-state check (section 11).
- The isolated 1,466 ms redo and a 1,307 ms repaint in one run were **not reproduced** in the sampled run and remain **unattributed**.

**Implemented + verified, not re-measured end-to-end:** the timeline drew every clip of the whole (mostly off-screen) project on each repaint. It now skips clips, ticks and transitions outside the exposed area, while replaying the painter state (brush/font) that skipped clips would have left — the existing drawing depends on that state, so this keeps the output **pixel-identical**: verified on 12 rendered regions at 3 zoom levels (`reliability_timeline_paint_culling.csv`). Visible-region paint time: 8.2 → 6.6 ms (1,400 px region, mean of 300 repaints); 6.9–7.6 → 3.0–3.2 ms for a 517 px region. The effect grows with project length. The end-to-end timeline benchmark was not re-run after this change.

While doing this, an existing visual quirk was found and **left unchanged** (identity preservation): the clip body fill depends on the previous clip's drawing state, so a clip that follows a masked clip is drawn in a slightly different colour. **Proposed:** set the brush explicitly (a deliberate visual change).

---

## 6. Project loading and saving

| Project | Open, median (baseline → final) | Max UI stall during open | Save (median) |
|---|---|---|---|
| Small (one 30 s 720p clip) | 2,243 → 1,788 ms; first in process 2,672 → 2,133 ms | 21 → 32 ms; first in process 159 → 439 ms | 1.9 → 3.6 ms |
| 21:57 clip | 504 → 250 ms; first in process 378 → 152 ms | 27 → 30 ms | — |
| Large (240 clips) | 2,203 → 1,206 ms | 30 → 40 ms (p95 54) | 48 → 52 ms (JSON serialisation 21 ms) |

- Open time = until the project is loaded and the first frame is shown; the timeline is usable at that point. The small project's media file is a stream copy whose container probe alone takes ~0.5 s (varied 1.2–1.9 s between runs). "First in process" includes OpenGL/driver initialisation; its 439 ms stall is the first composited paint (driver wait, section 5).
- Changes: media files open 4 at a time in parallel; a duplicate probe was removed; decoders open concurrently without holding the engine lock.
- Cold-cache opens (OS file cache flushed) were **not measured**; "first in process" is the closest measurement.
- **Thumbnails and waveforms do not exist in Z**, so their readiness times are not applicable.
- Autosave overhead: serialisation on the UI thread 0.05 ms (small) / ~21 ms (large project); the file write runs on a background thread (2.75 ms). Autosave is skipped while playing or importing.
- Recovery time was not timed separately; in the crash test, recovery is offered at startup and completes within the test's normal event pumping.

---

## 7. Reliability issues found and fixed

All **implemented + tested** unless stated otherwise.

1. **Replay stutter — cache eviction relative to the wrong frame** (`videoengine.cpp`). Eviction used the incoming decode-ahead frame as the reference and evicted the frames just ahead of the playhead whenever the cache held frames from an earlier pass. Now judged against the playhead. (Measured: section 4.)
2. **200–300 ms UI stalls on parameter changes** — re-applying unchanged optical-smear settings invalidated the cache. Settings are compared first.
3. **Project open serialised behind the engine lock** — decoders now open concurrently; per-clip CPU-effect setting caches are cleared when a clip is reloaded (otherwise setters skipped re-applying them to the new decoders).
4. **Decoded frames thrown away on every seek** — the worker now keeps frames that are still correct.
5. **Decoder off-by-one**: asking again for the frame just returned (re-render, quality change, a dropped result) read forward and returned the *next* frame — shown and cached under the wrong time. Now seeks. Test: `ColourTests` frame-identity checks.
6. **UI thread waited for in-flight decodes** (up to ~0.8 s at 4K) when changing preview quality — quality is now applied by the next decode (atomic request).
7. **Late frames**: playback shows the newest frame at or *before* the playhead, never a future one; paused seeks are decoded in the background with a deliberate "Loading frame…" state, a frame-ready notification and a 1.5 s watchdog.
8. **Whole audio tracks copied on clip selection** — audio buffers are now shared (`shared_ptr`).
9. **Stale frames after invalidation** (found this session with the quality benchmark): a frame still being decoded when the cache was invalidated (quality change, effect settings, source reload) was inserted *after* the invalidation and then served as current indefinitely — one 4K quality switch never showed the new resolution within 5 s. Fix: a cache epoch; frames decoded under an older epoch are rejected, and in-flight decodes are cancelled on invalidation (between packets; the decoder drops its reference frame so it stays consistent). Seeks do *not* cancel, so frames keep appearing while scrubbing. Test: `EditorTests` "quality" (fails 6 checks with the fix disabled, passes with it).
10. **Export output depended on UI repaints** (found this session by profiling the dialog export): preview (widget size) and export (export size) shared the GPU render targets, so every preview repaint during an export reallocated them — clearing the feedback history read by feedback/trail effects (`feedback_trail`, `temporal_echo`, `feedback_xor`, …) and costing ~19 % of export time. Preview and export now keep separate targets (swapped, not reallocated); the export's targets are freed when it ends, and each export starts from cleared targets (deterministic). Test: `RenderMaskTests` renders a feedback sequence with and without interleaved preview repaints and requires identical bytes (fails with the fix disabled).
11. **Export throughput regression from colour tags** (introduced earlier this session, section 3) — fixed; A/B parity (section 14).
12. **Dialog export repainted the window every third frame and on every encoder wait** — UI refresh is now time-based (~15 Hz) everywhere in the export loop; cancel is still checked every frame.
13. **Prefetch worker at end of stream**: containers can declare a duration past the last displayable frame (the test footage's last packet is flagged *discard*, so 1317.133 s has no frame). The worker logged a warning and retried on every request. The decoder now reports end-of-stream distinctly and the worker stops quietly. *Implemented, partly tested*: verified on the real footage with a scratch program (end-of-stream flag set exactly for requests past the last frame); `ColourTests` gained last-frame checks (sequential, seek, repeated) that pass; the worker change itself was not exercised by a test after the change.
14. **Exported audio ignored the edit** — audio came from one source range even after splits/moves. Export now builds the soundtrack from the timeline's audio segments (silence for gaps). Test: `EditorTests` export — an edited timeline with a flash+beep at 2.0 s in the source, moved by the edit, has both the flash and the beep at 0.500 s in the output.
15. **Export used the wrong clip id for fps/size lookup** (fell back to 30 fps and the preview's frame size after a split) — now the media id.

---

## 8. Autosave and recovery

**Implemented + tested** (`src/core/recovery.{h,cpp}`, `MainWindow`):

- **Autosave** every N minutes (Preferences → "Autosave every N min", default 2; `General/AutoSaveMinutes`), checked every 5 s, skipped while playing or importing, and also run before every export. Serialisation on the UI thread, write on a single background thread. Snapshots are written atomically (`autosave-<session>-<key>.json`).
- **Session lock** files (PID + process start time) detect sessions that ended without a clean shutdown; orphaned snapshots are offered at the next start: **Recover / Not Now / Discard**. A recovered project opens **untitled** with a suggested "(Recovered)" name — the original file is never overwritten.
- **Atomic saves** via `QSaveFile`; the previous version is kept as `<project>.bak` (last known good). A damaged project offers to open the backup (also untitled).
- Save failures explain what happened and that the existing file is unchanged; the project stays marked unsaved.
- A **save status** label shows "Saved …" / "Unsaved changes — recoverable (autosaved …)".
- The snapshot is removed after a successful save or when switching projects; a clean close removes the session lock.

**Tests (`EditorTests`, all passing in the last full run):** a child editor makes edits, autosaves and is killed with `TerminateProcess`; the parent's startup offers recovery, the recovered project equals the child's last state byte-for-byte (JSON), it is untitled and marked unsaved, and the original project file's hash is unchanged. "Not Now" keeps the snapshot; "Discard" removes it. Autosave content equals the project. Saving to a missing folder and over a read-only file fails without touching the existing file. A damaged project offers and opens the backup. Closing while playing and autosaving removes the session lock.

**Not tested:** power loss (only process termination), a crash *during* a save write (relies on `QSaveFile` semantics), recovery of an interrupted export (an export interrupted by a crash leaves a `*.partial.*` file that is not cleaned up automatically — the destination file is never touched).

---

## 9. Background tasks and cancellation

| Operation | State / feedback | Cancellation | Status |
|---|---|---|---|
| Paused seek / scrub decode | Background; "Loading frame…" after a short delay; watchdog | Superseded by newer requests (completed frames are still shown) | Implemented + tested |
| Decode-ahead during playback | Background; counted drops; never future frames | Restarted on seek; **cancelled between packets on invalidation** | Implemented + tested |
| Preview-quality change | Immediate; old-resolution frame stays until the new one is ready | Cancels in-flight old-scale decode | Implemented + tested |
| Autosave | Background write; status label | n/a (fast) | Implemented + tested |
| Export | Stages: "Initializing…", "Checking hardware encoder…", "Rendering and encoding frame N of M (fps, encoder) / ETA", "Finalizing…" (indeterminate); ETA from the measured rate | Real: kills FFmpeg, removes the partial file, keeps any existing file; also during finalisation | Implemented + tested |
| Project open | Parallel loading; the UI stays responsive (≤ 54 ms stalls, except first open) | Not cancellable | Implemented, measured |
| Import | Busy flag (autosave skipped), corrupt file reported | Not changed | Unchanged |
| Detection/tracking, shader/plugin loading | Not changed | Not changed | Investigated, not implemented |
| Thumbnails / waveforms | Feature does not exist | — | n/a |

No fake percentages were added; export progress is frame-accurate and finalisation is shown as indeterminate. A general task list UI was **not** implemented (**proposed** only if more long-running tasks appear).

---

## 10. Error handling and diagnostics

**Implemented + tested:**

- Logging (`src/core/logging.h`): each line has timestamp, level and category (subsystem tag such as `[Export]`, `[AsyncWorker]`, `[VideoDecoder]`); the log rotates at 16 MB (`z.log` → `z.1.log` → `z.2.log`); a failed log write is tolerated and never crashes the editor.
- Export failures say what failed, that the project and source media are safe, the likely causes and what to try, with FFmpeg's output in "Show Details" (not as the main message). Cancel messages state that no file was written and the project is unchanged.
- Opening a project with missing media vs unreadable (corrupt) media gives distinct messages; a corrupt import is reported.
- Save failures explain the cause and that the existing file is unchanged.

**Not implemented:** operation/task ids and error codes in log lines (**proposed**). Logging is switched off during exports (pre-existing behaviour), so the export's own profile lines are not written to the log (**proposed:** keep warnings and the profile summary enabled).

---

## 11. Undo/redo validation

**Implemented + tested:** effect-parameter edits now create undo steps (previously not recorded at all); a slider drag is coalesced into one step per parameter (1.5 s window).

`EditorTests` checks that undo restores the **exact project state** (full JSON comparison) and redo re-applies it for: split, delete, drag-move, hide track, duplicate track, add mask, keyframe mask, effect parameter change.

**Investigated, not implemented:**

- Undo is implemented as full-project JSON snapshots (max 50 states). On the 240-clip project a snapshot costs ~14 ms and undo/redo ~20 ms in the handler (~90 ms including repaint); the large project's JSON is 1.5 MB, so a full history is roughly 75 MB. In addition, every edit compares the full project JSON to detect "modified". **Proposed:** command-based or diff-based undo and an edit counter for the modified state.
- Not tested: transitions, trimming (no dedicated trim tool exists), undo across save + reopen (history is not persisted, by design).

---

## 12. Export through the real dialog

All exports below go through `MainWindow::exportVideo` → settings dialog → file dialog → progress dialog → completion message, driven by the harness, into dedicated folders under `build-agent/editor_bench_out/` (source media and existing exports never written).

**Functional (EditorTests, last full run passed):** NVENC and x264 exports of an edited 4.5 s timeline: 135 frames (4.5 s × 30 fps), audio covers the whole export, SD output tagged BT.601 (`smpte170m`), flash and beep both at 0.500 s after the edit; cancelling keeps an existing file at the destination and leaves no partial file; a failure (blocked partial path) shows the failure dialog and keeps the existing file.

**Full length, NVENC, real dialog** (`reliability_full_export.json`)

| Check | Result |
|---|---|
| Time | **105.6 s (374 fps)** for 39,510 frames incl. audio and finalisation; 306.8 s (129 fps) before the fixes in sections 7.10–7.12 |
| Container | H.264 Main, 1280×720, yuv420p, 30/1 fps, 39,510 frames, video 1317.000 s, AAC 48 kHz stereo 192 kb/s 1317.000 s, both starting at 0 |
| Colour tags | bt709 / bt709 / bt709, tv range |
| Frame identity | Per-frame PSNR vs the source frames 0–39,509: luma min 34.69 dB, mean 41.88 dB, 0.1 % percentile 36.34 dB, **0 frames below 30 dB**; chroma mean 48.6 dB |
| Alignment | 60-frame windows at frames 1,800 / 19,500 / 39,000: offset 0 gives 41.2 / 39.6 / 42.9 dB vs 19.9–38.0 dB for ±1 frame — no drop, duplicate or shift |
| A/V sync | Audio cross-correlation vs the source at 5, 300, 658, 1000, 1300 s: **lag 0.0 ms** (correlation 0.994–0.9999) |
| Leftovers | No `*.partial.*` file |
| Load | System CPU 38.5 % mean, GPU 33 %, NVENC 48 %, VRAM peak 2.4 GB (Opera/YouTube running) |

**x264, real dialog, 60 s In/Out range** (`reliability_x264_dialog_export.json`): 1,800 frames, 60.000 s video and audio, BT.709 tags, luma PSNR 39.5 dB mean (min 37.7 dB) against source frames 1,800–3,599, audio lag 0.0 ms at three positions, 18.4 s (98 fps, CRF 18 "medium").

**Not tested:** the automatic encoder fallback on a machine without NVENC (the x264 path was tested by selecting it explicitly), resolution/frame-rate conversion options (only "Source"), MOV/ProRes alpha export.

---

## 13. Failure injection and long-session results

| Scenario | How | Result | Status |
|---|---|---|---|
| Crash with unsaved work | Child editor killed (`TerminateProcess`) | Recovery offered; exact state restored; original untouched | Tested, pass |
| Failed saves | Missing folder; read-only target | Clear message; file untouched; stays unsaved | Tested, pass |
| Damaged project file | Truncated JSON | Backup offered, opens untitled | Tested, pass |
| Missing / corrupt media | Deleted file; random bytes as `.mp4`; corrupt import | Distinct messages; project still opens | Tested, pass |
| Broken shader, extreme parameters, degenerate masks | Invalid GLSL plugin, huge/negative values, empty/one-point masks | No crash; rendering continues | Tested, pass |
| Export failure / cancel | Blocked output path; cancel mid-export | Error/cancel explained; existing file kept; no partial | Tested, pass |
| Quality change during in-flight decode | 4K, switch 30 ms after seeking | New resolution shown; nothing stale cached | Tested, pass (new) |
| Preview repaints during export | Interleaved paints, feedback effect | Identical export bytes | Tested, pass (new) |
| Rapid interaction | 100 seeks without waiting, 15 play/stop toggles, cut/undo, ×4 reopen | No crash; private memory after warm-up 538 MB → 512 MB at end | Tested, pass |
| Shutdown during work | Close while playing and autosaving | Clean session end | Tested, pass |
| Long session (soak) | 64 cycles in **7.7 min** (planned 12; stopped on request) | See below | Partial |
| GPU device loss / simulated GPU errors | — | — | Not tested |
| Low memory, real low disk | Low-disk *warning* implemented (`QStorageInfo`), not triggered | — | Not tested |
| Plugin crash / timeout | Plugins are GLSL shaders in-process; only compile failure was tested | — | Not tested |
| Unsupported codec (valid file) | Only corrupt files tested | — | Not tested |
| Interrupted export (crash) | — | Partial file would remain | Not tested |

**Soak** (`reliability_soak_partial_7min.csv`). Each cycle alternates the 240-clip project and the 21:57 clip: open, play 4 s from a random point, 15 paused seeks, a 30-step ruler scrub, split + undo + redo, a parameter change, two quality switches, an autosave.

| Measure | Result over 7.7 min |
|---|---|
| Crashes / hangs | None |
| Private memory | 765 MB at 8 s → 899 MB at 40 s → peak 1,061 MB at 7.1 min → 929 MB at the last sample. Fitted trend after warm-up +16.7 MB/min, but the last sample fell by 132 MB: **inconclusive** — too short to separate a leak from allocation churn of the alternating projects |
| Handles / threads | 2,174–2,279 / 70–94, no upward trend |
| Frame cache | 36–37 frames throughout (bounded) |
| UI stalls | **198 stalls > 100 ms** in total (median 14 per 30 s interval); longest per interval 228–1,242 ms (median 371 ms). **Not attributed** — the sampled soak was not run before stopping |
| Preview frames | 13,223 exact, 106 late (an earlier frame shown, never a future one), 2,678 synchronous decodes on the UI thread, 2,097 deferred seeks, 0 watchdog fallbacks |

Likely (unverified) sources of the soak stalls: synchronous decodes on the UI thread for clips whose frames cannot be cached (clips with CPU temporal effects such as XOR/AND/NAND or datamosh — the soak project has them), reopening a project every cycle, undo/redo on the large project, and driver waits on the first composited paint after an open. Ordinary playback, seeking and scrubbing on plain clips measured ≤ 45 ms stalls (section 4).

System load was not recorded for the soak (the sampler stopped with the interrupted session); Opera and Discord were running.

---

## 14. Performance regressions and improvements

**Export pipeline A/B** (`reliability_ab_export.csv`, 900 frames from 60 s, headless `bench_export`, both builds interleaved under identical conditions; the pre-session build was reconstructed from the checkpoint):

| Configuration | Pre-session build | This session, before fix | This session, final |
|---|---|---|---|
| NVENC, GPU YUV, prefetch + pipelined readback | 365 / 367 fps | 333 fps (**−9 %**) | **382 fps** |
| x264, same pipeline | 83 / 77 fps | 75 fps (**−10 %**) | **75 fps** |

(medians of 2–3 runs; ranges overlap by ±25 fps on this machine under load). The regression was the output-only colour tags making FFmpeg insert a per-frame `auto_scale` pass (+2.7 ms CPU per frame); tagging the raw input removed it. Note the previous session measured 421 fps for the NVENC configuration on an idle machine; today's interleaved runs show the difference to that figure is system load, not code.

Decode + RGB conversion speed (`bench_playback`) is unchanged between builds (1.21–1.28 ms/frame at 720p).

**Export through the real dialog:** 60 s NVENC range 125 fps → 147 fps (UI refresh throttle) → 271 fps (separate render targets); full 21:57 export 306.8 s → 105.6 s.

**Editing experience:** see sections 4–6 (playback fps ×2–×5, UI blocking on seeks and scrubs ≥ 100× lower, quality changes that blocked for 86–870 ms now block for 2–13 ms, project open 1.2–2× faster). **Slower:** correct-frame latency for random seeks (+19–23 % median, decode-bound), new-resolution frame after some quality switches (section 4, a consequence of the frame-identity fix), and the first new frame after pressing play on short 720p/1080p clips (+27–37 ms, deliberate A/V alignment; it improved for the long clip and 4K). Timeline totals unchanged within noise.

---

## 15. Files changed in this session

Changes relative to the start-of-session checkpoint (the previous performance work is preserved underneath):

| File | Change |
|---|---|
| `src/engine/colourspace.{h,cpp}` (new) | Colour interpretation rules, matrix coefficients, export matrix by size |
| `src/engine/videodecoder.{h,cpp}` | Colour interpretation via `sws_setColorspaceDetails`; off-by-one fix + `canDecodeWithoutSeek`; deferred quality change; cancellable decode; end-of-stream reporting; shared audio buffers; `hasAudioStream` |
| `src/engine/videoengine.{h,cpp}` | Playhead-relative eviction; cache epoch + cancellation; keep frames across seeks; worker restart on invalidation; concurrent decoder open; frame-ready listener; `tryGetCachedFrameAtOrBefore`; end-of-stream handling; shared audio |
| `src/engine/audioengine.{h,cpp}` | Shared sample buffers; clock interpolation; output-latency compensation; `Z_AUDIO_MUTED` |
| `src/engine/glwidget.{h,cpp}` | Export YUV matrix uniforms; "Loading frame…" state; paint observer for tests; separate preview/export render targets + `releaseExportTargets` |
| `src/engine/shaders.cpp`, `compositing.h` | YUV conversion with selectable matrix |
| `src/media/exportencoder.{h,cpp}` | Colour tags (input-tagged YUV), matrix-aware RGBA conversion, timeline audio segments |
| `src/media/mediaexporter.cpp` | Partial file + publish, low-disk warning, detailed errors, time-based UI refresh, render-target release, audio segments |
| `src/core/recovery.{h,cpp}` (new) | Session locks, atomic snapshots, orphan detection |
| `src/core/project.{h,cpp}` | `save(path, error)` with `QSaveFile` and `.bak` |
| `src/core/logging.h` | Level/category, rotation, write-failure tolerance |
| `src/ui/mainwindow.{h,cpp}`, `mainwindow_workspace.cpp` | Autosave/recovery UI, save status, deferred seeks + watchdog, parallel loading, parameter undo, export media id, error messages, preview stats |
| `src/ui/preferencesdialog.{h,cpp}` | Autosave interval setting |
| `src/ui/components/timeline.{h,cpp}` | Off-screen culling with painter-state replay; harness friend |
| `CMakeLists.txt`, `tests/CMakeLists.txt` | New sources; `ColourTests`, `EditorTests`, `editor_bench` targets |
| `tests/unit/test_colour.cpp` (new), `tests/unit/test_render_masks.cpp` | Colour, frame identity, last frames; feedback/repaint independence |
| `tests/editor/*` (new) | Harness, benchmarks, functional tests, sampler, analysis scripts, media generator |
| `tests/bench/bench_export.cpp` | Matrix field |

`README.md` and `dist\z.exe` were not touched by this work (the README diff is the user's own editing). Nothing was committed or pushed.

---

## 16. Tests run, passed, failed, not run

| Suite / check | When | Result |
|---|---|---|
| ctest, all 11 suites (Keyframe, MediaImporter, AppState, Project, Detector, MaskGenerator, MaskPath, CpuEffects, Colour, RenderMask, Editor) | After the cache-epoch/cancellation and timeline-culling changes | **11/11 passed** (46 s) |
| `RenderMaskTests` binary (incl. new feedback test) | After separate render targets | Passed |
| `ColourTests` binary (incl. new last-frame test) | After end-of-stream change | Passed |
| `EditorTests` "quality" subset | After cache epoch | Passed; **fails 6 checks with the fix disabled** |
| New feedback test | After separate render targets | Passed; **fails with the fix disabled** |
| Timeline culling pixel comparison | After culling | 12/12 regions identical |
| Dialog exports + validation (NVENC 21:57, NVENC 60 s ×2, x264 60 s) | Final code except end-of-stream change | All valid (section 12) |
| Export A/B benchmark | Before and after the tag fix | Regression found and fixed |
| Editor benchmark, all scenarios | **Before** the last group of fixes (epoch, culling, export fixes, end-of-stream) | Reported in sections 4–6 |
| Soak | Final code | 7.7 / 12 min, partial |
| **Not re-run after the final four changes** (export input tags, export UI throttle, separate render targets, end-of-stream): full ctest, `EditorTests` (all), editor benchmark | Stopped on request | **Not run** |
| Never run | GPU device loss, low memory, real low disk, power loss, crash during save, plugin crash/timeout, unsupported-codec file, macOS/Linux, HDR sources, acoustic preview A/V sync | Not run |

No test failed in the runs listed (apart from the deliberate fix-disabled checks).

---

## 17. Remaining issues and risks

1. **UI stalls under the mixed soak workload** (198 > 100 ms in 7.7 min, max 1.24 s), not attributed. First step: run the soak with `Z_BENCH_SAMPLE=1` and `symbolize_samples.py` (the tooling exists).
2. **Clips with CPU temporal effects (XOR/AND/NAND/XNOR/OR, datamosh) decode synchronously on the UI thread** — their frames can't use the async cache. Proposed: decode them on the worker with ordered, epoch-guarded results.
3. **Memory trend over long sessions unknown** — the soak was too short. Run ≥ 1 h with the same CSV.
4. **4K playback ~22 fps** (decode/convert-bound). Proposed: hardware decode with GPU-side YUV→RGB.
5. **Random seeks on long-GOP media** take 0.15–0.33 s (720p) and 0.5–1.3 s (4K) to show the correct frame (the UI stays responsive).
6. **Timeline edits on large projects cost 25–90 ms**, mostly whole-window repaints composited through OpenGL; undo/redo use full JSON snapshots and a full JSON comparison per edit.
7. **Untagged HD BT.601 material** is decoded as BT.709; no HDR/BT.2020 conversion.
8. **Preview audio is skipped for clips over ~6 min.**
9. **Logging is off during exports**; a crash during export leaves a `*.partial.*` file.
10. **The final four changes have not been through the full test suite** (section 16).
11. Two isolated >1 s events (a redo and a repaint) in one benchmark run were not reproduced.
12. Not covered: GPU device loss, low memory/disk, macOS/Linux behaviour (CI was failing on macOS for an unrelated OpenCV 5 API change).

---

## 18. Reproduction

Environment (PowerShell):

```powershell
$env:PATH = "C:\msys64\mingw64\bin;C:\msys64\usr\bin;" + $env:PATH
$env:QT_PLUGIN_PATH = "C:\msys64\mingw64\share\qt6\plugins"
cmake --build build-agent -j 8
ctest --test-dir build-agent --output-on-failure
```

Test media (once): `python tests/editor/make_test_media.py "C:\Users\melon\Videos\2026-11-06 16-42-25.mp4" build-agent/editor_media`

Editor benchmarks (`Z_AUDIO_MUTED=1` keeps playback silent):

```powershell
$env:Z_AUDIO_MUTED = "1"
build-agent\tests\editor_bench.exe build-agent\editor_media build-agent\editor_bench_out\run1            # all default scenarios
python tests\editor\analyze_editor_bench.py build-agent\editor_bench_out\run1 > run1_summary.json
build-agent\tests\editor_bench.exe build-agent\editor_media build-agent\editor_bench_out\q quality        # one scenario
```

- Soak: `$env:Z_SOAK_MINUTES = "60"` and scenario `soak` → `soak.csv`.
- Stall attribution: `$env:Z_BENCH_SAMPLE = "1"`, then `python tests\editor\symbolize_samples.py <out_dir> --min-ms 25`.
- Export through the dialog: scenario `fullexport`, `$env:Z_FULL_EXPORT_ENCODER = "nvenc"` or `"x264"`, optional `$env:Z_FULL_EXPORT_SECONDS = "60"` (In/Out range from 60 s). `Z_BENCH_SOURCE_VIDEO` selects the long source.
- Timeline paint check: scenario `timelinegrab` writes PNGs of fixed regions for before/after comparison; `paintcensus` lists repainting widgets per operation.

Export validation (as used in section 12):

```powershell
ffprobe -v error -count_packets -select_streams v:0 -show_entries stream=nb_read_packets,duration,color_space,color_range out.mp4
ffmpeg -i out.mp4 -i source.mp4 -lavfi "[0:v]setpts=PTS-STARTPTS[a];[1:v]trim=end_frame=39510,setpts=PTS-STARTPTS[b];[a][b]psnr=stats_file=psnr.log" -f null -
```

A/V sync: decode 6 s mono 48 kHz windows of source and output at the same timeline positions and take the lag of the cross-correlation peak.

Export A/B: rebuild the pre-session tree from the checkpoint (section 2), build `bench_export` in both trees, and alternate `bench_export export <video> 900 60 <out> enc=nvenc input=yuv prefetch pipeline` between the two executables.
