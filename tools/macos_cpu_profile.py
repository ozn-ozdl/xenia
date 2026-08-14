#!/usr/bin/env python3

# Copyright 2026 Ben Vanik. All Rights Reserved.

"""Attribute Time Profiler CPU samples of xenia_canary to guest functions.

The Time Profiler cannot symbolize the A64 JIT code cache, so a CPU capture is
only actionable when combined with the guest->host range map that xenia logs
with --jit_host_pc_map=true.

Workflow:
  1. Capture (see tools/macos_cpu_trace.py):
       - launch xenia_canary with --jit_host_pc_map=true --log_file=...
       - position the scene, then attach 'Time Profiler' for ~30 s
  2. Analyze:
       python3 tools/macos_cpu_profile.py \
         --trace <run>/xenia_forza.trace \
         --log   <run>/xenia.log \
         --start 30 --end 60

Output: a per-guest-function CPU report (leaf and inclusive), per-thread CPU,
and host-side (non-JIT) leaf attribution.

Only "Running" samples are counted (equivalent to Time Profiler with
record-waiting-threads=0). A sample's weight is the sampling interval (1 ms),
so summing weights yields CPU time.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

import tempfile

# xenia.cpu.JitFunction guest=0x0042B000 guest_end=0x0042B080 host=0x00000001036A0000 size=128 source_map=8 name=...
JIT_LINE_RE = re.compile(
    r"xenia\.cpu\.JitFunction guest=0x([0-9A-Fa-f]+) "
    r"guest_end=0x([0-9A-Fa-f]+) "
    r"host=0x([0-9A-Fa-f]+) "
    r"size=(\d+) "
    r"source_map=(\d+) "
    r"name=(.*)$"
)

TIME_PROFILE_XPATH = (
    '/trace-toc/run[@number="1"]/data/table[@schema="time-profile"]'
)


class JitRange:
    __slots__ = ("host_start", "host_end", "guest_start", "guest_end", "name")

    def __init__(self, host_start, host_end, guest_start, guest_end, name):
        self.host_start = host_start
        self.host_end = host_end
        self.guest_start = guest_start
        self.guest_end = guest_end
        self.name = name


def parse_jit_map(log_path: Path):
    ranges = []
    with log_path.open("r", encoding="utf-8", errors="replace") as f:
        for line in f:
            m = JIT_LINE_RE.search(line)
            if not m:
                continue
            guest_start = int(m.group(1), 16)
            guest_end = int(m.group(2), 16)
            host_start = int(m.group(3), 16)
            size = int(m.group(4))
            name = m.group(6).strip()
            ranges.append(
                JitRange(host_start, host_start + size, guest_start, guest_end, name)
            )
    ranges.sort(key=lambda r: r.host_start)
    return ranges


def lookup_jit(ranges, addr):
    """Binary search for the JIT range containing addr."""
    lo, hi = 0, len(ranges) - 1
    while lo <= hi:
        mid = (lo + hi) // 2
        r = ranges[mid]
        if addr < r.host_start:
            hi = mid - 1
        elif addr >= r.host_end:
            lo = mid + 1
        else:
            return r
    return None


def export_time_profile(trace_path: Path, out_path: Path):
    proc = subprocess.run(
        [
            "xcrun",
            "xctrace",
            "export",
            "--input",
            str(trace_path),
            "--xpath",
            TIME_PROFILE_XPATH,
            "--output",
            str(out_path),
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if proc.returncode != 0:
        print(proc.stdout, file=sys.stderr)
        sys.exit(f"xctrace export failed: {proc.stdout}")
    return out_path


def int_text(el):
    if el is None:
        return None
    try:
        return int(el.text)
    except (TypeError, ValueError):
        return None


def parse_samples(xml_path: Path, pid_filter):
    """Yield (sample_time_ns, thread_name, is_running, weight_ns, frames)."""
    tree = ET.parse(xml_path)
    root = tree.getroot()
    # xctrace export deduplicates repeated values with ref="N" pointing at the
    # element with id="N". Build the id->element map first, then resolve.
    id_map = {}
    for el in root.iter():
        if "id" in el.attrib:
            id_map[el.get("id")] = el

    def resolve(el):
        seen = 0
        while el is not None and el.get("ref"):
            seen += 1
            if seen > 32:
                return None
            el = id_map.get(el.get("ref"))
        return el

    def col(row, tag):
        el = row.find(tag)
        return resolve(el) if el is not None else None

    for node in root.iter("node"):
        schema = node.find("schema")
        if schema is None or schema.get("name") != "time-profile":
            continue
        for row in node.iter("row"):
            st = col(row, "sample-time")
            if st is None:
                continue
            sample_time_ns = int_text(st)
            thread_el = col(row, "thread")
            state_el = col(row, "thread-state")
            weight_el = col(row, "weight")
            bt_el = col(row, "tagged-backtrace")
            thread_name = thread_el.get("fmt") if thread_el is not None else None
            is_running = bool(state_el is not None and
                              (state_el.get("fmt") or state_el.text or "")
                              .startswith("Running"))
            weight_ns = int_text(weight_el) or 0
            frames = []
            if bt_el is not None:
                for frame in bt_el.iter("frame"):
                    frame = resolve(frame)
                    if frame is None:
                        continue
                    frames.append((frame.get("name") or "",
                                   frame.get("addr") or ""))
            process_pid = None
            proc_el = col(row, "process")
            if proc_el is not None:
                pid_el = proc_el.find("pid")
                if pid_el is not None:
                    process_pid = int_text(pid_el)
            if pid_filter is not None and process_pid != pid_filter:
                continue
            if thread_name is None:
                continue
            yield sample_time_ns, thread_name, is_running, weight_ns, frames


def fmt_guest(guest):
    if guest is None:
        return "-"
    return f"0x{guest:08X}"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--trace", required=True, help="Path to the xctrace .trace bundle.")
    ap.add_argument("--log", required=True, help="Path to the xenia log with JitFunction lines.")
    ap.add_argument("--start", type=float, default=30.0, help="Keep samples at/after this many seconds.")
    ap.add_argument("--end", type=float, default=60.0, help="Keep samples before this many seconds.")
    ap.add_argument("--exe-name", default="xenia_canary", help="Process name to filter by.")
    args = ap.parse_args()

    trace_path = Path(args.trace).expanduser()
    log_path = Path(args.log).expanduser()
    if not trace_path.exists():
        sys.exit(f"trace not found: {trace_path}")
    if not log_path.exists():
        sys.exit(f"log not found: {log_path}")

    ranges = parse_jit_map(log_path)
    if not ranges:
        sys.exit(
            "no xenia.cpu.JitFunction lines found in the log; launch with "
            "--jit_host_pc_map=true"
        )

    with tempfile.TemporaryDirectory() as td:
        xml_path = Path(td) / "time-profile.xml"
        export_time_profile(trace_path, xml_path)
        sample_count = 0
        thread_cpu = {}
        thread_jit = {}
        thread_host = {}
        thread_host_leaves = {}
        guest_leaf = {}
        guest_incl = {}
        host_leaf = {}
        thunk_leaf = {}
        total_weight = 0
        unmapped_anon = 0
        start_ns = int(args.start * 1e9)
        end_ns = int(args.end * 1e9)
        for sample_time_ns, thread_name, is_running, weight_ns, frames in parse_samples(
            xml_path, None
        ):
            if sample_time_ns is None or not (start_ns <= sample_time_ns < end_ns):
                continue
            if not is_running or weight_ns == 0:
                continue
            sample_count += 1
            total_weight += weight_ns
            thread_cpu[thread_name] = thread_cpu.get(thread_name, 0) + weight_ns

            leaf_addr = None
            if frames:
                name, addr = frames[0]
                try:
                    # Instruments may mark arm64 PCs with the low bit set.
                    leaf_addr = int(addr, 16) & ~1
                except ValueError:
                    leaf_addr = None

            hit = lookup_jit(ranges, leaf_addr) if leaf_addr is not None else None
            if hit is not None:
                thread_jit[thread_name] = thread_jit.get(thread_name, 0) + weight_ns
                if hit.guest_start >= 0xFFFFFF00:
                    thunk_leaf[hit.name] = thunk_leaf.get(hit.name, 0) + weight_ns
                else:
                    guest_leaf[fmt_guest(hit.guest_start)] = (
                        guest_leaf.get(fmt_guest(hit.guest_start), 0) + weight_ns
                    )
            elif leaf_addr is not None and frames:
                thread_host[thread_name] = thread_host.get(thread_name, 0) + weight_ns
                leaf_sym = frames[0][0] or f"0x{leaf_addr:x}"
                if leaf_sym.startswith("0x"):
                    unmapped_anon += weight_ns
                host_leaf[leaf_sym] = host_leaf.get(leaf_sym, 0) + weight_ns
                per_thread = thread_host_leaves.setdefault(thread_name, {})
                per_thread[leaf_sym] = per_thread.get(leaf_sym, 0) + weight_ns

            # Inclusive guest attribution: any frame inside a JIT range.
            any_jit = False
            for name, addr in frames:
                if not addr:
                    continue
                try:
                    addr_i = int(addr, 16) & ~1
                except ValueError:
                    continue
                r = lookup_jit(ranges, addr_i)
                if r is None:
                    continue
                any_jit = True
                if r.guest_start < 0xFFFFFF00:
                    g = fmt_guest(r.guest_start)
                    guest_incl[g] = guest_incl.get(g, 0) + weight_ns
            if not any_jit:
                pass

        total_s = total_weight / 1e9
        wall = args.end - args.start
        guest_total = sum(guest_leaf.values())
        host_total = sum(host_leaf.values())
        thunk_total = sum(thunk_leaf.values())
        if total_weight and unmapped_anon / total_weight > 0.10:
            print(f"WARNING: {unmapped_anon / 1e9:.2f} s "
                  f"({100 * unmapped_anon / total_weight:.1f}%) of leaf samples "
                  "are unmapped anonymous addresses - the JIT map in the log "
                  "does not match this trace (different launch, ASLR differs). "
                  "Re-run tools/macos_cpu_trace.py and analyze the resulting "
                  "trace+log pair.")
        print(f"JIT ranges: {len(ranges)}")
        print(f"Samples kept: {sample_count}  ({sample_count / wall:.0f}/s)")
        print(f"Aggregate CPU in window: {total_s:.3f} s  "
              f"({total_s / wall:.3f} cores avg)")
        print(f"Leaf split: guest JIT {guest_total / 1e9:.3f} s "
              f"({100 * guest_total / total_weight:.1f}%), "
              f"host {host_total / 1e9:.3f} s "
              f"({100 * host_total / total_weight:.1f}%), "
              f"A64 thunks {thunk_total / 1e9:.3f} s "
              f"({100 * thunk_total / total_weight:.1f}%)")
        print()
        print("=== Host threads (running-only CPU, with JIT/host leaf split) ===")
        for name, w in sorted(thread_cpu.items(), key=lambda kv: -kv[1]):
            jit = thread_jit.get(name, 0)
            host = thread_host.get(name, 0)
            print(f"{name:<40} {w / 1e9:7.3f} s  {100 * w / total_weight:6.2f}%"
                  f"  (jit {jit / 1e9:6.3f} s, host {host / 1e9:6.3f} s)")
        print()
        print("=== Top guest JIT leaves (leaf CPU) ===")
        for g, w in sorted(guest_leaf.items(), key=lambda kv: -kv[1])[:25]:
            print(f"{g:<18} {w / 1e9:7.3f} s  {100 * w / total_weight:6.2f}%")
        print()
        print("=== Top guest JIT inclusive (any frame in function) ===")
        for g, w in sorted(guest_incl.items(), key=lambda kv: -kv[1])[:25]:
            print(f"{g:<18} {w / 1e9:7.3f} s  {100 * w / total_weight:6.2f}%")
        print()
        print("=== A64 transition helpers (leaf CPU) ===")
        for t, w in sorted(thunk_leaf.items(), key=lambda kv: -kv[1]):
            print(f"{t:<40} {w / 1e9:7.3f} s  {100 * w / total_weight:6.2f}%")
        print()
        print("=== Top host leaves (non-JIT) ===")
        for h, w in sorted(host_leaf.items(), key=lambda kv: -kv[1])[:25]:
            print(f"{h:<60} {w / 1e9:7.3f} s  {100 * w / total_weight:6.2f}%")
        print()
        print("=== Top host leaves of the hottest guest thread(s) ===")
        top_threads = sorted(thread_cpu.items(), key=lambda kv: -kv[1])[:3]
        for name, _ in top_threads:
            leaves = thread_host_leaves.get(name, {})
            print(f"\n{name}")
            for h, w in sorted(leaves.items(), key=lambda kv: -kv[1])[:12]:
                print(f"    {h:<55} {w / 1e9:7.3f} s  {100 * w / max(thread_cpu[name], 1):5.1f}% of thread")


if __name__ == "__main__":
    main()
