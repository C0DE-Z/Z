"""Repeatable export benchmark runner for Project Z.

Runs bench_export in interleaved order (so thermal drift affects every
configuration equally) and appends one CSV row per run.

    python tests/bench/run_export_bench.py <video> <out.csv> [repeats] [frames] [start]

Environment: MSYS2 MinGW64 on PATH, QT_PLUGIN_PATH set for the GL context.
"""
import csv
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BENCH = ROOT / "build-agent" / "tests" / "bench_export.exe"
OUT_DIR = ROOT / "build-agent" / "bench_out"

CONFIGS = [
    # Baseline-equivalent path: x264 medium CRF 18, RGBA pipe, serial decode.
    ("x264_rgba", ["enc=x264", "input=rgba"]),
    ("x264_yuv", ["enc=x264", "input=yuv"]),
    ("nvenc_rgba", ["enc=nvenc", "input=rgba"]),
    ("nvenc_yuv", ["enc=nvenc", "input=yuv"]),
    # Shipping export path: decode-ahead worker + pipelined GPU readback.
    ("x264_yuv_prefetch_pipeline", ["enc=x264", "input=yuv", "prefetch", "pipeline"]),
    ("nvenc_yuv_prefetch_pipeline", ["enc=nvenc", "input=yuv", "prefetch", "pipeline"]),
]

FIELDS = [
    "timestamp", "config", "run", "frames", "fps", "decode_ms", "upload_ms",
    "render_ms", "flatten_ms", "write_ms", "tail_ms", "cache_hit_rate", "wall_s",
]


def main() -> int:
    video = sys.argv[1]
    out_csv = Path(sys.argv[2])
    repeats = int(sys.argv[3]) if len(sys.argv) > 3 else 3
    frames = sys.argv[4] if len(sys.argv) > 4 else "900"
    start = sys.argv[5] if len(sys.argv) > 5 else "60"
    selected = os.environ.get("Z_BENCH_CONFIGS")
    configs = [c for c in CONFIGS if not selected or c[0] in selected.split(",")]

    env = dict(os.environ)
    env["PATH"] = r"C:\msys64\mingw64\bin;" + env["PATH"]
    env.setdefault("QT_PLUGIN_PATH", r"C:\msys64\mingw64\share\qt6\plugins")

    new_file = not out_csv.exists()
    with out_csv.open("a", newline="") as handle:
        writer = csv.writer(handle)
        if new_file:
            writer.writerow(FIELDS)
        for run in range(1, repeats + 1):
            for name, args in configs:
                began = time.perf_counter()
                result = subprocess.run(
                    [str(BENCH), "export", video, frames, start, str(OUT_DIR), *args],
                    env=env, capture_output=True, text=True, cwd=ROOT / "build-agent")
                wall = time.perf_counter() - began
                line = next((l for l in result.stdout.splitlines() if l.startswith("export,")), None)
                if result.returncode != 0 or line is None:
                    print(f"{name} run {run} FAILED rc={result.returncode}", flush=True)
                    continue
                parts = line.split(",")
                hit_rate = parts[12] if len(parts) > 12 else ""
                row = [time.strftime("%Y-%m-%dT%H:%M:%S"), name, run, parts[3], *parts[5:12], hit_rate, f"{wall:.1f}"]
                writer.writerow(row)
                handle.flush()
                print(",".join(str(v) for v in row), flush=True)
                time.sleep(3)  # let the encoder process exit and clocks settle
    return 0


if __name__ == "__main__":
    sys.exit(main())
