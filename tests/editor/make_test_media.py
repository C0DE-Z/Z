"""Generates the media used by the editor tests and benchmarks.

    python tests/editor/make_test_media.py <source.mp4> <out_dir>

Everything is written to <out_dir> (never next to the source). The source is
only read. Colour test clips are encoded losslessly (x264/x265 lossless) from a
PNG of known RGB patches so the expected decoded RGB is known independently of
Z: tests/editor/colour_patches.json lists the patches and their RGB values.
"""
import json
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageDraw

PATCHES = [
    ("red", (200, 40, 40)),
    ("green", (40, 200, 40)),
    ("blue", (40, 40, 200)),
    ("yellow", (220, 200, 40)),
    ("cyan", (40, 200, 220)),
    ("magenta", (200, 40, 200)),
    ("white", (235, 235, 235)),
    ("grey", (128, 128, 128)),
    ("dark", (20, 20, 20)),
    ("skin", (224, 172, 105)),
]


def run(args):
    print(" ".join(str(a) for a in args), flush=True)
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", *map(str, args)], check=True)


def patch_image(width, height, path):
    image = Image.new("RGB", (width, height), (0, 0, 0))
    draw = ImageDraw.Draw(image)
    cols = 5
    rows = 2
    cell_w = width // cols
    cell_h = height // rows
    layout = []
    for index, (name, rgb) in enumerate(PATCHES):
        cx = (index % cols) * cell_w
        cy = (index // cols) * cell_h
        draw.rectangle([cx, cy, cx + cell_w - 1, cy + cell_h - 1], fill=rgb)
        # Centre of the patch, normalised, for sampling after decode.
        layout.append({"name": name, "rgb": rgb,
                       "u": (cx + cell_w / 2) / width, "v": (cy + cell_h / 2) / height})
    image.save(path)
    return layout


def main():
    source = Path(sys.argv[1])
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)

    # Editing media cut from the real footage (stream copy: identical frames).
    run(["-ss", 120, "-i", source, "-t", 30, "-c", "copy", out / "clip720_30s.mp4"])
    run(["-ss", 300, "-i", source, "-t", 15,
         "-vf", "scale=3840:2160:flags=bicubic:out_color_matrix=bt709:out_range=tv",
         "-c:v", "libx264", "-preset", "veryfast", "-crf", 20, "-pix_fmt", "yuv420p",
         "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv",
         "-c:a", "aac", "-b:a", "160k", out / "clip4k_15s.mp4"])
    run(["-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=60", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000",
         "-t", 10, "-c:v", "libx264", "-preset", "veryfast", "-crf", 20, "-pix_fmt", "yuv420p",
         "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv",
         "-c:a", "aac", out / "clip1080p60_10s.mp4"])

    # Colour reference clips.
    hd_layout = patch_image(1280, 720, out / "patches_1280x720.png")
    sd_layout = patch_image(720, 480, out / "patches_720x480.png")
    lossless264 = ["-c:v", "libx264", "-qp", 0, "-preset", "veryfast", "-frames:v", 30, "-r", 30]
    variants = [
        # name, png, matrix, range, tag (None = leave unspecified)
        ("hd_bt709_tv", "patches_1280x720.png", "bt709", "tv", "bt709"),
        ("hd_bt601_tv", "patches_1280x720.png", "bt601", "tv", "smpte170m"),
        ("hd_bt709_pc", "patches_1280x720.png", "bt709", "pc", "bt709"),
        ("hd_bt709_untagged", "patches_1280x720.png", "bt709", "tv", None),
        ("hd_bt601_untagged", "patches_1280x720.png", "bt601", "tv", None),
        ("sd_bt601_untagged", "patches_720x480.png", "bt601", "tv", None),
        ("sd_bt601_tv", "patches_720x480.png", "bt601", "tv", "smpte170m"),
    ]
    manifest = {"patches_hd": hd_layout, "patches_sd": sd_layout, "clips": []}
    for name, png, matrix, rng, tag in variants:
        args = ["-loop", 1, "-i", out / png,
                "-vf", f"scale=out_color_matrix={matrix}:out_range={rng}:flags=accurate_rnd+full_chroma_int,format=yuv420p",
                *lossless264]
        if tag:
            args += ["-colorspace", tag, "-color_primaries", tag, "-color_trc", tag, "-color_range", rng]
        else:
            # Write "unspecified" (2) into the H.264 VUI; FFmpeg would
            # otherwise copy the scaler's matrix into the stream.
            args += ["-bsf:v", "h264_metadata=colour_primaries=2:transfer_characteristics=2:matrix_coefficients=2"]
        args.append(out / f"{name}.mp4")
        run(args)
        manifest["clips"].append({"file": f"{name}.mp4", "matrix": matrix, "range": rng, "tagged": bool(tag),
                                  "layout": "patches_sd" if png.startswith("patches_720") else "patches_hd"})
    # 10-bit HEVC, BT.709 limited, tagged.
    run(["-loop", 1, "-i", out / "patches_1280x720.png",
         "-vf", "scale=out_color_matrix=bt709:out_range=tv:flags=accurate_rnd+full_chroma_int,format=yuv420p10le",
         "-c:v", "libx265", "-x265-params", "lossless=1:log-level=error", "-frames:v", 30, "-r", 30,
         "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv",
         out / "hd_bt709_tv_10bit_hevc.mkv"])
    manifest["clips"].append({"file": "hd_bt709_tv_10bit_hevc.mkv", "matrix": "bt709", "range": "tv",
                              "tagged": True, "layout": "patches_hd", "bit_depth": 10})
    (out / "colour_manifest.json").write_text(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
