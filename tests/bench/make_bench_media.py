"""Builds the clips the benchmarks run on.

    python tests/bench/make_bench_media.py <out dir> [source video]

Only needs ffmpeg with libx264 and libx265 on PATH. The source defaults to media/Example.mp4
and is looped when it is shorter than a clip, so any footage works. Clips that
already exist are kept, which keeps before/after runs on identical files.
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BT709 = ["-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv"]


def encode(target, inputs, seconds, crf, scale=None, ten_bit_hevc=False):
    if target.exists():
        print(f"keeping {target.name}", flush=True)
        return
    command = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", *inputs, "-t", str(seconds)]
    if scale:
        command += ["-vf", f"scale={scale}:flags=bicubic"]
    if ten_bit_hevc:
        # what phones and action cameras record
        command += ["-c:v", "libx265", "-preset", "ultrafast", "-crf", str(crf), "-pix_fmt", "yuv420p10le",
                    "-x265-params", "log-level=error", "-tag:v", "hvc1", *BT709, "-an", str(target)]
    else:
        command += ["-c:v", "libx264", "-preset", "veryfast", "-crf", str(crf), "-pix_fmt", "yuv420p", *BT709,
                    "-c:a", "aac", "-b:a", "160k", str(target)]
    print(f"writing {target.name}", flush=True)
    subprocess.run(command, check=True)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    out = Path(sys.argv[1])
    source = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "media" / "Example.mp4"
    out.mkdir(parents=True, exist_ok=True)
    footage = ["-stream_loop", "-1", "-i", str(source)]
    encode(out / "clip720_30s.mp4", footage, 30, 18, "1280:720")
    encode(out / "clip1080_30s.mp4", footage, 30, 18, "1920:1080")
    encode(out / "clip4k_15s.mp4", footage, 15, 20, "3840:2160")
    encode(out / "clip4k_hevc10_8s.mp4", footage, 8, 22, "3840:2160", ten_bit_hevc=True)
    synthetic = ["-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=60",
                 "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000"]
    encode(out / "clip1080p60_10s.mp4", synthetic, 10, 20)
    return 0


if __name__ == "__main__":
    sys.exit(main())
