"""Symbolize and summarize editor_bench stack samples (Z_BENCH_SAMPLE=1).

    python symbolize_samples.py <bench_out_dir> [--min-ms 25] [--top 25] [--json out.json]

Reads sampler_modules.csv, sampler_samples.csv and slow_events.csv from the
bench output directory. Every UI-thread event that took longer than --min-ms
is matched with the samples taken while it was being dispatched, and the
functions that were on the stack in those samples are ranked (inclusive:
"how much of the stall was spent inside this function").

Symbols: binaries with DWARF debug info (the bench executable is built with
-g1) are resolved with addr2line, including inlined frames; DLLs without debug
info (Qt, FFmpeg, system) fall back to the nearest preceding exported symbol,
which is approximate for internal functions.
"""

import argparse
import bisect
import collections
import csv
import json
import os
import struct
import subprocess
import sys

# same switch as run_tests.bat
MINGW_BIN = os.path.join(os.environ.get("Z_TEST_PREFIX", r"C:\msys64\mingw64"), "bin")


def tool(name):
    path = os.path.join(MINGW_BIN, name + ".exe")
    return path if os.path.exists(path) else name


class PeFile:
    def __init__(self, path):
        self.path = path
        with open(path, "rb") as f:
            self.data = f.read()
        d = self.data
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        machine, sections, _, symbol_table, symbol_count, opt_size, _ = struct.unpack_from("<HHIIIHH", d, pe + 4)
        string_table = symbol_table + 18 * symbol_count if symbol_table else None
        opt = pe + 24
        magic = struct.unpack_from("<H", d, opt)[0]
        if magic == 0x20B:
            self.image_base = struct.unpack_from("<Q", d, opt + 24)[0]
            dirs = opt + 112
        else:
            self.image_base = struct.unpack_from("<I", d, opt + 28)[0]
            dirs = opt + 96
        self.export_rva, self.export_size = struct.unpack_from("<II", d, dirs)
        self.sections = []
        sec = opt + opt_size
        for i in range(sections):
            name = d[sec:sec + 8].rstrip(b"\0").decode("latin-1")
            if name.startswith("/") and string_table is not None:
                # long section names (".debug_info") live in the coff string table
                start = string_table + int(name[1:])
                name = d[start:d.index(b"\0", start)].decode("latin-1")
            vsize, vaddr, rsize, raddr = struct.unpack_from("<IIII", d, sec + 8)
            self.sections.append((name, vaddr, max(vsize, rsize), raddr))
            sec += 40
        self.has_dwarf = any(s[0] == ".debug_info" for s in self.sections)

    def offset(self, rva):
        for name, vaddr, size, raddr in self.sections:
            if vaddr <= rva < vaddr + size:
                return raddr + (rva - vaddr)
        return None

    def exports(self):
        if not self.export_rva:
            return []
        d = self.data
        base = self.offset(self.export_rva)
        if base is None:
            return []
        (_, _, _, _, _, ordinal_base, n_functions, n_names,
         functions_rva, names_rva, ordinals_rva) = struct.unpack_from("<IIHHIIIIIII", d, base)
        functions = self.offset(functions_rva)
        names = self.offset(names_rva)
        ordinals = self.offset(ordinals_rva)
        result = []
        for i in range(n_names):
            name_rva = struct.unpack_from("<I", d, names + 4 * i)[0]
            ordinal = struct.unpack_from("<H", d, ordinals + 2 * i)[0]
            function_rva = struct.unpack_from("<I", d, functions + 4 * ordinal)[0]
            off = self.offset(name_rva)
            end = d.index(b"\0", off)
            result.append((function_rva, d[off:end].decode("latin-1")))
        result.sort()
        return result


def demangle(names):
    if not names:
        return {}
    proc = subprocess.run([tool("c++filt")], input="\n".join(names) + "\n",
                          capture_output=True, text=True)
    out = proc.stdout.splitlines()
    if len(out) != len(names):
        return {n: n for n in names}
    return dict(zip(names, out))


def short(name, limit=140):
    # drop argument lists for readability
    depth = 0
    cut = None
    for i, ch in enumerate(name):
        if ch == "(" and depth == 0 and i > 0:
            cut = i
            break
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth -= 1
    if cut is not None:
        name = name[:cut]
    return name if len(name) <= limit else name[:limit] + "..."


class Symbolizer:
    def __init__(self, modules):
        self.modules = modules
        self.cache = {}
        self.pe = {}
        self.exports = {}

    def module_pe(self, index):
        if index not in self.modules:
            return None
        if index not in self.pe:
            path = self.modules[index]
            try:
                self.pe[index] = PeFile(path)
            except Exception:
                self.pe[index] = None
        return self.pe[index]

    def resolve(self, frames_by_module):
        """frames_by_module: {module_index: set(rva)} -> fills self.cache[(m, rva)]"""
        for m, rvas in frames_by_module.items():
            pe = self.module_pe(m)
            base_name = os.path.basename(self.modules[m]) if m in self.modules else "?"
            if pe is None:
                for rva in rvas:
                    self.cache[(m, rva)] = [f"{base_name}+0x{rva:x}"]
                continue
            if pe.has_dwarf:
                rva_list = sorted(rvas)
                addrs = "\n".join(hex(pe.image_base + r) for r in rva_list) + "\n"
                proc = subprocess.run([tool("addr2line"), "-a", "-f", "-C", "-i", "-e", pe.path],
                                      input=addrs, capture_output=True, text=True)
                groups = []
                for line in proc.stdout.splitlines():
                    if line.startswith("0x") and all(c in "0123456789abcdefx" for c in line.strip()):
                        groups.append([])
                    elif groups:
                        groups[-1].append(line)
                for rva, lines in zip(rva_list, groups):
                    names = [lines[i] for i in range(0, len(lines), 2)]
                    names = [n for n in names if n and n != "??"]
                    # addr2line -i prints innermost first; keep the chain
                    self.cache[(m, rva)] = [short(n) for n in names] or [f"{base_name}+0x{rva:x}"]
                continue
            if m not in self.exports:
                self.exports[m] = pe.exports()
            table = self.exports[m]
            starts = [t[0] for t in table]
            pending = {}
            for rva in rvas:
                i = bisect.bisect_right(starts, rva) - 1
                if i >= 0:
                    pending[(m, rva)] = table[i][1]
                else:
                    self.cache[(m, rva)] = [f"{base_name}+0x{rva:x}"]
            names = demangle(sorted(set(pending.values())))
            for key, mangled in pending.items():
                self.cache[key] = [f"{short(names.get(mangled, mangled))} [{base_name}~]"]

    def names(self, m, rva):
        return self.cache.get((m, rva), [f"{m}+0x{rva:x}"])


GENERIC = (
    "QApplication::notify", "QApplicationPrivate::notify_helper", "QCoreApplication::notifyInternal2",
    "QCoreApplicationPrivate::sendPostedEvents", "QEventDispatcherWin32::processEvents",
    "QWindowsGuiEventDispatcher::processEvents", "QEventLoop::exec", "QEventLoop::processEvents",
    "QCoreApplication::exec", "QGuiApplication::exec", "main", "TimedApplication::notify",
    "QCoreApplication::processEvents", "__tmainCRTStartup", "mainCRTStartup", "BaseThreadInitThunk",
    "RtlUserThreadStart",
)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out_dir")
    ap.add_argument("--min-ms", type=float, default=25.0)
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--json")
    ap.add_argument("--receiver", help="only events whose receiver contains this text")
    ap.add_argument("--window", nargs=2, type=int, metavar=("START_NS", "END_NS"),
                    help="analyze all samples in this time window instead of slow events")
    args = ap.parse_args()

    with open(os.path.join(args.out_dir, "sampler_modules.csv"), newline="") as f:
        modules = {int(r["module"]): r["path"] for r in csv.DictReader(f)}
    samples = []
    with open(os.path.join(args.out_dir, "sampler_samples.csv"), newline="") as f:
        for r in csv.DictReader(f):
            frames = []
            for token in r["frames"].split():
                m, rva = token.split(":")
                frames.append((int(m) if m != "?" else -1, int(rva, 16)))
            samples.append((int(r["ns"]), int(r["top_event_start_ns"]), frames))
    events = []
    with open(os.path.join(args.out_dir, "slow_events.csv"), newline="") as f:
        for r in csv.DictReader(f):
            if int(r["depth"]) != 0 or float(r["duration_ms"]) < args.min_ms:
                continue
            if args.receiver and args.receiver not in r["receiver"]:
                continue
            events.append({"start_ns": int(r["start_ns"]), "ms": float(r["duration_ms"]),
                           "receiver": r["receiver"], "type": int(r["event_type"]),
                           "end_ms": float(r["end_ms"])})

    by_start = collections.defaultdict(list)
    for s in samples:
        if s[1] >= 0:
            by_start[s[1]].append(s)
    if args.window:
        start, end = args.window
        events = [{"start_ns": -42, "ms": (end - start) / 1e6, "receiver": "window", "type": 0, "end_ms": end / 1e6}]
        by_start[-42] = [s for s in samples if start <= s[0] <= end]

    needed = collections.defaultdict(set)
    for e in events:
        for _, _, frames in by_start.get(e["start_ns"], []):
            for m, rva in frames:
                needed[m].add(rva)
    sym = Symbolizer(modules)
    sym.resolve(needed)

    def stack_names(frames):
        names = []
        for m, rva in frames:
            names.extend(sym.names(m, rva))
        return names

    groups = collections.defaultdict(lambda: {"events": 0, "ms": 0.0, "samples": 0,
                                              "inclusive": collections.Counter(),
                                              "self": collections.Counter()})
    report_events = []
    for e in events:
        ss = by_start.get(e["start_ns"], [])
        key = f'{e["receiver"]} (type {e["type"]})'
        g = groups[key]
        g["events"] += 1
        g["ms"] += e["ms"]
        g["samples"] += len(ss)
        inclusive = collections.Counter()
        for _, _, frames in ss:
            names = stack_names(frames)
            if names:
                g["self"][names[0]] += 1
            for n in set(names):
                if not n.startswith(GENERIC):
                    inclusive[n] += 1
        g["inclusive"].update(inclusive)
        report_events.append({**e, "samples": len(ss),
                              "top_inclusive": [(n, c) for n, c in inclusive.most_common(12)]})

    lines = []
    for key, g in sorted(groups.items(), key=lambda kv: -kv[1]["ms"]):
        lines.append(f"\n=== {key}: {g['events']} events, {g['ms']:.0f} ms total, {g['samples']} samples")
        if not g["samples"]:
            continue
        lines.append("  inclusive:")
        for n, c in g["inclusive"].most_common(args.top):
            lines.append(f"    {100.0 * c / g['samples']:5.1f}%  {n}")
        lines.append("  self (innermost frame):")
        for n, c in g["self"].most_common(10):
            lines.append(f"    {100.0 * c / g['samples']:5.1f}%  {n}")
    print("\n".join(lines))
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"events": report_events,
                       "groups": {k: {"events": g["events"], "ms": g["ms"], "samples": g["samples"],
                                      "inclusive": g["inclusive"].most_common(args.top),
                                      "self": g["self"].most_common(10)}
                                  for k, g in groups.items()}}, f, indent=1)


if __name__ == "__main__":
    main()
