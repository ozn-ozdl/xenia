#!/usr/bin/env python3

# Copyright 2026 Ben Vanik. All Rights Reserved.

"""Capture a Time Profiler CPU trace of xenia_canary with JIT mapping.

The validated per-title performance config (e.g. 4D5309C9/xenia.config.toml)
supplies the GPU/frame-rate settings; this script only adds the profiling
flags needed to make the CPU trace analyzable:

  --jit_host_pc_map=true            logs guest->host ranges (JIT symbolication)
  --vulkan_log_frame_counters=true  logs xenia's per-frame GPU attribution
  --log_file=<run>/xenia.log        captures both into one file

Flow:
  1. Launch xenia_canary (Release) with the Forza ISO.
  2. Wait until you press Enter once the game is positioned at a
     representative scene (driving vs wall scene differ in limiter).
  3. Attach 'Time Profiler' for --trace-time (default 30 s).
  4. Analyze with tools/macos_cpu_profile.py.

Measurement methodology (from docs/forza_macos_performance_experiments.md):
For stutter/hitch studies, prefer a PARKED or repeatable replay-like scene with
a fixed camera and NO asset-loading transitions during the capture. Active
driving produces single-frame GPU spikes (40-90 ms, normal for Forza) and
>100 ms streaming stalls that are capture artifacts, not emulator stutter.
For steady-state limiter studies, use --counter-interval=5 to correlate frame
counters with spikes.

Note: xenia command-line flags override the per-title config, so this script
deliberately does NOT pass --framerate_limit or the validated GPU flags - the
config is left in effect to reproduce the exact scenario under test.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import time


REPO_ROOT = Path(__file__).resolve().parents[1]


def parse_args() -> argparse.Namespace:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--iso", default=str(REPO_ROOT.parent / "forzaHorizon.iso"),
                   help="Path to the Forza Horizon ISO.")
    p.add_argument("--exe", default=str(REPO_ROOT / "build/bin/macOS/Release/xenia_canary"),
                   help="xenia_canary executable.")
    p.add_argument("--output-dir", default="/private/tmp/xenia_cpu_trace",
                   help="Directory for logs/traces.")
    p.add_argument("--trace-time", default="30s",
                   help="Time Profiler recording length (e.g. 30s, 1m).")
    p.add_argument("--counter-interval", type=int, default=30,
                   help="vulkan_log_frame_counters_interval value.")
    p.add_argument("xenia_args", nargs=argparse.REMAINDER,
                   help="Extra flags passed to xenia after '--'.")
    return p.parse_args()


def main() -> int:
    args = parse_args()
    exe = Path(args.exe).expanduser()
    iso = Path(args.iso).expanduser()
    if not exe.exists():
        print(f"error: executable not found: {exe}", file=sys.stderr)
        return 1
    if not iso.exists():
        print(f"error: ISO not found: {iso}", file=sys.stderr)
        return 1

    run_dir = Path(args.output_dir).expanduser()
    run_dir.mkdir(parents=True, exist_ok=True)
    log_path = run_dir / "xenia.log"
    trace_path = run_dir / "xenia_forza.trace"
    xctrace_log_path = run_dir / "xctrace.log"

    command = [
        str(exe),
        "--gpu=vulkan",
        "--jit_host_pc_map=true",
        f"--vulkan_log_frame_counters=true",
        f"--vulkan_log_frame_counters_interval={args.counter_interval}",
        f"--log_file={log_path}",
    ]
    command.extend(a for a in args.xenia_args if a != "--")
    command.append(str(iso))

    print("Xenia command:")
    print(" ".join(command))
    print(f"Log: {log_path}")
    print(f"Trace: {trace_path}")

    env = __import__("os").environ.copy()
    dyld_paths = ["/opt/homebrew/lib"]
    existing = env.get("DYLD_LIBRARY_PATH")
    if existing:
        dyld_paths.append(existing)
    env["DYLD_LIBRARY_PATH"] = ":".join(dyld_paths)

    with log_path.open("w", encoding="utf-8") as log_file:
        process = subprocess.Popen(command, cwd=REPO_ROOT, env=env,
                                   stdout=log_file, stderr=subprocess.STDOUT)
        try:
            print("\nPosition the game at a representative scene, stop input, "
                  "then press Enter to start the 30 s Time Profiler capture.")
            print("NOTE: park the car / fix the camera and avoid area "
                  "transitions, or the capture will be polluted by streaming "
                  "spikes (see the script docstring).")
            try:
                input()
            except EOFError:
                print("error: stdin closed while waiting to start xctrace",
                      file=sys.stderr)
                return 2
            if process.poll() is not None:
                print("error: xenia exited before capture started",
                      file=sys.stderr)
                return 1
            with xctrace_log_path.open("w", encoding="utf-8") as xt:
                if trace_path.exists():
                    print(f"Removing stale trace: {trace_path}")
                    if trace_path.is_dir():
                        shutil.rmtree(trace_path)
                    else:
                        trace_path.unlink()
                print(f"Recording Time Profiler for {args.trace_time}...")
                trace = subprocess.Popen(
                    ["xcrun", "xctrace", "record", "--template", "Time Profiler",
                     "--attach", str(process.pid), "--time-limit", args.trace_time,
                     "--output", str(trace_path)],
                    cwd=REPO_ROOT, stdout=xt, stderr=subprocess.STDOUT,
                )
                try:
                    trace.wait()
                except KeyboardInterrupt:
                    trace.send_signal(subprocess.signal.SIGINT)
                    trace.wait()
            if trace_path.exists():
                print(f"\nTrace saved: {trace_path}")
                print("Analyze with:\n"
                      f"  python3 tools/macos_cpu_profile.py --trace {trace_path} "
                      f"--log {log_path} --start 5 --end 30")
            else:
                print("Trace not saved; see " + str(xctrace_log_path), file=sys.stderr)
            if process.poll() is None:
                print("Xenia is still running; exit it when done.")
            return process.wait()
        except KeyboardInterrupt:
            if process.poll() is None:
                process.send_signal(subprocess.signal.SIGINT)
            return process.wait()


if __name__ == "__main__":
    sys.exit(main())
