# Performance report

Baseline is commit `a2532af` built from a clean copy of the tree. "New" is the working tree after this pass.
Both are Release builds made with the same toolchain on the same machine, run back to back.

## Hardware

| | |
|---|---|
| CPU | Intel Core i9-13900HX, 24 cores (8P + 16E), 32 threads |
| GPU | NVIDIA GeForce RTX 4070 Laptop, 8 GB, driver 621.47, plus Intel UHD Graphics |
| RAM | 32 GB |
| Storage | KIOXIA BG6 1 TB NVMe SSD |
| OS | Windows 11 Pro, build 26300 |
| Toolchain | MSYS2 MINGW64, GCC 15.2, Qt 6.10.0, FFmpeg 8.0, CMake 4.1.2, Ninja |

## Test configuration

- Media comes from `tests/bench/make_bench_media.py`: synthetic H.264 at 720p30, 1080p30 and 2160p30,
  and HEVC Main10 at 2160p30. The 2160p clips are short (15 s and 8 s).
- `tests/bench/run_benchmarks.py` runs the two builds interleaved (baseline, new, baseline, new ...), three
  times per case, startup five times. The tables show medians.
- CPU seconds come from a Windows job object, so they include the `ffmpeg` encoder process.
  Memory is the peak private bytes of the benchmark process alone.
- GPU load and VRAM are `nvidia-smi` samples every 0.5 s. They cover the whole GPU, including the desktop and
  every other program, so only differences between the two columns mean anything.
- Exports use the settings the editor ships with: YUV readback, decode ahead, pipelined readback.
  NVENC is `h264_nvenc`, x264 is `libx264`.
- Every x264 export of the two builds was compared by the MD5 of its video stream.
- The full run was taken before the last two engine changes (joining the engine threads before exit, and
  opening the first sources of a project ahead of time). Decode, NVENC export, startup and the 100 source
  project were then run again on the final build. The project table shows that second run; its decode and
  NVENC medians are within 5% of the tables below.

Rerun it with:

```sh
python tests/bench/make_bench_media.py <media dir>
python tests/bench/run_benchmarks.py --media <media dir> --out <out dir> --build baseline=<build dir> --build new=<build dir>
<build dir>/tests/editor_bench <media dir> <out dir> playback seek scrub timeline
python tests/editor/analyze_editor_bench.py <out dir>
```

## Results

### Decoding, frames per second

Sequential decode to the RGBA frames the renderer uploads, full resolution:

| clip | baseline fps | new fps | change |
|---|---:|---:|---:|
| 720p30 | 269 | 508 | 1.89× |
| 1080p30 | 138 | 266 | 1.92× |
| 2160p30 | 47.9 | 115 | 2.40× |
| 2160p30 hevc10 | 16.0 | 80.3 | 5.01× |

The half resolution preview (decode plus a scaling conversion):

| clip | baseline fps | new fps | change |
|---|---:|---:|---:|
| 720p30 | 211 | 456 | 2.16× |
| 1080p30 | 89.9 | 250 | 2.78× |
| 2160p30 | 22.8 | 97.6 | 4.28× |
| 2160p30 hevc10 | 32.0 | 89.8 | 2.81× |

### Export, frames per second

NVENC, the path that was limited by the editor and not by the encoder:

| clip | baseline fps | new fps | change |
|---|---:|---:|---:|
| 720p30 | 256 | 403 | 1.57× |
| 1080p30 | 163 | 248 | 1.53× |
| 2160p30 | 59.1 | 73.8 | 1.25× |
| 2160p30 hevc10 | 33.2 | 60.3 | 1.82× |

The same pipeline with the encoder taken out (frames piped to an `ffmpeg` that discards them):

| clip | baseline fps | new fps | change |
|---|---:|---:|---:|
| 720p30 | 286 | 514 | 1.80× |
| 1080p30 | 175 | 278 | 1.59× |
| 2160p30 | 63.5 | 92.6 | 1.46× |
| 2160p30 hevc10 | 35.8 | 67.5 | 1.89× |

libx264. The encoder is the limit here, so the faster pipeline changes little:

| clip | baseline fps | new fps | change |
|---|---:|---:|---:|
| 720p30 | 88.0 | 89.3 | 1.01× |
| 1080p30 | 53.4 | 53.4 | 1.00× |
| 2160p30 | 16.3 | 16.6 | 1.02× |
| 2160p30 hevc10 | 12.8 | 14.1 | 1.10× |

libx264 through the RGBA readback path (exports with transparency or a painted overlay):

| clip | baseline fps | new fps | change |
|---|---:|---:|---:|
| 720p30 | 85.0 | 85.7 | 1.01× |
| 1080p30 | 46.0 | 47.0 | 1.02× |
| 2160p30 | 13.8 | 13.9 | 1.01× |
| 2160p30 hevc10 | 11.5 | 12.2 | 1.05× |

libx264 with Gaussian Blur and Film Grain on the clip:

| clip | baseline fps | new fps | change |
|---|---:|---:|---:|
| 720p30 | 64.4 | 65.1 | 1.01× |
| 1080p30 | 36.5 | 36.5 | 1.00× |
| 2160p30 | 10.8 | 10.9 | 1.01× |
| 2160p30 hevc10 | 9.7 | 10.1 | 1.04× |

Share of export frames that were already decoded by the decode-ahead thread when the export asked for them:

| clip | baseline | new |
|---|---:|---:|
| 720p30 | 49% | 100% |
| 1080p30 | 90% | 100% |
| 2160p30 | 94% | 100% |
| 2160p30 hevc10 | 38% | 100% |

All nine x264 exports are bit identical between the two builds.

### CPU, memory and GPU

NVENC export (baseline → new):

| clip | cpu seconds | peak private MB | GPU util % (avg) | VRAM peak MB (whole GPU) |
|---|---:|---:|---:|---:|
| 720p30 | 29.7 → 22.5 | 578 → 646 | 10 → 13 | 2149 → 2149 |
| 1080p30 | 41.9 → 35.4 | 993 → 1115 | 16 → 17 | 2232 → 2232 |
| 2160p30 | 45.2 → 40.0 | 1808 → 2165 | 16 → 21 | 2640 → 2640 |
| 2160p30 hevc10 | 45.5 → 42.5 | 2124 → 2675 | 13 → 14 | 2640 → 2640 |

libx264 export:

| clip | cpu seconds | peak private MB | GPU util % (avg) | VRAM peak MB (whole GPU) |
|---|---:|---:|---:|---:|
| 720p30 | 114 → 113 | 577 → 650 | 12 → 11 | 1979 → 1979 |
| 1080p30 | 253 → 248 | 1000 → 1121 | 16 → 16 | 2010 → 2010 |
| 2160p30 | 439 → 425 | 1803 → 2128 | 11 → 14 | 2157 → 2157 |
| 2160p30 hevc10 | 320 → 299 | 2122 → 2725 | 13 → 13 | 2157 → 2157 |

Decode only:

| clip | cpu seconds | peak private MB | GPU util % (avg) | VRAM peak MB (whole GPU) |
|---|---:|---:|---:|---:|
| 720p30 | 16.2 → 14.7 | 388 → 412 | 2 → 3 | 1945 → 1945 |
| 1080p30 | 29.4 → 27.7 | 696 → 740 | 7 → 0 | 1945 → 1945 |
| 2160p30 | 35.6 → 32.4 | 920 → 1090 | 7 → 0 | 1945 → 1945 |
| 2160p30 hevc10 | 37.0 → 35.0 | 1072 → 1360 | 2 → 0 | 1945 → 1945 |

### Projects with many sources

One clip added 100 times as 100 separate sources, nothing playing (final build):

| source clip ×100 | load ms | threads after load | peak private MB | first frame ms |
|---|---:|---:|---:|---:|
| 720p30 | 6314 → 1961 | 1610 → 144 | 1915 → 256 | 257 → 210 |
| 1080p30 | 9699 → 3166 | 1610 → 144 | 1970 → 319 | 268 → 243 |
| 2160p30 | 23184 → 7856 | 1610 → 146 | 2180 → 620 | 399 → 349 |
| 2160p30 hevc10 | 1366 → 253 | 1608 → 144 | 2063 → 826 | 448 → 444 |

"first frame" is the first decode of a source that was not opened ahead of time. The baseline process did not
exit in one of its three 2160p HEVC runs in each session (see the note on shutdown below), so that row has two
baseline samples.

### Startup

Wall time of `z --package-smoke-test`, which builds the main window, waits 500 ms and quits:
1.92 s → 1.68 s. Time to "Ready" from the startup log went from about 1.2 s to about 0.8 s,
because PortAudio now initialises on a helper thread while the window is built.

### In the editor

`tests/editor/editor_bench` drives the real main window. Playback, seek and scrub are one run per build;
the timeline operations are two interleaved runs per build, median of each, averaged.

| playback | displayed fps | dropped % | cpu % of one core | longest ui gap ms | picture lag p95 ms |
|---|---:|---:|---:|---:|---:|
| 720p30 | 29.9 → 29.9 | 0.00 → 0.00 | 53 → 44 | 19.7 → 20.2 | 25.4 → 25.6 |
| 1080p60 | 59.6 → 59.5 | 0.21 → 0.42 | 95 → 68 | 15.3 → 22.9 | 7.7 → 7.8 |
| 2160p30 | 29.9 → 29.9 | 0.00 → 0.00 | 150 → 129 | 13.6 → 22.9 | 17.4 → 15.3 |

| case | right frame on screen, median ms | p95 ms | ui thread busy, p95 ms |
|---|---:|---:|---:|
| seek random | 238.7 → 218.2 | 314.8 → 348.6 | 4.58 → 0.63 |
| seek nearby +1s | 1.7 → 1.7 | 165.7 → 157.9 | 0.67 → 0.34 |
| seek frame step | 4.2 → 3.7 | 8.2 → 10.2 | 0.21 → 0.39 |
| scrub 720p30 | 2.1 → 2.0 | 5.8 → 4.7 | 0.26 → 0.42 |
| scrub 2160p30 | 22.1 → 5.9 | 295.8 → 21.9 | 0.48 → 0.66 |

| timeline operation | handled on the ui thread, ms | picture settled, ms |
|---|---:|---:|
| select clip | 3.45 → 3.65 | 23.8 → 25.4 |
| open inspector | 3.82 → 4.07 | 20.9 → 22.2 |
| drag move | 0.07 → 0.08 | 12.0 → 12.1 |
| drag release | 4.51 → 4.73 | 28.1 → 27.7 |
| split | 6.16 → 9.38 | 33.1 → 41.2 |
| undo | 2.91 → 2.98 | 26.4 → 29.3 |
| redo | 2.83 → 2.61 | 27.2 → 26.4 |
| zoom | 0.04 → 0.06 | 19.8 → 21.0 |

Playback was already real time and still is, with less CPU. Scrubbing 2160p footage is where the faster decode
shows. Split is about 3 ms slower on the UI thread. Sampling puts the extra time in the rebuild of the Active
Effects list, and the cause is not isolated.

### Rendering and CPU effects (unchanged, for reference)

| clip | texture upload ms | render ms | render p95 ms |
|---|---:|---:|---:|
| 720p30 | 0.23 → 0.23 | 1.67 → 1.69 | 1.94 → 1.97 |
| 1080p30 | 0.47 → 0.48 | 2.95 → 2.98 | 3.32 → 3.36 |
| 2160p30 | 1.74 → 1.78 | 10.25 → 10.34 | 10.95 → 11.10 |
| 2160p30 hevc10 | 1.76 → 1.75 | 12.31 → 10.41 | 34.45 → 11.62 |

| effect, avg ms per frame | 720p30 | 1080p30 | 2160p30 | 2160p30 hevc10 |
|---|---:|---:|---:|---:|
| XOR (cpu) | 0.63 → 0.56 | 0.75 → 0.77 | 2.17 → 1.76 | 1.93 → 2.21 |
| XOR at half preview | 0.89 → 1.03 | 1.32 → 0.96 | 2.22 → 2.23 | 2.16 → 2.30 |
| optical smear | 1.59 → 1.41 | 2.37 → 2.39 | 8.16 → 8.79 | 8.17 → 8.10 |
| optical smear, full res | 1.64 → 1.63 | 2.59 → 2.52 | 8.72 → 8.64 | 8.37 → 8.52 |

### Sandboxed C++ plugins (new)

`test_sandboxplugins` (`tests/unit/test_sandboxplugins.cpp`), 1920×1080 RGBA frames, 10 runs each, wasmtime 38.0.2,
modules built by `plugins/sdk/build.sh` (clang 21, `-O2`).

| | ms per frame |
|---|---:|
| host overhead: copy in and out, flip, the calls (a plugin that does nothing) | 3.9 |
| span sort rows, noise / gradient | 56.2 / 43.3 |
| span sort columns, noise / gradient | 79.8 / 56.7 |
| the same span sort source built natively with g++ -O2, rows / columns, gradient | 24.8 / 34.2 |

In the editor a plugin adds one GL readback and one upload of the render size to those numbers. The first version
of span sort took 357 ms on noise: counting sort cleared 512 buckets for every run of two or three pixels. Short
runs now use insertion sort, and the hot loops work through local pointers (pixels are bytes, so every store made
the compiler reload the globals). The timeout watchdog originally overshot a 200 ms budget by 3x because Windows
sleeps in about 15 ms steps; it now follows the clock (643 ms → about 215 ms for a 200 ms budget).

## What was optimised

- **Colour conversion.** The YUV to RGBA step ran on one thread and was the largest single cost of a decoded 4K
  frame. It now runs slice threaded (`sws_scale_frame`) and writes bottom up straight into the frame the
  renderer uploads, so the separate flip copy is gone. The result is bit exact (tested for 8 bit, 10 bit and
  alpha sources at every preview scale).
- **Frame buffers.** Every decoded frame used to get a fresh zero filled buffer (33 MB at 4K). Buffers are now
  recycled through a small pool (`src/engine/framepool.h`, three spares, 128 MB cap).
- **Decode threads.** 8 → 12 on machines with 16 or more logical cores, 16 from 24.
- **Exports wait for the decode-ahead thread.** The export loop used to race its own decode-ahead thread and
  decode the frame a second time whenever it lost. It now waits for the frame that is already being decoded.
- **No frame copies on the way to the renderer.** `VideoEngine::getFramePtr` hands out the cached frame.
- **Sleeping decoders.** A source used to hold four open decoders with eight threads each for as long as the
  project was open. Now a file is probed once, the first four sources are opened ahead of their first frame,
  and everything else opens on first use and closes again after 20 s without use.
- **One open less per import.** Datamosh eligibility is read from the probe, not from a second open of the file.
- **Startup.** PortAudio initialisation moved off the UI thread.
- **Encoders.** Quick Sync, AMF and VideoToolbox can be chosen for export next to NVENC and x264, with a fallback
  to x264 when the encoder is not usable. Only NVENC and x264 were measured.

## Found along the way

The baseline benchmark process hung at exit three times in this case (100 HEVC sources), always the same way:
`VideoEngine`'s static destructor was closing decoders, which joins codec threads, while another thread was
loading a DLL. On Windows a thread that exits needs the loader lock and the destructor runs under the C runtime's
exit lock, so the three wait on each other. The editor itself closed its decoders before leaving `main`, but it
still joined three worker threads from static destructors. All engine threads are now joined before `main`
returns (`src/engine/shutdown.h`). The new build did not hang in any run.

## Bottlenecks found

- swscale conversion on a single thread: most of the decode time at 4K, and nearly all of it for 10 bit HEVC.
- Page faults and zero fill from allocating a new buffer per frame.
- The export loop decoding frames its decode-ahead thread was already working on (38% to 94% hit rate).
- 1600 threads and about 2 GB for a project with 100 sources, before anything played.
- PortAudio device enumeration on the UI thread during startup (about 400 ms).
- libx264 itself. At the shipped settings the pipeline delivers frames about five times faster than x264 takes them.
- Hardware decoding was tested and left as it was: D3D11VA with a download to system memory decodes this
  2160p H.264 at about 50 fps on this machine, software decoding at about 115 fps.

## Remaining limits

- libx264 exports are no faster. Only a faster preset or a hardware encoder changes that.
- Peak memory during decode and export went up by 6% to 28%, most at 2160p, from the extra decode threads and
  the buffer pool.
- Frames still travel CPU decode → texture upload → render → readback → pipe to `ffmpeg`. A zero copy path
  (hardware decode into a texture, hardware encode from one) does not exist.
- In a multi layer export only one source uses the decode-ahead thread.
- A source that was not opened ahead of time costs one extra open on its first frame.
- Quick Sync, AMF and VideoToolbox exports are unmeasured. AMF and VideoToolbox are untested.
- Split takes about 3 ms longer on the UI thread than before (6 ms → 9 ms). Not yet explained.
- The editor level numbers are one or two runs each, so small differences there are noise.
- Sandboxed plugins run on one thread on the CPU, at roughly half native speed, and stall the GL thread for
  their readback. Fine for glitch effects at preview size, not for heavy per-pixel work at 4K.
- All of this is one machine, Windows, MINGW64.
