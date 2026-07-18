#!/usr/bin/env python3

# Copyright 2026 Ben Vanik. All Rights Reserved.

"""Launch and trace the macOS Forza Horizon stutter profiling scenario."""

from __future__ import annotations

import argparse
import datetime as dt
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import time


REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_COUNTERS = [
    "apu/sdl/underruns",
    "apu/sdl/frames_queued",
    "apu/sdl/frames_dropped",
    "apu/xma/kick_continued_async",
    "gpu/vulkan/pipeline_cache/queued_blocking",
    "gpu/vulkan/pipeline_cache/queued_nonblocking",
    "gpu/vulkan/pipeline_cache/busy_threads",
    "gpu/texture_cache/textures_to_load_last",
    "gpu/texture_cache/textures_created",
    "gpu/texture_cache/textures_uploaded",
    "gpu/texture_cache/textures_uploaded_last_frame",
    "gpu/texture_cache/vulkan/load_dispatches_last_frame",
    "gpu/texture_cache/vulkan/load_dispatch_groups_last_frame",
    "gpu/texture_cache/vulkan/upload_copy_commands_last_frame",
    "gpu/texture_cache/vulkan/upload_copy_regions_last_frame",
    "gpu/texture_cache/vulkan/upload_bytes_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_materializations_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_materialized_bytes_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_rgba8_attempts_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_rgb10a2_attempts_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_other_format_attempts_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_invalid_inputs_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_unsupported_format_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_rgb10a2_size_limit_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_storage_unsupported_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_exact_match_misses_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_storage_view_failures_last_frame",
    "gpu/texture_cache/vulkan/direct_resolve_descriptor_failures_last_frame",
    "gpu/vulkan/rt/resolve_copy_dispatches_last_frame",
    "gpu/vulkan/rt/resolve_copy_dispatch_groups_last_frame",
    "gpu/vulkan/rt/resolve_fsi_clear_dispatches_last_frame",
    "gpu/vulkan/rt/resolve_fsi_clear_dispatch_groups_last_frame",
    "gpu/vulkan/rt/host_depth_store_dispatches_last_frame",
    "gpu/vulkan/rt/host_depth_store_dispatch_groups_last_frame",
    "gpu/vulkan/rt/dump_dispatches_last_frame",
    "gpu/vulkan/rt/dump_dispatch_groups_last_frame",
    "gpu/vulkan/rt/dump_skips_last_frame",
    "gpu/vulkan/rt/direct_resolve_materialization_attempts_last_frame",
    "gpu/vulkan/rt/direct_resolve_materializations_last_frame",
    "gpu/vulkan/rt/direct_resolve_no_clear_dispatches_last_frame",
    "gpu/vulkan/rt/direct_resolve_clear_depth_dispatches_last_frame",
    "gpu/vulkan/rt/direct_resolve_clear_color_dispatches_last_frame",
    "gpu/vulkan/rt/direct_resolve_source_current_attachment_dispatches_last_frame",
    "gpu/vulkan/rt/direct_resolve_source_active_attachment_dispatches_last_frame",
    "gpu/vulkan/rt/direct_resolve_in_render_pass_dispatches_last_frame",
    "gpu/vulkan/render_pass_begins_last_frame",
    "gpu/vulkan/render_pass_reuses_last_frame",
    "gpu/vulkan/render_pass_ends_last_frame",
    "gpu/vulkan/render_pass_switch_ends_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_cp_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_rt_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_texture_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_shared_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_producer_cp_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_producer_primitive_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_producer_rt_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_producer_texture_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_producer_shared_last_frame",
    "gpu/vulkan/render_pass_barrier_ends_producer_mixed_last_frame",
    "gpu/vulkan/render_pass_submission_ends_last_frame",
    "gpu/vulkan/barriers_flushed_last_frame",
    "gpu/vulkan/buffer_memory_barriers_last_frame",
    "gpu/vulkan/image_memory_barriers_last_frame",
    "gpu/vulkan/copy_buffer_gamma_ramp_last_frame",
    "gpu/vulkan/copy_buffer_memexport_last_frame",
    "gpu/vulkan/copy_buffer_readback_resolve_last_frame",
    "gpu/vulkan/copy_buffer_fast_readback_last_frame",
    "gpu/pm4/wait_reg_mem_spins",
]

PRESETS = {
    "baseline": [],
    "xma-sync-1": ["--xma_context_sync_wait_ms=1"],
    "xma-sync-2": ["--xma_context_sync_wait_ms=2"],
    "xma-blocking": ["--xma_context_sync_wait_ms=-1"],
    "pipeline-sync": ["--async_shader_compilation=false"],
    "pipeline-threads-4": ["--vulkan_pipeline_creation_threads=4"],
    "pm4-yield-1": ["--pm4_wait_reg_mem_yield_interval=1"],
    "pm4-yield-16": ["--pm4_wait_reg_mem_yield_interval=16"],
    "a64-stack-sync-off": ["--a64_enable_host_guest_stack_synchronization=false"],
}


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=(
            "Run the standard macOS Forza Horizon profiling configuration and "
            "optionally collect an Instruments trace."
        )
    )
    parser.add_argument(
        "--iso",
        default="../forzaHorizon.iso",
        help="Path to the Forza Horizon ISO, relative to the repo root by default.",
    )
    parser.add_argument(
        "--exe",
        default="build/bin/macOS/Release/xenia_canary",
        help="Xenia executable path, relative to the repo root by default.",
    )
    parser.add_argument(
        "--output-dir",
        default="/private/tmp/xenia_forza_profile",
        help="Directory where logs, traces, and notes are written.",
    )
    parser.add_argument(
        "--preset",
        choices=sorted(PRESETS),
        default="baseline",
        help="A/B profiling preset to append to the baseline launch flags.",
    )
    parser.add_argument(
        "--build",
        action="store_true",
        help="Build the Release xenia_canary target before launching.",
    )
    parser.add_argument(
        "--vsync",
        action=argparse.BooleanOptionalAction,
        default=True,
        help="Enable Xenia presentation synchronization (default: enabled).",
    )
    parser.add_argument(
        "--trace",
        action="store_true",
        help="Capture an xctrace Instruments run while Xenia is open.",
    )
    parser.add_argument(
        "--trace-mode",
        choices=("attach", "launch-window"),
        default="launch-window",
        help=(
            "attach launches Xenia first and attaches after --trace-delay; "
            "launch-window launches Xenia under xctrace and keeps the final "
            "--trace-time window after --trace-delay warmup."
        ),
    )
    parser.add_argument(
        "--trace-template",
        default="",
        help="Explicit xctrace template. Defaults to Game Performance, then Metal System Trace, then Time Profiler.",
    )
    parser.add_argument(
        "--trace-time",
        default="5m",
        help="xctrace time limit, such as 60s, 2m, or 5m.",
    )
    parser.add_argument(
        "--trace-finalize-timeout",
        type=float,
        default=45.0,
        help=(
            "Seconds to wait after the trace time limit for xctrace to finish "
            "writing before terminating it."
        ),
    )
    parser.add_argument(
        "--trace-delay",
        type=float,
        default=20.0,
        help="Seconds to wait after launching Xenia before attaching xctrace.",
    )
    parser.add_argument(
        "--trace-wait-for-enter",
        action="store_true",
        help=(
            "In attach mode, launch Xenia and wait for Enter before starting "
            "xctrace. This replaces --trace-delay so a reproducible scene can "
            "be positioned manually."
        ),
    )
    parser.add_argument(
        "--allow-heavy-attached-metal-trace",
        action="store_true",
        help=(
            "Allow Metal System Trace in attach mode despite its risk of "
            "unbounded trace growth and stalled finalization."
        ),
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print the commands and write notes without launching anything.",
    )
    parser.add_argument(
        "--keep-instruments-temp",
        action="store_true",
        help="Keep Instruments instruments*.ktrace scratch files left in the temp directory.",
    )
    parser.add_argument(
        "--keep-failed-trace",
        action="store_true",
        help="Keep incomplete xenia_forza.trace bundles when xctrace fails before saving them.",
    )
    parser.add_argument(
        "xenia_args",
        nargs=argparse.REMAINDER,
        help="Extra arguments passed to Xenia after '--'.",
    )
    return parser.parse_args()


def resolve_repo_path(path: str) -> Path:
    candidate = Path(path).expanduser()
    if not candidate.is_absolute():
        candidate = REPO_ROOT / candidate
    return candidate.resolve()


def timestamp() -> str:
    return dt.datetime.now().strftime("%Y%m%d-%H%M%S")


def run_dir_for(output_dir: str, preset: str) -> Path:
    run_dir = Path(output_dir).expanduser() / f"forza-{preset}-{timestamp()}"
    run_dir.mkdir(parents=True, exist_ok=True)
    return run_dir


def instruments_temp_files() -> set[Path]:
    return set(Path(os.getenv("TMPDIR", "/tmp")).glob("instruments*.ktrace"))


def cleanup_instruments_temp_files(before: set[Path]) -> None:
    for path in sorted(instruments_temp_files() - before):
        try:
            size_mb = path.stat().st_size / (1024 * 1024)
            path.unlink()
            print(f"Removed Instruments temp file: {path} ({size_mb:.1f} MiB)")
        except FileNotFoundError:
            continue
        except OSError as exc:
            print(f"warning: failed to remove Instruments temp file {path}: {exc}", file=sys.stderr)


def build_release() -> None:
    subprocess.run(
        ["cmake", "--build", "build", "--target", "xenia_canary", "--config", "Release"],
        cwd=REPO_ROOT,
        check=True,
    )


def list_xctrace_templates() -> str:
    result = subprocess.run(
        ["xcrun", "xctrace", "list", "templates"],
        cwd=REPO_ROOT,
        check=False,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    return result.stdout


def choose_trace_template(explicit_template: str) -> str:
    if explicit_template:
        return explicit_template
    templates = list_xctrace_templates()
    for candidate in ("Game Performance", "Metal System Trace", "Time Profiler"):
        if candidate in templates:
            return candidate
    return "Time Profiler"


def xenia_command(
    exe: Path,
    iso: Path,
    preset: str,
    extra_args: list[str],
    *,
    vsync: bool = True,
) -> list[str]:
    command = [
        str(exe),
        "--gpu=vulkan",
        "--apu=sdl",
        "--show_profiler=true",
        f"--vsync={'true' if vsync else 'false'}",
        "--framerate_limit=0",
        "--keyboard=true",
        "--keyboard_user_index=0",
        "--log_file=stdout",
    ]
    command.extend(PRESETS[preset])
    command.extend(arg for arg in extra_args if arg != "--")
    command.append(str(iso))
    return command


def write_notes(run_dir: Path, preset: str, command: list[str], trace_path: Path | None) -> None:
    notes_path = run_dir / "notes.md"
    trace_text = str(trace_path) if trace_path else "not captured"
    counter_list = "\n".join(f"- `{counter}`:" for counter in DEFAULT_COUNTERS)
    notes = f"""# Forza Horizon macOS Stutter Profile

Preset: `{preset}`

Command:

```sh
{" ".join(command)}
```

Trace: `{trace_text}`

## Repro

- Scene / route:
- Cold or warm run:
- First-time hitch or repeated hitch:
- Approximate time of hitch:

## Counters At Hitch

{counter_list}

## Diagnosis

- Audio path if `apu/sdl/underruns` rises while GPU counters stay quiet.
- Pipeline path if Vulkan pipeline queue or busy-thread counters spike.
- Texture path if texture creation/upload counters spike.
- PM4 wait path if `gpu/pm4/wait_reg_mem_spins` climbs around hitches.
- ARM64 JIT path if Instruments samples land in A64 thunks, `CallNativeSafe`, stackpoint sync, or fallback helpers.
"""
    notes_path.write_text(notes, encoding="utf-8")


def start_attached_trace(
    template: str,
    time_limit: str,
    output: Path,
    log_file,
    *,
    pid: int | None = None,
) -> subprocess.Popen:
    attach_target = str(pid) if pid is not None else "xenia_canary"
    return subprocess.Popen(
        [
            "xcrun",
            "xctrace",
            "record",
            "--template",
            template,
            "--attach",
            attach_target,
            "--time-limit",
            time_limit,
            "--output",
            str(output),
        ],
        cwd=REPO_ROOT,
        stdout=log_file,
        stderr=subprocess.STDOUT,
    )


def format_duration_seconds(seconds: float) -> str:
    if seconds.is_integer():
        return f"{int(seconds)}s"
    return f"{seconds:.3f}s"


def start_launch_window_trace(
    template: str,
    warmup_seconds: float,
    window_duration: str,
    output: Path,
    log_file,
    xenia_log_path: Path,
    env: dict[str, str],
    command: list[str],
) -> subprocess.Popen:
    window_seconds = parse_duration_seconds(window_duration)
    if window_seconds is None:
        raise ValueError(f"Unsupported --trace-time value: {window_duration}")

    time_limit = format_duration_seconds(warmup_seconds + window_seconds)
    xctrace_command = [
        "xcrun",
        "xctrace",
        "record",
        "--template",
        template,
        "--time-limit",
        time_limit,
        "--window",
        window_duration,
        "--output",
        str(output),
        "--env",
        f"DYLD_LIBRARY_PATH={env['DYLD_LIBRARY_PATH']}",
        "--target-stdout",
        str(xenia_log_path),
        "--launch",
        "--",
    ]
    xctrace_command.extend(command)
    return subprocess.Popen(
        xctrace_command,
        cwd=REPO_ROOT,
        stdout=log_file,
        stderr=subprocess.STDOUT,
    )


def parse_duration_seconds(value: str) -> float | None:
    match = re.fullmatch(r"\s*(\d+(?:\.\d+)?)\s*([smhSMH]?)\s*", value)
    if not match:
        return None

    duration = float(match.group(1))
    unit = match.group(2).lower()
    if unit == "m":
        return duration * 60.0
    if unit == "h":
        return duration * 60.0 * 60.0
    return duration


def is_metal_system_trace(template: str) -> bool:
    return template.casefold() == "metal system trace"


def trace_was_saved(trace_path: Path, xctrace_log_path: Path) -> bool:
    if not trace_path.exists():
        return False
    if not (trace_path / "form.template").exists():
        return False
    try:
        log_text = xctrace_log_path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return False
    return "Output file saved as:" in log_text


def cleanup_failed_trace(trace_path: Path) -> None:
    if not trace_path.exists():
        return
    try:
        size_mb = sum(path.stat().st_size for path in trace_path.rglob("*") if path.is_file())
        shutil.rmtree(trace_path)
        print(f"Removed incomplete trace bundle: {trace_path} ({size_mb / (1024 * 1024):.1f} MiB)")
    except OSError as exc:
        print(f"warning: failed to remove incomplete trace bundle {trace_path}: {exc}", file=sys.stderr)


def stop_trace(process: subprocess.Popen, timeout_seconds: float = 90.0) -> int:
    if process.poll() is None:
        process.send_signal(signal.SIGINT)

    deadline = time.monotonic() + timeout_seconds
    interrupt_count = 0
    while process.poll() is None:
        try:
            return process.wait(timeout=1)
        except subprocess.TimeoutExpired:
            if time.monotonic() >= deadline:
                print(
                    "xctrace did not finish after being asked to stop; "
                    "terminating it. The trace bundle may be incomplete.",
                    file=sys.stderr,
                )
                process.terminate()
                try:
                    return process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    return process.wait()
            continue
        except KeyboardInterrupt:
            interrupt_count += 1
            if interrupt_count == 1:
                print(
                    "xctrace is not stopping; terminating it. The trace "
                    "bundle may be incomplete.",
                    file=sys.stderr,
                )
                process.terminate()
                deadline = min(deadline, time.monotonic() + 10.0)
            else:
                print(
                    "xctrace is still unresponsive; killing it now.",
                    file=sys.stderr,
                )
                process.kill()
                return process.wait()
    return process.returncode


def wait_for_trace_completion(
    process: subprocess.Popen,
    trace_time: str,
    finalize_timeout_seconds: float,
) -> int:
    trace_seconds = parse_duration_seconds(trace_time)
    deadline = (
        time.monotonic() + trace_seconds + finalize_timeout_seconds
        if trace_seconds is not None
        else None
    )
    warned = False
    while process.poll() is None:
        try:
            return process.wait(timeout=1)
        except subprocess.TimeoutExpired:
            if deadline is not None and time.monotonic() >= deadline:
                print(
                    "xctrace did not exit after the trace time limit plus "
                    f"{finalize_timeout_seconds:g}s finalize timeout; stopping it.",
                    file=sys.stderr,
                )
                return stop_trace(process, timeout_seconds=15.0)
            continue
        except KeyboardInterrupt:
            if not warned:
                print(
                    "xctrace is recording; wait for the time limit to finish, "
                    "or press Ctrl-C again to abort the trace.",
                    file=sys.stderr,
                )
                warned = True
                continue
            raise
    return process.returncode


def wait_for_trace_delay(process: subprocess.Popen, delay_seconds: float) -> bool:
    """Returns true if the target is still running after the delay."""
    if delay_seconds <= 0:
        return process.poll() is None

    deadline = time.monotonic() + delay_seconds
    while process.poll() is None:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return True
        time.sleep(min(1.0, remaining))
    return False


def main() -> int:
    args = parse_args()
    if args.trace_wait_for_enter and (
        not args.trace or args.trace_mode != "attach"
    ):
        print(
            "error: --trace-wait-for-enter requires --trace-mode attach",
            file=sys.stderr,
        )
        return 2
    exe = resolve_repo_path(args.exe)
    iso = resolve_repo_path(args.iso)
    run_dir = run_dir_for(args.output_dir, args.preset)
    trace_path = run_dir / "xenia_forza.trace" if args.trace else None

    if not exe.exists():
        print(f"error: executable not found: {exe}", file=sys.stderr)
        return 1
    if not iso.exists():
        print(f"error: ISO not found: {iso}", file=sys.stderr)
        return 1

    if args.build and not args.dry_run:
        build_release()

    command = xenia_command(
        exe, iso, args.preset, args.xenia_args, vsync=args.vsync
    )
    write_notes(run_dir, args.preset, command, trace_path)

    env = os.environ.copy()
    dyld_paths = ["/opt/homebrew/lib"]
    if env.get("DYLD_LIBRARY_PATH"):
        dyld_paths.append(env["DYLD_LIBRARY_PATH"])
    env["DYLD_LIBRARY_PATH"] = os.pathsep.join(dyld_paths)

    print(f"Run directory: {run_dir}")
    print("Xenia command:")
    print(" ".join(command))
    if args.trace:
        template = choose_trace_template(args.trace_template)
        if (
            args.trace_mode == "attach"
            and is_metal_system_trace(template)
            and not args.allow_heavy_attached_metal_trace
        ):
            print(
                "error: attached Metal System Trace is disabled because it "
                "can keep recording while finalization is stalled and create "
                "multi-gigabyte incomplete traces. Use launch-window mode, "
                "a Time Profiler attachment, or explicitly pass "
                "--allow-heavy-attached-metal-trace to accept the risk.",
                file=sys.stderr,
            )
            return 2
        print(f"xctrace template: {template}")
        print(f"xctrace output: {trace_path}")
        print(f"xctrace mode: {args.trace_mode}")
        if args.trace_wait_for_enter:
            print("xctrace will wait for Enter before attaching.")
        elif args.trace_delay > 0 and args.trace_mode == "attach":
            print(f"xctrace attach delay: {args.trace_delay:g}s")
        elif args.trace_delay > 0:
            print(f"xctrace warmup before kept window: {args.trace_delay:g}s")
        if args.trace_delay >= 300:
            print(
                "warning: --trace-delay is in seconds; this will wait a long "
                "time before recording starts.",
                file=sys.stderr,
            )
        trace_seconds = parse_duration_seconds(args.trace_time)
        if (
            trace_seconds is not None
            and trace_seconds > 90
            and is_metal_system_trace(template)
        ):
            print(
                "warning: Metal System Trace windows over 90s can produce huge "
                "raw traces and may fail to finalize on this machine. Use a "
                "shorter Metal window around the hitch, or Time Profiler for "
                "longer CPU captures.",
                file=sys.stderr,
            )
    if args.dry_run:
        return 0

    log_path = run_dir / "xenia.log"
    xctrace_log_path = run_dir / "xctrace.log"
    trace_process = None
    trace_log_file = None
    instruments_temp_before = instruments_temp_files() if args.trace else set()
    if args.trace and args.trace_mode == "launch-window":
        trace_time_seconds = parse_duration_seconds(args.trace_time)
        if trace_time_seconds is None:
            print(f"error: unsupported --trace-time value: {args.trace_time}", file=sys.stderr)
            return 1

        trace_log_file = xctrace_log_path.open("w", encoding="utf-8")
        try:
            trace_process = start_launch_window_trace(
                template,
                args.trace_delay,
                args.trace_time,
                trace_path,
                trace_log_file,
                log_path,
                env,
                command,
            )
            total_seconds = args.trace_delay + trace_time_seconds
            total_time = format_duration_seconds(total_seconds)
            print(
                f"xctrace launched Xenia for {total_time}; keeping the final "
                f"{args.trace_time} window."
            )
            print("This mode exits Xenia when the trace time limit is reached.")
            trace_exit = wait_for_trace_completion(
                trace_process,
                total_time,
                args.trace_finalize_timeout,
            )
            trace_process = None
            trace_log_file.close()
            trace_log_file = None
            if trace_exit == 0:
                print(f"xctrace finished: {trace_path}")
            elif trace_was_saved(trace_path, xctrace_log_path):
                print(
                    f"xctrace saved a readable trace despite exit code {trace_exit}: "
                    f"{trace_path}"
                )
                trace_exit = 0
            else:
                print(
                    f"xctrace exited with code {trace_exit}; see {xctrace_log_path}",
                    file=sys.stderr,
                )
                if not args.keep_failed_trace:
                    cleanup_failed_trace(trace_path)
            return trace_exit
        except KeyboardInterrupt:
            if trace_process:
                return stop_trace(trace_process)
            return 130
        finally:
            if trace_process:
                stop_trace(trace_process)
            if trace_log_file:
                trace_log_file.close()
            if not args.keep_instruments_temp:
                cleanup_instruments_temp_files(instruments_temp_before)

    with log_path.open("w", encoding="utf-8") as log_file:
        process = subprocess.Popen(
            command,
            cwd=REPO_ROOT,
            env=env,
            stdout=log_file,
            stderr=subprocess.STDOUT,
        )
        try:
            if args.trace:
                if args.trace_wait_for_enter:
                    print(
                        "Position Xenia at the measurement scene, stop input, "
                        "then press Enter to start xctrace."
                    )
                    try:
                        input()
                    except EOFError:
                        print(
                            "error: standard input closed while waiting to "
                            "start xctrace",
                            file=sys.stderr,
                        )
                        return 2
                    target_running = process.poll() is None
                else:
                    if args.trace_delay > 0:
                        print(
                            f"Waiting {args.trace_delay:g}s before starting "
                            "xctrace..."
                        )
                    target_running = wait_for_trace_delay(
                        process, args.trace_delay
                    )
                if target_running:
                    trace_log_file = xctrace_log_path.open("w", encoding="utf-8")
                    trace_process = start_attached_trace(
                        template, args.trace_time, trace_path, trace_log_file,
                        pid=process.pid,
                    )
                    print(
                        f"xctrace recording for up to {args.trace_time}; "
                        "wait for this to finish before pressing Ctrl-C."
                    )
                    trace_exit = wait_for_trace_completion(
                        trace_process,
                        args.trace_time,
                        args.trace_finalize_timeout,
                    )
                    trace_process = None
                    if trace_exit == 0:
                        print(f"xctrace finished: {trace_path}")
                    else:
                        print(
                            f"xctrace exited with code {trace_exit}; see "
                            f"{xctrace_log_path}",
                            file=sys.stderr,
                        )
                        if not args.keep_failed_trace:
                            cleanup_failed_trace(trace_path)
                    if process.poll() is None:
                        print("Xenia is still running; exit it when done.")
            return process.wait()
        except KeyboardInterrupt:
            if trace_process:
                stop_trace(trace_process, timeout_seconds=15.0)
                trace_process = None
                if (
                    trace_path
                    and not args.keep_failed_trace
                    and not trace_was_saved(trace_path, xctrace_log_path)
                ):
                    cleanup_failed_trace(trace_path)
            if process.poll() is None:
                process.send_signal(signal.SIGINT)
            return process.wait()
        finally:
            if trace_process:
                stop_trace(trace_process)
            if trace_log_file:
                trace_log_file.close()
            if not args.keep_instruments_temp:
                cleanup_instruments_temp_files(instruments_temp_before)


if __name__ == "__main__":
    sys.exit(main())
