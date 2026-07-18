# macOS performance tuning (Vulkan / MoltenVK)

This document summarizes configuration and profile counters useful when
diagnosing frame stutter on macOS release builds.

## Recommended defaults (Canary macOS fork)

These values are tuned for MoltenVK and the threaded audio/GPU paths in this
tree:

| Cvar | Suggested value | Notes |
|------|-----------------|-------|
| `vsync` | `true` | Keeps guest vblank pacing; PM4 `WAIT_REG_MEM` uses yield (not sleep) on Mac when vsync is on. |
| `framerate_limit` | Generic: `0` with vsync; Forza: `120` | With vsync enabled and limit `0`, the frame limiter uses 60 Hz (playable cap 30 FPS). Set to 2× the desired FPS cap: `120` enables up to 60 FPS. Present mode is IMMEDIATE regardless; `vsync` does not affect Vulkan present-mode selection. |
| `xma_context_sync_wait_ms` | `0` (default on Mac) | Async XMA context kick — guest threads do not block on FFmpeg. Try `1`–`2` if audio crackles. |
| `use_dedicated_xma_thread` | `true` | Keep XMA decode off guest threads. |
| `async_shader_compilation` | `true` | Pipelines compile in the background; blocking waits only for draws that need a ready pipeline. |
| `vulkan_pipeline_creation_threads` | `-1` | Auto (about 75% of logical cores). Set `0` only when debugging pipeline issues. |
| `pm4_wait_reg_mem_yield_interval` | `8` | macOS-only PM4 polling backoff. `1` restores yield-on-every-miss behavior; higher values reduce scheduler churn at the cost of short active polling bursts. |

### Forza Horizon validated configuration (4D5309C9)

In addition to the defaults above, the following per-title flags are validated
for Forza Horizon (confirmed by isolated HUD A/B, 2026-07-17). These are stored
in `~/Library/Application Support/Xenia/4D5309C9/xenia.config.toml`.

**GPU pipeline:**

| Cvar | Value | Impact |
|------|-------|--------|
| `vulkan_direct_fbo_resolves` | `true` | Direct FBO color resolves; CB GPU 37.5→31.9 ms (−14.8%) |
| `vulkan_direct_fbo_depth_resolves` | `true` | Direct depth resolves; further encoder reduction |
| `vulkan_direct_fbo_fast_4x_color_via_full` | `true` | Route fast 4× MSAA through full shader |
| `vulkan_direct_fbo_texture_materialization` | `true` | Write resolved targets into cached textures; CB GPU −13.7%, blit encoders −42% |
| `vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes` | `4194304` | 4 MiB per-target RGB10A2 materialization limit |

**CPU / JIT:**

| Cvar | Value | Impact |
|------|-------|--------|
| `a64_db16cyc_host_yield_interval` | `128` | Adaptive yield on guest delay groups; eliminates startup poll-stall |
| `a64_extern_call_lightweight_thunk` | `true` | Lightweight extern-call thunk; −2.4% on hottest guest thread |
| `a64_extern_call_literal_constants` | `true` | PC-relative extern-call constant loads |

**Code-level (always-on, no flag):**

| Change | Impact |
|--------|--------|
| Exact-resolve texture lookup index | `FindExactResolveTexture` 0.5–0.9 s → noise on GPU Commands thread |
| Eliminated redundant `mprotect` in guest trampolines | Two dead kernel calls per trampoline; `pthread_jit_write_protect_np` already handles W^X |

### Rejected experiments (kept flagged-off, do not repeat)

| Cvar | Reason |
|------|--------|
| `vulkan_dynamic_uniform_constants` | Host descriptor-write reduction real but added per-draw bind cost in command stream; pacing regressed, user-observed stutters |
| `vulkan_direct_fbo_resolve_in_render_pass` | MoltenVK input-attachment reads visually corrupt |
| `vulkan_resolve_skip_redundant_edram_dumps` | Covered-interval skip produced 0 skips in Forza |
| `a64_inline_guest_saverest_hir` | Duplicated register spills into 32K+ call sites with no measurable CPU win |

## Profile counters to watch

Enable the profiler overlay or inspect counter values when stutter occurs.
Counters should stay bounded during steady gameplay — monotonic growth often
indicates a leak or backlog.

## Forza Horizon profiling workflow

Use the helper from the repository root so each run gets its own log, trace, and
counter notes template:

```sh
python3 tools/macos_forza_profile.py --preset baseline --trace
```

By default this launches:

```sh
DYLD_LIBRARY_PATH=/opt/homebrew/lib ./build/bin/macOS/Release/xenia_canary \
  --gpu=vulkan \
  --apu=sdl \
  --show_profiler=true \
  --vsync=true \
  --framerate_limit=0 \
  --keyboard=true \
  --keyboard_user_index=0 \
  --log_file=stdout \
  ../forzaHorizon.iso
```

The helper writes run artifacts under `/private/tmp/xenia_forza_profile/`.
During the run, drive to the stutter, record the counter values in the generated
`notes.md`, and mark whether the hitch is first-time-only or repeats in the same
scene.

Trace mode defaults to `launch-window`. In that mode `--trace-delay` is a
warmup period, `--trace-time` is the kept tail window, and `xctrace` exits Xenia
when the time limit is reached. For example, this launches under Instruments,
lets the intro/game run for 100 seconds, and keeps the following 60 seconds:

```sh
python3 tools/macos_forza_profile.py --preset pipeline-threads-4 --trace \
  --trace-delay 100 \
  --trace-time 60s \
  --trace-template "Metal System Trace"
```

The older late-attach behavior is still available with `--trace-mode attach`,
but some Xcode/Instruments versions hang while finalizing attached Metal traces.
The helper removes new `instruments*.ktrace` scratch files left by Instruments
unless `--keep-instruments-temp` is passed.
Keep Metal System Trace windows short. On the tested machine, a 60 second
window finalized and exported successfully, while a 200 second Metal window
failed during finalization and produced an unreadable bundle. Use Time Profiler
for longer captures:

```sh
python3 tools/macos_forza_profile.py --preset pipeline-threads-4 --trace \
  --trace-delay 100 \
  --trace-time 5m \
  --trace-template "Time Profiler"
```

The log's early config dump is the loaded TOML config, not a full runtime dump
after command-line overrides. Trust the generated command in `notes.md` for
per-run overrides, and verify runtime behavior through the overlay counters or
the trace.

To capture manually instead of through the helper:

```sh
xcrun xctrace record --template "Game Performance" \
  --attach xenia_canary \
  --time-limit 5m \
  --output /private/tmp/xenia_forza_game_performance.trace
```

If that template is not available, run `xcrun xctrace list templates` and use
`Metal System Trace` or `Time Profiler`.

On some Xcode/Instruments versions, `Game Performance` records in a rolling
window even when a longer `--time-limit` is requested. If the exported table of
contents shows a short capture or misses the hitch, rerun with the hitch already
set up, lower `--trace-delay`, or use `--trace-template "Metal System Trace"` for
GPU scheduling/resource analysis.

### GPU / Vulkan

- `gpu/vulkan/descriptor_pools_full` — full transient descriptor pool pages.
- `gpu/vulkan/pipeline_cache/queued_blocking` — pipelines the GPU thread is waiting on.
- `gpu/vulkan/pipeline_cache/queued_nonblocking` — background pipeline queue depth.
- `gpu/vulkan/pipeline_cache/busy_threads` — pipeline creation worker threads active.
- `gpu/texture_cache/textures` — live cached textures.
- `gpu/texture_cache/textures_created` — new host textures (spikes = allocation churn).
- `gpu/texture_cache/textures_uploaded` — guest→host uploads per batch.
- `gpu/texture_cache/textures_to_load_last` — textures loaded in the latest `RequestTextures`.
- `gpu/pm4/wait_reg_mem_spins` — spins in `WAIT_REG_MEM` (high = GPU thread polling guest sync).

### Audio

- `apu/sdl/frames_queued` — SDL playback queue depth.
- `apu/sdl/frames_dropped` — frames dropped when the queue is full.
- `apu/sdl/underruns` — SDL callback had no frame (audio silence).
- `apu/xma/kick_continued_async` — XMA context kicks that did not finish within `xma_context_sync_wait_ms`.

## lldb sampling during a hitch

```text
(lldb) script import lldb
(lldb) script result = lldb.SBCommandReturnObject()
(lldb) script lldb.debugger.GetCommandInterpreter().HandleCommand("thread backtrace all -c 40", result)
(lldb) script open("/tmp/xenia_hang_bt.txt", "w").write(result.GetOutput() + result.GetError())
```

Check whether the `GPU Commands` thread is in `FindOrCreateTexture`,
`LoadTextureData`, `ConfigurePipeline`, or `ExecutePacketType3_WAIT_REG_MEM`.

## A/B tests

Run one preset at a time and compare against `baseline` in the same scene:

```sh
python3 tools/macos_forza_profile.py --preset xma-sync-1 --trace
python3 tools/macos_forza_profile.py --preset xma-sync-2 --trace
python3 tools/macos_forza_profile.py --preset xma-blocking --trace
python3 tools/macos_forza_profile.py --preset pipeline-sync --trace
python3 tools/macos_forza_profile.py --preset pipeline-threads-4 --trace
python3 tools/macos_forza_profile.py --preset pm4-yield-1 --trace
python3 tools/macos_forza_profile.py --preset pm4-yield-16 --trace
python3 tools/macos_forza_profile.py --preset a64-stack-sync-off --trace
```

1. **Audio vs GPU:** compare `xma_context_sync_wait_ms=0`, `1`, `2`, and `-1`; keep the lowest value that avoids audio starvation without guest-thread stalls.
2. **Pipelines:** compare async shader compilation with synchronous compilation, and compare automatic pipeline threads with `4`.
3. **PM4 waits:** compare `pm4-yield-1`, baseline (`8`), and `pm4-yield-16`; keep the lowest value that reduces `WAIT_REG_MEM` scheduler samples without increasing repeated hitches.
4. **ARM64 stack sync:** only compare `a64_enable_host_guest_stack_synchronization=false` after Instruments shows hot samples in stackpoint sync or A64 helper thunks.
5. **Vsync:** use `-- --vsync=false` as an extra Xenia arg only for targeted PM4 wait testing; compare `gpu/pm4/wait_reg_mem_spins`.

## Diagnosis guide

- If `apu/sdl/underruns` rises while GPU counters stay quiet, focus on XMA/SDL scheduling and audio queue depth.
- If `gpu/vulkan/pipeline_cache/queued_blocking` or `gpu/vulkan/pipeline_cache/busy_threads` spikes, focus on Vulkan pipeline compilation and MoltenVK pipeline cache reuse.
- If `gpu/texture_cache/textures_to_load_last`, `gpu/texture_cache/textures_created`, or `gpu/texture_cache/textures_uploaded` spikes, focus on texture allocation/upload churn.
- If `gpu/pm4/wait_reg_mem_spins` climbs around hitches, focus on PM4 wait polling and GPU command-thread scheduling.
- If Instruments shows hot samples in `a64` thunks, `CallNativeSafe`, stackpoint sync, or fallback helpers, focus on ARM64 JIT overhead.

## Trace triage notes

- Empty `potential-hangs` plus command-buffer completion gaps points to missed
  frame budget rather than an OS-detected hang.
- Empty `metal-resource-allocations` during the hitch argues against texture or
  render-target allocation churn for that capture window.
- `GPU Commands` samples in `ExecutePacketType3_WAIT_REG_MEM`,
  `vkQueueSubmit`, `MVKCommandEncoder`, or `MVKCmdPipelineBarrier` point at PM4
  wait polling, MoltenVK command encoding, or pipeline/barrier work.
- Samples in `MVKRenderPipelineCompiler` or
  `newRenderPipelineStateWithDescriptor` during the hitch make the next A/B run
  `pipeline-sync` and `pipeline-threads-4`.
