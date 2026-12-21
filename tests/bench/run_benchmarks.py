"""Repeatable benchmarks for one or more builds of Z.

    python tests/bench/run_benchmarks.py --media <dir> --out <dir> \
        --build baseline=<build dir> --build new=<build dir> [--repeats 3] [--only decode,export]

Builds are run interleaved (a, b, a, b ...) so thermal drift and background
load hit every build the same way. Each run appends one row to <out>/runs.csv
and a median table is written to <out>/summary.md.

The media directory comes from make_bench_media.py. Each build directory must
contain bin/z and tests/bench_export, so configure it with -DZ_BUILD_TESTS=ON.
"""
import argparse
import csv
import os
import shutil
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXE = ".exe" if os.name == "nt" else ""

# (clip file, frames to run, start second)
CLIPS = {
    "720p30": ("clip720_30s.mp4", 600, 2.0),
    "1080p30": ("clip1080_30s.mp4", 600, 2.0),
    "2160p30": ("clip4k_15s.mp4", 300, 1.0),
    "2160p30 hevc10": ("clip4k_hevc10_8s.mp4", 180, 1.0),
}

SHIPPING = ["input=yuv", "prefetch", "pipeline"]
EXPORTS = {
    # the pipeline alone: frames go to an ffmpeg that throws them away
    "export_null": (["enc=x264", *SHIPPING], {"Z_BENCH_NULL_ENCODER": "1"}),
    "export_x264": (["enc=x264", *SHIPPING], {}),
    # the path exports with transparency or a painted overlay take: rgba readback, converted by ffmpeg
    "export_x264_rgba": (["enc=x264", "input=rgba", "prefetch"], {}),
    "export_nvenc": (["enc=nvenc", *SHIPPING], {}),
}
EXPORT_FIELDS = ["fps", "decode_ms", "upload_ms", "render_ms", "flatten_ms", "write_ms", "tail_ms", "cache_hit"]


class GpuSampler:
    """Polls nvidia-smi while a benchmark runs. The numbers cover the whole GPU."""

    def __init__(self):
        self.tool = shutil.which("nvidia-smi")
        self.samples = []
        self.stop = threading.Event()
        self.thread = None

    def __enter__(self):
        if self.tool:
            self.thread = threading.Thread(target=self.poll, daemon=True)
            self.thread.start()
        return self

    def __exit__(self, *_):
        self.stop.set()
        if self.thread:
            self.thread.join()

    def poll(self):
        query = [self.tool, "--query-gpu=utilization.gpu,memory.used", "--format=csv,noheader,nounits"]
        while not self.stop.wait(0.5):
            try:
                line = subprocess.run(query, capture_output=True, text=True, timeout=5).stdout.splitlines()[0]
                self.samples.append(tuple(float(v) for v in line.split(",")))
            except (OSError, ValueError, IndexError, subprocess.SubprocessError):
                return

    def result(self):
        if not self.samples:
            return {}
        return {
            "gpu_util_avg": round(statistics.fmean(s[0] for s in self.samples), 1),
            "vram_peak_mb": max(s[1] for s in self.samples),
        }


def process_usage_windows(handle, job):
    import ctypes
    from ctypes import wintypes

    class Accounting(ctypes.Structure):
        _fields_ = [("user", ctypes.c_int64), ("kernel", ctypes.c_int64), ("period_user", ctypes.c_int64),
                    ("period_kernel", ctypes.c_int64), ("faults", wintypes.DWORD), ("processes", wintypes.DWORD),
                    ("active", wintypes.DWORD), ("terminated", wintypes.DWORD)]

    class Memory(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD), ("peak_ws", ctypes.c_size_t),
                    ("ws", ctypes.c_size_t), ("peak_paged", ctypes.c_size_t), ("paged", ctypes.c_size_t),
                    ("peak_nonpaged", ctypes.c_size_t), ("nonpaged", ctypes.c_size_t),
                    ("pagefile", ctypes.c_size_t), ("peak_pagefile", ctypes.c_size_t)]

    usage = {}
    accounting = Accounting()
    # class 1 is JobObjectBasicAccountingInformation: cpu time of every process the job ever held
    if ctypes.windll.kernel32.QueryInformationJobObject(job, 1, ctypes.byref(accounting),
                                                        ctypes.sizeof(accounting), None):
        usage["cpu_s"] = round((accounting.user + accounting.kernel) / 1e7, 2)
    memory = Memory()
    memory.cb = ctypes.sizeof(memory)
    psapi = ctypes.WinDLL("psapi")
    psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD]
    if psapi.GetProcessMemoryInfo(handle, ctypes.byref(memory), memory.cb):
        usage["peak_rss_mb"] = round(memory.peak_ws / 2**20)
        usage["peak_private_mb"] = round(memory.peak_pagefile / 2**20)
    return usage


def run_measured(command, env, cwd):
    """Runs a benchmark and returns (exit code, stdout, usage of the process tree)."""
    began = time.perf_counter()
    with GpuSampler() as gpu:
        if os.name == "nt":
            import ctypes
            kernel = ctypes.windll.kernel32
            kernel.CreateJobObjectW.restype = ctypes.c_void_p
            kernel.AssignProcessToJobObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
            kernel.QueryInformationJobObject.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p,
                                                         ctypes.c_uint32, ctypes.c_void_p]
            job = kernel.CreateJobObjectW(None, None)
            # start suspended so the encoder child is always inside the job
            process = subprocess.Popen(command, env=env, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       text=True, creationflags=0x4)
            kernel.AssignProcessToJobObject(job, int(process._handle))
            ctypes.windll.ntdll.NtResumeProcess(ctypes.c_void_p(int(process._handle)))
            stdout, _ = process.communicate()
            usage = process_usage_windows(int(process._handle), job)
            kernel.CloseHandle(ctypes.c_void_p(job))
        else:
            import resource
            before = resource.getrusage(resource.RUSAGE_CHILDREN)
            process = subprocess.Popen(command, env=env, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       text=True)
            stdout, _ = process.communicate()
            after = resource.getrusage(resource.RUSAGE_CHILDREN)
            scale = 2**20 if sys.platform == "darwin" else 2**10
            usage = {"cpu_s": round(after.ru_utime + after.ru_stime - before.ru_utime - before.ru_stime, 2),
                     "peak_rss_mb": round(after.ru_maxrss / scale)}
    usage["wall_s"] = round(time.perf_counter() - began, 2)
    usage.update(gpu.result())
    return process.returncode, stdout, usage


def build_environment(build):
    """Puts the toolchain that built this tree on PATH so its Qt and FFmpeg are the ones loaded."""
    env = dict(os.environ)
    env["Z_AUDIO_MUTED"] = "1"
    cache = build / "CMakeCache.txt"
    if os.name == "nt" and cache.exists():
        for line in cache.read_text(errors="replace").splitlines():
            if line.startswith("CMAKE_CXX_COMPILER:"):
                prefix = Path(line.split("=", 1)[1]).parent.parent
                env["PATH"] = f"{prefix / 'bin'};{env['PATH']}"
                plugins = prefix / "share" / "qt6" / "plugins"
                if plugins.is_dir():
                    env.setdefault("QT_PLUGIN_PATH", str(plugins))
                break
    return env


def parse(case, stdout):
    """Turns the benchmark's csv lines into rows of named numbers, keyed by case name."""
    rows = [line.split(",") for line in stdout.splitlines()]
    if case == "cpufx":
        return {f"cpufx_{parts[1]}": {"avg_ms": float(parts[3]), "p50_ms": float(parts[4])}
                for parts in rows if parts[0] == "cpufx"}
    for parts in rows:
        if case == "project_100" and parts[0] == "idle":
            return {case: dict(zip(["load_ms", "first_frame_ms", "threads"], map(float, parts[2:5])))}
        if case.startswith("decode") and parts[0] == "decode":
            return {case: dict(zip(["fps", "avg_ms", "p50_ms", "p95_ms"], map(float, parts[3:7])))}
        if case == "renderloop" and parts[0] == "renderloop":
            return {case: dict(zip(["upload_ms", "render_ms", "render_p95_ms"], map(float, parts[3:6])))}
        if case.startswith("export") and parts[0] == "export":
            return {case: dict(zip(EXPORT_FIELDS, map(float, parts[5:13])))}
    return {case: {}}


def cases(media, only):
    """Yields (case, clip label, arguments, extra environment). EXPORT_DIR is filled in per build."""
    for label, (file, frames, start) in CLIPS.items():
        clip = str(media / file)
        if not Path(clip).exists():
            print(f"skipping {label}: {clip} is missing", flush=True)
            continue
        plan = [("decode", ["decode", clip, str(frames), str(start)], {}),
                # a project with 100 sources, before anything plays
                ("project_100", ["idle", clip, "100"], {}),
                # the half resolution preview: decode plus a scaling conversion
                ("decode_half", ["decode", clip, str(frames), str(start), "2"], {}),
                ("renderloop", ["renderloop", clip, str(frames)], {}),
                ("cpufx", ["cpufx", clip], {})]
        for name, (options, extra) in EXPORTS.items():
            plan.append((name, ["export", clip, str(frames), str(start), "EXPORT_DIR", *options], extra))
        fx = ["export", clip, str(frames), str(start), "EXPORT_DIR", "enc=x264", *SHIPPING,
              f"plugins={ROOT / 'plugins'}", "gaussian_blur", "film_grain"]
        plan.append(("export_x264_fx", fx, {}))
        for case, arguments, extra in plan:
            if not only or any(case.startswith(prefix) for prefix in only):
                yield case, label, arguments, extra


def startup(builds, repeats, writer, handle):
    """Wall time of a headless launch. It includes the fixed 500 ms the smoke test waits before quitting."""
    for run in range(1, repeats + 1):
        for name, build in builds:
            exe = build / "bin" / f"z{EXE}"
            if not exe.exists():
                continue
            code, _, usage = run_measured([str(exe), "--package-smoke-test"], build_environment(build), build)
            row = {"build": name, "case": "startup", "clip": "-", "run": run, "exit": code, **usage}
            writer.writerow(row)
            handle.flush()
            print(row, flush=True)


def summarise(path, out):
    with path.open(newline="") as handle:
        rows = [row for row in csv.DictReader(handle) if row["exit"] == "0"]
    groups = {}
    for row in rows:
        for key, value in row.items():
            if key in ("build", "case", "clip", "run", "exit", "time") or value == "":
                continue
            groups.setdefault((row["case"], row["clip"], key), {}).setdefault(row["build"], []).append(float(value))
    builds = sorted({row["build"] for row in rows})
    lines = ["| case | clip | metric | " + " | ".join(builds) + " |", "|---|---|---|" + "---|" * len(builds)]
    for (case, clip, metric), values in sorted(groups.items()):
        cells = [f"{statistics.median(values[b]):.2f}" if b in values else "-" for b in builds]
        lines.append(f"| {case} | {clip} | {metric} | " + " | ".join(cells) + " |")
    (out / "summary.md").write_text("\n".join(lines) + "\n")
    print("\n".join(lines))


def compare_exports(out, builds):
    """x264 is deterministic, so two builds that render the same frames write the same video stream."""
    if len(builds) < 2 or not shutil.which("ffmpeg"):
        return
    first = out / "exports" / builds[0][0]
    lines = ["", "| export | " + " | ".join(name for name, _ in builds) + " | identical |", "|---|" + "---|" * (len(builds) + 1)]
    for file in sorted(first.glob("*x264*.mp4")):
        digests = []
        for name, _ in builds:
            candidate = out / "exports" / name / file.name
            command = ["ffmpeg", "-v", "error", "-i", str(candidate), "-map", "0:v", "-c", "copy", "-f", "md5", "-"]
            result = subprocess.run(command, capture_output=True, text=True) if candidate.exists() else None
            digests.append(result.stdout.strip().removeprefix("MD5=")[:12] if result and result.returncode == 0 else "missing")
        same = "yes" if len(set(digests)) == 1 and digests[0] != "missing" else "NO"
        lines.append(f"| {file.name} | " + " | ".join(digests) + f" | {same} |")
    with (out / "summary.md").open("a") as handle:
        handle.write("\n".join(lines) + "\n")
    print("\n".join(lines))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--media", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--build", action="append", required=True, metavar="NAME=DIR")
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--only", default="", help="comma separated case prefixes, e.g. decode,export_x264,startup")
    arguments = parser.parse_args()

    builds = [(name, (ROOT / path).resolve()) for name, path in (item.split("=", 1) for item in arguments.build)]
    out = arguments.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    only = [item for item in arguments.only.split(",") if item]
    fields = ["time", "build", "case", "clip", "run", "exit", "wall_s", "cpu_s", "peak_rss_mb", "peak_private_mb",
              "gpu_util_avg", "vram_peak_mb", "fps", "avg_ms", "p50_ms", "p95_ms", "decode_ms", "upload_ms",
              "render_ms", "render_p95_ms", "flatten_ms", "write_ms", "tail_ms", "cache_hit",
              "load_ms", "first_frame_ms", "threads"]
    runs = out / "runs.csv"
    new_file = not runs.exists()
    with runs.open("a", newline="") as handle:
        writer = csv.DictWriter(handle, fieldnames=fields, extrasaction="ignore")
        if new_file:
            writer.writeheader()
        if not only or "startup" in only:
            startup(builds, max(arguments.repeats, 5), writer, handle)
        for case, clip, command, extra in cases(arguments.media.resolve(), only):
            for run in range(1, arguments.repeats + 1):
                for name, build in builds:
                    bench = build / "tests" / f"bench_export{EXE}"
                    env = build_environment(build)
                    env.update(extra)
                    exports = out / "exports" / name
                    exports.mkdir(parents=True, exist_ok=True)
                    resolved = [str(exports) if part == "EXPORT_DIR" else part for part in command]
                    code, stdout, usage = run_measured([str(bench), *resolved], env, build / "tests")
                    for row_case, numbers in parse(case, stdout).items():
                        # the process totals belong to the whole run, not to one cpu effect
                        shared = usage if row_case == case else {}
                        row = {"time": time.strftime("%Y-%m-%dT%H:%M:%S"), "build": name, "case": row_case,
                               "clip": clip, "run": run, "exit": code, **shared, **numbers}
                        writer.writerow(row)
                        print(",".join(f"{key}={value}" for key, value in row.items()), flush=True)
                    handle.flush()
                    # let the encoder exit and the clocks settle
                    time.sleep(2)
    summarise(runs, out)
    compare_exports(out, builds)
    return 0


if __name__ == "__main__":
    sys.exit(main())
