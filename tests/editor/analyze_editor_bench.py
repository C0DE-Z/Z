"""Summarises an editor_bench output directory.

    python tests/editor/analyze_editor_bench.py <benchOutDir> [<summary.json>]

Prints a readable summary and writes JSON with the same numbers.
Definitions (see the reliability report for discussion):
  * displayed frames: distinct source frames that reached the screen during
    playback, in display order.
  * dropped: source frames between the first and last displayed frame that
    never reached the screen.
  * out of order: a displayed frame older than the one before it.
  * pacing: time between the first appearances of consecutive displayed
    frames (ideal = 1000 / fps ms).
  * stale paint: a paint whose frame does not cover the playhead (lag >= one
    frame) or shows a frame that is still in the future (lag < 0).
"""
import csv
import glob
import json
import math
import os
import statistics
import sys


def read(path):
    with open(path, newline="") as handle:
        return list(csv.DictReader(handle))


def pct(values, p):
    if not values:
        return float("nan")
    values = sorted(values)
    k = max(0, min(len(values) - 1, math.ceil(p * len(values)) - 1))
    return values[k]


def stats(values):
    values = [v for v in values if v is not None and not math.isnan(v)]
    if not values:
        return {"n": 0}
    return {"n": len(values), "median": round(statistics.median(values), 2),
            "p95": round(pct(values, 0.95), 2), "max": round(max(values), 2),
            "mean": round(statistics.fmean(values), 2)}


def playback(out):
    runs = {r["project"] + "_run" + r["run"]: r for r in read(os.path.join(out, "playback_runs.csv"))}
    result = {}
    for path in sorted(glob.glob(os.path.join(out, "playback_paints_*.csv"))):
        tag = os.path.basename(path)[len("playback_paints_"):-4]
        meta = runs.get(tag)
        if not meta:
            continue
        fps = float(meta["fps"])
        duration_ms = float(meta["duration_s"]) * 1000.0
        frame_ms = 1000.0 / fps
        paints = [r for r in read(path) if 0.0 <= float(r["t_ms"]) <= duration_ms]
        order = []
        first_seen = {}
        stale = 0
        ahead = 0
        lags = []
        for r in paints:
            pts = float(r["pts"])
            if math.isnan(pts):
                continue
            index = round(pts * fps)
            if index not in first_seen:
                first_seen[index] = float(r["t_ms"])
                order.append(index)
            lag = (float(r["playhead"]) - pts) * 1000.0
            lags.append(lag)
            if lag >= frame_ms + 0.5:
                stale += 1
            elif lag < -0.5:
                ahead += 1
        out_of_order = sum(1 for a, b in zip(order, order[1:]) if b < a)
        dropped = 0
        if order:
            span = max(order) - min(order) + 1
            dropped = span - len(set(order))
        intervals = [first_seen[b] - first_seen[a] for a, b in zip(order, order[1:])]
        active_ms = (first_seen[order[-1]] - first_seen[order[0]]) if len(order) > 1 else 0.0
        result[tag] = {
            "project": meta["project"], "fps_source": round(fps, 3),
            "first_paint_ms": float(meta["first_paint_ms"]),
            "first_advance_ms": float(meta["first_advance_ms"]),
            "displayed_frames": len(order),
            "displayed_fps": round((len(order) - 1) / (active_ms / 1000.0), 2) if active_ms > 0 else 0.0,
            "dropped_frames": dropped,
            "dropped_percent": round(100.0 * dropped / max(1, dropped + len(order)), 2),
            "out_of_order": out_of_order,
            "paints": len(paints),
            "stale_paints": stale,
            "ahead_paints": ahead,
            "stale_percent": round(100.0 * stale / max(1, len(paints)), 2),
            "lag_ms": stats(lags),
            "pacing_ms": stats(intervals),
            "pacing_jitter_ms": round(statistics.pstdev(intervals), 2) if len(intervals) > 1 else 0.0,
            "cpu_percent_of_one_core": float(meta["cpu_percent_of_one_core"]),
            "max_ui_gap_ms": float(meta["max_ui_gap_ms"]),
        }
    return result


def grouped(rows, key, fields):
    groups = {}
    for r in rows:
        groups.setdefault(r[key], []).append(r)
    return {k: {f: stats([float(r[f]) for r in v if float(r[f]) >= 0]) |
                {"failures": sum(1 for r in v if float(r[f]) < 0)} for f in fields}
            for k, v in groups.items()}


def main():
    out = sys.argv[1]
    summary = {}
    if os.path.exists(os.path.join(out, "playback_runs.csv")):
        summary["playback"] = playback(out)
    if os.path.exists(os.path.join(out, "seek.csv")):
        rows = read(os.path.join(out, "seek.csv"))
        for r in rows:
            r["group"] = r["project"] + "/" + r["kind"]
        summary["seek"] = grouped(rows, "group", ["ui_block_ms", "correct_frame_ms"])
    if os.path.exists(os.path.join(out, "scrub.csv")):
        summary["scrub"] = grouped(read(os.path.join(out, "scrub.csv")), "project", ["handle_ms", "correct_after_ms"])
    if os.path.exists(os.path.join(out, "param_change.csv")):
        rows = read(os.path.join(out, "param_change.csv"))
        summary["param_change"] = grouped(rows, "playing", ["handle_ms", "next_paint_ms"])
    if os.path.exists(os.path.join(out, "quality_switch.csv")):
        rows = read(os.path.join(out, "quality_switch.csv"))
        for r in rows:
            r["group"] = f'{r["project"]}/{r["from_scale"]}->{r["to_scale"]}'
        summary["quality_switch"] = grouped(rows, "group", ["ui_block_ms", "paint_ms"])
    if os.path.exists(os.path.join(out, "timeline_ops.csv")):
        summary["timeline_ops"] = grouped(read(os.path.join(out, "timeline_ops.csv")), "op", ["handle_ms", "settle_ms"])
    if os.path.exists(os.path.join(out, "project_open.csv")):
        rows = read(os.path.join(out, "project_open.csv"))
        for r in rows:
            r["group"] = r["project"] + "/" + r["kind"]
        summary["project_open"] = grouped(rows, "group", ["open_ms", "max_ui_gap_ms"])
    if os.path.exists(os.path.join(out, "project_save.csv")):
        summary["project_save"] = grouped(read(os.path.join(out, "project_save.csv")), "project", ["save_ms", "to_json_ms"])
    if os.path.exists(os.path.join(out, "ui_gaps.csv")):
        gaps = read(os.path.join(out, "ui_gaps.csv"))
        by = {}
        for r in gaps:
            scenario = r["scenario"].split("_run")[0].split("_pass")[0]
            by.setdefault(scenario, []).append(float(r["gap_ms"]))
        summary["ui_gaps"] = {k: {"gaps_over_50ms": sum(1 for g in v if g > 50), "gaps_over_100ms": sum(1 for g in v if g > 100),
                                  "max_gap_ms": round(max(v), 1)} for k, v in by.items()}
    text = json.dumps(summary, indent=1)
    print(text)
    if len(sys.argv) > 2:
        with open(sys.argv[2], "w") as handle:
            handle.write(text)


if __name__ == "__main__":
    main()
