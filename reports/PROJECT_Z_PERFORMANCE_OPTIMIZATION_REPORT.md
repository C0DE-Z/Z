# Project Z — Performance Optimization Report

*Generated 2026-12-13 (local), machine: the user's laptop (details in B). All numbers below were measured in this session unless explicitly labelled otherwise. Raw data: `reports/bench/` (CSV/JSON).*

> **Session length disclosure.** This was **not** a 6–8 hour overnight run. Benchmarks span 01:32–02:45 local time on 2026-12-13 (about 1¼ h of measurement inside a ~2 h working session). The sustained tests are two full-length (21 min 57 s source) exports and 12 back-to-back 900-frame exports, not an overnight soak. Items not measured are marked **not measured**.

![Export throughput and CPU effect timings](performance_summary.png)

---

## A. Executive summary

**What changed (all built, all 9 test suites pass):**

1. **Found and fixed a frame-accuracy bug that affected every export and playback.** The decoded-frame cache matched requests within a fixed 45 ms — more than one frame at 30 fps — so sequential requests were served the *previous* frame and the decoder then skipped one. The baseline 900-frame export contained **429 duplicated frames** (source: 2) and as many dropped frames. The cache now matches on each frame's exact presentation interval. Regression test added. Consequence for benchmarking: the original baseline (82 fps) did roughly half the decode work, so it is reported next to a *frame-accurate* baseline-path measurement (79 fps, same encoder/settings) taken in the same session.
2. **Export pipeline** (`MediaExporter`): GPU RGB→YUV 4:2:0 conversion (2.7× less data over the pipe), NVENC encoder selection (Auto → NVENC when available, x264 fallback), **decode-ahead on the async worker during export** (98–99 % exact cache hits), **pipelined PBO readback** (frame N's GPU→CPU copy overlaps frame N+1), full-resolution decode forced during export (the preview's ½/¼ quality setting previously leaked into exports), and three concurrency bugs fixed in the async decoder (worker discarded its frame on every playhead update; `canUseAsyncFrameCache()` blocked behind a whole decode while holding the engine lock; cache not invalidated on quality change).
3. **CPU effects** (`cpueffects.cpp`): 16–20× (bitwise effects), 15× (bitwise at 50 % intensity), 6–7.5× (optical smear) with **byte-identical output** (hashes match the baseline; reference-implementation unit test added).
4. **Shader first-use hitch:** Qt program-binary disk cache for all shaders — median first-use 10.4 ms → 2.0 ms (warm cache), worst case 250 ms → 4.9 ms.

**Headline result (720p H.264 source, 900 frames, 3 runs each):**

| Path | Throughput | vs original baseline (82.0 fps) | vs frame-accurate baseline path (79.1 fps) |
|---|---|---|---|
| Shipping default (Auto → NVENC p5, YUV, prefetch + pipelined readback) | **421.6 fps** (417–427) | **5.14×** | **5.33×** |
| Same encoder as baseline (x264 medium CRF 18, YUV, prefetch + pipeline) | 101.9 fps (101–104) | 1.24× | 1.29× |

Full-length export (39,515 frames + audio) with the shipping path: **421.2 fps, 95.7 s for 21 min 57 s of footage (13.8× real-time)**, flat memory, A/V durations within one AAC frame.

**Targets:** export 10× **missed** (5.1–5.3×; limited by the H.264 encoder — FFmpeg alone reaches 393–522 fps doing decode + NVENC with the same settings, so ~820 fps is above what this encoder path can deliver). CPU effects 10× **reached for 6 of 8** benchmark configurations, **missed for optical smear** (5.9–7.5×). Shader effects 10× **missed / not meaningfully measurable** (per-effect GPU cost is below 0.1–0.2 ms; frame time is fixed overhead). Preview 5×, timeline latency 2×, project open 2×/3× **not measured**. Sustained operation: **no leak or slowdown observed** in the tests that were run.

---

## B. Hardware / software environment

| Item | Value |
|---|---|
| CPU | Intel Core i9-13900HX, 24 cores (8P + 16E) / 32 threads, AVX2 (no AVX-512) |
| GPU | NVIDIA GeForce RTX 4070 Laptop GPU, 8 GB, driver 621.40 (32.0.16.2140); Intel UHD (iGPU) present. OpenGL context verified on the NVIDIA GPU. |
| RAM | 32 GB DDR5-4800 |
| Storage | KIOXIA NVMe 1 TB (≈113 GB free at start) |
| OS | Windows 11 Pro build 26300, power plan "High performance", on AC power |
| Toolchain | MSYS2 MinGW64, GCC 15.2.0 (Rev8), CMake/Ninja, Release `-O3`, no `-march=native` (generic x86-64, `Z_NATIVE_CPU=OFF`) |
| Libraries | Qt 6.10.0, FFmpeg 8.0 (libav* + CLI; encoders h264_nvenc, h264_qsv, h264_amf, libx264) |
| Profiling tools | Custom harness `tests/bench/bench_export.cpp` (per-stage `QElapsedTimer`), `nvidia-smi`, Windows performance counters; FFmpeg `psnr`/`ssim` filters for quality. Nsight Systems / Tracy / RenderDoc were not installed. |
| Source tree | Baseline: commit `0bfb72e` + working-tree diff (sha256 prefix `BC094FD6557A`), recorded in `reports/bench/baseline_build.txt`. Optimized: same commit + this session's uncommitted changes. |

**Test footage** (read-only, verified unchanged after all tests — SHA-256 `1934FA1E…5B3` before and after): `C:\Users\melon\Videos\2026-11-06 16-42-25.mp4`, 1,015,993,694 bytes, H.264 High 1280×720 yuv420p 8-bit, BT.709 limited range, 30 fps CFR, 39,515 frames (1317.17 s), AAC-LC stereo 48 kHz. Standard segment: 900 frames starting at 60 s. Note: the file contains luma outside the nominal 16–235 range (Y min 0, max 254), which matters for quality numbers (see J).

---

## C. Baseline results (baseline build, before changes)

| Scenario | Result | Samples | File |
|---|---|---|---|
| Decode only (software, 8 threads, 720p) | 685 fps (1.46 ms/frame) | 3 × 900 frames | `baseline_pipeline.csv` |
| Export, x264 medium CRF 18, RGBA pipe, no audio | **82.0 fps** (79.6 / 82.7 / 83.7) — *output had 429/900 duplicated frames* | 3 × 900 | `baseline_pipeline.csv`, `frame_accuracy_summary.csv` |
| Export, same, with audio | 80.0 fps (78.6 / 81.4) | 2 × 900 | `baseline_pipeline.csv` |
| Export stage costs (no audio) | decode 1.7, upload 0.19, render+readback 6.4, flatten 0.5, pipe write 2.8 ms/frame | | |
| Render loop (pre-decoded frames, upload+render+RGBA readback) | 1.85 ms/frame | 600 | (session notes) |
| Shader effects (render + RGBA readback, per frame) | no effect 1.17 ms; most effects +0.05–0.6 ms; `raymarch_box` +1.45 ms; first use 8–38 ms typical, max 250 ms | 60 per effect, 91 effects | `baseline_effects.csv` |
| CPU effects (720p, per frame) | 6.6–9.2 ms each | 60 per effect | `baseline_cpufx.csv` |
| Encoder reference (FFmpeg CLI from lossless 900-frame reference) | x264 medium CRF 18: 71.8 fps; NVENC p5 CQ 19: 253.8 fps; quality in `encoder_quality.csv` | 1 each | `encoder_quality.csv` |

The synthetic "encode only" figure (238 fps for x264) used generated content and is **not** representative; it is kept only for completeness.

---

## D. Final results

| Metric | Baseline | Optimized | Speedup | Target | Status |
|---|---|---|---|---|---|
| Export throughput, 720p, 900 frames (fps, mean of 3) | 82.0 (original, frame-duplicating) / 79.1 (frame-accurate, same session) | **421.6** (shipping NVENC path) | **5.14× / 5.33×** | 10× | **Missed** — encoder-bound (K) |
| Export throughput, same encoder (x264 medium CRF 18) | 79.1 | 101.9 | 1.29× | 10× | Missed — x264 is the bottleneck |
| Full-length export (39,515 frames + audio) | not measured on baseline build | 421.2 fps, 95.7 s | — | — | Measured |
| Export frame accuracy (duplicated frames / 900) | 429 | 2 (same as source) | — | correct | **Fixed** |
| Preview frame-processing throughput | 1.85 ms/frame (render loop, proxy metric) | 1.60 ms/frame (p95 1.83) | 1.16× (proxy only) | 5× | **Not measured in the live preview**; proxy shows little change |
| Timeline interaction latency | — | — | — | 2× | **Not measured** |
| Cold / warm project open | — | — | — | 2× / 3× | **Not measured** |
| CPU effects (per effect, see E) | 6.6–9.2 ms | 0.39–1.35 ms | 5.9×–20.4× | 10× | 6 of 8 reached |
| Shader effects (frame time incl. readback) | 1.11–2.61 ms | 0.86–2.61 ms | ~1.0–1.7× (mostly clock/noise) | 10× | **Missed** (K) |
| Shader first-use compile hitch (median / total of 91) | 10.4 ms / 1362 ms | 2.0 ms / 198 ms (warm cache); 4.6 ms / 436 ms (cold) | 5.2× / 6.9× | — | Improved |
| Decode cache hit rate during export | 0 % (no prefetch) | 98.1–98.9 % (900 frames), 100.0 % (full length) | — | ≥ 90 % | **Reached** |
| Sustained operation | — | 12 repeated exports: no slowdown (first 3: 241.8 fps, last 3: 237.4 fps); full-length: private memory 603–622 MB, no upward trend over 39,515 frames | — | no leaks / slowdown | **Reached for the tests run** |

Conditions: Release build, AC power, other applications idle (VS Code, Vector open). Run-to-run variation on this laptop is significant (x264 baseline path measured 63–69 fps in an earlier block and 77–81 fps in the final block, likely thermal/boost state). Ratios above use numbers from the same block.

**Stage breakdown, final block (ms/frame, mean of 3):**

| Config | fps | decode (main thread) | render + readback | pipe write/wait | exact cache hits |
|---|---|---|---|---|---|
| x264 RGBA (baseline path) | 79.1 | 2.45 | 6.97 | 1.99 | — |
| x264 YUV | 92.7 | 2.57 | 5.93 | 1.50 | — |
| x264 YUV + prefetch + pipeline | 101.9 | 0.04 | 3.29 | 5.61 (encoder back-pressure) | 98.5 % |
| NVENC RGBA | 171.1 | 1.82 | 1.95 | 1.52 | — |
| NVENC YUV | 241.3 | 1.75 | 1.43 | 0.75 | — |
| **NVENC YUV + prefetch + pipeline** | **421.6** | **0.05** | **1.28** | **0.93** | **98.3 %** |

Output of the serial NVENC YUV, prefetch, and prefetch + pipeline variants is **bit-identical** (decoded-stream MD5 `b8b4ce24…` for all three).

---

## E. Individual effect results

### CPU effects (720p, 1280×720 RGB, 60 iterations × 5 runs; median of run medians)

| Effect | Baseline ms | Optimized ms (range over 5 runs) | Speedup | Output |
|---|---|---|---|---|
| cpu_and | 8.14 | 0.40 (0.34–0.42) | **20.4×** | identical (`e6626261e02b259c`) |
| cpu_nand | 7.25 | 0.42 (0.35–0.43) | **17.1×** | identical (`da004ef793ac9640`) |
| cpu_or | 6.57 | 0.41 (0.36–0.43) | **15.9×** | identical (`5bd20ebadff5b300`) |
| cpu_xnor | 6.95 | 0.41 (0.40–0.45) | **17.1×** | identical (`1b913ead5e39eed7`) |
| cpu_xor | 8.27 | 0.42 (0.38–0.44) | **19.9×** | identical (`cf8334eb7a48978b`) |
| cpu_xor_half | 7.24 | 0.49 (0.48–0.51) | **14.7×** | identical (`77c1ddc74ffc4266`) |
| optical_smear | 9.24 | 1.24 (0.78–1.44) | **7.5×** | identical (`778e42aa65ea9700`) |
| optical_smear_full | 7.92 | 1.35 (1.09–1.44) | **5.9×** | identical (`16006929d9ede7d6`) |

Remaining bottleneck: optical smear keeps per-pixel double-precision arithmetic (required for byte-identical output); single-thread cost ≈ 4.4 ms, and scaling across pooled threads on this hybrid CPU is limited (≈7× at 16 threads, with high variance from thread wake-up/P-vs-E-core scheduling). `cpu_xor_half` (intensity 0.5) uses a verified fixed-point fast path; other fractional intensities fall back to a 64 KB lookup table (≈1.0 ms, ≈7×).

### Shader (GLSL plugin) effects — all 91 non-transition plugins

Method: render the same decoded 720p frame through the effect and read back RGBA (`renderExportFrame`), 60 timed iterations after 5 warm-ups; "first use" is the first render including compile/link. Columns "increment" are relative to the no-effect row; in the optimized run the no-effect row (0.86 ms vs. 1.04 ms median for effects) was measured first while GPU clocks were still ramping, so small negative increments are measurement artefacts. **Shader code was not modified**, so steady-state differences are not attributable to code changes; the first-use columns are (program-binary cache).

| Effect | Base frame ms | Opt frame ms | Base increment | Opt increment | Base first use ms | Opt first use (cold cache) ms | Opt first use (warm cache) ms |
|---|---|---|---|---|---|---|---|
| anaglyph_3d | 1.194 | 1.057 | +0.036 | +0.020 | 38.1 | 5.1 | 2.3 |
| analog_bleed | 1.263 | 1.066 | +0.105 | +0.029 | 9.6 | 5.2 | 2.4 |
| analog_reception | 1.266 | 1.104 | +0.108 | +0.067 | 32.3 | 5.6 | 2.8 |
| ascii_art | 1.266 | 1.091 | +0.108 | +0.055 | 34.5 | 5.6 | 2.6 |
| bad_signal | 1.266 | 1.101 | +0.108 | +0.064 | 10.9 | 4.7 | 2.3 |
| barrel_roll | 1.227 | 1.050 | +0.069 | +0.014 | 11.5 | 4.9 | 2.5 |
| beat_flash | 1.256 | 1.053 | +0.098 | +0.016 | 12.3 | 5.1 | 2.2 |
| bent | 1.237 | 1.173 | +0.079 | +0.136 | 8.0 | 4.9 | 2.1 |
| bit_rotate | 1.212 | 1.102 | +0.054 | +0.065 | 8.4 | 5.4 | 2.3 |
| block_smear | 1.219 | 1.064 | +0.062 | +0.027 | 10.4 | 4.5 | 2.4 |
| bloom_glitch | 1.277 | 1.073 | +0.119 | +0.036 | 10.6 | 5.3 | 2.3 |
| buffer_underrun | 1.226 | 0.986 | +0.068 | -0.051 | 11.6 | 4.5 | 2.4 |
| chroma_420 | 1.206 | 1.014 | +0.048 | -0.023 | 8.9 | 4.3 | 2.1 |
| chromatic_aberration | 1.228 | 0.986 | +0.070 | -0.051 | 10.0 | 4.0 | 2.2 |
| color_cycle | 1.223 | 0.981 | +0.065 | -0.056 | 12.6 | 4.3 | 2.0 |
| cpu_and | 1.196 | 0.978 | +0.038 | -0.059 | 9.3 | 5.1 | 2.4 |
| cpu_nand | 1.235 | 0.950 | +0.077 | -0.087 | 9.1 | 4.5 | 2.3 |
| cpu_or | 1.164 | 0.911 | +0.006 | -0.126 | 9.3 | 4.5 | 2.1 |
| cpu_xnor | 1.192 | 0.937 | +0.034 | -0.100 | 8.7 | 4.5 | 1.7 |
| cpu_xor | 1.210 | 0.915 | +0.052 | -0.122 | 8.8 | 4.7 | 1.7 |
| crt | 1.411 | 0.920 | +0.254 | -0.117 | 11.5 | 4.3 | 2.0 |
| cyberpunk_neon | 1.361 | 0.904 | +0.203 | -0.133 | 19.2 | 4.0 | 1.9 |
| datamosh | 1.220 | 0.919 | +0.062 | -0.117 | 7.9 | 5.4 | 3.1 |
| digital_noise | 1.367 | 0.991 | +0.209 | -0.045 | 9.0 | 4.4 | 1.7 |
| dither_boy_still | 1.464 | 1.026 | +0.306 | -0.010 | 17.4 | 4.4 | 2.2 |
| edge_glow | 1.438 | 1.075 | +0.280 | +0.039 | 12.0 | 4.3 | 2.3 |
| feedback_trail | 1.343 | 0.939 | +0.186 | -0.098 | 7.7 | 4.3 | 2.4 |
| feedback_xor | 1.309 | 0.899 | +0.151 | -0.138 | 9.2 | 4.5 | 1.9 |
| fisheye | 1.323 | 0.922 | +0.165 | -0.115 | 14.2 | 4.2 | 2.1 |
| fpv_analog_feed | 1.366 | 0.924 | +0.208 | -0.112 | 22.0 | 4.8 | 2.2 |
| fpv_osd | 1.448 | 0.970 | +0.290 | -0.067 | 249.9 | 7.3 | 4.9 |
| frame_ghost | 1.432 | 0.920 | +0.274 | -0.116 | 12.6 | 4.4 | 2.8 |
| glitch_blocks | 1.453 | 0.889 | +0.295 | -0.148 | 10.7 | 4.3 | 2.0 |
| halftone | 1.352 | 0.903 | +0.194 | -0.133 | 11.1 | 4.4 | 1.8 |
| hex_grid | 1.373 | 0.910 | +0.215 | -0.127 | 8.5 | 4.2 | 1.8 |
| interlace | 1.315 | 0.896 | +0.157 | -0.141 | 9.2 | 4.4 | 2.2 |
| jpeg_soup | 1.350 | 0.893 | +0.192 | -0.144 | 11.4 | 4.5 | 1.9 |
| kaleidoscope | 1.342 | 0.876 | +0.184 | -0.161 | 16.5 | 5.0 | 2.0 |
| macroblock | 1.318 | 0.922 | +0.160 | -0.115 | 10.9 | 4.5 | 1.7 |
| melt_clock | 1.381 | 1.090 | +0.223 | +0.053 | 8.1 | 4.5 | 2.4 |
| milkdrop | 1.431 | 0.947 | +0.273 | -0.090 | 8.5 | 4.7 | 2.1 |
| mirror_flip | 1.341 | 0.966 | +0.183 | -0.071 | 9.3 | 4.5 | 1.9 |
| noise_displace | 1.399 | 1.020 | +0.241 | -0.017 | 15.5 | 4.8 | 1.9 |
| ntsc_composite | 1.426 | 0.919 | +0.268 | -0.118 | 22.5 | 4.5 | 2.3 |
| object_mask | 1.360 | 0.908 | +0.202 | -0.129 | 9.0 | 4.5 | 1.9 |
| optical_smear | 1.356 | 0.904 | +0.198 | -0.133 | 5.2 | 5.0 | 1.8 |
| pixel_sort | 1.587 | 1.021 | +0.429 | -0.016 | 8.7 | 4.5 | 2.6 |
| pixel_sorter | 1.411 | 0.947 | +0.253 | -0.089 | 9.9 | 4.6 | 2.1 |
| pixelation | 1.308 | 1.008 | +0.150 | -0.029 | 8.4 | 4.9 | 2.0 |
| posterize | 1.181 | 0.986 | +0.023 | -0.050 | 7.8 | 4.8 | 2.2 |
| pulse_zoom | 1.224 | 0.955 | +0.066 | -0.082 | 9.0 | 6.3 | 2.3 |
| raymarch_box | 2.610 | 2.607 | +1.452 | +1.570 | 29.9 | 6.5 | 3.8 |
| rf_interference | 1.151 | 0.983 | -0.007 | -0.053 | 20.1 | 5.2 | 2.2 |
| rgb_split | 1.113 | 0.999 | -0.045 | -0.038 | 7.1 | 4.7 | 2.2 |
| ribbon_melt | 1.183 | 0.955 | +0.026 | -0.082 | 8.4 | 4.4 | 2.1 |
| rockband1_venue_lights | 1.189 | 0.897 | +0.032 | -0.140 | 10.5 | 5.0 | 1.9 |
| rockband2_multiplier_streak | 1.224 | 0.925 | +0.067 | -0.112 | 9.6 | 5.0 | 1.8 |
| rockband3_keys_harmonies | 1.573 | 0.922 | +0.415 | -0.115 | 10.7 | 4.7 | 1.9 |
| rockband_acid_wash | 1.201 | 0.924 | +0.043 | -0.113 | 12.7 | 4.5 | 1.8 |
| rockband_bw_ink | 1.164 | 0.931 | +0.006 | -0.106 | 9.1 | 4.6 | 1.8 |
| rockband_duotone | 1.257 | 0.955 | +0.099 | -0.082 | 10.4 | 5.2 | 3.4 |
| rockband_fail_screen | 1.351 | 0.902 | +0.194 | -0.135 | 10.2 | 6.5 | 1.8 |
| rockband_highway | 1.148 | 0.945 | -0.010 | -0.092 | 14.2 | 5.1 | 1.8 |
| rockband_overdrive | 1.207 | 0.886 | +0.049 | -0.151 | 12.0 | 4.6 | 2.0 |
| rockband_pop_art | 1.194 | 0.897 | +0.036 | -0.139 | 10.8 | 3.4 | 1.9 |
| rockband_sepia_film | 1.254 | 0.903 | +0.096 | -0.134 | 12.1 | 4.6 | 1.8 |
| rockband_solo_button_masher | 1.141 | 0.931 | -0.016 | -0.106 | 10.2 | 5.6 | 1.9 |
| rolling_shutter | 1.151 | 0.921 | -0.006 | -0.116 | 8.1 | 6.1 | 1.9 |
| scanline_tear | 1.189 | 1.008 | +0.031 | -0.028 | 8.7 | 4.7 | 4.7 |
| security_cam | 1.132 | 1.009 | -0.026 | -0.028 | 9.5 | 3.5 | 2.1 |
| signal_loss | 1.152 | 1.042 | -0.005 | +0.006 | 25.2 | 4.6 | 2.4 |
| signal_scramble | 1.127 | 1.002 | -0.030 | -0.035 | 9.4 | 4.9 | 2.4 |
| slice_shuffle | 1.168 | 0.927 | +0.011 | -0.110 | 9.1 | 4.6 | 2.1 |
| solarize | 1.164 | 0.902 | +0.006 | -0.134 | 9.5 | 5.5 | 1.8 |
| spectrum_bars | 1.202 | 0.938 | +0.044 | -0.099 | 10.1 | 5.0 | 1.8 |
| spin_tunnel | 1.299 | 0.949 | +0.141 | -0.087 | 18.4 | 4.6 | 2.0 |
| strobe | 1.163 | 0.950 | +0.005 | -0.087 | 9.0 | 4.9 | 1.9 |
| tape_dropout | 1.226 | 0.910 | +0.068 | -0.127 | 24.3 | 4.9 | 2.3 |
| temporal_echo | 1.245 | 0.922 | +0.087 | -0.114 | 6.7 | 4.4 | 1.8 |
| thermal_vision | 1.334 | 0.906 | +0.176 | -0.131 | 10.1 | 4.9 | 1.8 |
| tunnel_warp | 1.360 | 0.900 | +0.202 | -0.137 | 12.1 | 4.6 | 1.8 |
| tutorial_color_wobble | 1.382 | 0.894 | +0.224 | -0.143 | 8.9 | 4.4 | 1.8 |
| uv_scramble | 1.408 | 0.893 | +0.250 | -0.143 | 9.6 | 4.5 | 1.8 |
| vertigo | 1.394 | 0.949 | +0.236 | -0.088 | 18.3 | 4.6 | 1.9 |
| vhs | 1.376 | 0.979 | +0.218 | -0.058 | 10.4 | 6.6 | 1.9 |
| voltage_drop | 1.498 | 0.936 | +0.340 | -0.101 | 13.8 | 4.6 | 1.9 |
| watch_dogs_2_still | 1.367 | 0.965 | +0.209 | -0.072 | 14.8 | 4.8 | 2.0 |
| wave_rider | 1.371 | 0.872 | +0.213 | -0.165 | 13.2 | 4.9 | 1.9 |
| xbox360_blades | 1.348 | 0.879 | +0.190 | -0.157 | 12.3 | 4.9 | 1.8 |
| xbox360_ring_of_death | 1.346 | 0.879 | +0.188 | -0.158 | 17.6 | 4.6 | 2.0 |
| xor_gate | 1.334 | 0.859 | +0.176 | -0.178 | 7.0 | 3.8 | 1.7 |

Conclusion: per-effect GPU work is ≤ 0.2 ms at 720p for 90 of 91 effects (`raymarch_box` ≈ 1.5 ms); the measured frame time is dominated by fixed upload/FBO/readback overhead, so a 10× per-effect gain cannot be demonstrated with this method and was not pursued by rewriting shaders (that would risk changing their look). GPU timer queries per pass would be the right next measurement.

---

## F. Hardware utilization

| Resource | Before | After | Comment |
|---|---|---|---|
| CPU cores | Decode (8 FFmpeg threads), single-threaded CPU effects, x264 using all cores | Decode on async worker overlapping render; CPU effects on Qt global pool (up to 8–16 threads); x264 still CPU-bound when selected | ≈24 % total CPU during the NVENC export — CPU is no longer the bottleneck |
| SIMD | Not used explicitly; generic x86-64 build | Bitwise effects' hot loops made alias-free so the compiler can vectorise them (inferred from a 12× single-thread speed-up in a micro-benchmark; generated code not inspected) | AVX2 runtime dispatch not added (MinGW stack-alignment risk with 256-bit spills; see L) |
| GPU 3D | Compositing, effects, mask passes | + RGB→I420 conversion shader; asynchronous PBO readback | Low utilisation; not the limit |
| NVENC (hardware encoder) | Unused (x264 only) | Used by default when present (p5, `-tune hq`, VBR CQ = CRF + 1) | Now the dominant stage; FFmpeg alone reaches 393–522 fps |
| NVDEC / D3D11VA decode | Off by default (software was faster in earlier measurements) | unchanged; opt-in `Z_DECODE_HW=1` | Software decode at 685 fps is not the limit once it overlaps rendering |
| RAM | Frame cache ≤ 96 frames / 512 MB | unchanged limits; worker look-ahead capped to half the cache so large (4K) frames don't thrash | Export process: ~605–620 MB private, flat |
| VRAM | not instrumented | not instrumented | — |
| SSD | Output ≈ 9.4 MB/s at 421 fps | — | far below NVMe limits |
| Pipe to FFmpeg | 3.7 MB/frame RGBA | 1.38 MB/frame I420 | 0.93 ms/frame including back-pressure |

Underused but not helpful for the current bottleneck: the Intel iGPU (QSV encoder present in FFmpeg — could run a second encode in parallel, but that changes the codec implementation and quality, so it was not benchmarked as equivalent).

---

## G. Code changes

| Area / files | Change | Why |
|---|---|---|
| `src/engine/videoengine.{h,cpp}` | Cache lookups match the frame's presentation interval `[pts, pts + 1/fps)` instead of ±45 ms (`cacheEntryCovers`) | Fixed duplicated/dropped frames in export and playback |
| same | Async worker keeps its decoded frame on ordinary playhead updates (discards only on seek/clip change/stop); look-ahead capped to half the cache | Worker could never get ahead of a fast consumer (export, slow 4K decodes) |
| same | `setPlaybackQuality` clears the cache; `playbackQuality()`; export-prefetch flag | Stale lower-resolution frames; export decode-ahead |
| `src/engine/videodecoder.{h,cpp}` | `canUseAsyncFrameCache()` reads an atomic instead of taking the decode mutex | Main thread blocked behind a whole decode while holding the engine lock |
| `src/ui/mainwindow.cpp` | During export, timeline renders take exact cache hits from the worker (no nearest-frame fallback), else decode synchronously | Overlap decode with render/encode |
| `src/media/mediaexporter.{h,cpp}` | Encoder choice (Auto/NVENC/x264), GPU YUV path, pipelined readback with ordered flush, forced full-resolution decode during export (RAII guard), unified cleanup, accurate tooltip | Throughput + correctness |
| `src/media/exportencoder.{h,cpp}` (new) | FFmpeg argument builder, NVENC probe, CQ mapping | Shared by app and benchmark |
| `src/engine/glwidget.{h,cpp}` | `renderExportFrameYuv420` (GPU I420), `renderExportFrameYuv420Pipelined` / `finish…` / `reset…` (double PBO readback), all shaders via Qt program-binary cache | Export speed; first-use hitch |
| `src/engine/shaders.{h,cpp}`, `src/engine/compositing.h` | YUV conversion shader; CPU reference `rgbaToI420` | GPU path + verified fallback |
| `src/engine/cpueffects.cpp` | Threaded, alias-free loops; exact 256×256 mix tables; verified fixed-point path; tabulated smear alpha | 6–20× with identical output |
| `src/core/parallel.h` (new) | Shared `Parallel::forRanges` (Qt pool, dynamic grain hand-out) used by feathering and CPU effects | Load balance on P/E cores |
| `tests/unit/test_cpueffects.cpp` (new), `tests/unit/test_render_masks.cpp` | Byte-exact CPU-effect reference test; sequential frame selection at 30/60 fps; GPU-vs-CPU I420; pipelined-vs-synchronous readback | Regression protection |
| `tests/bench/bench_export.cpp`, `run_export_bench.py`, `monitor_process.ps1` (new) | Benchmark harness, interleaved runner, memory monitor | Reproducibility |

---

## H. Plugin architecture

**Current system (inspected):** plugins are GLSL 3.3 fragment shaders (`plugins/*.frag`, 98 loaded on this machine) described by comment annotations — `// @name`, `// @category`, `// @desc`, `// @param <uniform> <label> <min> <max> <default> [bool]`. `PluginManager::scanPluginsDir` parses them (≈22–29 ms for 98 files, measured); `GLWidget` compiles each on first use and binds parameters as uniforms.

**Changes made this session:** shader programs now go through Qt's program-binary disk cache, cutting first-use stalls from a 10.4 ms median (max 250 ms) to 2.0 ms (max 4.9 ms) on later runs. Compile errors are still reported (at link time) and a rejected cached binary falls back to compiling from source.

**Sandbox model (as is):** GLSL plugins have no file, network or process access — they can only read the textures and uniforms the host binds and write a colour — so they are effectively sandboxed by construction. Their remaining risk is GPU time: an expensive or endless loop can stall the frame or trigger a Windows TDR driver reset. CPU effects are built-in native code (trusted).

**Not implemented (proposal only):** a versioned manifest (`plugin.json`: id, version, author, API version, category, parameters, permissions), per-plugin GPU-time budget measured with timer queries (disable or warn above budget), and a WebAssembly runtime (e.g. Wasmtime) for CPU plugins with capability-based permissions (frame buffers only; no filesystem/network by default). Native C++ plugins would have to be labelled trusted. None of these were built or measured; per-plugin overhead and the developer workflow for them remain open.

---

## I. Competitor comparison

| Application | Status |
|---|---|
| Adobe Premiere Pro | **Unavailable** — not installed (only Acrobat DC under `C:\Program Files\Adobe`) |
| DaVinci Resolve | **Unavailable** — not installed |
| Shotcut | **Unavailable** — not installed |
| Kdenlive | **Unavailable** — not installed |
| FFmpeg 8.0 CLI (reference, not an editor) | **Measured:** same 900-frame segment, software decode (8 threads) → `h264_nvenc` p5 `-tune hq` VBR CQ 19 (Z's export settings): **393.2 / 422.8 / 521.7 fps** (wall time including process start, 3 runs, `ffmpeg_cli_reference.csv`). A CUDA-decode variant failed in this FFmpeg build ("Function not implemented") and is marked unavailable. |

Interpretation: Z's full editing pipeline (decode → GPU compositing → YUV conversion → readback → pipe → NVENC) at 421.6 fps is within the range of a bare FFmpeg transcode with the same encoder settings on this machine. No editor-to-editor comparison could be made, and no published competitor numbers are cited.

---

## J. Correctness and regression testing

- **Unit/integration tests:** 9/9 suites pass (`ctest --test-dir build-agent`): Keyframe, MediaImporter, AppState, Project, Detector, MaskGenerator, MaskPath, **CpuEffects (new)**, RenderMasks (GPU; now also covers sequential frame selection at 30/60 fps, GPU-vs-CPU I420 within 1 code value, and pipelined vs synchronous readback byte equality). The frame-selection test was confirmed to **fail** with the old 45 ms tolerance and pass with the fix.
- **CPU effects:** output hashes identical to the baseline for all 8 benchmark configurations; the new unit test compares against the original implementations byte for byte (4 frame sizes × several strength/intensity/mask values, including the table and fixed-point paths).
- **Export quality** (900 frames, aligned by frame index; `export_quality.csv`):

| Output | Size | PSNR / SSIM vs source | PSNR / SSIM vs 8-bit RGB round trip of source |
|---|---|---|---|
| Baseline build export (x264, duplicated frames) | 24.3 MB | 26.57 dB / 0.890 | 26.89 dB / 0.893 |
| Frame-accurate x264 RGBA | 29.7 MB | 36.92 dB / 0.9833 | 44.47 dB / 0.9861 |
| x264 YUV + prefetch + pipeline | 29.9 MB | 36.87 dB / 0.9833 | 44.40 dB / 0.9859 |
| **NVENC YUV + prefetch + pipeline (shipping)** | 34.3 MB (+15 %) | 37.08 dB / 0.9841 | 45.27 dB / 0.9865 |

  The ≈37 dB ceiling against the raw source comes from the 8-bit RGB pipeline itself: the source has super-black/super-white luma that RGB clips, and an FFmpeg-only YUV→RGB→YUV round trip scores 37.7 dB / 0.9959. NVENC output is equal to or better than x264 on both metrics, with files about 15 % larger.
- **Frame order/count:** 900/900 frames; duplicated consecutive pairs 2 (same as source); 4 low-PSNR frames (631–634) align best at offset 0, i.e. they are content, not misalignment. Full-length exports: 39,515 video packets, video 1317.17 s vs audio 1317.12 s.
- **Sustained:** full-length export (pre-prefetch build) 242 fps, memory flat at 573–579 MB; full-length export (final build) 421 fps, 603–622 MB with no upward trend; 12 back-to-back exports, no progressive slowdown. Source footage hash unchanged.
- **Not tested:** interactive GUI export through the dialog (the harness reproduces its code path but not the dialog itself), cancellation mid-pipeline in the GUI, multi-clip/transition timelines under prefetch, playback smoothness in the live preview, project save/load under load, macOS/Linux builds of these changes.
- **Known limitation (pre-existing):** the decoder converts with the BT.601 matrix while the source is BT.709. Exports are self-consistent (BT.601 both directions), but preview colours are slightly off and the output is untagged.

---

## K. Unreached targets

| Target | Measured | Limiting factor (evidence) | Type | What would help |
|---|---|---|---|---|
| Export 10× (≈820 fps) | 421.6 fps (5.1–5.3×) | Encoder side. Z's own stages now add up to ≈2.3 ms/frame; FFmpeg doing nothing but decode + NVENC p5 with identical settings reaches 393–522 fps on the same segment. NVENC p5 at matched quality cannot absorb 820 fps of 720p on this GPU. | Hardware / encoder | Faster presets (p1–p3) or a lower-complexity tune would need their own quality-vs-speed benchmark; splitting the timeline into segments encoded in parallel (NVENC session limits apply) and joining them; a direct libavcodec encoder instead of the pipe (saves ≈0.9 ms/frame but not the encoder limit). Next realistic target: ≈450–500 fps. |
| Export 10× with x264 | 101.9 fps (1.29×) | Z waits on encoder back-pressure (5.6 ms/frame in the pipe write), so x264 medium is the limiting stage; CPU saturation by x264 was not separately profiled. | Algorithmic (encoder) | Only a faster x264 preset (quality changes) or a hardware encoder. |
| Each shader effect 10× | ≈1× | Per-effect GPU cost ≤ 0.2 ms; frame time is fixed overhead (upload/FBO/readback). | Measurement / architecture | GPU timer queries per pass; batching multiple effects into one pass; then optimise individual heavy shaders (`raymarch_box`) with visual A/B checks. |
| Optical smear 10× | 5.9–7.5× | Exactness requires double-precision math (≈4.4 ms single thread); thread scaling ≈7× with high variance on a hybrid CPU. | Algorithmic + scheduling | Hand-vectorised SSE2/AVX2 path with runtime dispatch (verified byte-exact), or a GPU port accepting tolerance-based validation. |
| Preview 5×, timeline latency 2×, project open 2×/3× | Not measured | Time; GUI interaction needs an automation harness. | Time | Add a scripted GUI benchmark (QTest + timed scrub/play/open) and measure first. The async-worker and frame-accuracy fixes should help playback, but this is not measured. |

---

## L. Remaining work (by expected impact ÷ effort)

1. **Measure preview, scrubbing and project open** with a scripted GUI harness. These are unknowns now, so measuring them first is the most valuable next step.
2. **Decode straight to YUV textures** (upload Y/U/V planes, convert in the shader with the correct BT.709 matrix). This removes `sws_scale` RGB conversion (~1 ms of the 1.8 ms decode), fixes the colour-matrix issue and halves upload bandwidth.
3. **Encoder in-process via libavcodec** (no pipe; feed NVENC with mapped frames). Saves ≈0.9 ms/frame and enables GPU-resident frames later.
4. **Cache copies:** `VideoEngine::getFrame` copies each decoded frame into the cache (2.7 MB at 720p, 25 MB at 4K). Shared pointers end to end would remove the copy and save memory.
5. **Optical smear SIMD path** with runtime dispatch and the existing byte-exact test.
6. **Plugin manifest + GPU-time budget** (H), then optionally a WASM CPU-plugin runtime.
7. **CI:** run `test_cpueffects` and the frame-selection test on macOS/Linux (the render test needs an FFmpeg CLI on PATH; it skips otherwise).

---

## M. Reproduction instructions

Prerequisites: MSYS2 MinGW64 toolchain at `C:\msys64\mingw64` with Qt 6, FFmpeg, OpenCV, PortAudio (as in `deploy.bat`).

```powershell
$env:PATH = "C:\msys64\mingw64\bin;C:\msys64\usr\bin;" + $env:PATH
cmake -B build-agent -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-agent -j 8
ctest --test-dir build-agent                      # 9 suites

$env:QT_PLUGIN_PATH = "C:\msys64\mingw64\share\qt6\plugins"
$video = "C:\Users\melon\Videos\2026-11-06 16-42-25.mp4"

# Export matrix (interleaved configs, appends one CSV row per run)
C:\msys64\mingw64\bin\python.exe tests/bench/run_export_bench.py $video reports/bench/my_run.csv 3

# Single runs: export <video> <frames> <startSec> <outDir> [audio] [enc=nvenc|x264] [input=yuv|rgba] [prefetch] [pipeline]
build-agent\tests\bench_export.exe export $video 900 60 build-agent\bench_out enc=nvenc input=yuv prefetch pipeline
build-agent\tests\bench_export.exe cpufx $video          # CPU effects: ms + output hash
build-agent\tests\bench_export.exe effects $video plugins # shader effects + plugin scan + first-use
build-agent\tests\bench_export.exe decode $video 900 60

# Memory during a long run (start before the export)
powershell -File tests/bench/monitor_process.ps1 reports/bench/mem.csv 3
```

Quality check (aligning by frame index, so timestamp jitter cannot shift the pairing):

```powershell
ffmpeg -ss 60 -i $video -frames:v 900 -c:v ffv1 ref.mkv
ffmpeg -i ref.mkv -i export.mp4 -filter_complex "[0:v]settb=1/30,setpts=N,format=yuv420p[a];[1:v]settb=1/30,setpts=N,format=yuv420p[b];[a][b]ssim" -f null -
```

To compare a future build, run `run_export_bench.py` on both builds back-to-back on AC power. Compare only rows with the same `config`, and check the CPU-effect hashes against `baseline_cpufx.csv`.

**Artifacts:** `reports/bench/baseline_*.csv` (before), `final_pipeline.csv` (final export matrix), `optimized_pipeline.csv` (intermediate, after the frame-accuracy fix, before prefetch/pipelining), `sustained_*.csv`, `cpufx_comparison.csv`, `optimized_cpufx.csv`, `effects_comparison.csv`, `optimized_effects_{cold,warm}_cache.csv`, `export_quality.csv`, `encoder_quality.csv`, `frame_accuracy_*.csv`, `ffmpeg_cli_reference.csv`, `summary.json`.
