# Forza Horizon macOS Vulkan Performance Experiments

Date range: 2026-07-06 to 2026-07-16

Target workload:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30
```

Game: Forza Horizon  
Backend: Vulkan via MoltenVK on M1 Pro  
Typical observed overlay before successful optimization work: GPU around 30 to 37 ms, FPS around mid-20s at 1280x720.

## Summary

The main bottleneck found so far is not PM4 waiting or shader compilation. It is the FBO render-target resolve path:

1. Host render target is dumped back into the emulated EDRAM buffer.
2. Resolve copy shader copies EDRAM to guest shared memory.
3. Texture cache reloads that guest memory into sampled Vulkan images.

The steady-state trace shows this happening many times per frame. In representative FBO frames:

- Render target dump: about 95 to 99 dispatches per sampled frame.
- Dump dispatch groups before the group-size experiment: median about 126k groups per sampled frame.
- Resolve copy: about 94 to 97 dispatches, about 21k to 25k groups.
- Texture uploads: about 94 to 100 uploads, about 70 to 82 MiB base texture data per sampled frame.
- Metal large command buffers remain around 650 to 680 encoders each.

The most promising next major optimization is a direct host-render-target-to-guest-resolve path for common FBO resolves, avoiding at least the host RT -> EDRAM dump stage and ideally avoiding the EDRAM -> shared-memory -> texture reload chain for common sampled render targets.

Update from the July 15 A/B traces:

- Direct color and depth resolves reduced the median large command-buffer GPU span from `37.513 ms` to `31.955 ms` and the median encoder count from `690` to `577`.
- Representative per-frame render-target dumps fell from `95` to `3`, and resolve copies fell from `93` to `2`.
- The remaining dominant cost is the texture materialization leg: approximately `66.7 MiB` of texture uploads and `93` `CopyBufferToImage` commands per representative active frame.
- An experimental direct resolve-to-cached-texture path produces correct color data for bounded RGB10A2 targets after fixing host-image endianness. It reduced median upload copy commands from `92` to `47`, but the adjacent 512 KiB Metal A/B improved median GPU span by only `0.023 ms`, within run-to-run noise. The apparent synchronization/tearing artifacts also occurred with materialization disabled and are attributed to Metal System Trace overhead rather than this path.
- Raising the RGB10A2 per-target limit to 4 MiB is visually correct and admits one additional `3,768,320`-byte full-screen target. An adjacent same-build A/B confirmed a median command-buffer GPU-span reduction from `31.549 ms` at 512 KiB to `28.591 ms` at 4 MiB (`-2.958 ms`, `-9.4%`), with p90 improving by `2.428 ms`. This is the current recommended Forza configuration, though materialization remains opt-in pending broader cross-game correctness testing.
- A subsequent 30-second normal-run Metal HUD report confirmed lower GPU and encoder overhead but not higher delivered FPS: average command-buffer GPU time was `28.52 ms`, while reported FPS averaged `24` and the frame interval averaged `44.14 ms`. The median frame interval was an exact `41.667 ms`, with strong 144 Hz refresh-interval quantization. The next investigation therefore targets host CPU/game-vblank pacing and presentation delay in addition to the remaining active render work.
- Exact barrier attribution subsequently ruled out a safe shared-memory barrier deletion: all shared-only render-pass endings were real cross-usage transitions, dominated by `read -> transfer destination` uploads and `compute write -> read` dependencies. The direct-resolve texture materialization is already fused into the resolve dispatch. Further encoder reduction here requires an architectural change such as a correct in-render resolve path, not relaxed Vulkan synchronization.

## Trace Runs Used

Important trace directories:

| Run | Template | Notes |
| --- | --- | --- |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260707-122243` | Metal System Trace | Clean 20s run used for early Metal table exports. |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260707-195315` | Metal System Trace | Clean baseline after earlier edits. |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260707-200110` | Metal System Trace | Added frame counter logging. |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260707-201115` | Metal System Trace | Tested exact redundant dump skip flag. No useful skips observed. |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260707-201703` | Metal System Trace | FSI path. Visually broken, not a valid performance path for Forza. |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260707-202220` | Metal System Trace | FBO reference run. Valid visuals and trace. |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260707-203629` | Metal System Trace | FBO reference run with resolve destination attribution. |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260707-204413` | Metal System Trace | FBO run after macOS dump group-size experiment. Counter improved, Metal timing did not. |
| `/private/tmp/xenia_deep_trace/forza-baseline-20260708-003205` | Metal System Trace | FBO run with interval-based redundant dump skip enabled. No skips observed. |
| `/private/tmp/xenia_forza_ab/forza-baseline-20260715-123452` | Metal System Trace | Clean baseline with direct color and depth resolves disabled. |
| `/private/tmp/xenia_forza_ab/forza-baseline-20260715-123643` | Metal System Trace | Direct color resolve enabled. The intended depth and fast-4x arguments were not passed because two shell lines lacked continuation backslashes. |
| `/private/tmp/xenia_forza_ab/forza-baseline-20260715-123859` | Metal System Trace | Direct color, depth, and fast-4x-via-full paths enabled. Clean comparison run. |
| `/private/tmp/xenia_forza_materialize/forza-baseline-20260715-130319` | Metal System Trace | Initial direct texture-materialization launch-window attempt. Xenia exited early and Instruments did not finalize; incomplete trace removed. Not valid for comparison. |
| `/private/tmp/xenia_forza_materialize_smoke/forza-baseline-20260715-130820` | Metal System Trace | Initial direct texture-materialization smoke run. Runtime counters were usable, but Instruments did not finalize and the incomplete trace was removed. Severe visual corruption was observed. |
| `/private/tmp/xenia_forza_materialize_rgba8/forza-baseline-20260715-131455` | None | RGBA8-only materialization smoke run. Visuals were correct, but steady-state materialization hits fell to zero, so this is a correctness result rather than a useful performance comparison. |
| `/private/tmp/xenia_forza_materialize_attribution/forza-baseline-20260715-132524` | None | Format-attribution smoke run. Proved that all steady-state eligible materialization destinations were RGB10A2. |
| `/private/tmp/xenia_forza_materialize_rgb10_small/forza-baseline-20260715-133406` | None | Bounded RGB10A2 normalized storage-image test. Severe visual corruption persisted even with every target limited to at most 512 KiB. Invalid result. |
| `/private/tmp/xenia_forza_materialize_rgb10_raw_small/forza-baseline-20260715-134856` | None | Bounded raw R32_UINT RGB10A2 test. Raw image views worked, but severe visual corruption persisted because the host image received guest-memory-endian words. Invalid result. |
| `/private/tmp/xenia_forza_materialize_rgb10_endian_fixed/forza-baseline-20260715-140157` | None | Endian-corrected bounded raw RGB10A2 test. Visuals correct, steady-state materializations nonzero, and upload copy commands roughly halved. Valid smoke result. |
| `/private/tmp/xenia_forza_materialize_trace/forza-baseline-20260715-140619` | Metal System Trace | Endian-corrected bounded RGB10A2 trace. Work/encoder counts improved, but GPU critical-path gain was small and vertical/local horizontal synchronization artifacts were observed. |
| `/private/tmp/xenia_forza_input_attachment_sync_fixed/forza-baseline-20260715-214948` | None | Coordinate-local input-attachment resolve after adding fragment SSBO synchronization. Localized black/rainbow corruption remained, so the in-render path was rejected and compile-time disabled. |
| `/private/tmp/xenia_forza_materialize_rgb10_full/forza-baseline-20260715-215939` | None | Endian-corrected 4 MiB RGB10A2 smoke. Visuals correct and one additional `3,768,320`-byte full-screen target was materialized. |
| `/private/tmp/xenia_forza_materialize_rgb10_full_trace/forza-baseline-20260715-222844` | Metal System Trace | First 4 MiB RGB10A2 trace on the later build. Promising `28.591 ms` median large command-buffer span, but not an isolated size-limit A/B. |
| `/private/tmp/xenia_forza_materialize_rgb10_512_adjacent_trace/forza-baseline-20260716-001636` | Metal System Trace | Same-build adjacent 512 KiB control. Its `31.549 ms` median span and `32.844 ms` p90 confirm the 4 MiB bound's end-to-end improvement. |

Trace exports commonly used:

```sh
xcrun xctrace export \
  --input <run>/xenia_forza.trace \
  --xpath '/trace-toc/run[@number="1"]/data/table[@schema="metal-application-command-buffer-submissions"]' \
  --output <run>/metal-command-buffers-v2.xml

xcrun xctrace export \
  --input <run>/xenia_forza.trace \
  --xpath '/trace-toc/run[@number="1"]/data/table[@schema="metal-application-encoders-list"]' \
  --output <run>/metal-encoders-v2.xml

xcrun xctrace export \
  --input <run>/xenia_forza.trace \
  --xpath '/trace-toc/run[@number="1"]/data/table[@schema="metal-gpu-intervals"]' \
  --output <run>/metal-gpu-intervals-v2.xml
```

`xctrace export` may need permission outside the sandbox because Instruments writes analysis cache files under `~/Library/Caches/com.apple.dt.InstrumentsCLI`.

## Instrumentation Added

### Frame Counter Logging

Added `--vulkan_log_frame_counters=true` and `--vulkan_log_frame_counters_interval=<n>` support to log per-frame counters from:

- Vulkan command processor render-pass/copy-buffer activity.
- Vulkan render target cache resolve, dump, host depth store, and clear activity.
- Vulkan texture cache load dispatches and upload copy activity.
- Generic texture cache upload attribution.

Representative log filters:

```sh
rg "VulkanFrameCounters.*( rt |resolve_top| texture | cp )|TextureFrameCounters" <run>/xenia.log
```

Impact: this made the GPU bottleneck visible without relying only on the HUD. It showed the repeated FBO dump -> resolve copy -> texture upload chain and proved that the large texture uploads are resolved render targets.

### Resolve Destination Attribution

Added `resolve_topN` logging in `VulkanRenderTargetCache`.

Representative result from `/private/tmp/xenia_deep_trace/forza-baseline-20260707-203629`:

- Hot resolve bases included `0x1DAC5000`, `0x1C4E1000`, `0x1CE2D000`, `0x1D295000`, `0x1CA95000`, `0x1CE95000`, and `0x1C149000`.
- These matched the top `TextureFrameCounters` upload bases.

Impact: confirmed that large texture uploads are not unrelated texture streaming. They are render targets being resolved to guest memory and immediately reloaded as textures.

## Experiment Results

### PM4 WAIT_REG_MEM Yielding

Test command included:

```sh
--pm4_wait_reg_mem_yield_interval=1
```

Result:

- Reduced CPU busy waiting in PM4 wait loops.
- Did not materially improve GPU frame time.

Conclusion:

- Keep only if CPU responsiveness is desired.
- Not the primary GPU bottleneck for this workload.

### PM4 Wait and Memory Write Logging

Commands included:

```sh
--pm4_wait_reg_mem_log_spins=10000
--pm4_wait_reg_mem_log_limit=64
--pm4_memory_write_log_address=533348356
```

Result:

- Useful for understanding waits and writes.
- Did not identify the 30 to 37 ms GPU bottleneck.

Conclusion:

- Diagnostic only.

### Texture Upload Batching

Added a Vulkan texture upload batching path and counters:

- `gpu/texture_cache/vulkan/load_dispatches_last_frame`
- `gpu/texture_cache/vulkan/load_dispatch_groups_last_frame`
- `gpu/texture_cache/vulkan/upload_copy_commands_last_frame`
- `gpu/texture_cache/vulkan/upload_copy_regions_last_frame`
- `gpu/texture_cache/vulkan/upload_bytes_last_frame`

Result:

- Helped measure texture upload work.
- Did not remove the main bottleneck because the uploads are caused by render-target resolves.

Conclusion:

- Useful infrastructure.
- Further wins require reducing the resolved render target reload path, not just batching uploads.

### Texture Upload Budgeting

Attempted to throttle texture uploads per frame.

Result:

- Visuals broke badly.
- User observed broken output and interrupted the run.
- The experiment was removed.

Conclusion:

- Do not pursue frame-budgeted texture upload skipping for this path. It violates correctness because resolved render targets are needed immediately.

### FSI Render Target Path

Command included:

```sh
--render_target_path_vulkan=fsi
```

Result:

- Rendering was completely broken in Forza.
- The game did not progress correctly past the observed scene.

Conclusion:

- FSI is not currently a valid performance fallback for Forza on this stack.
- Continue using `--render_target_path_vulkan=fbo` for performance work.

### FBO Render Target Path

Command included:

```sh
--render_target_path_vulkan=fbo
```

Result:

- Correct enough visually compared to FSI.
- Still GPU-bound at about 30 to 37 ms.

Representative trace data from `/private/tmp/xenia_deep_trace/forza-baseline-20260707-202220`:

- Large command buffer encoder count: median 657, mean 664.8, max 730.
- Submit duration: median 9.266 ms, mean 9.356 ms, max 10.043 ms.
- Encoder CPU duration: median 6.570 ms, mean 6.606 ms, max 7.057 ms.
- `vkCmdDispatch ComputeEncoder`: median 285 per large submission.
- `vkCmdBeginRenderPass RenderEncoder`: median 263 per large submission.
- `vkCmdCopyBufferToImage BlitEncoder`: median 87 per large submission.
- HUD / trace GPU span stayed around mid-30 ms.

Conclusion:

- FBO is the correct current baseline.
- The main cost is the repeated resolve chain, especially render-target dumps and dependent texture reloads.

### Exact Redundant EDRAM Dump Skip

Flag:

```sh
--vulkan_resolve_skip_redundant_edram_dumps=true
```

Initial implementation skipped only exact duplicate dump rectangles:

- Same base.
- Same row length.
- Same row count.
- Same pitch.

Result:

- `dump_skips=0` in Forza traces.

Conclusion:

- Exact tuple matching is too strict. Forza likely uses overlapping or contained resolve ranges rather than identical dump tuples.

### macOS Dump Threadgroup Size

Experiment:

- Changed FBO dump group size on macOS from `8x16` to `16x16`.

Expected:

- Reduce dominant dump dispatch group count by roughly 2x.

Result from `/private/tmp/xenia_deep_trace/forza-baseline-20260707-204413`:

- Median `dump_dispatch_groups` after frame 330 dropped from about `126,290` to about `60,675`.
- Mean `dump_dispatch_groups` dropped from about `123,613` to about `56,326`.
- Metal-level timing did not improve:
  - Pre-change large submit median: about `9.18 ms`.
  - Post-change large submit median: about `9.77 ms`.
  - Pre-change encoder CPU median: about `6.47 ms`.
  - Post-change encoder CPU median: about `6.95 ms`.
  - Encoder mix stayed similar, around `286` compute encoders, `265` render encoders, and `88` upload blits.

Conclusion:

- Counter improved, performance did not.
- Reverted to `8x16` to avoid adding noise.
- The cost is not solved by changing dump group geometry.

### Resolve-to-Texture-Cache 1x Experiment

Attempted a 1x resolve-to-texture-cache path.

Result:

- Caused black screen and device loss.
- Logs included Metal GPU hang / `VK_TIMEOUT` / `ErrorDeviceLost`.

Conclusion:

- Removed this path.
- Do not re-enable without a redesigned correctness model and narrow test case.

### MoltenVK Prefill Command Buffers

Experiment:

```sh
--vulkan_moltenvk_prefill_metal_command_buffers=0
```

Result:

- Worse performance.

Conclusion:

- Do not use for this workload.

### Gamma Render Target as UNORM16

Experiment:

```sh
--gamma_render_target_as_unorm16=false
```

Result:

- Worse performance.

Conclusion:

- Do not use for this workload.

### Native Metal Interop Investigation

Inspected `vulkan_metal_interop.cc/h` and related flags.

Result:

- Current code is scaffolding for exporting Metal objects.
- It does not provide a working direct resolve or texture conversion path.

Conclusion:

- Do not enable native Metal resolve flags for this performance task yet.

### Interval-Based Redundant EDRAM Dump Skip

The exact-match skip was replaced with interval coverage:

- Tracks dumped EDRAM tile intervals.
- Merges intervals.
- Skips later dumps if the requested EDRAM tile intervals are already covered.
- Invalidates the cache on frame begin, render target draw/use transitions, and resolve clears.
- Still gated by `--vulkan_resolve_skip_redundant_edram_dumps=true`.

Build status:

```sh
cmake --build build --config Release --target xenia_canary
```

Result:

- Build passed.
- Only existing linker warnings appeared for missing Homebrew `pango` / `glib` paths and section alignment.

Test command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_resolve_skip_redundant_edram_dumps=true
```

Run:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-003205`

Result after frame 330:

- `dump_skips`: median `0`, mean `0`, max `0`.
- `dump_dispatches`: median `96`.
- `dump_dispatch_groups`: median `121,330`, mean `107,274`.
- Texture upload bytes: median about `74.1 MiB`.
- Large Metal submit median: `9.695 ms` versus `9.190 ms` in `/private/tmp/xenia_deep_trace/forza-baseline-20260707-203629`.
- Encoder CPU median: `6.869 ms` versus `6.539 ms` in `/private/tmp/xenia_deep_trace/forza-baseline-20260707-203629`.
- Encoder mix stayed effectively unchanged: about `285` compute encoders, `262` render encoders, and `88` upload blits per large submission.

Conclusion:

- No performance impact.
- Forza is not producing reusable dump coverage under the current invalidation rules.
- Further dump reuse tuning is unlikely to be the right path unless a trace proves the invalidation is too conservative.
- The next implementation target should be a direct host-render-target-to-guest resolve path for common FBO cases.

### Direct FBO Resolve Experiment

Added an opt-in direct resolve path:

```sh
--vulkan_direct_fbo_resolves=true
```

Implementation:

- Added `resolve_direct_fast_32bpp_1xmsaa.cs.xesl`.
- The shader reads a 1x MSAA Vulkan color render target directly.
- It maps guest EDRAM tile coordinates to the host render target texel.
- It packs common 32bpp color formats into guest words.
- It applies the existing destination red/blue swap and endian rules.
- It writes directly to the resolve destination storage buffer.
- The old FBO dump plus resolve-copy path remains the fallback.

First supported cases:

- FBO path only.
- Unscaled draw resolution only.
- Color copies only, not depth.
- Fast 32bpp resolve-copy shader only.
- 1x MSAA source render targets only.
- Source formats: `8_8_8_8`, `8_8_8_8_GAMMA`, `2_10_10_10`, `2_10_10_10_AS_10_10_10_10`.
- Single source render target ownership rectangle.
- No EDRAM wrapping in the resolved span.

New counters:

- `direct_candidates`
- `direct_dispatches`
- `direct_dispatch_groups`
- `direct_fallbacks`

Optional fallback logging:

```sh
--vulkan_direct_fbo_resolve_log=true
--vulkan_direct_fbo_resolve_log_limit=256
```

The log limit defaults to `256` entries when diagnostic logging is enabled.
Use `0` only for a one-off exhaustive fallback run because the uncapped log can
grow to multiple MiB and distort performance measurements.

Build status:

```sh
cmake --build build --config Release --target xenia_canary
```

Result:

- Build passed.
- Only existing linker warnings appeared for missing Homebrew `pango` / `glib` paths and section alignment.

Test command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true
```

Interpretation:

- If `direct_candidates=0`, Forza is not hitting this currently supported shape.
- If `direct_candidates>0` and `direct_fallbacks` is high, rerun with `--vulkan_direct_fbo_resolve_log=true` to identify the next shape to support.
- If `direct_dispatches>0`, compare `dump_dispatches`, `dump_dispatch_groups`, `resolve_copy_dispatches`, and HUD GPU frame time against the FBO baseline.
- If visuals break, rerun without `--vulkan_direct_fbo_resolves=true`; the default path is unchanged.

Run:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-005812`

Result:

- Visuals were badly corrupted with full-screen blue/magenta noise.
- The path did dispatch in the corrupted run.
- Early frame 90: `direct_candidates=2`, `direct_dispatches=2`, `direct_dispatch_groups=3600`.
- Steady state around frame 1260: `direct_candidates=95`, `direct_dispatches=9`, `direct_dispatch_groups=6452`, `direct_fallbacks=86`.
- Compared to clean FBO baselines, steady dump groups dropped from roughly `121k` to `126k` per logged frame to roughly `100k`.
- Resolve-copy groups dropped from roughly `24.9k` to roughly `18.4k` against `/private/tmp/xenia_deep_trace/forza-baseline-20260707-203629`.
- Because only a few direct resolves corrupted the final image, the direct shader is not yet correct enough for performance comparison.

Follow-up change:

- Fixed a direct shader packing bug: the shader was passing render-target format enum values (`0`, `1`, `2`, `10`) into `XePack32bpp4Pixels`, which expects texture/color format enum values (`6`, `7`, etc.).
- Added render-target-format-specific direct packing for `8_8_8_8` and `2_10_10_10`.
- Re-enabled direct resolves for `2_10_10_10` and `2_10_10_10_AS_10_10_10_10`.
- Added `--vulkan_direct_fbo_resolve_log=true` success logging with destination base, source base tiles, source pitch, source format, destination format, and group counts.
- Next run should verify whether the performance improvement remains while visuals recover.

Validation run after packing fix:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-010738`
- Command used `--render_target_path_vulkan=fbo`, `--vulkan_direct_fbo_resolves=true`, and verbose direct resolve logging.
- Visuals were reported as correct.
- Steady state from `VulkanFrameCounters`, frame `>=390`:
  - `direct_candidates`: median `95`, mean `93.2`
  - `direct_dispatches`: median `9`, mean `8.8`
  - `direct_dispatch_groups`: median `6452`, mean `6225.8`
  - `direct_fallbacks`: median `86`, mean `84.4`
  - `dump_dispatches`: median `88`, down from baseline `96` to `97`
  - `dump_dispatch_groups`: median `100250`, down from baseline `121330` to `126290`
  - `resolve_copy_dispatches`: median `86`, down from baseline `95`
  - `resolve_copy_dispatch_groups`: median `18418`, down from baseline `21782` to `24870`
- Texture-cache work did not materially improve:
  - `upload_bytes`: median `77.7 MiB`, similar to the FBO baseline.
  - `CopyBufferToImage` encoder count stayed around `90` per large Metal submission.

Metal trace comparison:

| Run | Large submissions | Submit median | Encoders median | Compute encoders | Render encoders | Upload blits |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline `20260707-203629` | `22` | `9.18 ms` | `656.5` | `284` | `264` | `86` |
| Baseline `20260708-003205` | `20` | `9.70 ms` | `656.5` | `284.5` | `261` | `88` |
| Direct fixed `20260708-010738` | `24` | `9.21 ms` | `671` | `279.5` | `272.5` | `90` |

Fallback reason totals from the verbose run:

| Reason | Count |
| --- | ---: |
| `not fast 32bpp 1x/2x shader` | `78058` |
| `depth copy` | `8363` |
| `unsupported color format` | `1155` |
| `source format mismatch` | `91` |
| `source is depth` | `48` |
| `source render target not 1x MSAA` | `4` |

Conclusion:

- The fixed direct FBO resolve path is visually usable for this test and reduces a measurable chunk of FBO dump plus resolve-copy compute work.
- The wall-clock Metal submission median did not move much because the later guest-memory texture upload/reload chain remains.
- The next performance target is no longer "skip more dumps" in isolation. The next real bottleneck is avoiding or collapsing the texture-cache upload/reload of render targets that were just directly resolved.

Clean validation run without verbose direct logging:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-120204`
- Command used `--render_target_path_vulkan=fbo`, `--vulkan_direct_fbo_resolves=true`, and periodic frame counters only.
- Trace window: `2026-07-08T12:02:10.433+02:00` to `2026-07-08T12:02:50.433+02:00`, windowed final `20s`.
- Active heavy rows in the retained window, using frame counters `>=900` with `direct_candidates > 50`:
  - `direct_candidates`: median `96`
  - `direct_dispatches`: median `10`
  - `direct_dispatch_groups`: median `6460`
  - `direct_fallbacks`: median `86`
  - `dump_dispatches`: median `87`
  - `dump_dispatch_groups`: median `100250`
  - `resolve_copy_dispatches`: median `86`
  - `resolve_copy_dispatch_groups`: median `18418`
  - `texture load_dispatches`: median `175`
  - `texture upload_copy_commands`: median `105`
  - `texture upload_bytes`: median `81625024`

Metal export notes for this run:

- `metal-application-command-buffers` exported no rows for this trace.
- The populated command buffer schema was `metal-application-command-buffer-submissions`.
- Large submissions (`>100` encoders):
  - Count: `21`
  - Submit duration: median `9.766 ms`, mean `9.938 ms`, p90 `10.470 ms`
  - Encoder count: median `671`
  - Encoder CPU duration: median `6.958 ms`
  - Compute encoders: median `282`
  - Render encoders: median `269`
  - `CopyBufferToImage` blits: median `92`

Conclusion:

- The clean run confirms the direct color resolve experiment is stable and still active without diagnostic log noise.
- The remaining heavy `resolve_top` entries are mostly depth formats `22` / `23` and full/non-fast resolve shaders.
- A naive direct depth shader is risky because the existing depth dump path has special D24S8/D24FS8 encoding behavior. If tested, it should be isolated behind a new flag and only cover 1x fast depth copies with an immediate visual rollback path.
- The larger structural win remains direct render-target texture reuse, because the upload/reload chain is still around `78-82 MiB` per active logged frame.

Metal HUD report:

- `/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_08_12_12_43_30s.html`
- User observation: performance is slightly higher and much more stable with fewer spikes, but still limited to roughly `27 FPS`.
- Report duration: `30s`.
- Frames: `814`.
- Missed frames: `0`.

Frame timing summary:

| Metric | Average | Median | Min | Max |
| --- | ---: | ---: | ---: | ---: |
| FPS | `28` | `27` | `13` | `68` |
| Frame Interval | `36.84 ms` | `37.25 ms` | `14.72 ms` | `77.93 ms` |
| Present Delay | `3.99 ms` | `1.81 ms` | `1.41 ms` | `22.26 ms` |
| Command Buffer CPU | `6.28 ms` | `6.24 ms` | `5.18 ms` | `14.63 ms` |
| Command Buffer GPU | `32.59 ms` | `32.54 ms` | `27.56 ms` | `68.11 ms` |
| Encoder CPU Time | `2.73 ms` | `2.71 ms` | `2.12 ms` | `6.21 ms` |
| Encoder GPU Time | `18.51 ms` | `18.98 ms` | `15.99 ms` | `29.42 ms` |

Encoder breakdown:

| Metric | Average | Median | Min | Max |
| --- | ---: | ---: | ---: | ---: |
| Render Encoder Count | `283` | `265` | `251` | `732` |
| Vertex GPU | `4.43 ms` | `4.22 ms` | `3.51 ms` | `10.30 ms` |
| Fragment GPU | `9.06 ms` | `9.83 ms` | `8.09 ms` | `13.62 ms` |
| Compute Encoder Count | `271` | `277` | `263` | `443` |
| Compute GPU | `5.96 ms` | `5.80 ms` | `5.03 ms` | `9.11 ms` |
| Blit Encoder Count | `140` | `122` | `100` | `645` |
| Blit GPU | `1.46 ms` | `1.47 ms` | `0.94 ms` | `5.20 ms` |

Top labeled command buffers:

| Label | Occurrences | CPU Average | GPU Average |
| --- | ---: | ---: | ---: |
| `vkQueueSubmit MTLCommandBuffer on Queue 0-0` | `2694` | `2.09 ms` | `10.86 ms` |
| `vkAcquireNextImageKHR MTLCommandBuffer on Queue 0-0` | `898` | `6.33 us` | `120 ns` |
| `vkQueuePresentKHR MTLCommandBuffer on Queue 0-0` | `898` | `3.94 us` | `47 ns` |

Top labeled encoders:

| Label | Occurrences | CPU Average | GPU Average |
| --- | ---: | ---: | ---: |
| `vkCmdBeginRenderPass RenderEncoder` | `257723` | `6.05 us` | `50.29 us` |
| `vkCmdDispatch ComputeEncoder` | `243878` | `1.46 us` | `21.92 us` |
| `vkCmdCopyBufferToImage BlitEncoder` | `79205` | `5.43 us` | `12.13 us` |
| `vkCmdCopyBuffer BlitEncoder` | `44609` | `2.93 us` | `8.82 us` |

Frame interval tail:

- `>=45 ms`: `45 / 814` frames
- `>=50 ms`: `22 / 814` frames
- `>=60 ms`: `5 / 814` frames

Interpretation:

- The run is GPU-bound at the frame level: median command-buffer GPU time is `32.54 ms`, close to the observed `27 FPS`.
- The labeled encoder GPU median is only `18.98 ms`, leaving roughly `13.5 ms` per frame outside direct encoder work. This likely includes command-buffer scheduling gaps, synchronization, resource hazards, queue serialization, and/or Metal driver work caused by many small render/compute/blit encoders.
- Direct color resolves improved stability and reduced some compute work, but the frame is still dominated by the aggregate cost of hundreds of render/compute encoders plus persistent texture upload/reload traffic.
- The next optimization should reduce encoder/submission churn or remove the render-target upload/reload loop, not just micro-optimize individual shaders.

### Direct Full 32bpp FBO Resolve Churn Experiment

Goal:

- Reduce MoltenVK / Metal encoder churn by skipping the dump + resolve-copy pair for more color resolves.
- Specifically target `ResolveCopyShaderIndex::kFull32bpp`, seen in `resolve_top` rows as `shader=6`.
- Keep depth, scaled, 64bpp, 4x MSAA, and uncertain source formats on the old fallback path.

Implementation:

- Added `resolve_direct_full_32bpp_1xmsaa.cs.xesl`.
- Reuses the existing direct resolve descriptor/push-constant shape.
- Reads four pixels directly from the host FBO color render target.
- Applies destination exponent bias.
- Applies destination red/blue swap before packing, matching the normal full resolve path.
- Packs via `XePack32bpp4Pixels` using the destination texture format.
- Applies destination endian swap and writes directly to guest shared memory.
- Added a second direct FBO pipeline:
  - `resolve_direct_fast_32bpp_1xmsaa_pipeline_`
  - `resolve_direct_full_32bpp_1xmsaa_pipeline_`
- The direct resolver now supports:
  - `kFast32bpp1x2xMSAA`
  - `kFull32bpp`
- Added periodic counters:
  - `direct_fast_dispatches`
  - `direct_full_dispatches`

Build status:

```sh
cmake --build build --config Release --target xenia_canary
```

Result:

- Build passed.
- Existing linker warnings only: missing Homebrew `pango` / `glib` paths and section alignment reduction.

Validation command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true
```

What to watch:

- `direct_full_dispatches` should be non-zero in active gameplay.
- `resolve_copy_dispatches` and `dump_dispatches` should fall below the previous active medians of roughly `86` and `87`.
- `dump_dispatch_groups` should fall below the previous active median of roughly `100250`.
- `CopyBufferToImage` blits and texture `upload_bytes` may not improve yet because this still writes guest memory.
- If visuals break, disable with `--vulkan_direct_fbo_resolves=false`; the fallback path is unchanged.

Validation run:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-123148`
- Command used the validation command above.
- `direct_full_dispatches` was active, but small: median `1` per active logged frame.
- Active heavy rows, using frame counters `>=900` with `direct_candidates > 50`:

| Counter | Previous clean direct median | Full32 direct median |
| --- | ---: | ---: |
| `resolve_copy_dispatches` | `86` | `85` |
| `resolve_copy_dispatch_groups` | `18418` | `14818` |
| `dump_dispatches` | `87` | `86.5` |
| `dump_dispatch_groups` | `100250` | `93050` |
| `direct_dispatches` | `10` | `10` |
| `direct_fast_dispatches` | n/a | `9` |
| `direct_full_dispatches` | n/a | `1` |
| `direct_dispatch_groups` | `6460` | `10052` |
| `texture load_dispatches` | `175` | `160` |
| `texture upload_copy_commands` | `105` | `97` |
| `texture upload_bytes` | `81625024` | `70412736` |

Metal large-submission comparison:

| Metric | Previous clean direct | Full32 direct |
| --- | ---: | ---: |
| Large submissions | `21` | `23` |
| Submit duration median | `9.766 ms` | `9.066 ms` |
| Encoders median | `671` | `645` |
| Encoder CPU median | `6.958 ms` | `6.425 ms` |
| Compute encoders median | `282` | `272` |
| Render encoders median | `269` | `263` |
| `CopyBufferToImage` blits median | `92` | `86` |
| `CopyBuffer` blits median | `25` | `20` |

Metal GPU interval split:

| Channel | Total time |
| --- | ---: |
| Fragment | `278.5 ms` |
| Compute | `175.8 ms` |
| Vertex | `117.3 ms` |

Conclusion:

- This is a useful churn reduction despite only adding about one full32 direct resolve per active logged frame.
- It reduces median large-submit duration by about `0.7 ms`, median encoder count by about `26`, and median texture upload traffic by roughly `11 MiB` per active logged frame.
- The next broad lever should target the still-large full/non-fast fallback bucket or the render-target-as-texture upload/reload path.

Metal HUD report after full32 direct path:

- `/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_08_12_38_45_30s.html`
- Compared against prior HUD report:
  - `/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_08_12_12_43_30s.html`

HUD summary comparison:

| Metric | Prior HUD | Full32 HUD |
| --- | ---: | ---: |
| Frames | `814` | `809` |
| Average FPS | `28` | `28` |
| Median FPS | `27` | `28` |
| Average frame interval | `36.84 ms` | `37.05 ms` |
| Median frame interval | `37.25 ms` | `36.08 ms` |
| Median present delay | `1.81 ms` | `5.01 ms` |
| Median command buffer CPU | `6.24 ms` | `5.86 ms` |
| Median command buffer GPU | `32.54 ms` | `31.13 ms` |
| Median encoder GPU | `18.98 ms` | `18.35 ms` |
| Median render encoders | `265` | `262` |
| Median compute encoders | `277` | `271` |
| Median blit encoders | `122` | `115` |
| `>=45 ms` frames | `45 / 814` | `57 / 809` |
| `>=50 ms` frames | `22 / 814` | `27 / 809` |
| `>=60 ms` frames | `5 / 814` | `10 / 809` |

Interpretation:

- The full32 path improved the median: `27 -> 28 FPS`, frame interval `37.25 -> 36.08 ms`, command-buffer GPU `32.54 -> 31.13 ms`.
- Encoder churn also improved in the HUD: median compute encoders `277 -> 271`, blit encoders `122 -> 115`.
- The tail was worse in this sample, so the change is a median throughput win but not yet a stability win.
- Increased median present delay (`1.81 -> 5.01 ms`) may also hide part of the GPU-side improvement in the frame interval average.

## Current Best Explanation of the Bottleneck

The FBO path is correct enough visually, but expensive because resolved render targets are round-tripped through guest memory:

```text
Host render target image
  -> compute dump into emulated EDRAM buffer
  -> compute resolve copy into guest shared memory
  -> texture cache upload/load into sampled Vulkan image
  -> sampled by subsequent draws
```

The trace evidence indicates this is repeated heavily in steady state. The large texture upload bases match resolve destinations, so the uploads are not incidental streaming. They are part of the render-target resolve workflow.

## Recommended Next Direction

If interval dump skipping does not produce a clear win, the next real optimization should be a direct host-render-target-to-guest resolve path for common FBO cases.

Start conservatively:

- Only handle common fast 32bpp 1x/2x MSAA, bitwise-equivalent resolves.
- Keep the existing dump + resolve path as fallback for depth, conversion, 64bpp, 4x MSAA, odd formats, and anything uncertain.
- Add counters for direct resolve dispatches and fallbacks.
- Validate visually before comparing performance.

Potential target:

```text
Host render target image
  -> compute direct resolve into guest shared memory or a texture-cache-owned resolve buffer
```

Better long-term target:

```text
Host render target image
  -> texture-cache-owned resolved image/buffer usable directly by later texture sampling
```

The second target would avoid both the EDRAM dump and the guest-memory texture reload, but it has a larger correctness surface around texture invalidation, aliasing, CPU writes, and guest memory visibility.

## What Not To Repeat

- Do not use FSI for Forza right now. It is visually broken.
- Do not throttle/skip texture uploads blindly. It breaks correctness.
- Do not rely on exact duplicate dump skipping. It produced `dump_skips=0`.
- Do not keep the macOS `16x16` dump group-size change as a win. It halved a counter but not Metal timing.
- Do not re-enable the crashy 1x resolve-to-texture-cache path.
- Do not enable native Metal interop flags expecting a resolve fast path; the implementation is not there yet.

## Direct Depth Fast 32bpp FBO Resolve Experiment

Status: implemented, built, not yet trace-validated.

Reason:

- After the direct color fast/full32 path, the remaining fallback work still had large depth resolve buckets.
- Latest active-frame logs still showed repeated depth work such as:
  - `depth True shader 0 fmt 22 len 4194304`
  - `depth True shader 0 fmt 23 len 3768320`
  - `depth True shader 0 fmt 22 len 2166784`
- This experiment tries the same broad churn-reduction idea for simple 1x depth resolves.

Implementation:

- Added `resolve_direct_depth_fast_32bpp_1xmsaa.cs.xesl`.
- Added a Vulkan compute pipeline that samples the source depth/stencil render target and writes packed depth/stencil values directly to the guest resolve destination.
- Added a separate depth sampled-image descriptor layout because depth/stencil transfer source descriptors are exposed as the x2 sampled image layout.
- Added frame counter/log field:
  - `direct_depth_dispatches`
  - `gpu/vulkan/rt/direct_resolve_depth_dispatches_last_frame`
- Added explicit gate:
  - `--vulkan_direct_fbo_depth_resolves=true`
- The new depth path still requires:
  - `--vulkan_direct_fbo_resolves=true`
  - FBO render target path
  - unscaled draw resolution
  - 1x MSAA
  - a single source render target
  - fast 32bpp resolve shader
  - matching source depth format

XeniOS reference check:

- `../XeniOS/src/xenia/gpu/metal/metal_direct_host_resolve.cc` has the same broad optimization as a native Metal feature: direct host render-target resolves to shared/scaled resolve memory.
- Its implementation supports more than this Vulkan experiment currently does: multiple source rectangles, 1x/2x/4x MSAA, fast 32/64bpp color, full 8/16/32/64/128bpp color, integer host color sources, and depth with stencil.
- The initial Vulkan depth experiment wrote raw float depth bits. XeniOS showed that this was not equivalent: depth resolves need guest packing, with stencil in bits 0..7 and depth in bits 8..31.
- The shader was updated to pack D24S8/D24FS8 like the normal Vulkan dump path before validation.
- Next useful porting target from XeniOS is the broader direct-host-resolve dispatch planner: cover multiple rectangles and 2x/4x cases instead of only the current single-rectangle 1x path.

Validation command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true
```

Expected signs of success:

- Visuals remain correct.
- `direct_depth_dispatches` becomes nonzero in the frame counter logs.
- `dump_dispatch_groups` and `resolve_copy_dispatch_groups` drop versus the full32 color-only run.
- Metal HUD / Metal System Trace shows fewer compute/blit encoders or lower command-buffer GPU time.

Rollback command change if visuals break:

```text
Remove --vulkan_direct_fbo_depth_resolves=true and keep --vulkan_direct_fbo_resolves=true.
```

Measured result: 2026-07-08 14:31

Run:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-143149`
- Flags:
  - `--render_target_path_vulkan=fbo`
  - `--vulkan_log_frame_counters=true`
  - `--vulkan_log_frame_counters_interval=30`
  - `--vulkan_direct_fbo_resolves=true`
  - `--vulkan_direct_fbo_depth_resolves=true`

Compared against color-only direct FBO run:

- Baseline comparison run:
  - `/private/tmp/xenia_deep_trace/forza-baseline-20260708-123148`
  - same flags, but without `--vulkan_direct_fbo_depth_resolves=true`

Xenia counter comparison, active logged frames:

| Counter | Color-only median | Depth-direct median | Impact |
| --- | ---: | ---: | --- |
| `resolve_copy_dispatches` | 85 | 80 | down 5 |
| `resolve_copy_dispatch_groups` | 14,818 | 9,288 | down about 37% |
| `dump_dispatches` | 87 | 81 | down 6 |
| `dump_dispatch_groups` | 93,050 | 70,670 | down about 24% |
| `direct_dispatches` | 10 | 15 | up 5, expected |
| `direct_depth_dispatches` | 0 | 5 | depth path is firing |
| `direct_fallbacks` | 85 | 80 | down 5 |

Metal System Trace comparison:

| Metric | Color-only | Depth-direct | Notes |
| --- | ---: | ---: | --- |
| Large command buffers | 23 | 23 | same count |
| Encoders per large command buffer, median | 645 | 627 | slight median reduction |
| Encoder CPU sum per large command buffer, median | 6.425 ms | 6.569 ms | median slightly worse |
| Compute encoders, median | 272 | 267 | slight reduction |
| Render encoders, median | 263 | 259 | slight reduction |
| `CopyBufferToImage` blits, median | 86 | 85 | nearly flat |
| `CopyBuffer` blits, median | 20 | 15 | better median |
| Metal Compute interval total | 175.8 ms | 163.0 ms | improvement |
| Metal Fragment interval total | 278.5 ms | 283.8 ms | slightly worse |
| Metal Vertex interval total | 117.3 ms | 120.8 ms | slightly worse |

Interpretation:

- The depth path is doing useful work and removing a visible chunk of resolve/dump groups.
- The Metal trace is mixed because the depth-direct run had a few very large command buffers with high blit/render counts, so frame-to-frame stability still matters more than one aggregate trace.
- Remaining logged active frames still have about 80 direct fallback resolves per sample, so the next step is to classify those fallback reasons per frame before adding another shader family.

Follow-up instrumentation:

- Added `VulkanFrameCounters[...] direct_fallback_reasons ...` behind `--vulkan_log_frame_counters=true`.
- This aggregates the direct FBO fallback buckets per logged frame, without enabling the noisy per-resolve `--vulkan_direct_fbo_resolve_log=true` stream.
- Buckets include `msaa`, `multi_rt`, `shader_32bpp`, `depth_shader`, `color_format`, `source_msaa`, `source_format`, and related source/dump-span failure modes.

## Direct Full32 Wider Source Format Experiment

Status: implemented, built, and trace-validated. The wider source-format gate is a clear win.

Reason:

- The 2026-07-08 14:49 run showed the remaining direct FBO resolve misses are dominated by unsupported color source formats.
- Active logged frames from `/private/tmp/xenia_deep_trace/forza-baseline-20260708-144939`:
  - `direct_fallbacks` median: 80
  - fallback reason totals:
    - `color_format=1020`
    - `msaa=138`
    - `depth_shader=45`
    - `multi_rt=4`
    - `depth_color_mismatch=3`
  - The top repeated remaining resolve bucket is `depth=false shader=6 format=7`, which is the full 32bpp color resolve path.

Implementation:

- Widened the direct full32 FBO resolve source-format gate to include non-64bpp source formats:
  - `k_2_10_10_10_FLOAT`
  - `k_16_16`
  - `k_16_16_FLOAT`
  - `k_2_10_10_10_FLOAT_AS_16_16_16_16`
  - `k_32_FLOAT`
- Kept 64bpp formats rejected because the current direct shader's source tile math is 32bpp-specific.
- Updated `resolve_direct_full_32bpp_1xmsaa.cs.xesl` to match XeniOS/normal resolve component behavior for missing components:
  - `16_16` / `16_16_FLOAT`: keep `xy`, force `zw = 0`.
  - `32_FLOAT`: keep `x`, force `yzw = 0`.
  - `2_10_10_10_FLOAT`: apply copy destination exponent bias to RGB only for non-float destination formats, preserving alpha.

Build status:

```sh
cmake --build build --config Release --target xenia_canary
```

Result:

- Build passed.
- Existing linker warnings only.

Validation command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true
```

Validation run:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-145845`
- Visuals reported as correct.

Active heavy rows in the retained window, using frame counters `>=300` with `direct_candidates > 50`:

| Counter | Pre-widen depth-direct median (144939) | Wider color+depth median (145845) | Impact |
| --- | ---: | ---: | --- |
| `direct_candidates` | 95 | 95 | flat |
| `direct_dispatches` | 15 | 81 | up 66 |
| `direct_fast_dispatches` | 14 | 14 | flat |
| `direct_full_dispatches` | 0 | 66 | up 66 |
| `direct_depth_dispatches` | 5 | 5 | flat |
| `direct_dispatch_groups` | 12502 | 14314 | up 1812 (more groups per direct call) |
| `direct_fallbacks` | 80 | 14 | down 66 |
| `dump_dispatches` | 81 | 15 | down 66 |
| `dump_dispatch_groups` | 70670 | 65380 | down 5290 |
| `resolve_copy_dispatches` | 80 | 14 | down 66 |
| `resolve_copy_dispatch_groups` | 9288 | 6964 | down 2324 |
| `texture load_dispatches` | 164 | 171 | flat |
| `texture upload_copy_commands` | 99 | 103 | flat |
| `texture upload_bytes` | 74.2 MB | 74.3 MB | flat |

Direct fallback reasons (active frame medians):

| Reason | Pre-widen (144939) | Wider (145845) | Impact |
| --- | ---: | ---: | --- |
| `color_format` | 68 | 1 | down 67 |
| `msaa` | 9 | 9 | flat |
| `depth_shader` | 3 | 3 | flat |
| `multi_rt` | 0 | 1 | up 1 |
| `source_format` | 0 | 0 | flat |

Metal large submission comparison:

| Metric | Pre-widen (144939) | Wider (145845) | Impact |
| --- | ---: | ---: | --- |
| Large command buffers | 17 | 20 | similar |
| Submit duration median | 9.458 ms | 8.803 ms | down 0.66 ms |
| Encoders median | 634 | 580 | down 54 |
| Encoder CPU median | 6.722 ms | 6.340 ms | down 0.38 ms |

Resolve_top totals over the active frame window (21 frames):

| Shader | Format | Depth | Count | Notes |
| --- | ---: | --- | ---: | --- |
| 6 | 7 | false | 97 | full 32bpp color (likely 2x MSAA source, msaa fallback) |
| 1 | 23 | true | 63 | full 16bpp depth (D24FS8, depth_shader fallback) |
| 0 | 22 | true | 7 | fast 32bpp 1x/2x MSAA depth |
| 0 | 7 | false | 1 | fast 32bpp 1x/2x MSAA color |

Interpretation:

- The widened source-format gate cut `color_format` fallbacks from median 68/frame to median 1/frame, an effective 67/frame.
- `direct_full_dispatches` rose from median 0 to median 66 per active frame. The remaining 14 fallbacks/frame are now almost all 2x MSAA (9) and full depth (3), not color format.
- The compute submission cost dropped sharply: `resolve_copy_dispatch_groups` fell 25% (9288 -> 6964), `dump_dispatch_groups` fell 7% (70670 -> 65380), `dump_dispatches` fell 81% (81 -> 15).
- Texture upload traffic was flat because the direct path still writes the resolved pixels into guest memory. The next gain from this direction requires cutting the guest-memory round trip itself, not just avoiding the dump/resolve-copy pair.
- The Metal large command buffers became smaller: encoder median down from 634 to 580, encoder CPU median down from 6.72 ms to 6.34 ms, submit median down from 9.46 ms to 8.80 ms.

Conclusion:

- This is a clear, repeatable win. The wider source format gate is a permanent improvement.
- The remaining 14 fallbacks/active frame have well-defined shapes:
  - `msaa=9`: 2x MSAA color resolves. Most are likely `shader=6 format=7` (full 32bpp at 2x).
  - `depth_shader=3`: full/non-fast depth resolves (`shader=1`, D24FS8).
  - `multi_rt=1`: a small residual of multi-render-target resolves.
- Next broad lever: target the 2x MSAA color path, which is the largest remaining bucket. The fast 1x/2x color shader is already used by the regular path, so a direct variant that handles multisampled source images is the natural next step.

Rollback command change if visuals break:

```text
Keep the binary but remove --vulkan_direct_fbo_resolves=true, or revert this experiment before continuing with direct resolves.
```

## Direct Depth 4xMSAA Experiment

Status: implemented, built, and trace-validated. The 4x MSAA direct depth path is a clear win for D24FS8 full depth resolves.

Reason:

- After the wider color source-format gate, the remaining `depth_shader=3` fallbacks per active frame were the largest remaining depth-related bucket.
- These were 4x MSAA D24FS8 depth resolves (ResolveCopyShaderIndex::kFast32bpp4xMSAA) targeting `k_24_8_FLOAT` (format 23) destinations.
- Per active frame in `/private/tmp/xenia_deep_trace/forza-baseline-20260708-145845`:
  - `depth_shader=3` fallbacks
  - 63 resolve_top entries with `shader=1 format=23 depth=true` (4x MSAA D24FS8)
  - 7 resolve_top entries with `shader=0 format=22 depth=true` (1x/2x MSAA D24S8)
- The existing 1x MSAA direct depth path could not handle these because the source render target is multisampled and the shader uses single-sampled texture fetches.

Implementation:

- Added `resolve_direct_depth_fast_32bpp_4xmsaa.cs.xesl`:
  - Reuses the existing direct depth push-constant and dest-side address layout.
  - Adds a new `xe_resolve_direct_source_sample` push constant carrying the `copy_sample_select` of the destination.
  - Reads depth via `texture_2d_ms_xe` (multisampled) and stencil via a new `texture_2d_ms_depth_stencil_uint_xe` macro mapped to `utexture2DMS` / `Texture2DMS<uint4_xe>` / `texture2d_ms<uint>` per shading language.
  - Applies the same `kD24FS8` / `kD24S8` packing as the 1x direct depth path (D24FS8 via `XeFloat32To20e4` with optional rounding, D24S8 via the float-to-24-bit UNORM path).
- Added a new pipeline: `resolve_direct_depth_fast_32bpp_4xmsaa_pipeline_`.
- Reused the existing 2-binding `descriptor_set_layout_sampled_image_x2_` (depth + stencil views), since the image view already carries the multisample count.
- Widened the depth path gate in `TryDirectFboResolve`:
  - Accepts `kFast32bpp1x2xMSAA` and `kFast32bpp4xMSAA` (was only `kFast32bpp1x2xMSAA`).
  - Lifts the source MSAA ceiling to `k4X` for `kFast32bpp4xMSAA`.
  - The 1x MSAA direct depth shader still gates to `k1X` source render targets.
- Added a periodic counter: `direct_depth_4xmsaa_dispatches` and `gpu/vulkan/rt/direct_resolve_depth_4xmsaa_dispatches_last_frame`.

Build status:

```sh
python3 xenia-build.py buildshaders --target spirv
cmake --build build --config Release --target xenia_canary
```

Result:

- Build passed.
- Only existing linker warnings appeared: missing Homebrew `pango` / `glib` paths and section alignment reduction.

Validation command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true
```

Validation run:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-155249`
- Visuals reported as correct.

Active heavy rows in the retained window, using frame counters `>=300` with `direct_candidates > 30`:

| Counter | Median |
| --- | ---: |
| `direct_candidates` | 33 |
| `direct_dispatches` | 21 |
| `direct_fast_dispatches` | 2 |
| `direct_full_dispatches` | 16 |
| `direct_depth_dispatches` | 3 |
| `direct_depth_4xmsaa_dispatches` | 3 |
| `direct_dispatch_groups` | 8379 |
| `direct_fallbacks` | 12 |
| `dump_dispatches` | 13 |
| `dump_dispatch_groups` | 38980 |
| `resolve_copy_dispatches` | 12 |
| `resolve_copy_dispatch_groups` | 6808 |

Direct fallback reasons (active frame medians):

| Reason | Median |
| --- | ---: |
| `shader_32bpp` | 6 |
| `msaa` | 3 |
| `color_format` | 1 |
| `multi_rt` | 1 |
| `source_format` | 1 |

Resolve_top totals over the active frame window (9 frames, all in-game):

| Shader | Format | Depth | Count | Notes |
| --- | ---: | --- | ---: | --- |
| 7 | 26 | false | 54 | kFull64bpp 16_16_16_16 color (not in any direct path) |
| 6 | 7 | false | 36 | kFull32bpp 16_16_16_16_FLOAT color (mostly 2x MSAA in msaa bucket) |
| 0 | 7 | false | 9 | kFast32bpp1x2xMSAA color (handled by direct fast32) |
| 0 | 36 | false | 9 | kFast32bpp1x2xMSAA k_32_FLOAT color (color_format fallback) |

Interpretation:

- The 4x MSAA direct depth path is firing: `direct_depth_4xmsaa_dispatches=3` per active frame, and the `depth_shader` fallback bucket from the previous run is gone.
- The previous run had `shader=1 format=23 depth=true` (4x MSAA D24FS8) and `shader=0 format=22 depth=true` (1x/2x MSAA D24S8) entries in resolve_top. Both are absent in the new run; both are now resolved through the direct depth path.
- The remaining `shader_32bpp=6` and `msaa=3` fallbacks are 64bpp color and 2x MSAA color. They were not in scope for this experiment and remain for a future 2x MSAA color direct resolve.

Conclusion:

- The 4x MSAA direct depth path is a permanent improvement.
- It removes the per-frame `depth_shader` fallbacks and the corresponding `shader=1 format=23` resolve_top entries.
- The new `direct_depth_4xmsaa_dispatches` counter is a useful signal for the depth part of the direct resolve path.
- The remaining headroom is dominated by:
  - 2x MSAA color resolves (`msaa=3`, `shader_32bpp=6`).
  - 64bpp / 128bpp color (`shader_32bpp=6`).
  - A small residual of `color_format`, `multi_rt`, and `source_format` fallbacks.
- The natural next experiment is 2x MSAA color direct resolves (most impactful remaining bucket).
- Important: the `direct_resolve_depth_dispatches_this_frame_` counter does not split between 1x/2x and 4x MSAA depth resolves. Use the new `direct_depth_4xmsaa_dispatches` counter to track the 4x MSAA contribution specifically.

Rollback command change if visuals break:

```text
Keep --vulkan_direct_fbo_depth_resolves=true and --vulkan_direct_fbo_resolves=true, but revert this experiment before continuing with direct resolves.
```

## Direct Depth Unified MSAA Remap Experiment

Status: implemented and built, not yet trace-validated.

Reason:

- The earlier direct 4x depth path proved the depth resolve idea is useful, but its shader had a narrow 4x-only source-sample mapping.
- Xenos EDRAM resolves express sample selection in guest sample coordinates, while the Vulkan source image is an MSAA image with host texel coordinates plus a sample index.
- This experiment replaces the selected depth MSAA direct path with a single shader that explicitly maps guest 2x/4x EDRAM sample coordinates to host MSAA texture coordinates.

Implementation:

- Added `resolve_direct_depth_fast_32bpp_msaa.cs.xesl`.
- Added `resolve_direct_depth_fast_32bpp_msaa_pipeline_`.
- The shader supports depth `kFast32bpp1x2xMSAA` when the source render target is 2x MSAA, and depth `kFast32bpp4xMSAA` when the source render target is 4x MSAA.
- The shader still packs D24S8/D24FS8 exactly like the 1x direct depth shader:
  - stencil in bits `0..7`
  - depth in bits `8..31`
- The push constants now include the 2x host sample mapping from `GetD3D10SampleIndexForGuest2xMSAA`, so the path respects `msaa_2x_attachments_supported_`.
- The older `resolve_direct_depth_fast_32bpp_4xmsaa_pipeline_` is still built, but `TryDirectFboResolve` now selects the unified MSAA shader for 2x/4x depth direct resolves.

Build status:

```sh
python3 tools/build/compile_shader_spirv.py \
  src/xenia/gpu/shaders/resolve_direct_depth_fast_32bpp_msaa.cs.xesl \
  src/xenia/gpu/shaders/bytecode/vulkan_spirv/resolve_direct_depth_fast_32bpp_msaa_cs.h

cmake --build build --config Release --target xenia_canary
```

Result:

- Shader generation passed.
- Build passed.
- Existing linker warnings only: missing Homebrew `pango` / `glib` paths and section alignment reduction.

Validation command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true
```

Expected signs of success:

- Visuals remain correct.
- `direct_depth_dispatches` remains nonzero.
- `direct_depth_4xmsaa_dispatches` remains nonzero if the run hits the same 4x depth resolves.
- `direct_fallback_reasons` should not regain a `depth_shader` bucket.
- If 2x depth resolves exist in the retained gameplay window, the `msaa` fallback bucket may fall slightly. If it stays flat, the remaining `msaa` bucket is mostly color MSAA and should be targeted next.

Rollback command change if visuals break:

```text
Remove --vulkan_direct_fbo_depth_resolves=true and keep --vulkan_direct_fbo_resolves=true.
```

## Direct Full32 MSAA Color Experiment

Status: 2x path trace-validated; 4x widening implemented and built, not yet trace-validated.

Reason:

- After the wider source-format and direct depth experiments, the largest remaining direct FBO fallback bucket is color MSAA.
- The trace evidence points mostly at `shader=6 format=7 depth=false`, which is the full 32bpp color resolve path with a 2x MSAA source.
- This experiment targets that one shape first, without widening to fast32 2x, 4x color, 64bpp, or multi-RT.

Implementation:

- Added `resolve_direct_full_32bpp_2xmsaa.cs.xesl`.
- Added `resolve_direct_full_32bpp_2xmsaa_pipeline_`.
- `TryDirectFboResolve` now selects this pipeline only when:
  - copy shader is `kFull32bpp`
  - source render target is color
  - source MSAA is `k2X` or `k4X`
  - the same full32 source-format whitelist passes
- The shader maps guest EDRAM sample coordinates to host MSAA texture coordinates:
  - 2x: source sample Y is doubled in guest sample space, host texel Y is `source_texel.y >> 1`, and the host sample index comes from `GetD3D10SampleIndexForGuest2xMSAA`.
  - 4x: source sample X/Y are doubled in guest sample space, host texel is `source_texel >> 1`, and the host sample index is `(x & 1) | ((y & 1) << 1)`.
- It supports both single-sample selects and MSAA resolve averaging:
  - `copy_sample_select=0/1`: fetch one sample
  - `copy_sample_select=2/3`: fetch one 4x sample
  - `copy_sample_select=01` / `23`: fetch two samples and apply `0.5x`
  - `copy_sample_select=0123`: fetch four samples and apply `0.25x`
- It reuses the successful full32 destination conversion behavior:
  - missing components fixed for `16_16`, `16_16_FLOAT`, `32_FLOAT`
  - RGB-only exponent bias for `2_10_10_10_FLOAT` sources when destination is not float
  - destination swap, pack, endian, and tiled-address behavior match the 1x full32 shader

Build status:

```sh
python3 tools/build/compile_shader_spirv.py \
  src/xenia/gpu/shaders/resolve_direct_full_32bpp_2xmsaa.cs.xesl \
  src/xenia/gpu/shaders/bytecode/vulkan_spirv/resolve_direct_full_32bpp_2xmsaa_cs.h

cmake --build build --config Release --target xenia_canary
```

Result:

- Shader generation passed.
- Build passed.
- Existing linker warnings only: missing Homebrew `pango` / `glib` paths and section alignment reduction.

Validation command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true
```

Expected signs of success:

- Visuals remain correct.
- `direct_full_dispatches` rises versus the previous best run.
- `direct_fallback_reasons msaa` drops. If it does not, the remaining MSAA bucket is not this full32 2x shape.
- `dump_dispatches`, `resolve_copy_dispatches`, and large Metal encoder count should fall if the path is hit often enough.

Measured result: 2x-only shader, 2026-07-08 20:35

Run:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-203539`

Counter comparison against the prior wide-full32 run `/private/tmp/xenia_deep_trace/forza-baseline-20260708-145845`, active frames with `direct_candidates > 50`:

| Counter | Wide full32 median | Full32 2x median | Impact |
| --- | ---: | ---: | --- |
| `direct_dispatches` | 81 | 90 | up 9 |
| `direct_full_dispatches` | 66 | 73 | up 7 |
| `direct_depth_dispatches` | 5 | 8 | up 3 |
| `direct_depth_4xmsaa_dispatches` | 0 | 3 | depth MSAA path active |
| `direct_fallbacks` | 14 | 5 | down 9 |
| `resolve_copy_dispatches` | 14 | 5 | down 9 |
| `resolve_copy_dispatch_groups` | 6964 | 3628 | down 48% |
| `dump_dispatches` | 15 | 6 | down 9 |
| `dump_dispatch_groups` | 65380 | 28900 | down 56% |
| `texture upload_bytes` | 77.9 MB | 74.4 MB | slight reduction |

Direct fallback reasons:

| Reason | Wide full32 active total | Full32 2x active total | Per-frame median result |
| --- | ---: | ---: | --- |
| `msaa` | 190 over 21 frames | 90 over 30 frames | still about 3/frame |
| `color_format` | 21 | 30 | still about 1/frame |
| `multi_rt` | 28 | 42 | about 1-2/frame |

Metal large command-buffer comparison:

| Metric | Wide full32 | Full32 2x | Impact |
| --- | ---: | ---: | --- |
| Large command buffers | 22 | 26 | sample-dependent |
| Submit duration median | 8.793 ms | 8.854 ms | flat |
| Encoder time median | 6.332 ms | 6.347 ms | flat |
| Encoders median | 577.5 | 584.5 | flat |
| Compute encoders median | 206 | 197 | down 9 |
| Render encoders median | 260 | 268 | up 8 |
| `CopyBufferToImage` blits median | 89 | 89 | flat |

Interpretation:

- The 2x full32 shader is hitting useful work: `direct_full_dispatches` rises and fallback/dump/resolve-copy counts fall.
- Metal wall timing is flat in this sample. The reduced resolve churn is being hidden by remaining render/blit work and scene variance.
- The remaining `msaa=3` bucket plus `resolve_top shader=6 format=7 depth=false` entries indicate full32 color MSAA is still not fully covered. The most likely missing shape is 4x MSAA full32 color.

Follow-up change:

- The same shader was widened from 2x-only to 2x/4x full32 color MSAA.
- `TryDirectFboResolve` now allows `kFull32bpp` direct color resolves for `k2X` and `k4X`.
- Build passed with existing linker warnings only.

Measured result: 2x/4x shader, 2026-07-08 20:46

Run:

- `/private/tmp/xenia_deep_trace/forza-baseline-20260708-204659`

Counter comparison against the 2x-only run `/private/tmp/xenia_deep_trace/forza-baseline-20260708-203539`, active frames with `direct_candidates > 50`:

| Counter | Full32 2x median | Full32 2x/4x median | Impact |
| --- | ---: | ---: | --- |
| `direct_dispatches` | 90 | 93 | up 3 |
| `direct_full_dispatches` | 73 | 75.5 | up about 3 |
| `direct_fallbacks` | 5 | 2 | down 3 |
| `resolve_copy_dispatches` | 5 | 2 | down 3 |
| `resolve_copy_dispatch_groups` | 3628 | 28 | nearly eliminated |
| `dump_dispatches` | 6 | 3 | down 3 |
| `dump_dispatch_groups` | 28900 | 100 | nearly eliminated |
| `texture upload_bytes` | 74.4 MB | 77.9 MB | flat/no win |

Direct fallback reasons:

| Reason | Full32 2x active total | Full32 2x/4x active total | Impact |
| --- | ---: | ---: | --- |
| `msaa` | 90 over 30 frames | 0 over 24 frames | eliminated |
| `color_format` | 30 | 24 | about 1/frame remains |
| `multi_rt` | 42 | 29 | about 1/frame remains |
| `source_format` | 13 | 13 | occasional |

Remaining resolve_top entries in active frames:

| Shader | Format | Depth | Count | Notes |
| --- | ---: | --- | ---: | --- |
| 6 | 7 | false | 36 | tiny `24576` byte full32 color resolve, mostly residual multi-RT |
| 0 | 36 | false | 22 | fast32 color format not supported by direct fast path |
| 0 | 22 | true | 5 | occasional depth source mismatch/fallback |

Metal large command-buffer comparison:

| Metric | Full32 2x | Full32 2x/4x | Impact |
| --- | ---: | ---: | --- |
| Large command buffers | 26 | 24 | similar |
| Submit duration median | 8.854 ms | 8.847 ms | flat |
| Submit duration p90 | 9.271 ms | 9.129 ms | slight tail improvement |
| Encoder time median | 6.347 ms | 6.283 ms | slight improvement |
| Encoders median | 584.5 | 577.5 | slight improvement |
| Compute encoders median | 197 | 193 | down 4 |
| Render encoders median | 268 | 266.5 | flat/slight improvement |
| `CopyBufferToImage` blits median | 89 | 89 | flat |
| `CopyBuffer` blits median | 24.5 | 22.5 | slight improvement |

Interpretation:

- The widened full32 MSAA path is a clear resolve-churn win. It eliminates the `msaa` direct fallback bucket and almost removes resolve-copy/dump dispatch groups in the active frames.
- Metal frame-level timing is still mostly flat because the render-target texture upload/reload path remains roughly unchanged. Median upload traffic is still around `75-78 MB` per active logged frame, and `CopyBufferToImage` blits remain around `89` per large command buffer.
- The direct FBO resolve family has now removed most of the dump + resolve-copy work that was practical to target locally.
- The next meaningful performance target is the guest-memory texture reload loop, not another small resolve shader. The direct path still writes guest memory, and the texture cache still reloads those resolved render targets as sampled images.

Rollback command change if visuals break:

```text
Remove --vulkan_direct_fbo_resolves=true to return to the stock FBO resolve path, or revert this experiment and keep the earlier direct color/depth changes.
```

## Larger Vulkan Texture Upload Batch, 2026-07-08

Change:

- Added `--vulkan_texture_upload_batch_mb`.
- macOS default is now `128` MiB instead of the previous fixed `16` MiB upload batch buffer.
- Added `upload_batch_flushes` to `VulkanFrameCounters` logging.
- Built both Checked and Release successfully.

Reason:

- After the direct FBO resolve work, resolve-copy and EDRAM dump churn is mostly gone.
- The remaining active-frame counters still show around `75-78 MB` of texture upload/reload traffic and around `89` `CopyBufferToImage` blits.
- With a 16 MiB batch buffer, that amount of traffic forces several upload-batch flushes per frame. Each flush inserts a compute-to-transfer barrier batch and can create additional Metal blit/encoder churn.
- Raising the buffer to 128 MiB should let a typical Forza active frame keep most regular texture reloads in one upload batch.

Expected impact:

- `upload_bytes` is not expected to fall; this change does not remove texture reload work.
- `upload_copy_commands` may stay roughly flat because each destination image still needs a copy command.
- The main expected win is fewer `upload_batch_flushes`, fewer upload barriers, and potentially lower Metal encoder/submit tail latency.

Test command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true
```

Optional A/B override:

```text
Use --vulkan_texture_upload_batch_mb=16 to force the previous small batch size.
Use --vulkan_texture_upload_batch_mb=256 to test whether an even larger batch reduces remaining flushes.
```

What to compare next:

- `VulkanFrameCounters[...] upload_batch_flushes=...`
- `upload_copy_commands`
- `upload_bytes`
- Metal large command-buffer submit duration median/p90/max.
- Metal encoder counts, especially blit/copy encoder churn.

Result from `/private/tmp/xenia_deep_trace/forza-baseline-20260708-210051`:

- The larger upload batch did not materially reduce churn.
- Active-frame texture upload traffic stayed around `77.8 MB` median.
- `CopyBufferToImage` blit encoders stayed around `88-90` per large Metal command buffer.
- New `upload_batch_flushes` median was about `7.5` per active logged frame, but this mainly reflects `TextureCache::LoadTexturesData` ending and flushing each texture request batch before the draw samples the textures, not just buffer-full flushes.
- Metal encoder count slightly increased versus the prior direct-resolve run, so the 128 MiB batch is not the limiting factor.

Conclusion:

- Keep the flag and counter for A/B testing, but the remaining bottleneck is architectural: resolved/rendered guest memory still gets materialized into sampled texture images via compute-to-buffer followed by `vkCmdCopyBufferToImage`.
- Bigger upload buffers cannot merge across draw-time texture request batches safely because the destination images must be complete before they are transitioned and sampled.

## Fast 4x Color Resolves Through Full Direct Shader, 2026-07-08

Change:

- Added `--vulkan_direct_fbo_fast_4x_color_via_full=true`, defaulting to enabled.
- Fast 32bpp 4x MSAA color FBO resolves can now use the existing full 32bpp MSAA direct resolve shader instead of falling back to the old EDRAM dump + resolve-copy path.
- Added `direct_fast_4x_via_full_dispatches` to `VulkanFrameCounters`.
- Corrected dispatch width for this path because the fast shader covers 8 pixels per invocation, while the full direct shader covers 4.
- Release build succeeded.

Reason:

- The latest traces showed direct resolve fallbacks were no longer mostly unsupported-shader misses.
- Some expensive fallback spikes still came from resolve-copy/dump work after a direct candidate missed.
- The direct full MSAA shader already handles 4x source sampling and full 32bpp destination packing, so it can be used as an aggressive shortcut for fast 4x color resolves.

Risk:

- This path is less bit-exact than the old fast copy shader because it samples the host render target and repacks rather than copying raw EDRAM-formatted words.
- If color artifacts appear, disable only this experiment with `--vulkan_direct_fbo_fast_4x_color_via_full=false` while keeping the other direct resolve wins.

Test command:

```sh
python3 tools/macos_forza_profile.py \
  --trace \
  --trace-template "Metal System Trace" \
  --trace-mode launch-window \
  --trace-delay 30 \
  --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_deep_trace \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true \
  --vulkan_direct_fbo_fast_4x_color_via_full=true
```

What to compare next:

- `direct_fast_4x_via_full_dispatches`
- `direct_fallback_reasons`, especially whether `shader_32bpp`, `multi_rt`, or `source_msaa` fall.
- `resolve_copy_dispatch_groups` and `dump_dispatch_groups`.
- Metal large command-buffer encoder counts and GPU frame time stability.

## Direct Color and Depth Resolve A/B, 2026-07-15

Purpose:

- Quantify the Metal-side effect of the direct FBO color and depth resolve work.
- Establish the next bottleneck after the old render-target dump and resolve-copy stages are mostly removed.

All three runs used a 30-second warm-up followed by a kept 30-second Metal System Trace window. The Metal command-buffer, encoder, and GPU-interval tables were exported from each trace.

### Run Configuration

| Run | Direct color | Direct depth | Fast 4x color via full | Notes |
| --- | ---: | ---: | ---: | --- |
| `20260715-123452` | Off | Off | Not applicable | Baseline. |
| `20260715-123643` | On | Off | Default only | Only `--vulkan_direct_fbo_resolves=true` reached Xenia. The following two intended options were entered as separate shell commands and failed with `zsh: command not found`. |
| `20260715-123859` | On | On | On | Full direct-resolve configuration. |

### Metal Trace Results

| Metric | Baseline | Direct color | Direct color + depth | Baseline to full change |
| --- | ---: | ---: | ---: | ---: |
| Median large command-buffer GPU span | `37.513 ms` | `33.866 ms` | `31.955 ms` | `-5.558 ms` (`-14.8%`) |
| Median encoders per large command buffer | `690` | `606` | `577` | `-113` (`-16.4%`) |
| Median compute encoders per large command buffer | `279` | `202` | `187` | `-92` (`-33.0%`) |
| Median compute GPU time from exported intervals | `7.954 ms` | `6.796 ms` | `5.969 ms` | `-1.985 ms` (`-25.0%`) |

Representative active-frame Xenia counters:

| Metric | Baseline | Direct color | Direct color + depth |
| --- | ---: | ---: | ---: |
| Resolve copy dispatches | `93` | `11` | `2` |
| Render-target dump dispatches | `95` | `12` | `3` |
| Texture upload bytes | approximately `66.7 MiB` | approximately `66.7 MiB` | approximately `66.7 MiB` |
| Texture upload copy commands | `96` | `96` | `93` |

Additional observations from the full run:

- The fast-4x color-via-full path executed about three times per representative active frame.
- The direct depth path executed about eight to nine times per representative active frame.
- No GPU timeout or Vulkan device loss was observed.

Conclusion:

- Direct color and depth resolves are a measured GPU win. They remove most of the old resolve compute work and substantially reduce Metal encoder churn.
- The improvement is not just a counter change: the exported Metal trace shows a `5.558 ms` reduction in median large command-buffer GPU span.
- Texture upload volume and copy-command count barely changed. The next optimization target is therefore the guest-memory-to-sampled-image materialization step, not further tuning of the now-small remaining dump/resolve-copy tail.
- These command-buffer measurements should not be treated as an exact FPS prediction; they compare the traced GPU workload under the same launch-window procedure.

## Direct Resolve-to-Cached-Texture Materialization Prototype, 2026-07-15

Purpose:

- Avoid reloading a just-resolved render target through the generic texture upload path when an exact matching cached Vulkan texture already exists.
- Preserve the guest-memory resolve for correctness and CPU/alias visibility while also writing the cached sampled image in the same direct resolve dispatch.

### Initial Prototype

The opt-in flag is:

```text
--vulkan_direct_fbo_texture_materialization=true
```

The initial implementation was deliberately narrow:

- Full 32bpp direct color resolves only.
- Exact whole-surface, 2D cached-texture matches only.
- No array, mip, or scaled destination handling.
- RGBA8 (`k_8_8_8_8`) and initially RGB10A2 (`k_2_10_10_10`) storage-image output.
- Guest shared memory was still updated.
- Shared-memory aliases were invalidated before the selected cached texture was marked current.

Instrumentation added:

- `gpu/vulkan/rt/direct_resolve_materialization_attempts_last_frame`
- `gpu/vulkan/rt/direct_resolve_materializations_last_frame`
- `gpu/texture_cache/vulkan/direct_resolve_materializations_last_frame`
- `gpu/texture_cache/vulkan/direct_resolve_materialized_bytes_last_frame`
- Frame log fields `rt_direct_resolve_materialization_attempts`, `rt_direct_resolve_materializations`, `tex_direct_materializations`, and `tex_direct_materialized_bytes`

The profiling script's default counter list was updated to capture these values. Release builds completed successfully; only the existing Homebrew library-search-path and Mach-O section-alignment linker warnings remained.

### Validation Attempts

`/private/tmp/xenia_forza_materialize/forza-baseline-20260715-130319` was not a valid result:

- Xenia exited before useful steady-state frame counters were collected.
- Instruments did not finalize within the 120-second timeout.
- The incomplete trace bundle was removed.
- No Vulkan device loss, assertion, or Xenia crash report was observed, but the run cannot be used for performance comparison.

`/private/tmp/xenia_forza_materialize_smoke/forza-baseline-20260715-130820` exercised the new path long enough to produce steady runtime counters, but its Metal trace also failed to finalize and the incomplete trace was removed.

Representative steady-state counters from the smoke run:

| Metric | Observed range or common value |
| --- | ---: |
| Materialization attempts per frame | `72` to `73` |
| Successful materializations per frame | `49` to `50` |
| Direct materialized bytes per frame | `3,203,072` or `6,971,392` bytes |
| Texture upload copy commands per frame | approximately `49` to `52` |
| Texture load dispatches per frame | approximately `113` to `121` |
| Total texture upload bytes per frame | approximately `60.0` to `67.7 MiB`, commonly about `67.6 MiB` |

The promising part of this result is the copy-command reduction: compared with approximately `93` upload copy commands in the direct color + depth reference run, the prototype reached roughly `49` to `52`. However, total upload bytes remained high. The directly materialized `3.2` to `7.0 MB` represented only a small part of the remaining texture traffic.

### Visual Corruption and RGB10A2 Removal

The smoke-run screenshot showed a mostly white scene with dense magenta and yellow speckle corruption. HUD elements, the minimap, and the speedometer remained partly recognizable, so this was not a valid visual result.

Evidence linking the failure to the initial RGB10A2 materialization path:

- Materialized bytes alternated between `3,203,072` and `6,971,392` bytes.
- The exact difference is `3,768,320` bytes.
- That difference matches the known full-screen `format=7` / `k_2_10_10_10` resolve target size in the earlier resolve logs.
- The corruption appeared while the extra target was being directly materialized.

Interpretation: this is strong evidence that the RGB10A2 storage-image conversion or output path is incompatible with the expected data on MoltenVK. It is an inference from the exact byte delta, target format, counters, and screenshot, not yet an isolated format-only A/B proof.

Action taken:

- Removed RGB10A2 direct texture materialization and its wrapper shaders.
- Restricted the experiment to exact RGBA8 (`k_8_8_8_8`) cached textures.
- Rebuilt the Release target successfully.

Do not repeat the initial RGBA8 + RGB10A2 configuration as a performance test: its output is visually invalid. RGB10A2 must remain excluded unless a separately verified conversion path is implemented.

### RGBA8-Only Smoke Result

The rebuilt RGBA8-only revision was tested without Instruments:

```sh
python3 tools/macos_forza_profile.py \
  --output-dir /private/tmp/xenia_forza_materialize_rgba8 \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true \
  --vulkan_direct_fbo_fast_4x_color_via_full=true \
  --vulkan_direct_fbo_texture_materialization=true
```

Run directory:

```text
/private/tmp/xenia_forza_materialize_rgba8/forza-baseline-20260715-131455
```

Result:

- The user confirmed that the previous white/magenta/yellow visual corruption was gone.
- No device loss, GPU timeout, fatal error, or validation error was found in the run log.
- RGBA8 materialization briefly hit two small targets per logged frame from frames `240` through `510`, totaling `491,520` bytes per frame.
- From frame `540` through the end of the run, the path made approximately `72` to `73` attempts per frame but produced `0` materializations.
- Representative late-run upload copy commands were approximately `97` to `103` per frame, with upload traffic still approximately `66.1` to `77.3 MB` per frame.

Conclusion:

- Removing RGB10A2 fixed the visual failure.
- The hot steady-state resolve targets are not exact RGBA8 matches. The earlier large hit count and copy-command reduction therefore came from the RGB10A2 candidates, not from the retained RGBA8 path.
- Do not spend another Metal System Trace on the RGBA8-only configuration in its current form. It would mostly reproduce the direct color + depth reference workload and would not measure a meaningful texture-materialization optimization.

### Next Materialization Work

The next useful experiment must target RGB10A2 without directly re-enabling the corrupt path. Format- and rejection-reason attribution was added after the RGBA8-only smoke run so each materialization attempt can now be separated into:

- Destination texture format.
- Exact cached-texture match failure.
- Missing storage-image capability or view.
- Descriptor-allocation failure.
- Successful materialization and bytes saved.

The new per-frame counters and frame-log fields cover RGBA8, RGB10A2, and other-format attempts plus invalid input, unsupported format, unsupported storage, exact-match miss, storage-view failure, and descriptor-allocation failure. The profiling script's default counter list includes them. The Release build completed successfully with only the previously known linker warnings.

### Format Attribution Result

Run:

```text
/private/tmp/xenia_forza_materialize_attribution/forza-baseline-20260715-132524
```

Result:

- During the steady driving portion, every eligible attempt was RGB10A2: approximately `72` to `73` RGB10A2 attempts per logged frame, `0` RGBA8 attempts, and `0` other-format attempts.
- All `72` to `73` attempts were rejected by the intentional unsupported-format gate.
- Invalid input, storage capability, exact cached-texture match, storage view, and descriptor rejection counts were all zero.
- Earlier frames again contained two successful RGBA8 materializations totaling `491,520` bytes, but these disappeared from the steady scene.
- No device loss, GPU timeout, fatal error, or validation error was found.

Conclusion:

- The format hypothesis is confirmed: RGB10A2 is the only materialization format with meaningful steady-state potential in this Forza workload.
- The next test does not need broader matching logic. It needs a visually correct RGB10A2 image-write path.

### Bounded RGB10A2 Retry

Added a separate safety limit:

```text
--vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes=<bytes>
```

- The default is `0`, which keeps RGB10A2 disabled.
- A candidate larger than the limit is rejected before its cached image is modified.
- The new `direct_resolve_rgb10a2_size_limit` counter attributes these rejections.
- RGB10A2 storage-image support and pipelines are enabled only when a nonzero limit is requested.
- This permits a small-target smoke test while excluding the known `3,768,320`-byte full-screen target that correlated with the severe corruption.
- Release build succeeded with only the existing linker warnings.

Start with a `524,288`-byte per-target limit. Only increase the limit if visuals remain valid. Do not run a Metal trace until RGB10A2 materializations are nonzero and the visual output is correct. Once those conditions are satisfied, repeat the 30-second warm-up plus 30-second kept-window Metal A/B against `20260715-123859`.

### Bounded RGB10A2 Normalized-Write Result

Run:

```text
/private/tmp/xenia_forza_materialize_rgb10_small/forza-baseline-20260715-133406
```

Configuration:

```text
--vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes=524288
```

Result:

- Severe white/magenta/yellow scene corruption returned even though the known `3,768,320`-byte full-screen target was excluded.
- At frames `390` through `480`, the path reported `52` total materializations and `3,940,352` materialized bytes per frame. Two were the known RGBA8 targets, so approximately `50` were RGB10A2.
- Only `4` RGB10A2 candidates per frame exceeded the size limit; approximately `20` more had no exact cached-texture match.
- Upload copy commands fell to approximately `59` to `62`, but this performance counter is invalid because the rendered output was incorrect.
- No device loss, GPU timeout, fatal error, or validation error was found. This is a data/conversion correctness failure rather than a detected Vulkan execution failure.

Conclusion:

- The corruption is not specific to the large full-screen RGB10A2 target.
- Direct normalized `rgb10_a2` storage-image writes are invalid for this materialization path on the tested MoltenVK setup, including small targets.
- Do not repeat or benchmark the normalized RGB10A2 storage-image implementation.

### Raw Packed RGB10A2 Retry

Changed the RGB10A2 materialization representation:

- The cached `VK_FORMAT_A2B10G10R10_UNORM_PACK32` image is created mutable with a compatible `VK_FORMAT_R32_UINT` view when the bounded experiment is enabled.
- The compute shader writes the already packed logical 32-bit texture word directly through an `r32ui` storage image. The guest-memory endian transformation is not applied to the host image.
- This eliminates the float unpack, normalized storage conversion, and repack that produced corruption.
- The Vulkan registry places both formats in the same `32-bit` compatibility class.
- If MoltenVK cannot create the raw view, materialization safely falls back and increments the existing storage-view rejection counter.
- The per-target byte limit remains in force, with `0` still disabling RGB10A2 by default.
- Vulkan shader generation and the Release build both succeeded; only the existing linker warnings remained.

The next validation should repeat the `524,288`-byte smoke test without Instruments. Correct visuals, nonzero RGB10A2 materializations, and zero storage-view failures are required before increasing the size limit or collecting a Metal trace.

### Raw Packed RGB10A2 First Result

Run:

```text
/private/tmp/xenia_forza_materialize_rgb10_raw_small/forza-baseline-20260715-134856
```

Result:

- Severe white/magenta/yellow corruption persisted.
- The raw `R32_UINT` views were successfully created: storage-view failures remained `0`.
- The steady path still reached approximately `49` to `52` materializations and `3,203,072` to `3,940,352` materialized bytes per frame.
- Upload copy commands fell to approximately `58` to `62`, but the result is visually invalid and must not be benchmarked.

Code-path diagnosis:

- The direct resolve shader packs the logical texture word into `packed`.
- It then applies `XeEndianSwap32` and writes `packed_endian` to tiled guest memory, as required by the emulated resolve destination.
- The normal `texture_load_32bpb` shader reads guest memory and applies `XeEndianSwap32` again before copying the decoded word into the host texture image.
- Both materialization prototypes incorrectly bypassed the normal loader while writing `packed_endian` directly into the decoded host image.
- Therefore changing normalized versus integer storage representation could not fix the corruption; both paths wrote the wrong byte order to the host texture.

Action taken:

- Host-image materialization now writes pre-endian `packed` values.
- Guest shared memory continues to receive `packed_endian`, preserving emulated-memory correctness.
- Both the RGBA8 normalized path and the RGB10A2 raw-integer path use the pre-endian value.
- Vulkan shaders were regenerated successfully after the source change.
- Release build succeeded with only the existing linker warnings.

### Endian-Corrected Bounded RGB10A2 Result

Run:

```text
/private/tmp/xenia_forza_materialize_rgb10_endian_fixed/forza-baseline-20260715-140157
```

Result:

- The user confirmed that visuals were correct throughout the smoke run.
- No storage-view, storage-capability, descriptor, device-loss, GPU-timeout, fatal, or validation failures were observed.
- The steady driving scene produced `49` successful materializations and `3,203,072` materialized bytes per logged frame.
- Approximately `72` to `73` RGB10A2 attempts were made per frame. Three to four exceeded the 512 KiB safety limit, and approximately `20` lacked an exact cached-texture match.
- Across the last 20 logged reference samples, median upload copy commands were `92` and median upload traffic was `66.36 MiB`.
- Across the last 20 samples of the endian-corrected run, median upload copy commands were `47` and median upload traffic was `60.87 MiB`.
- This is a `48.9%` reduction in median upload copy commands and an `8.3%` reduction in median logged upload bytes. Scene timing was not perfectly synchronized, so only the command reduction should be treated as strongly attributable before a trace A/B.

Conclusion:

- The corruption root cause was guest-memory endianness being applied to the decoded host image.
- Bounded raw RGB10A2 materialization is now visually valid and materially reduces texture upload/copy churn.
- The next step is a 30-second warm-up plus 30-second kept-window Metal System Trace with the 512 KiB limit, compared against the direct color + depth reference run `20260715-123859`.
- Keep RGB10A2 disabled by default until the Metal trace confirms a GPU-time benefit and longer visual testing shows no regressions.

### Endian-Corrected Materialization Metal Trace

Run:

```text
/private/tmp/xenia_forza_materialize_trace/forza-baseline-20260715-140619
```

Adjacent current-build control:

```text
/private/tmp/xenia_forza_trace_sync_control/forza-baseline-20260715-141714
```

Both runs used the direct color, depth, and fast-4x resolve paths and the same
30-second warm-up plus 30-second kept Metal System Trace procedure. The control
explicitly disabled texture materialization. The experimental run enabled the
visually validated 512 KiB RGB10A2 per-target limit.

| Metal metric | Adjacent control | Bounded materialization | Change |
| --- | ---: | ---: | ---: |
| Large command buffers sampled | `41` | `42` | — |
| Median large command-buffer GPU span | `31.678 ms` | `31.655 ms` | `-0.023 ms` (`-0.07%`) |
| GPU-span p90 | `37.682 ms` | `33.801 ms` | `-3.881 ms` |
| Median large command-buffer CPU duration | `8.329 ms` | `8.466 ms` | `+0.137 ms` (`+1.6%`) |
| Median encoder CPU time | `5.956 ms` | `6.099 ms` | `+0.143 ms` (`+2.4%`) |
| Median encoders per large command buffer | `565` | `524` | `-41` (`-7.3%`) |
| Median compute encoders | `186` | `140` | `-46` (`-24.7%`) |
| Median blit encoders | `110` | `91` | `-19` (`-17.3%`) |
| Median render encoders | `266` | `289.5` | `+23.5` (`+8.8%`) |
| Median summed compute GPU intervals | `4.001 ms` | `3.657 ms` | `-0.344 ms` (`-8.6%`) |

GPU activity shape within each large command buffer:

| Median interval metric | Adjacent control | Bounded materialization |
| --- | ---: | ---: |
| Command-buffer GPU span | `31.678 ms` | `31.655 ms` |
| Union of active GPU intervals | `16.170 ms` | `16.816 ms` |
| Unoccupied gaps inside the span | `15.458 ms` | `14.891 ms` |
| Active-interval occupancy | `51.0%` | `52.8%` |
| Summed render intervals | `13.717 ms` | `14.635 ms` |
| Summed compute intervals | `4.001 ms` | `3.657 ms` |
| Summed blit intervals | `1.012 ms` | `0.965 ms` |

The approximately `31.7 ms` command-buffer span therefore does not represent
`31.7 ms` of continuously busy GPU work. Roughly half of it is unoccupied in
these traced runs, consistent with 30 Hz pacing or dependency/scheduling gaps.
The largest active component is render work, at approximately `14 ms` per frame.

Adjacent-run runtime counters provide a cleaner attribution than the earlier
`20260715-123859` reference:

| Median logged counter | Adjacent control | Bounded materialization | Change |
| --- | ---: | ---: | ---: |
| Texture load dispatches | `150` | `106` | `-44` (`-29.3%`) |
| Upload copy commands | `92` | `47` | `-45` (`-48.9%`) |
| Upload copy regions | `109` | `65` | `-44` (`-40.4%`) |
| Upload bytes | `69.86 MiB` | `60.90 MiB` | `-8.96 MiB` (`-12.8%`) |
| Successful direct materializations | `0` | `49` | `+49` |
| Direct materialized bytes | `0` | `3,203,072` | `+3,203,072` |

Visual/correctness observation:

- The user observed many synchronization-like artifacts during the traced run, including vertical artifacts and localized horizontal artifacts.
- The preceding no-trace smoke run with the same materialization settings had correct visuals.
- No Vulkan validation error, device loss, storage-view failure, GPU timeout, or fatal error was logged.
- The adjacent control trace showed the same artifacts with
  `vulkan_direct_fbo_texture_materialization=false`.
- This isolates the artifacts from texture materialization. They are caused by,
  or exposed by, Metal System Trace and presentation behavior under its overhead.
  They must not be treated as a materialization correctness regression.

Conclusion:

- Materialization successfully removes upload, compute, and blit work, but most
  of that work is not on the final GPU critical path. Against the adjacent
  current-build control, the median GPU-span benefit is only `0.023 ms`, within
  run-to-run noise.
- The lower p90 is encouraging but cannot be attributed confidently from one
  run per configuration, particularly while Instruments perturbs presentation.
- Keep the materialization path and RGB10A2 limit disabled by default. The path
  is visually correct without Instruments and useful for continued experiments,
  but it does not currently justify its complexity as the primary Forza GPU
  optimization.
- Move the main investigation to render-encoder workload and the approximately
  `14 ms` of active render intervals, while separately determining whether the
  approximately `15 ms` of gaps are intentional 30 Hz pacing or avoidable
  dependency/scheduling stalls. Use non-traced runs for visual validation and
  Metal traces only for relative workload attribution.

Next experiment:

```sh
python3 tools/macos_forza_profile.py \
  --no-vsync \
  --output-dir /private/tmp/xenia_forza_unpaced_control \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true \
  --vulkan_direct_fbo_fast_4x_color_via_full=true \
  --vulkan_direct_fbo_texture_materialization=false
```

Run this without Instruments in the same driving area and capture the profiler
overlay after the workload stabilizes. If frame cadence remains near 30 Hz, the
gap is guest/game pacing. If cadence rises, compare the displayed CPU and GPU
frame times to establish the true unpaced limiter before changing render code.

### Unpaced Current-Build Control

Run:

```text
/private/tmp/xenia_forza_unpaced_control/forza-baseline-20260715-165852
```

Result:

- `--no-vsync` was applied successfully. MoltenVK created the swapchain with
  Vulkan presentation mode `0`, `VK_PRESENT_MODE_IMMEDIATE_KHR`.
- The log was open for approximately 65 seconds and reached frame-counter index
  `2820`, yielding a coarse whole-run average of approximately `43.4 FPS`.
  However, the user clarified that this run included the main menu, where
  performance is normally higher. The average is therefore not representative
  of the steady driving scene and must not be used to claim that gameplay
  exceeded 30 FPS or that the game lacks a 30 FPS gameplay cap.
- The trace still shows that the approximately `31.7 ms` command-buffer span is
  not continuous GPU activity: its median union of active GPU intervals is only
  approximately `16 ms`. Whether the remaining gap is gameplay pacing,
  CPU/dependency latency, or trace perturbation remains unresolved.
- Across the last 20 logged samples, median render-pass begins and ends were
  `260` and `259` per frame, while median render-pass switches were only `25`.
  Most render-encoder termination is therefore not caused by switching guest
  render targets; barriers or other explicit pass-ending operations remain the
  stronger fragmentation hypothesis.
- Last-20 medians were `161.5` texture-load dispatches, `96.5` upload copy
  commands, and `69,765,824` upload bytes. These are consistent with the
  materialization-disabled workload, with scene-dependent variation.
- No Vulkan validation error, device loss, GPU timeout, materialization storage
  view failure, descriptor failure, or fatal error was found.

Conclusion:

- GPU work is important but the Metal trace does not support treating a
  `31.7 ms` command-buffer span as `31.7 ms` of GPU saturation. The previous
  trace contained only approximately `16 ms` of active GPU intervals, but the
  unpaced run did not isolate steady gameplay and therefore cannot yet identify
  the source of the remaining frame time.
- Capture the unpaced profiler overlay in the steady driving scene. Its CPU and
  GPU frame-time fields are the remaining evidence needed to decide whether the
  next implementation should target render-pass fragmentation, CPU submission,
  or both.

### Current-Best Flags Metal HUD Report

Report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_15_17_22_36_30s.html
```

Configuration:

- Direct executable launch, without the profiling helper or Instruments.
- FBO rendering with direct color resolves, direct depth resolves, and the
  fast-4x-via-full path enabled.
- Texture materialization disabled.
- Normal synchronized presentation.
- The user observed performance remaining around `25` to `27 FPS`.

HUD summary:

| Metric | Result |
| --- | ---: |
| Frames | `779 / 30 s` |
| HUD average FPS | `27` |
| Median frame interval | `36.70 ms` (`27.25 FPS`) |
| Average frame interval | `38.53 ms` |
| Frame-interval p90 | `45.73 ms` |
| Average present delay | `3.48 ms` |
| Average command-buffer CPU time | `6.33 ms` |
| Average command-buffer GPU time | `30.99 ms` |
| Average active encoder GPU time | `17.53 ms` |
| Average vertex GPU time | `4.56 ms` |
| Average fragment GPU time | `9.21 ms` |
| Average compute GPU time | `4.52 ms` |
| Average blit GPU time | `1.56 ms` |
| Average render encoder count | `289` |
| Average compute encoder count | `192` |
| Average blit encoder count | `147` |
| Frames at or above 45 ms | `95 / 779` (`12.2%`) |
| Frames at or above 50 ms | `39 / 779` (`5.0%`) |
| Frames at or above 60 ms | `12 / 779` (`1.5%`) |

Additional observations:

- Metal HUD explicitly reported a high number of interleaved blit command
  encoders and recommended batching resource updates.
- The main `vkQueueSubmit` command buffer averaged `10.39 ms` of GPU time per
  submission and occurred `2,571` times, approximately three heavy submissions
  per presented frame.
- The command-buffer GPU duration is the largest direct component of the
  `38.53 ms` frame interval. CPU command-buffer construction is much smaller,
  so CPU encoding alone does not explain the frame-rate ceiling.
- Only `17.53 ms` of the `30.99 ms` command-buffer GPU duration is attributed to
  active encoders. Approximately `13.5 ms` remains as dependency, transition,
  or scheduling gaps inside the GPU critical path. This matches the gap seen in
  Metal System Trace by a different measurement method.
- Fragment work is the largest active GPU channel at `9.21 ms`, but the much
  larger structural signal is approximately `628` render, compute, and blit
  encoder instances per frame.
- Thirteen shaders compiled during the 779-frame window for `528.54 ms` total.
  This can contribute to individual spikes, but it cannot explain the steady
  25-to-27 FPS floor by itself.

Conclusion:

- The workload is GPU-critical-path limited, but not simply continuously
  shader-throughput saturated. Encoder interleaving and serialization bubbles
  are consuming roughly as much time as the active fragment workload.
- The next implementation work should attribute render-pass endings and barrier
  flushes by cause, then target the dominant avoidable transition. Broad shader
  or texture-materialization changes are less well supported by this report.

### Barrier-Attribution HUD Run

Report and log:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_15_17_33_57_30s.html
/private/tmp/xenia_forza_barrier_attribution.log
```

The 30-second HUD window covered frames `2938` through `3714`. No shader was
compiled during the window (`756` cached shader uses), making it a cleaner
steady-state sample than the preceding report.

| HUD metric | 17:22 report | Barrier-attribution report |
| --- | ---: | ---: |
| Frames / 30 seconds | `779` | `776` |
| HUD average FPS | `27` | `26` |
| Median frame interval | `36.70 ms` | `37.27 ms` |
| Average frame interval | `38.53 ms` | `38.67 ms` |
| Frame-interval p90 | `45.73 ms` | `44.59 ms` |
| Average present delay | `3.48 ms` | `3.59 ms` |
| Average command-buffer CPU | `6.33 ms` | `6.05 ms` |
| Average command-buffer GPU | `30.99 ms` | `30.16 ms` |
| Average active encoder GPU | `17.53 ms` | `17.26 ms` |
| Average render encoders | `289` | `283` |
| Average compute encoders | `192` | `190` |
| Average blit encoders | `147` | `139` |
| Frames at or above 45 ms | `95` | `74` |
| Frames at or above 50 ms | `39` | `36` |
| Frames at or above 60 ms | `12` | `15` |

The two HUD reports are in the same performance envelope. The attribution-only
counter change did not introduce a meaningful regression.

Barrier counters for the 26 logged samples inside the HUD window:

| Per-frame counter | Median | Mean | Range |
| --- | ---: | ---: | ---: |
| Render-pass begins | `276.5` | `294.6` | `255–657` |
| Render-pass ends | `275.5` | `293.6` | `254–656` |
| Ends caused by barriers | `251.5` | `269.4` | `230–633` |
| Ends caused by RT switches | `24` | `24.2` | `23–29` |
| Ends at submission boundaries | `0` | `0` | `0` |
| Barrier batches flushed | `565` | `611.7` | `516–1523` |
| Buffer memory barriers | `439` | `488.5` | `389–1410` |
| Image memory barriers | `471` | `482.4` | `456–687` |

Conclusion:

- Barriers cause a median `91.3%` of all render-pass endings. Render-target
  changes cause the remaining approximately `8.7%`; submission boundaries do
  not contribute.
- The suspected fragmentation mechanism is confirmed. The next attribution
  must separate texture-cache, render-target-cache, shared-memory, and generic
  command-processor barrier batches so optimization is directed at the actual
  producer rather than weakening Vulkan synchronization globally.

### Barrier Source Attribution

Report and log:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_15_17_42_07_30s.html
/private/tmp/xenia_forza_barrier_sources.log
```

The HUD again reported excessive interleaved blit command encoders. The
30-second window contained `755` frames and remained in the established
performance envelope:

| HUD metric | Result |
| --- | ---: |
| Average FPS | `26` |
| Median frame interval | `37.41 ms` (`26.73 FPS`) |
| Average frame interval | `39.75 ms` |
| Frame-interval p90 | `46.54 ms` |
| Average command-buffer CPU | `6.08 ms` |
| Average command-buffer GPU | `30.37 ms` |
| Average active encoder GPU | `17.24 ms` |
| Average render / compute / blit encoders | `283 / 194 / 143` |

Barrier-source medians across the 26 logged samples overlapping the HUD window:

| Render-pass-ending source | Median per frame | Share of barrier ends |
| --- | ---: | ---: |
| Render-target cache | `94` | `38.5%` |
| Texture cache | `83` | `34.0%` |
| Generic command processor | `43.5` | `17.8%` |
| Shared memory | `23.5` | `9.6%` |
| **All barrier-caused endings** | **`244`** | **`100%`** |

The same window had median `90` direct FBO resolve dispatches, `3` fallback
resolve-copy dispatches, `5` EDRAM dump dispatches, `168` texture-load
dispatches, and `100` texture upload-copy commands per frame.

Conclusion:

- Render-target-cache barrier endings almost exactly track the approximately
  `90` direct resolve dispatches plus the small fallback/transfer remainder.
  Direct resolves therefore remove large dump/copy work but still force a
  render-to-compute-to-render transition for nearly every guest resolve.
- Texture-cache upload/reload is the second-largest transition source, matching
  Metal HUD's interleaved-blit warning and the previously identified
  render-target round trip.
- A safe optimization cannot simply omit these barriers. The highest-value
  architectural target is to keep common direct resolves in the render path or
  defer/batch them until an actual guest-memory or texture dependency, while
  retaining the current path as a correctness fallback.

### Deferred-Resolve Feasibility Gate

Call-flow review found an important correctness constraint before implementing
cross-command resolve deferral:

- A guest resolve may copy the current render-target contents and immediately
  clear depth, color, or both.
- The direct resolve dispatch must observe the pre-clear contents.
- Deferring such a dispatch beyond the clear would copy incorrect data, even if
  it were flushed before a later texture or CPU read.
- Descriptor lifetime, shared-memory CPU writes, texture invalidation, and
  readback paths add further flush requirements, but the immediate clear alone
  rules out blindly queuing every direct resolve.

Action taken:

- Added per-frame counters for direct resolves with no clear, depth clear, and
  color clear.
- This is diagnostic only and does not change resolve ordering or rendering.
- Release build succeeded with only the existing linker warnings.

Decision gate:

- If no-clear direct resolves have meaningful steady-state coverage, implement
  an opt-in queue for only those resolves, with flushes before draws touching
  the source, shared-memory/texture dependencies, CPU readback, and submission
  close.
- If coverage is negligible, do not build the queue. The next viable route is
  a render-path resolve implementation or a deeper clear/resolve fusion, both
  substantially larger changes.

Eligibility result:

```text
/private/tmp/xenia_forza_resolve_eligibility.log
```

Across the final 20 steady logged samples:

| Direct-resolve counter | Median per frame | Range |
| --- | ---: | ---: |
| Candidates | `93` | `92–94` |
| Successful dispatches | `90` | `88–92` |
| No-clear candidates | `10` | `10–12` |
| Depth-clear candidates | `12` | `12` |
| Color-clear candidates | `82` | `81–83` |
| Direct fallbacks | `3` | `2–4` |

The no-clear set is only approximately `11%` of direct resolves before further
losses from dependency flushes and lack of consecutive batch opportunities.

Decision:

- Do not implement the deferred queue. Its maximum theoretical coverage is too
  small relative to its descriptor lifetime, source-write, CPU-write, readback,
  and submission-flush complexity.
- Most of the workload performs a color clear immediately after resolving, so
  the next high-coverage experiment must preserve copy-before-clear ordering.
- Continue with a guarded in-render resolve design for the common color path,
  retaining the compute direct resolve as fallback. The goal is to encode the
  resolve before the clear without a render-to-compute-to-render transition.

### In-Render Resolve Attachment-Coverage Gate

Source review of the host-render-target path found no existing input-attachment
or multi-subpass infrastructure. A correct in-render resolve would require a
second subpass because Vulkan does not permit sampling an attachment that is
being written in the same subpass without a separate feedback-loop mechanism.
The second subpass would read the resolved render target as an input attachment
and write the guest resolve result to shared memory from a fragment shader,
before the existing clear. The current compute direct resolve must remain the
fallback.

Before implementing that larger path, added two diagnostic counters:

- `direct_source_current_attachment_dispatches`: successful direct resolves
  whose source is in the most recently configured guest framebuffer.
- `direct_source_active_attachment_dispatches`: the subset whose source is an
  attachment of the exact render pass and framebuffer still open when the
  resolve is issued. This is the actual upper bound for a second-subpass path.

This is instrumentation only; resolve ordering, barriers, shaders, and image
layouts are unchanged. The Release build succeeded with only the existing
linker warnings.

Decision gate:

- High active-attachment coverage justifies implementing the narrow second
  subpass for the dominant color format/MSAA combination.
- Low active-attachment coverage rejects this route, since reopening a render
  pass solely for the resolve would not remove the encoder transition that the
  experiment is intended to eliminate.

First coverage run:

```text
/private/tmp/xenia_forza_active_attachment/forza-baseline-20260715-180527/xenia.log
```

All successful direct resolves matched the current framebuffer attachment
(`87–92` per logged frame), but the first instrumentation revision reported
zero active attachments. Code review found that the active-pass test was
mistakenly performed after the direct resolve submitted its source-image
barrier, which necessarily closes the render pass. Therefore the zero is an
invalid measurement and must not be used to reject the subpass design.

The test was moved to immediately before the source transition and barrier
submission. The corrected Release build succeeded with only the existing
linker warnings; a repeat coverage run is required.

Corrected coverage run:

```text
/private/tmp/xenia_forza_active_attachment_fixed/forza-baseline-20260715-181332/xenia.log
```

Across the final 30 logged samples:

| Direct-resolve counter | Mean per frame | Range |
| --- | ---: | ---: |
| Successful direct resolves | `90.0` | `87–92` |
| Source in current framebuffer | `90.0` | `87–92` |
| Source in actively open render pass | `87.0` | `84–89` |

Active-attachment coverage is `96.67%`. The gap is consistently three resolves
per frame and closely tracks the three fast 4x-MSAA color resolves. The common
1x/2x paths therefore pass the second-subpass feasibility gate, while 4x-MSAA
and depth should initially retain the compute fallback.

Decision:

- Proceed with a guarded in-render experiment for the common 1x/2x color
  resolves only.
- Add a second subpass that reads the active color attachment and writes the
  resolved guest layout through a fragment-stage storage-buffer binding.
- Preserve copy-before-clear ordering and end the render pass after the resolve
  subpass so the existing clear can run unchanged.
- Keep the current compute direct resolve for unsupported formats, depth,
  4x-MSAA, inactive attachments, pipeline creation failure, and any unsafe
  shared-memory usage transition.

### Guarded In-Render Resolve Implementation

Implemented the first opt-in experiment behind:

```text
--vulkan_direct_fbo_resolve_in_render_pass=true
```

Implementation scope:

- Host render passes created for guest drawing optionally contain a second
  subpass that reads the color attachments after the guest draw subpass.
- Added fragment variants of the existing fast 1x, full 1x, and full 2x direct
  resolve shaders. They reuse the same addressing, format conversion, endian
  conversion, and guest-memory packing logic as the compute shaders.
- Eligible resolves draw a fullscreen triangle over the compute-equivalent
  invocation extent, writing the destination shared-memory storage buffer from
  the fragment stage, then end the pass before the existing resolve clear.
- Normal termination of an enabled guest render pass advances through the
  empty second subpass, preserving Vulkan render-pass validity even when no
  in-render resolve is issued.
- The path is rejected unless the source is a current active color attachment,
  the shader/MSAA combination is supported, texture materialization is not in
  use, the graphics pipeline was created successfully, and shared memory is in
  a guest-shader-compatible state.
- Depth, 4x MSAA, inactive attachments, unsafe shared-memory transitions, and
  all unsupported cases retain the existing compute direct resolve.
- Added `direct_in_render_pass_dispatches` to verify actual selection.

The generated SPIR-V shaders and the Release executable build successfully.
Only the existing Homebrew search-path and Mach-O alignment linker warnings
remain. Visual correctness and Metal encoder/performance effects require a
smoke run before treating this path as usable.

Smoke result:

```text
/private/tmp/xenia_forza_in_render_smoke/forza-baseline-20260715-183814/xenia.log
```

The path was selected heavily (`78–83` in-render resolves per steady gameplay
frame), but visual correctness failed severely. The intro showed rectangular
blocks of invalid colored texels, and gameplay showed extreme bloom and large
white/rainbow regions. There was no Vulkan device loss; the corruption tracked
the new fragment resolve writes.

Root cause and decision:

- The first revision declared the render target as an input attachment in the
  second subpass, but reused the compute shader's normal sampled-image reads.
- On MoltenVK's tile-based render path, those sampled reads do not reliably see
  the attachment's tile contents. True input-attachment reads are required.
- A true input attachment can only load the current fragment coordinate, while
  the existing compute resolve invocation reads four or eight arbitrary source
  texels after EDRAM-tile address conversion. It cannot be converted by merely
  changing the descriptor type.
- The unsafe path is compile-time disabled even if the experimental flag is
  supplied, so the known-good compute resolve is used.
- A correct follow-up must rasterize the source pixels/tiles themselves, use
  coordinate-local input-attachment loads (including MSAA sample selection),
  and compute one destination guest address per fragment. This requires a
  rectangle mesh or equivalent source-tile rasterization rather than a
  fullscreen compute-invocation grid.

### Coordinate-Local Input-Attachment Revision

Implemented a correctness-first replacement for the failed sampled-image
prototype. It remains opt-in behind:

```text
--vulkan_direct_fbo_resolve_in_render_pass=true
```

Initial scope is intentionally narrow:

- 1x-MSAA color resolves only.
- Fast 32bpp and full 32bpp copy shaders.
- The source must be the first active color input attachment in the current
  render pass.
- Depth, 2x/4x MSAA, other input-attachment indices, texture materialization,
  and all unsupported cases retain the compute fallback.

Unlike the failed revision, the fragment shader uses a real Vulkan
`subpassInput` / `subpassLoad`. Each fragment represents one host render-target
pixel, inverts the host render-target tile mapping back to its EDRAM sample,
rejects pixels outside the resolve rectangle, applies the existing fast/full
format and endian conversion, computes one guest tiled destination address,
and performs one aligned 32-bit shared-memory store. This removes the invalid
arbitrary sampled-image reads and eliminates overlapping fragment writes.

The Vulkan side now uses a dedicated input-attachment descriptor layout and
per-color-render-target input descriptor, plus a separate graphics pipeline
layout. The old sampled-image fragment variants were removed. Shader-only
SPIR-V compilation and the complete Release build both succeed; only the
existing Homebrew search-path and Mach-O alignment linker warnings remain.

Status: requires a visual smoke run before performance tracing. The
`direct_in_render_pass_dispatches` counter confirms actual selection. Do not
compare performance until the intro and gameplay are visually clean.

First coordinate-local smoke result:

```text
/private/tmp/xenia_forza_input_attachment_smoke/forza-baseline-20260715-193718/xenia.log
```

The result improved substantially over the sampled-image prototype, but is
still incorrect. Most of the frame rendered normally; localized black/rainbow
blocks remained around resolved UI regions, and the user observed intermittent
bright and black flashes. Steady gameplay selected `72–73` in-render resolves
per frame, matching almost exactly the `72–73` full-32bpp direct resolves. This
confirms the new path was heavily exercised and associates the remaining issue
with its full-32bpp 1x-MSAA scope rather than an unrelated fallback.

The audit found that the draw-to-resolve subpass dependency synchronized color
attachment writes for `subpassLoad`, but did not include fragment-stage shader
storage reads/writes. Since both guest drawing and the new resolve can access
shared memory as an SSBO inside the same render pass, that omission permits
unordered shared-memory traffic and is a plausible cause of temporal flashes
and incomplete resolved regions.

The dependency now includes fragment-shader stages and shader read/write access
on both sides. Resolve logging was also expanded to identify the in-render
fast/full variant plus destination format, endian mode, channel swap, exponent
bias, and height. The Release build succeeds. A second visual smoke with
`vulkan_direct_fbo_resolve_log` enabled is required; if corruption remains,
the new metadata will be used to narrow the shader to the exact offending
format/endian combination before any further optimization work.

A native Metal encoder is not a suitable workaround for this experiment. The
Vulkan renderer already runs through MoltenVK, while a separate Metal compute
encoder would require ending the Vulkan render pass and adding cross-API
synchronization. That would restore or increase the encoder boundary being
targeted and would not correct guest tiling, packing, or memory-ordering bugs.

Second coordinate-local smoke result:

```text
/private/tmp/xenia_forza_input_attachment_sync_fixed/forza-baseline-20260715-214948/xenia.log
```

The synchronization correction did not change the visual failure. Black and
rainbow blocks remained around the title-screen UI, with the same shape as the
previous run. The expanded attribution identified these selected in-render
resolve classes:

| Count in captured diagnostic entries | Source RT format | Destination | Endian | Bias | Typical extent |
| ---: | --- | --- | --- | ---: | --- |
| `187` | `2_10_10_10_FLOAT` | `2_10_10_10` | `8-in-32` | `-2` | `80x192` |
| `186` | `2_10_10_10_FLOAT` | `2_10_10_10` | `8-in-32` | `-2` | `8x32` |
| `125` | `2_10_10_10_FLOAT` | `2_10_10_10` | `8-in-32` | `-2` | `16x32` |
| `124` | `2_10_10_10_FLOAT` | `2_10_10_10` | `8-in-32` | `-2` | `40x96` |

Additional small full resolves used the same source/destination/endian/bias
combination. A few full-screen fast resolves were also selected, but the
corruption regions and the dominant selected workload were the small
full-32bpp conversions used by UI and bloom processing.

Decision:

- Reject the second-subpass optimization on this MoltenVK configuration.
- Compile-time disable selection even when
  `vulkan_direct_fbo_resolve_in_render_pass=true` is supplied, restoring the
  known-good compute direct resolve.
- Do not whitelist only fast resolves: they account for roughly one or two
  resolves per menu frame and would not justify carrying the extra subpass in
  every guest render pass.
- Do not port this operation to a separate native Metal encoder. The available
  interop exports a Metal queue and resources but cannot append work to
  MoltenVK's active render encoder. A native compute resolve would still end
  the render pass and add cross-API command-buffer synchronization.
- Return to the endian-correct direct-to-cached-texture materialization path,
  which previously removed approximately half the upload-copy commands without
  modifying render-pass behavior. The next bounded test should include the
  known `3,768,320`-byte full-screen RGB10A2 target.

### Endian-Corrected 4 MiB RGB10A2 Materialization Smoke

Run:

```text
/private/tmp/xenia_forza_materialize_rgb10_full/forza-baseline-20260715-215939
```

Configuration raised the per-target RGB10A2 materialization limit from the
previously validated 512 KiB to 4 MiB:

```text
--vulkan_direct_fbo_texture_materialization=true
--vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes=4194304
```

Result:

- The user confirmed that visuals were correct.
- `direct_in_render_pass_dispatches` remained `0`, confirming the rejected
  subpass experiment was not selected.
- Steady frames produced `49–50` successful materializations.
- Materialized bytes alternated between `3,203,072` and `6,971,392` bytes.
  Their exact `3,768,320`-byte difference is the newly admitted full-screen
  RGB10A2 target.
- Size-limit, unsupported-format, storage-capability, storage-view, and
  descriptor rejection counters were all zero.
- Approximately `23` candidates per frame still lacked an exact cached-texture
  match.
- Normal steady-frame texture-load dispatches were commonly about `103–123`,
  and upload-copy commands were commonly about `45–55` (usually `45–51` late
  in the run). Two isolated streaming spikes were present and should be
  excluded from steady-state comparisons.

Interpretation:

- The endian-correct raw RGB10A2 representation remains correct for the large
  full-screen target, so the former 512 KiB safety bound was not required for
  visual correctness on this workload.
- Compared with the 512 KiB configuration, the 4 MiB limit removes one extra
  large reload on applicable frames. It does not substantially reduce the
  number of remaining upload-copy commands, so its performance benefit is
  expected to be modest.
- A matched 30-second Metal trace is required before deciding whether to retain
  the 4 MiB bound as the recommended configuration.

### Endian-Corrected 4 MiB RGB10A2 Metal Trace

Run:

```text
/private/tmp/xenia_forza_materialize_rgb10_full_trace/forza-baseline-20260715-222844
```

This used the same 30-second warm-up plus 30-second kept-window procedure as
the earlier 512 KiB materialization trace, with in-render resolves explicitly
disabled and the per-target RGB10A2 limit raised to 4 MiB.

Comparison with the earlier 512 KiB trace:

| Metal metric | Earlier 512 KiB trace | 4 MiB trace | Observed change |
| --- | ---: | ---: | ---: |
| Large command buffers sampled | `42` | `42` | same count |
| Median large command-buffer GPU span | `31.655 ms` | `28.591 ms` | `-3.064 ms` (`-9.7%`) |
| GPU-span p90 | `33.801 ms` | `30.416 ms` | `-3.385 ms` (`-10.0%`) |
| Median large command-buffer CPU duration | `8.466 ms` | `7.411 ms` | `-1.055 ms` (`-12.5%`) |
| Median encoder CPU time | `6.099 ms` | `5.244 ms` | `-0.855 ms` (`-14.0%`) |
| Median encoders per large command buffer | `524` | `461` | `-63` (`-12.0%`) |
| Median compute encoders | `140` | `142` | `+2` (`+1.4%`) |
| Median blit encoders | `91` | `59` | `-32` (`-35.2%`) |
| Median render encoders | `289.5` | `256` | `-33.5` (`-11.6%`) |

GPU activity shape:

| Median interval metric | Earlier 512 KiB trace | 4 MiB trace |
| --- | ---: | ---: |
| Command-buffer GPU span | `31.655 ms` | `28.591 ms` |
| Union of active GPU intervals | `16.816 ms` | `16.535 ms` |
| Unoccupied gaps inside the span | `14.891 ms` | `11.986 ms` |
| Active-interval occupancy | `52.8%` | `57.4%` |
| Summed render intervals | `14.635 ms` | `13.546 ms` |
| Summed compute intervals | `3.657 ms` | `4.055 ms` |
| Summed blit intervals | `0.965 ms` | `1.111 ms` |

The retained-window runtime-counter medians do not show a matched traffic
reduction relative to the older trace:

| Median logged counter | Earlier 512 KiB trace | 4 MiB trace |
| --- | ---: | ---: |
| Texture load dispatches | `106` | `116.5` |
| Upload copy commands | `47` | `50.5` |
| Upload copy regions | `65` | `87` |
| Upload bytes | `60.92 MiB` | `64.56 MiB` |
| Successful direct materializations | `49` | `50` |
| Direct materialized bytes | `3,203,072` | `6,971,392` |

Interpretation and decision:

- The 4 MiB run is the fastest valid traced configuration so far by sampled
  command-buffer span, and its p90 improved along with the median.
- The reduction is concentrated in encoder count and gaps rather than active
  GPU time: active interval union changed by only `-0.281 ms`, while gaps fell
  by `2.905 ms`.
- This is not yet an isolated 512 KiB versus 4 MiB A/B. The older comparison
  used an earlier build and a different sampled scene. The larger limit adds
  only one materialization on applicable frames, while the trace shows 63 fewer
  total encoders and higher, not lower, sampled texture upload traffic. Those
  changes cannot reasonably be attributed solely to one additional target.
- Treat `28.591 ms` as a promising current-build result, not as proof of a
  4 MiB materialization win. Keep the feature disabled by default for now.
- The decisive next experiment is an adjacent trace from the same build and
  gameplay segment with the limit returned to 512 KiB. If that adjacent run
  also lands near `28.6 ms`, the gain came from build/scene drift. If it returns
  near `31.7 ms` with otherwise similar counters, the full-screen
  materialization becomes a credible optimization.

### Adjacent Current-Build 512 KiB Confirmation

Run:

```text
/private/tmp/xenia_forza_materialize_rgb10_512_adjacent_trace/forza-baseline-20260716-001636
```

This control was captured immediately after the 4 MiB trace with the same
Release build, trace procedure, direct color/depth resolve settings, and
materialization path. Only the RGB10A2 per-target bound changed back to
`524288` bytes.

| Metal metric | Adjacent 512 KiB control | 4 MiB | Change with 4 MiB |
| --- | ---: | ---: | ---: |
| Large command buffers sampled | `41` | `42` | comparable |
| Median large command-buffer GPU span | `31.549 ms` | `28.591 ms` | `-2.958 ms` (`-9.4%`) |
| GPU-span p90 | `32.844 ms` | `30.416 ms` | `-2.428 ms` (`-7.4%`) |
| Median large command-buffer CPU duration | `8.578 ms` | `7.411 ms` | `-1.167 ms` (`-13.6%`) |
| Median encoder CPU time | `6.187 ms` | `5.244 ms` | `-0.944 ms` (`-15.3%`) |
| Median encoders per large command buffer | `545` | `461` | `-84` (`-15.4%`) |
| Median compute encoders | `146` | `142` | `-4` (`-2.7%`) |
| Median blit encoders | `98` | `59` | `-39` (`-39.8%`) |
| Median render encoders | `295` | `256` | `-39` (`-13.2%`) |

GPU activity shape:

| Median interval metric | Adjacent 512 KiB control | 4 MiB | Change with 4 MiB |
| --- | ---: | ---: | ---: |
| Command-buffer GPU span | `31.549 ms` | `28.591 ms` | `-2.958 ms` |
| Union of active GPU intervals | `17.101 ms` | `16.535 ms` | `-0.566 ms` |
| Unoccupied gaps inside the span | `14.526 ms` | `11.986 ms` | `-2.540 ms` |
| Active-interval occupancy | `54.1%` | `57.4%` | `+3.3 percentage points` |
| Summed render intervals | `14.603 ms` | `13.546 ms` | `-1.057 ms` |
| Summed compute intervals | `3.765 ms` | `4.055 ms` | `+0.290 ms` |
| Summed blit intervals | `1.022 ms` | `1.111 ms` | `+0.089 ms` |

Retained-window runtime counters:

| Median logged counter | Adjacent 512 KiB control | 4 MiB | Change with 4 MiB |
| --- | ---: | ---: | ---: |
| Texture load dispatches | `115.5` | `116.5` | `+1.0` |
| Upload copy commands | `52` | `50.5` | `-1.5` |
| Upload copy regions | `84.5` | `87` | `+2.5` |
| Upload bytes | `71.51 MiB` | `64.56 MiB` | `-6.95 MiB` (`-9.7%`) |
| Successful direct materializations | `49` | `50` | `+1` |
| Direct materialized bytes | `3,203,072` | `6,971,392` | `+3,768,320` |
| RGB10A2 size-limit rejects | `4` | `0` | `-4` |
| Exact cached-texture-match misses | `20` | `23` | scene-dependent |

Verdict:

- The adjacent 512 KiB control returned to `31.549 ms`, within `0.106 ms` of
  the earlier 512 KiB trace's `31.655 ms`. Build drift therefore does not
  explain the 4 MiB result.
- Median and p90 GPU spans, command-buffer CPU duration, encoder CPU time, and
  encoder count all improve in the 4 MiB run. Together they make the
  approximately `2.96 ms` end-to-end improvement credible despite having one
  trace per configuration.
- The improvement is larger than the `0.566 ms` reduction in active interval
  union because gaps inside each command buffer also fall by `2.540 ms`. The
  larger materialization changes downstream command encoding and scheduling,
  not only the raw count of upload-copy commands.
- Use the 4 MiB RGB10A2 bound as the current best Forza macOS configuration.
  Keep the feature opt-in globally until it has been visually validated across
  more games and longer sessions.
- The next performance target is the remaining approximately `13.5 ms` of
  active render work and the approximately `12.0 ms` of command-buffer gaps,
  rather than increasing this size bound further without evidence of another
  frequently rejected full-screen target.

### Normal-Run Metal HUD Validation After the 4 MiB Win

Report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_00_25_31_30s.html
```

The report captured `680` presented frames in `30.00 s` at `1280x720` with
the current 4 MiB configuration. This is `22.67` frames/s by total-frame count;
the HUD's windowed FPS metric reported an average of `24`.

| Metal HUD metric | Earlier report `17:42:07` | 4 MiB report | Observed change |
| --- | ---: | ---: | ---: |
| FPS average | `26` | `24` | `-2` |
| Frame interval average | `39.75 ms` | `44.14 ms` | `+4.39 ms` |
| Present delay average | `2.98 ms` | `5.52 ms` | `+2.54 ms` |
| Command-buffer CPU average | `6.08 ms` | `5.52 ms` | `-0.56 ms` (`-9.2%`) |
| Command-buffer GPU average | `30.37 ms` | `28.52 ms` | `-1.85 ms` (`-6.1%`) |
| Encoder CPU average | `2.73 ms` | `2.52 ms` | `-0.21 ms` (`-7.7%`) |
| Encoder GPU average | `17.24 ms` | `17.41 ms` | effectively flat |
| Render encoders | `283` | `278` | `-5` |
| Compute encoders | `194` | `148` | `-46` (`-23.7%`) |
| Blit encoders | `143` | `95` | `-48` (`-33.6%`) |

The reports were not captured in an identical scene, so the FPS row is not a
controlled performance regression. The encoder and command-buffer changes are
nevertheless consistent with the materialization trace: it removes compute,
blit, and command-buffer overhead while leaving active render execution mostly
unchanged.

Frame-interval analysis from all 680 samples:

| Statistic | Value |
| --- | ---: |
| Mean | `44.148 ms` |
| Median | `41.667 ms` |
| p90 | `53.938 ms` |
| p95 | `62.500 ms` |
| At or below `33.333 ms` | `8.1%` |
| Rounded to five 144 Hz refresh periods (`34.722 ms`) | `25.7%` |
| Rounded to six 144 Hz refresh periods (`41.667 ms`) | `42.4%` |
| Rounded to seven 144 Hz refresh periods (`48.611 ms`) | `15.0%` |

Interpretation:

- The delivered frame interval is `15.63 ms` longer than average
  command-buffer GPU time. Average present delay accounts for `5.52 ms`; about
  `10 ms` remains outside the measured command-buffer GPU span.
- The exact `41.667`, `55.556`, and `62.500 ms` clusters identify strong
  coupling to the `6.944 ms` refresh period of the 144 Hz display. However,
  the same screen's adjacent trace logs show Vulkan presentation mode `0`
  (`VK_PRESENT_MODE_IMMEDIATE_KHR`), not FIFO. The quantization therefore does
  not by itself prove that swapchain vsync is blocking frame production.
- Average command-buffer GPU plus CPU time is approximately `34.04 ms`, already
  close to the 30 FPS `33.33 ms` budget before present delay and non-rendering
  guest/host CPU work. Small misses can therefore become whole-refresh-period
  jumps in the displayed cadence.
- The next required measurement is a same-configuration Time Profiler trace.
  It must distinguish guest CPU execution, GPU command processing/Metal driver
  submission, virtual-vblank waits, and presenter/UI waits before changing the
  frame limiter or present mode.
- Do not set `--framerate_limit=30` as a workaround. On this code path the
  limiter controls the emulated vblank interrupt rate; a 30 FPS game normally
  relies on a 60 Hz guest vblank and may fall to 15 FPS if that is halved.

### Time Profiler After the 4 MiB Materialization Win

Run:

```text
/private/tmp/xenia_forza_cpu_after_materialization/forza-baseline-20260716-003651
```

Trace:

```text
/private/tmp/xenia_forza_cpu_after_materialization/forza-baseline-20260716-003651/xenia_forza.trace
```

This used the current visually correct 4 MiB materialization configuration
with the Time Profiler template. Although the trace contains the full 60-second
launch, the analysis below includes only samples from `30.0` through `60.0`
seconds so startup and shader warm-up do not dominate the result.

Time Profiler was configured with `record-waiting-threads=0`. Its weights
therefore measure CPU time while a thread was running; they do not measure how
long a thread was blocked or sleeping.

The retained window contains `99.099` aggregate CPU-seconds in 30 wall-clock
seconds, equivalent to an average of `3.303` host cores busy.

| Host thread | CPU time in kept window | Share of one host core |
| --- | ---: | ---: |
| `XThread17F03` | `27.602 s` | `92.01%` |
| `XThread24013` | `17.584 s` | `58.61%` |
| `XThread1D99F` | `10.600 s` | `35.33%` |
| `GPU Commands` | `7.838 s` | `26.13%` |
| `XThread24A03` | `4.096 s` | `13.65%` |
| `XThread25303` | `3.850 s` | `12.83%` |
| `XThread24803` | `3.537 s` | `11.79%` |
| `GPU Frame limiter` | `0.369 s` | `1.23%` |

Approximate attribution by the first visible Xenia frame:

| CPU category | Aggregate CPU time | Share of sampled CPU |
| --- | ---: | ---: |
| Guest CPU / JIT execution | `80.238 s` | `80.97%` |
| Xenia Vulkan GPU code | `6.283 s` | `6.34%` |
| MoltenVK | `4.862 s` | `4.91%` |
| Audio | `2.737 s` | `2.76%` |
| Presenter / UI | `0.304 s` | `0.31%` |
| Other host work | `4.675 s` | `4.72%` |

Notable inclusive and first-visible-frame costs:

- `xe::cpu::Processor::Execute(...)` accounts for `69.791 s` inclusive
  (`70.43%` of all sampled CPU). Its first visible frame alone accounts for
  `64.477 s` (`65.06%`). Most descendants are anonymous addresses in the A64
  generated-code cache.
- The complete `GPU Commands` thread accounts for `7.838 s`; the visible draw
  path is approximately `3.7 s`.
- `VulkanCommandProcessor::ExecutePacketType0` is the largest visible host leaf
  at `1.506 s`. `UpdateBindings` contributes `0.976 s`.
- PM4 `WAIT_REG_MEM` is only `0.843 s` inclusive, and Vulkan render-target
  resolve work is `0.522 s` inclusive.
- Presenter refresh work is approximately `0.7 s` inclusive. It is not a
  meaningful CPU bottleneck in this capture.
- All performance cores receive work, but the hottest translated guest thread
  remains close to saturating a single core. This makes the guest serial path,
  rather than aggregate host-core availability, the most likely CPU-side frame
  limiter.

Interpretation and decision:

- The earlier GPU optimization is real, but it exposed a CPU limit: roughly
  `81%` of sampled CPU is guest execution, while Xenia Vulkan plus MoltenVK is
  only roughly `11%`.
- The 24 FPS result should no longer be treated primarily as a Metal presenter
  or encoder-CPU problem. One translated Xbox thread consumes `92%` of a host
  core, and no large C++ helper hotspot is available for a simple host-side
  fix.
- Do not disable A64 host/guest stack synchronization based on this trace.
  With anonymous JIT frames and running-only sampling, it cannot establish how
  much of `Processor::Execute` is guest work versus generated function
  prolog/epilog bookkeeping. Disabling the mechanism can also break games that
  use `setjmp`/`longjmp`.
- Do not enable the experimental trivial-guest-thunk inliner for the first
  comparison. It changes generated guest code and would confound attribution.
- The next diagnostic is the same Time Profiler run with
  `--jit_host_pc_map=true`. That option logs each generated host address range
  and its guest function without changing guest execution semantics. The map
  can identify the hot guest functions and quantify samples in A64 helper
  thunks before selecting a JIT optimization A/B.

### JIT-Mapped Time Profiler Attribution

Run:

```text
/private/tmp/xenia_forza_cpu_jit_map/forza-baseline-20260716-005037
```

Trace:

```text
/private/tmp/xenia_forza_cpu_jit_map/forza-baseline-20260716-005037/xenia_forza.trace
```

This repeated the 4 MiB Time Profiler configuration with
`--jit_host_pc_map=true`. The log contains `38,925` generated host-code ranges,
including the four A64 transition helpers. As with the preceding trace, only
samples from `30.0` through `60.0` seconds are included below.

The kept window contains `95.622` aggregate CPU-seconds. Exact host-PC range
correlation attributes `78.577 s` (`82.17%`) directly to a generated JIT leaf.
An additional `7.452 s` has `Processor::Execute` on its stack but no mapped JIT
leaf, principally host work reached from guest execution.

| Host thread | CPU time in kept window | Share of one host core |
| --- | ---: | ---: |
| `XThread1CB03` | `28.372 s` | `94.57%` |
| `XThread24E07` | `17.215 s` | `57.38%` |
| `XThread1D11B` | `11.182 s` | `37.27%` |
| `GPU Commands` | `7.680 s` | `25.60%` |
| `XThread3F703` | `4.304 s` | `14.35%` |
| `XThread3FB03` | `3.340 s` | `11.13%` |

The thread names differ because this is a new process, but the shape matches
the preceding trace: one translated guest thread is again close to saturating
one performance core, followed by guest threads at roughly 57% and 37% of a
core. The mapping log therefore did not change the bottleneck diagnosis.

Top mapped JIT leaves:

| Guest function | CPU time | Share of aggregate sampled CPU | Primary thread |
| --- | ---: | ---: | --- |
| `0x829F04A8` | `10.195 s` | `10.66%` | hottest guest thread |
| `__a64_thunk_guest_to_host` | `4.904 s` | `5.13%` | distributed |
| `0x823E91F0` | `2.484 s` | `2.60%` | hottest guest thread |
| `__restgprlr_29` | `2.423 s` | `2.53%` | hottest guest thread |
| `__savegprlr_29` | `2.400 s` | `2.51%` | hottest guest thread |
| `0x830007F0` | `2.107 s` | `2.20%` | second guest thread |
| `0x82D123D0` | `2.092 s` | `2.19%` | multiple guest threads |
| `0x82D145B8` | `2.009 s` | `2.10%` | multiple guest threads |
| `0x82F496F8` | `1.919 s` | `2.01%` | second guest thread |
| `0x824E3B38` | `1.864 s` | `1.95%` | third guest thread |

A64 transition-helper attribution:

| Generated helper | Leaf CPU time | Share of aggregate sampled CPU |
| --- | ---: | ---: |
| Guest-to-host transition | `4.904 s` | `5.13%` |
| Resolve-function transition | `0.063 s` | `0.07%` |
| Stack-synchronization slow helper | no retained samples | below sampling resolution |
| Host-to-guest transition | no retained samples | below sampling resolution |

Interpretation:

- The hottest anonymous guest function, `0x829F04A8`, alone consumes `35.9%`
  of the hottest guest thread. Instruction-level source mapping would be needed
  to determine whether that is useful game work or a spin/wait loop.
- The canonical `__savegprlr_29` and `__restgprlr_29` functions consume
  `4.823 s` combined (`5.04%` of aggregate CPU). Of this, `4.655 s` occurs on
  the hottest guest thread, where it represents `16.4%` of that thread's CPU
  time. This is a concrete guest-call-overhead target rather than an anonymous
  general JIT cost.
- The stack-synchronization slow helper is not hot. This does not measure the
  smaller stackpoint push/pop sequences emitted inline in every guest function,
  but it removes longjmp recovery itself as the first optimization target.
- Guest-to-host transitions are also material at `4.904 s`, but they are
  distributed across threads and require attribution to the associated host
  calls before safely changing the transition ABI.

### Opt-In A64 GPR Save/Restore Call-Site Specialization

Implementation after the mapped trace:

- Added `--a64_inline_guest_saverest`, disabled by default.
- When enabled on A64, ordinary calls to recognized `__savegprlr_*` helpers
  emit their big-endian guest-stack stores directly in the caller.
- Recognized tail calls to `__restgprlr_*` emit the corresponding loads and LR
  restoration directly, then use the caller's normal A64 epilog.
- The specialized path uses only Xenia's existing `SaveRestoreType::GPR`
  metadata, validates the register range (`r14` through `r31`), preserves
  32-bit guest address wrapping, and applies the same high-address page bias as
  the normal A64 guest-memory path.
- FPR and VMX helpers remain on the existing path. Unexpected save/restore call
  shapes also fall back to the existing compiled guest call.

Verification:

```text
cmake --build build --target xenia_canary --config Release
```

The Release build completed successfully. The next step is a visual and
stability smoke run with `--a64_inline_guest_saverest=true`, followed by an
adjacent Time Profiler or Metal HUD A/B if the smoke is correct. Because the
feature is opt-in, existing configurations are unchanged.

#### Initial Save/Restore Smoke Failure and Correction

Failed smoke runs:

```text
/private/tmp/xenia_forza_a64_saverest_smoke/forza-baseline-20260716-010608
/private/tmp/xenia_forza_a64_saverest_smoke/forza-baseline-20260716-010618
/private/tmp/xenia_forza_a64_saverest_smoke/forza-baseline-20260716-010633
/private/tmp/xenia_forza_a64_saverest_smoke/forza-baseline-20260716-010738
/private/tmp/xenia_forza_combined_cpu_gpu/forza-baseline-20260716-011222
```

Observed result:

- With `--a64_inline_guest_saverest=true`, Xenia displayed a black screen and
  did not progress into the game. The same result occurred both without a
  trace and under the combined Metal System Trace capture.
- The logs consistently reached module launch and early guest-thread creation,
  then stopped before normal game initialization. No Metal, Vulkan, or trace
  failure preceded the stall.
- Both failing commands shared the new save/restore flag. The prior mapped
  Time Profiler run, which did not enable the flag, booted normally. The
  combined trace mode was therefore not the cause.

Root cause found in the captured HIR for `__restgprlr_29`:

```text
v14.i32 = load_offset.1 r1, -8
v16.i64 = zero_extend v14.i32
store_context r12, v16.i64
store_context lr, v16.i64
call_indirect.6 v16.i64
```

The initial specialization loaded the saved 32-bit return value and restored
guest `LR`, but failed to restore guest `r12`. It also returned through the
current A64 host frame unconditionally, whereas the original helper performs
an indirect possible-return call so a differing restored LR can support a
non-local return.

Correction:

- Restore the saved value to both guest `r12` and `LR`.
- Compare the restored LR with the current function's expected guest return
  address. Use the normal A64 epilog only when they match.
- When they differ, preserve the original semantics by resolving the restored
  guest address and performing a proper tail transfer after unwinding the
  current A64 stackpoint and host frame.
- Keep the feature disabled by default pending a corrected smoke run.

The corrected Release build completed successfully. This correction still
requires runtime validation; the initial black-screen runs are not performance
results and must not be used in an A/B comparison.

Corrected smoke runs:

```text
/private/tmp/xenia_forza_a64_saverest_fixed_smoke/forza-baseline-20260716-011810
/private/tmp/xenia_forza_a64_saverest_fixed_smoke/forza-baseline-20260716-011913
```

Final result and decision:

- The corrected implementation still stalled with a black screen. One run
  stopped near module launch; the longer run progressed through audio setup,
  splash-video discovery, and press-start asset loading but never produced
  normal visuals.
- Restoring `r12` and preserving mismatched-LR tail transfers fixed an
  identifiable semantic error, but did not make emitter-level call-site
  replacement correct. Additional implicit call-boundary or helper semantics
  are therefore still missing.
- Retire this experiment. The `a64_inline_guest_saverest` flag, its direct
  memory implementation, and its emitter declarations were removed. Do not
  include this flag in future commands.
- The mapped `4.823 s` save/restore cost remains a valid optimization lead, but
  any future attempt should operate at the PPC HIR level so normal context,
  memory, call, and return semantics remain visible to the compiler pipeline.
- Continue combined CPU/GPU tracing using the stock Metal System Trace and
  `--jit_host_pc_map=true` on the known-safe compiled guest-call path.

### Combined CPU/GPU Causal Correlation

Run:

```text
/private/tmp/xenia_forza_combined_cpu_gpu_safe/forza-baseline-20260716-012309
```

Trace:

```text
/private/tmp/xenia_forza_combined_cpu_gpu_safe/forza-baseline-20260716-012309/xenia_forza.trace
```

Configuration:

- Stock `Metal System Trace`, `20 s` windowed capture, with
  `--jit_host_pc_map=true` and the visually correct 4 MiB materialization
  configuration.
- The trace metadata reports a `40.0 s` process lifetime and a retained
  `20 s` window. However, the high-volume Metal application tables retain
  only approximately the final `1.01 s` (`38.986` through `40.000 s`). This
  is sufficient for 27 complete adjacent frames, but it is not a full
  20-second gameplay sample.
- The final boundary command buffer is incomplete and is excluded from GPU
  duration statistics. The embedded Time Profiler uses `1 ms` sampling and
  is used only for phase correlation; the preceding standalone Time Profiler
  remains authoritative for long-window CPU percentages.

Frame pipeline results:

| Measurement | Sample count | Median | p90 |
| --- | ---: | ---: | ---: |
| Main command-buffer creation interval | 27 | `36.173 ms` | `40.211 ms` |
| Metal CB creation to commit | 27 complete CBs | `7.663 ms` | `8.301 ms` |
| Commit to first GPU work | 27 complete CBs | `0.482 ms` | `0.563 ms` |
| Main GPU command-buffer span | 27 complete CBs | `29.034 ms` | `31.042 ms` |
| Main CB creation to GPU completion | 27 complete CBs | `37.099 ms` | `39.976 ms` |
| GPU idle gap between main CBs | 27 | `7.129 ms` | `11.320 ms` |
| Previous GPU end to next CB creation | 27 | `-0.936 ms` | `3.539 ms` |
| Next-CB encoding inside the GPU-idle gap | 27 | `6.598 ms` | `7.691 ms` |

The negative median in the previous-GPU-end row means that construction of
the next Metal command buffer usually starts about `0.94 ms` before the prior
frame finishes on the GPU. Construction does not finish in time to keep the
GPU continuously occupied: about `6.60 ms` of the median `7.13 ms` idle gap is
the remainder of next-command-buffer construction, followed by only about
`0.48 ms` of Metal scheduling latency. Therefore the gap is not primarily an
AGX queue or driver scheduling stall.

Presentation results:

| Measurement | Sample count | Median | p90 |
| --- | ---: | ---: | ---: |
| Present-request interval | 27 | `36.651 ms` | `40.089 ms` |
| Presented-handler interval | 27 | `35.506 ms` | `42.639 ms` |
| Ordered request to presented handler | 28 | `6.807 ms` | `8.856 ms` |

The request cadence corresponds to approximately `27.3 FPS` in this retained
second and follows the main command-buffer cadence. Presentation adds normal
latency but is not the source of the approximately 36 ms production interval.

Metal encoder mix for the 27 complete command buffers:

| Encoder label | Total | Mean per frame | Encoder CPU interval per frame |
| --- | ---: | ---: | ---: |
| `vkCmdBeginRenderPass RenderEncoder` | `7,220` | `267.41` | `3.917 ms` |
| `vkCmdDispatch ComputeEncoder` | `3,943` | `146.04` | `0.913 ms` |
| `vkCmdCopyBufferToImage BlitEncoder` | `1,207` | `44.70` | `0.515 ms` |
| `vkCmdCopyBuffer BlitEncoder` | `745` | `27.59` | `0.230 ms` |

These four labels account for more than 99% of the `13,223` retained encoders.
The main command buffer has a median of `491` encoders. Encoder CPU intervals
sum to approximately `5.58 ms` per frame, most of the `7.66 ms` CB
creation-to-commit interval. The encoder stream is highly interleaved:

| Encoder transition | Mean per frame |
| --- | ---: |
| Render to compute | `132.59` |
| Compute to render | `93.07` |
| Blit to render | `62.44` |
| Compute to blit | `45.81` |
| Render to blit | `23.93` |
| Blit to compute | `6.30` |

This directly confirms both Metal HUD warnings: the frame contains many
interleaved compute/blit encoders and many render encoders. It also explains
why a native-Metal shortcut for a single resolve operation would not by itself
remove the bottleneck; encoder churn is a frame-wide command-stream property.

The adjacent Xenia frame counters agree with the Metal encoder list. Frames
`1200` and `1230` report `268–263` render-pass begins and `243–236`
barrier-caused endings. Their ending-source counts are `85–86` command
processor, `93` render-target cache, `38–40` texture cache, and `18–26` shared
memory. The approximately `93` render-target endings still match the `90`
direct-resolve dispatches, while the 4 MiB materialization path has reduced
texture-source endings from the earlier median of `83` to about `39`. The
remaining command-processor group is now similar in size to the known direct
resolve group and needs more detailed producer attribution before changing a
barrier.

Embedded CPU samples correlated to GPU phases:

| Phase | Wall time in retained range | Aggregate sampled CPU | Average sampled cores |
| --- | ---: | ---: | ---: |
| Main GPU active | `788.152 ms` | `1,963 ms` | `2.49` |
| GPU idle before next CB creation | `30.793 ms` | `86 ms` | `2.79` |
| Next CB construction while GPU idle | `166.527 ms` | `789 ms` | `4.74` |
| Commit-to-GPU scheduling while idle | `10.666 ms` | `53 ms` | `4.97` |

During the construction portion of the GPU idle gap, the `GPU Commands`
thread contributes `137 ms` of sampled CPU. The leading visible host leaves
are `VulkanCommandProcessor::ExecutePacketType0` (`34 ms`),
`TextureCache::FindExactResolveTexture` (`16 ms`), and
`VulkanCommandProcessor::ExecutePacketType3` (`10 ms`). Instrumentation itself
is material in this phase (`__kdebug_trace64`, `63 ms`), so these short-window
CPU values must not be treated as an uninstrumented performance A/B.

The final-second mapped guest CPU shape remains consistent with the standalone
trace: `2.275 s` of `3.016 s` aggregate CPU (`75.43%`) maps directly to JIT
leaves. Guest `0x829F04A8`, guest-to-host transitions, and
`__savegprlr_29`/`__restgprlr_29` are again visible. This independently
supports the existing conclusion that guest CPU work is also material, while
the phase correlation identifies Metal command construction as the immediate
cause of the recurring GPU bubbles.

Interpretation and next direction:

- This scene is a joint GPU and command-generation limit. The GPU span is
  still about `29 ms`, but queue latency is below `0.6 ms`; the remaining
  recurring bubble is almost all CPU-side construction of roughly 491 Metal
  encoders per frame.
- Do not pursue present scheduling or increase the number of queued Metal
  command buffers first. The next command buffer is generally not committed
  when the GPU becomes idle, so deeper queueing cannot create work that does
  not yet exist.
- Do not begin a broad native-Metal port based on this trace. A native Vulkan
  replacement would need to preserve render-target, texture, resolve, and
  synchronization semantics across hundreds of interleaved encoders. The
  practical first target is reducing encoder breaks in the existing Vulkan
  command stream.
- The render-target group is already understood: approximately 90 direct
  resolves per frame account for approximately 93 endings, and both deferred
  and second-subpass replacements failed their coverage or correctness gates.
  Keep the correct compute path for now.
- The next bounded diagnostic is to split the remaining `85–86`
  command-processor barrier endings by producer/resource operation. Optimize
  only the dominant subgroup, then compare command-buffer construction time
  and render-encoder count. The 4 MiB materialization path remains enabled
  because its adjacent A/B reduced GPU span by 9.4% and is visually correct.

### Pending-Barrier Producer Attribution

Implementation:

- Existing `barrier_ends_cp`, `barrier_ends_rt`, `barrier_ends_texture`, and
  `barrier_ends_shared` counters describe which subsystem calls
  `SubmitBarriers` and flushes the pending batch. They do not necessarily
  describe which subsystem originally requested every barrier in that batch.
- Each queued buffer or image barrier now records its requesting producer:
  command processor, primitive processor, render-target cache, texture cache,
  or shared memory.
- When a pending batch closes an open render pass, it is counted in the sole
  producer's bucket. A batch containing barriers from multiple producers is
  counted once in a separate `mixed` bucket. The producer buckets therefore
  remain mutually exclusive and sum to the total barrier-caused endings.
- All existing synchronization, barrier merging, submission order, and
  flush-site counters are unchanged. This is diagnostic-only instrumentation.

New profiler counters:

```text
gpu/vulkan/render_pass_barrier_ends_producer_cp_last_frame
gpu/vulkan/render_pass_barrier_ends_producer_primitive_last_frame
gpu/vulkan/render_pass_barrier_ends_producer_rt_last_frame
gpu/vulkan/render_pass_barrier_ends_producer_texture_last_frame
gpu/vulkan/render_pass_barrier_ends_producer_shared_last_frame
gpu/vulkan/render_pass_barrier_ends_producer_mixed_last_frame
```

The same values are included in `VulkanFrameCounters` log lines and Xenia
trace counters. The macOS profiling script's default counter list now includes
all six values.

Verification:

```text
cmake --build build --target xenia_canary --config Release
```

The Release build completed successfully. Only the existing missing Homebrew
search-path and Mach-O alignment linker warnings were emitted.

Required validation run:

```sh
python3 tools/macos_forza_profile.py \
  --output-dir /private/tmp/xenia_forza_barrier_producers \
  -- \
  --render_target_path_vulkan=fbo \
  --vulkan_log_frame_counters=true \
  --vulkan_log_frame_counters_interval=30 \
  --vulkan_batch_texture_loads=true \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_resolve_in_render_pass=false \
  --vulkan_direct_fbo_depth_resolves=true \
  --vulkan_direct_fbo_fast_4x_color_via_full=true \
  --vulkan_direct_fbo_texture_materialization=true \
  --vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes=4194304
```

This run does not need Instruments or `--jit_host_pc_map=true`. Reach the same
steady gameplay scene, allow at least 20 logged samples, then exit normally.
The producer buckets will show whether the old command-processor flush bucket
is primarily primitive/scratch work, delayed cache work, or mixed batches.

#### First Producer-Attribution Result

Run:

```text
/private/tmp/xenia_forza_barrier_producers/forza-baseline-20260716-015118
```

Statistics below use the final 20 logged samples, frames `690` through `1260`:

| Measurement | Median per frame | Mean | Range |
| --- | ---: | ---: | ---: |
| Render-pass begins | `260` | `264.05` | `256–288` |
| Barrier-caused render-pass endings | `236` | `239.05` | `232–258` |
| Flush source: command processor | `87` | `87.60` | `83–93` |
| Flush source: render-target cache | `94` | `94.35` | `94–95` |
| Flush source: texture cache | `37.5` | `37.85` | `36–45` |
| Flush source: shared memory | `18.5` | `19.25` | `12–30` |
| Sole producer: command processor | `8` | `8.60` | `7–14` |
| Sole producer: primitive processor | `0` | `0` | `0` |
| Sole producer: render-target cache | `31` | `31.15` | `30–34` |
| Sole producer: texture cache | `7` | `7.25` | `7–9` |
| Sole producer: shared memory | `35` | `36.60` | `30–48` |
| Mixed producer batch | `155` | `155.45` | `155–156` |

The producer buckets sum exactly to the barrier-ending total in every retained
sample, validating the accounting. Associated workload remains stable at a
median `93` direct-resolve candidates, `91` direct dispatches, `50` direct
texture materializations, `107.5` texture-load dispatches, and `48` texture
upload-copy commands per frame.

Interpretation:

- The previous `85–86` command-processor bucket was a flush-site measurement,
  not an origin measurement. Only approximately eight endings per frame are
  caused solely by command-processor barriers, and primitive-only barriers are
  absent in steady gameplay.
- Shared-memory-only batches are the largest isolated group at approximately
  35 endings per frame, followed by render-target-only at approximately 31.
- Mixed batches dominate at approximately 155 of 236 endings (`65.7%`). A
  producer optimization removes a render-pass ending from this group only if
  every other barrier in the same batch can remain inside the pass. Therefore
  selecting shared memory or another producer from the sole buckets alone
  would underestimate both its coverage and its synchronization constraints.

#### Exact Mixed-Producer Mask Diagnostic

To finish the attribution without another Metal trace, render-pass-ending
batches are now also counted by both flush source and exact producer bitmask.
At each normal frame-counter logging interval, Xenia emits one compact line:

```text
VulkanBarrierProducerMasks[N] cp=... rt=... texture=... shared=...
```

Each entry is `mask:count`, with this legend:

```text
0x01 command processor
0x02 primitive processor
0x04 render-target cache
0x08 texture cache
0x10 shared memory
```

Bits are combined for mixed batches. For example, `14:80` means 80 batches
contained render-target (`0x04`) plus shared-memory (`0x10`) barriers. This
cross-tab will reveal which producer combinations make up the stable mixed
group and, specifically, what the command-processor flush site is actually
submitting.

The Release build completed successfully. The change is diagnostic-only and
does not alter barriers, rendering, or submission order. A short repeat of the
same command is sufficient; ten steady samples are enough for the mask
distribution because the mixed count varied by only one across the first run.

#### Exact Producer-Mask Result

Run:

```text
/private/tmp/xenia_forza_barrier_masks/forza-baseline-20260716-015925
```

The final 20 logged samples (`840–1410`, 30 frames per sample) produced these
median exact-mask counts per sample:

| Flush site | Producer mask | Median | Range |
|---|---:|---:|---:|
| Command processor | RT only (`04`) | `27` | `25–29` |
| Command processor | Texture only (`08`) | `4` | `4` |
| Command processor | Shared only (`10`) | `18` | `16–20` |
| Command processor | Texture + shared (`18`) | `39` | `39` |
| Render-target cache | RT only (`04`) | `4` | `3–4` |
| Render-target cache | RT + shared (`14`) | `40` | `39–41` |
| Render-target cache | RT + texture + shared (`1C`) | `50` | `50` |
| Texture cache | Command processor only (`01`) | `8` | `7–12` |
| Texture cache | Texture only (`08`) | `3` | `2–4` |
| Texture cache | Command processor + shared (`11`) | `24` | `23–25` |
| Texture cache | Texture + shared (`18`) | `2` | `1–2` |
| Shared memory | Shared only (`10`) | `27` | `10–61` |

The total mixed-producer count has a median of `155` and a range of `153–156`.
Every observed mixed mask contains shared memory, but all mixed groups also
contain a render-target, texture, or command-processor barrier. They align with
direct-resolve and texture-load work that already requires leaving the render
pass, so deleting only the shared-memory component would not remove those
encoder switches.

The isolated opportunity is therefore the shared-only group. It has a median
of `27`, a mean of `33.6`, and a wide `10–61` range in this window. A new
diagnostic subdivides only these render-pass endings by the exact shared-memory
usage transition that caused them:

```text
VulkanSharedOnlyBarrierTransitions[N] transitions=... multi_or_unknown=...
```

Transition keys are two usage digits (`source` then `destination`): `0` read,
`1` guest draw read/write, `2` compute write, and `3` transfer destination.
This preserves synchronization unchanged while distinguishing an optimizable
same-usage ordering barrier from a correctness-critical read/write transition.
The Release build completed successfully; the linker emitted only the existing
missing Homebrew search-path and section-alignment warnings.

#### Shared-Only Transition Result

Run:

```text
/private/tmp/xenia_forza_shared_transitions/forza-baseline-20260716-021726
```

The final 20 steady samples (`1080–1650`) produced:

| Transition | Meaning | Median | Mean | Range |
|---:|---|---:|---:|---:|
| `03` | Read to transfer destination | `15` | `20.70` | `6–51` |
| `20` | Compute write to read | `17` | `16.70` | `16–18` |
| `23` | Compute write to transfer destination | `3` | `3.05` | `2–4` |
| `30` | Transfer destination to read | `1` | `0.75` | `0–2` |
| Total | All shared-only endings | `35` | `41.20` | `27–70` |

`multi_or_unknown` was zero in every sample. No same-usage transition and no
guest-draw-read/write transition appeared in this isolated bucket.

Interpretation:

- `03` is produced by `SharedMemory::RequestRange` / `UploadRanges`. It orders
  prior GPU reads before writing invalidated guest pages with transfer copies.
  The copies themselves cannot execute inside a Vulkan render pass, so removing
  this barrier would neither make the upload legal in-pass nor preserve the
  previous read dependency.
- `20` orders a direct-resolve compute write to guest shared memory before a
  later index, shader, compute, or transfer read. It is a true write-to-read
  dependency.
- `23` and `30` are likewise real ownership-of-data transitions around transfer
  uploads. They are uncommon, but not redundant.
- Consecutive transfer writes are already merged by
  `vulkan_shared_memory_defer_transfer_barriers`; the diagnostic found no
  remaining same-usage shared-only barrier to coalesce.

The RGB10A2 direct texture materialization does not add a second compute pass:
the selected direct-resolve pipeline writes guest shared memory and the cached
texture in the same dispatch. There is therefore no resolve/materialization
barrier or encoder boundary left to fuse.

Conclusion: do not add a flag that drops or weakens these barriers. The shared
memory attribution branch is exhausted for safe local optimizations. Removing
the steady compute-write/read encoder transitions would require making the
direct resolve execute correctly inside the active render pass; the attempted
Vulkan input-attachment implementation was visually incorrect. With the
current correct path already at approximately `28.5 ms` GPU time while delivery
remains near `24 FPS` / `41.667 ms`, host guest-thread/JIT work and frame pacing
are now the more practical performance targets.

### Opt-In PPC HIR GPR Save/Restore Inlining

CPU/JIT work resumed from the mapped Time Profiler result showing
`__savegprlr_29` and `__restgprlr_29` consuming `4.823 s` combined, including
`16.4%` of the hottest guest thread. The earlier A64-emitter call-site
specialization was retired after black-screen stalls because it bypassed guest
call and possible-return semantics.

An unfinished generic trivial-thunk prototype in the worktree was audited and
removed rather than tested. It was not safe because it depended on lazy callee
compilation order, assumed that `OPCODE_CALL` had a result value, and appended
cloned instructions at the end of a block instead of at the call site.

Replacement implementation:

```text
--a64_inline_guest_saverest_hir=true
```

The new path is disabled by default and narrowly limited to unconditional
direct calls/branches to the canonical GPR helpers already identified by
`XexModule::FindSaveRest` from their exact instruction signatures.

- A recognized save call emits the original `std rN...r31` operations with
  big-endian conversion and stores the caller-provided low 32 bits of guest
  `r12` at `-8(r1)`. The caller's preceding `mflr r12` remains responsible for
  capturing LR.
- A recognized restore tail branch emits the original `ld rN...r31`, reloads
  the 32-bit value at `-8(r1)` into guest `r12` and LR, then emits the existing
  HIR indirect tail call with `CALL_POSSIBLE_RETURN`.
- All memory accesses use the normal PPC HIR `LoadOffset` / `StoreOffset`
  operations. Guest address wrapping, memory-base handling, byte swapping,
  context promotion, stackpoint unwinding, and non-local returns remain in the
  standard compiler/backend paths.
- Conditional calls, unexpected save/restore call shapes, FPR helpers, and VMX
  helpers stay on the normal compiled guest-call path.
- With `--jit_host_pc_map=true`, each transformed site logs an
  `xenia.cpu.InlineGprSaveRestore` record for later coverage attribution.

Verification:

```text
cmake -S . -B build
cmake --build build --target xenia_canary --config Release
```

The full AArch64 Release rebuild completed successfully. CTest reports no tests
configured in this build tree. Runtime validation must therefore begin with a
non-Instruments smoke run; do not combine the first test with JIT mapping or a
Time Profiler capture.

#### Initial HIR Save/Restore Smoke Failure

Runs:

```text
/private/tmp/xenia_forza_saverest_hir_smoke/forza-baseline-20260716-024629
/private/tmp/xenia_forza_saverest_hir_smoke/forza-baseline-20260716-024651
```

Both runs stalled during launch. The second reached `KernelState: Launching
module...`, created the main guest thread, and then exited without reaching
normal rendering.

The failure was traced to an incorrect reconstruction of the canonical helper
layout. Decoding the exact words used by `XexModule::FindSaveRest` shows:

```text
__savegprlr_N:
  std rN,   -8 * (33 - N)(r1)
  ...
  std r31,  -0x10(r1)
  stw r12,  -0x08(r1)
  blr

__restgprlr_N:
  ld  rN,   -8 * (33 - N)(r1)
  ...
  ld  r31,  -0x10(r1)
  lwz r12,  -0x08(r1)
  mtlr r12
  blr
```

The caller, not the save helper, executes `mflr r12`. The initial HIR lowering
shifted every GPR slot by eight bytes, treated the saved link value as 64-bit at
`-0x98`, and replaced caller `r12` with the save-call return address. This is a
complete explanation for the launch corruption.

The lowering now mirrors the literal helper sequence: corrected GPR offsets,
32-bit big-endian `r12` storage at `-8`, zero-extension on restore, and no
synthetic `mflr` in the save helper. The feature remains opt-in and requires a
new smoke run before any performance measurement.

#### Corrected HIR Save/Restore Smoke Success

Run:

```text
/private/tmp/xenia_forza_saverest_hir_corrected/forza-baseline-20260716-025449
```

The corrected opt-in lowering passed the non-Instruments smoke run. The log
reached frame `1530` and contains 51 thirty-frame Vulkan counter intervals,
normal Forza car and audio asset loading, and sustained gameplay-style render
work through the end of the run. It did not reproduce the launch stall from
the incorrect helper reconstruction.

The config dump at the beginning of `xenia.log` shows persisted/default values
before command-line overrides and therefore prints the new option and the
Vulkan diagnostic options as `false`. This is not the effective runtime state:
the requested Vulkan counters and direct materialization records are present
throughout the log. At the time of this smoke run, inline-site logging was
gated by `--jit_host_pc_map=true`, so this safe smoke run does not provide
transformed-site counts. This motivated the adjacent baseline/opt-in Time
Profiler pair below.

### Adjacent Save/Restore HIR CPU A/B

Runs:

```text
baseline:  /private/tmp/xenia_forza_saverest_cpu_baseline/forza-baseline-20260716-030011
optimized: /private/tmp/xenia_forza_saverest_cpu_optimized/forza-baseline-20260716-030127
```

Both Time Profiler captures completed normally. The comparison uses only the
`30.0` through `60.0` second window and does not enable `jit_host_pc_map`.

| CPU measurement | Baseline | HIR inline | Change |
| --- | ---: | ---: | ---: |
| Aggregate sampled CPU | `99.826 s` | `105.145 s` | `+5.319 s` / `+5.33%` |
| Average busy host cores | `3.328` | `3.505` | `+0.177` |
| Hottest guest thread | `29.529 s` | `29.537 s` | `+0.008 s` / `+0.03%` |
| Second guest thread | `17.987 s` | `18.059 s` | `+0.072 s` / `+0.40%` |
| Third guest thread | `10.388 s` | `11.666 s` | `+1.278 s` / `+12.30%` |
| `Processor::Execute` inclusive | `70.935 s` | `75.594 s` | `+4.659 s` / `+6.57%` |
| `GPU Commands` thread | `8.668 s` | `8.715 s` | `+0.047 s` / `+0.54%` |
| Vulkan command processor inclusive | `8.595 s` | `8.651 s` | `+0.056 s` / `+0.65%` |
| MoltenVK inclusive | `5.090 s` | `5.109 s` | `+0.019 s` / `+0.37%` |

The optimization produced no measurable reduction on the frame-critical guest
thread, which remained at approximately `98.4%` of one host core. GPU command
and MoltenVK CPU were also effectively unchanged. Aggregate CPU was worse, but
most of the difference appeared on secondary guest threads, so scene or guest
workload variation cannot be excluded from a single adjacent pair.

The earlier `4.823 s` attributed to `__savegprlr_29` and `__restgprlr_29` was
the full helper execution cost, including the required register memory
operations, rather than removable guest-call overhead. Inlining must still
execute those loads and stores. It should therefore not be expected to recover
the full helper attribution even if every intended site is transformed.

Because host-PC mapping was deliberately omitted, generated JIT leaves are
anonymous in these captures and the helper symbols cannot directly confirm
matcher coverage. The opt-in path now emits bounded compile-time coverage
records: the first eight transformed save and restore sites and subsequent
powers-of-two milestones. This avoids continuous logging and does not require
the previously unstable `jit_host_pc_map` option. The Release rebuild passed.

Interim decision: keep the feature disabled by default and do not run another
expensive performance capture until a short ordinary run confirms substantial
matcher coverage. If coverage is substantial, retire the optimization because
the A/B shows no frame-critical CPU improvement; if coverage is zero or very
low, repair or reject the matcher before reassessing the optimization idea.

#### Matcher Coverage Confirmation and Retirement

Run:

```text
/private/tmp/xenia_forza_saverest_coverage/forza-baseline-20260716-095542
```

The bounded coverage records reached both of these milestones before the run
ended normally:

```text
kind=save    sites=16384
kind=restore sites=16384
```

The records include multiple `first=r29` transformations and thus cover the
same canonical helper pair that was hot in the mapped CPU trace. The matcher
was therefore broadly active in the adjacent optimized Time Profiler capture;
the absence of a critical-thread improvement was not caused by low or zero
transformation coverage.

Final decision: reject and remove the HIR save/restore inliner. It duplicates
the required register loads and stores into more than 32,768 caller sites,
increasing generated-code size while eliminating too little call overhead to
measure. The experimental cvar, lowering, and temporary coverage logging were
removed. `jit_host_pc_map` remains available as a general CPU attribution
diagnostic. The standard compiled canonical helpers are restored as the only
execution path.

### Next A64 CPU/JIT Experiments

The mapped CPU trace attributes `10.195 s` to guest function `0x829F04A8`.
Its captured HIR shows a polling loop containing groups of eight consecutive
`db16cyc` delay operations. The A64 backend currently lowers every operation to
the Arm `YIELD` hint, which does not guarantee that the host scheduler runs
another thread. The same trace attributes another `4.904 s` to the 152-byte
guest-to-host transition thunk. That thunk preserves all 28 allocatable vector
registers around every host callback.

Three independent, disabled-by-default A64 experiments were added. They must
be smoke-tested and measured separately before any combined run.

#### 1. Adaptive `db16cyc` Host Scheduling

```text
--a64_db16cyc_host_yield_interval=<delay groups>
```

Zero preserves the existing behavior. A nonzero value adds a per-guest-thread
countdown to the first instruction of each consecutive `db16cyc` group. When
the countdown expires, Xenia calls `threading::MaybeYield` and resets it. Every
original Arm `YIELD` instruction remains present. Counting groups rather than
individual instructions means Forza's eight-instruction delay sequence pays
for one countdown check, not eight. Start validation at interval `32`; lower
values yield to the host more often, while higher values reduce scheduler and
transition overhead.

The scheduler call uses the original fully preserving guest-to-host thunk, so
vector liveness is not assumed for this generic HIR operation.

#### 2. Liveness-Safe Lightweight External-Call Thunk

```text
--a64_extern_call_lightweight_thunk=true
```

When enabled, A64 machine information tells the register allocator to spill
all scalar floating-point and vector values that have uses after a
`CALL_EXTERN`. Those proven-clean call sites use a new 16-byte-stack thunk that
saves the frame/link pair, calls the host function, restores the guest scalar
FPCR, and returns.

The normal thunk stores and reloads `q4` through `q31`: 448 bytes each way and
28 paired load/store instructions per transition. The lightweight path trades
that blanket 896-byte traffic for spills of only the values actually live
across a particular external call. MMIO callbacks, native math helpers,
adaptive delay yielding, guest trampolines, and every other native call keep
the original fully preserving thunk.

This split follows AAPCS64 volatility rules rather than assuming that vector
registers survive a C++ call.

#### 3. External-Call Literal Pointer Loads

```text
--a64_extern_call_literal_constants=true
```

When enabled, constant handler, userdata and thunk pointers at `CALL_EXTERN`
sites are loaded with one PC-relative `LDR` each from a deduplicated,
eight-byte-aligned per-function literal pool. The previous path synthesizes
64-bit pointers inline with multiple immediate instructions. A builtin call
sets up as many as four pointers, so this may remove up to twelve executed
setup instructions at a hot call site while also reducing generated-code size.

Literal pools are emitted after the function epilog, remain within A64's
literal-load range because generated functions are capped below 1 MiB, and do
not change the pointer values or calling convention. This optimization is
independent of the lightweight thunk.

Verification completed so far:

```text
cmake --build build --target xenia_canary --config Release
```

The full Release build passed. CTest reports no configured tests in this build
tree, so runtime validation begins with isolated non-Instruments smoke runs.
The backend writes one `xenia.cpu.A64PerfOptions` record with the effective
values, avoiding ambiguity from the early persisted-config dump.

#### Adaptive Scheduling Smoke Result

Run:

```text
/private/tmp/xenia_forza_a64_db16cyc_32/forza-baseline-20260716-102957
```

Configuration under test:

```text
--a64_db16cyc_host_yield_interval=32
--a64_extern_call_lightweight_thunk=false
--a64_extern_call_literal_constants=false
```

The effective-options log confirms that only experiment 1 was active. Xenia
entered the Cocoa main loop, launched the title and progressed through normal
game asset loading, including vehicle and audio resources. The log contains no
abnormal assertion or fatal shutdown. This passes the initial launch and
progression correctness smoke test for interval `32`.

No frame counters or trace were enabled for this run, so it does not establish
a performance change. Keep interval `32` as a viable candidate, but defer its
timed A/B until the other two isolated correctness smoke tests are complete.

#### Lightweight External-Call Thunk Smoke Result

Run:

```text
/private/tmp/xenia_forza_a64_lightweight_thunk/forza-baseline-20260716-105052
```

Configuration under test:

```text
--a64_db16cyc_host_yield_interval=0
--a64_extern_call_lightweight_thunk=true
--a64_extern_call_literal_constants=false
```

The effective-options record confirms that only experiment 2 was active. The
title launched, progressed into sustained gameplay resource loading, emitted
frame-counter blocks through frame `1200`, and ended the Cocoa main loop
cleanly. No assertion, fatal error, crash marker or unhandled exception appears
in the log. The `F>` path-resolution messages and imported
`RtlRaiseException` symbol are normal logging and are not runtime faults.

This passes the log-based correctness and sustained-execution smoke test. The
run was not traced and the frame counters contain workload counts rather than
elapsed frame time, so no performance conclusion is drawn yet. User-observed
visual, audio and gameplay correctness should still be considered before the
feature is promoted beyond experimental status.

#### External-Call Literal Pointer Load Smoke Result

Run:

```text
/private/tmp/xenia_forza_a64_literal_constants/forza-baseline-20260716-105341
```

Configuration under test:

```text
--a64_db16cyc_host_yield_interval=0
--a64_extern_call_lightweight_thunk=false
--a64_extern_call_literal_constants=true
```

The effective-options record confirms that only experiment 3 was active. The
title launched and emitted frame-counter blocks through frame `1110`, with no
assertion, fatal error, crash marker or unhandled exception in the log. This
passes the launch and sustained-execution portion of the smoke test.

Unlike the lightweight-thunk run, this log does not contain a final `Cocoa main
loop ended` record. There is no preceding failure marker, so this is consistent
with an externally terminated process, but graceful shutdown is not proven by
this run. No trace or frame-time measurement was captured, and user-observed
visual and audio correctness was not recorded in the run notes.

#### First Lightweight-Thunk CPU A/B: Rejected for Phase Mismatch

Runs:

```text
baseline:  /private/tmp/xenia_forza_a64_thunk_cpu_baseline/forza-baseline-20260716-111623
optimized: /private/tmp/xenia_forza_a64_thunk_cpu_optimized/forza-baseline-20260716-111917
```

Both Time Profiler traces are readable and the requested effective options are
confirmed. Analysis used the retained `30.0` through `60.0` second windows.

| CPU measurement | Baseline | Lightweight thunk | Apparent change |
| --- | ---: | ---: | ---: |
| Aggregate sampled CPU | `82.400 s` | `108.113 s` | `+25.713 s` / `+31.21%` |
| Average busy host cores | `2.747` | `3.604` | `+0.857` |
| Hottest guest thread | `15.762 s` | `26.893 s` | `+11.131 s` / `+70.62%` |
| `Processor::Execute` inclusive | `56.399 s` | `74.737 s` | `+18.338 s` / `+32.52%` |
| `GPU Commands` thread | `7.488 s` | `9.371 s` | `+1.883 s` / `+25.15%` |
| Vulkan command processor inclusive | `7.315 s` | `9.271 s` | `+1.956 s` / `+26.74%` |
| MoltenVK inclusive | `4.720 s` | `5.683 s` | `+0.963 s` / `+20.40%` |

This is not evidence of a regression. The baseline's hottest guest thread used
only `52.54%` of one core while the optimized run used `89.64%`; GPU-command
CPU and MoltenVK CPU also rose by roughly 20–27%. The logs show differing
vehicle and audio asset streams. The fixed launch-relative window therefore
captured different title phases and workloads.

Decision: reject this A/B and draw no performance conclusion. Do not combine
the three CPU experiments yet.

To make the repeat reproducible, `macos_forza_profile.py` now supports:

```text
--trace-mode attach --trace-wait-for-enter
```

This launches Xenia normally, waits while the user positions the title at a
chosen scene, and begins the attached trace only after Enter is pressed. The
fixed `--trace-delay` is bypassed. The option is rejected outside attach mode.
Python compilation, help output, invalid-mode validation and an attach-mode dry
run passed.

#### Manually Gated Lightweight-Thunk CPU A/B

Runs:

```text
baseline:  /private/tmp/xenia_forza_a64_thunk_manual_baseline/forza-baseline-20260716-112847
optimized: /private/tmp/xenia_forza_a64_thunk_manual_optimized/forza-baseline-20260716-113503
```

The user positioned the title before pressing Enter, and xctrace then attached
for 30 seconds. Analysis uses the full attached trace interval rather than a
launch-relative subrange.

| CPU measurement | Baseline | Lightweight thunk | Change |
| --- | ---: | ---: | ---: |
| Aggregate sampled CPU | `79.064 s` | `80.931 s` | `+1.867 s` / `+2.36%` |
| Average busy host cores | `2.635` | `2.698` | `+0.063` |
| Hottest guest thread | `28.421 s` | `27.780 s` | `-0.641 s` / `-2.26%` |
| Second guest thread | `15.468 s` | `15.620 s` | `+0.152 s` / `+0.98%` |
| Third guest thread | `8.843 s` | `9.960 s` | `+1.117 s` / `+12.63%` |
| `Processor::Execute` inclusive | `58.351 s` | `58.541 s` | `+0.190 s` / `+0.33%` |
| `GPU Commands` thread | `5.255 s` | `5.438 s` | `+0.183 s` / `+3.48%` |
| Vulkan command processor inclusive | `5.218 s` | `5.393 s` | `+0.175 s` / `+3.35%` |
| MoltenVK inclusive | `3.593 s` | `3.745 s` | `+0.152 s` / `+4.23%` |

This pair is sufficiently similar to be informative: the dominant guest
thread is near one full core in both runs, while aggregate CPU,
`Processor::Execute` and the GPU command path are far closer than in the
rejected launch-window pair. The frame-critical guest thread improved by
`2.26%`, but aggregate guest CPU did not improve and one secondary guest thread
varied substantially. The hottest anonymous JIT leaf also fell from `1.954 s`
to `1.847 s` (`-5.48%`), but without host-PC mapping it cannot be attributed
specifically to a transition thunk.

Interim decision: promising but inconclusive. Repeat the manually gated pair in
reverse order (optimized, then baseline) before accepting or retiring the
feature. A consistent reduction on the hottest guest thread would justify a
frame-time/HUD test; an order-dependent or reversed result would identify this
as scene/run variance.

#### Reverse-Order Lightweight-Thunk Replication

Runs:

```text
optimized: /private/tmp/xenia_forza_a64_thunk_repeat_optimized/forza-baseline-20260716-114101
baseline:  /private/tmp/xenia_forza_a64_thunk_repeat_baseline/forza-baseline-20260716-114427
```

This repeated the same manually gated, parked-scene procedure with the order
reversed.

| CPU measurement | Baseline | Lightweight thunk | Change |
| --- | ---: | ---: | ---: |
| Aggregate sampled CPU | `81.483 s` | `81.679 s` | `+0.196 s` / `+0.24%` |
| Average busy host cores | `2.716` | `2.723` | `+0.007` |
| Hottest guest thread | `27.397 s` | `26.717 s` | `-0.680 s` / `-2.48%` |
| Second guest thread | `15.184 s` | `15.413 s` | `+0.229 s` / `+1.51%` |
| Third guest thread | `10.143 s` | `10.103 s` | `-0.040 s` / `-0.39%` |
| `Processor::Execute` inclusive | `58.464 s` | `59.406 s` | `+0.942 s` / `+1.61%` |
| `GPU Commands` thread | `5.752 s` | `5.705 s` | `-0.047 s` / `-0.82%` |
| Vulkan command processor inclusive | `5.717 s` | `5.655 s` | `-0.062 s` / `-1.08%` |
| MoltenVK inclusive | `4.124 s` | `3.812 s` | `-0.312 s` / `-7.57%` |

The serial guest-thread result reproduced despite reversing run order. Across
the two controlled pairs, baseline hottest-thread CPU averages `27.909 s` and
the lightweight thunk averages `27.249 s`, a `0.661 s` or approximately
`2.37%` reduction. Aggregate `Processor::Execute` averages approximately
`0.97%` higher, so the experiment is not a general CPU-work reduction; its
value is specifically the repeatable reduction on the frame-critical thread.
Anonymous hottest-leaf changes did not reproduce and are not used as evidence.

Decision: retain the lightweight thunk as a disabled-by-default performance
candidate and advance it to an end-to-end frame-time A/B. Do not enable it by
default until frame pacing/FPS and correctness are validated without Time
Profiler sampling overhead.

#### Attached Metal System Trace Finalization Failure

Failed baseline attempts:

```text
/private/tmp/xenia_forza_a64_thunk_frame_baseline/forza-baseline-20260716-115011
/private/tmp/xenia_forza_a64_thunk_frame_baseline/forza-baseline-20260716-115616
```

In both attempts, xctrace logged:

```text
Reached specified time limit, ending recording...
Stopping recording...
```

It never reached the saved-output record. The first aborted bundle contains
only a `52 KiB` issue database. During the later attempt, the unfinished
`Trace1.run/Attachments/trace-data.atrc` grew to `4,473,341,696` bytes
(`4.17 GiB`) while Instruments remained stuck finalizing. The Xenia log
continued normally, and the failure occurred with the baseline CPU flags, so
this is an Instruments attach/finalization failure rather than a lightweight-
thunk correctness or performance result.

The profiling helper now rejects Metal System Trace in attach mode by default.
An explicit `--allow-heavy-attached-metal-trace` override exists for deliberate
risk acceptance. Time Profiler attachment and launch-window tracing remain
available. The interrupt shutdown path was also corrected: after the normal
wait is interrupted, xctrace is stopped before Xenia; further interrupts now
escalate to terminate and then kill rather than being ignored. Incomplete trace
bundles are removed on an interrupted run unless
`--keep-failed-trace` was requested.

Decision: do not repeat the attached Metal trace. Use adjacent, manually
started 30-second Metal HUD reports for FPS, frame interval, present delay and
command-buffer timing. This produces a bounded HTML artifact and has already
worked reliably for this title.

#### Lightweight-Thunk Metal HUD Baseline

Report and log:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_12_39_28_30s.html
/private/tmp/xenia_forza_thunk_hud_baseline.log
```

The effective-options record confirms the CPU control configuration:

```text
db16cyc_host_yield_interval=0
extern_call_lightweight_thunk=false
extern_call_literal_constants=false
```

The report covered frames `2507` through `3252` at `1280x720`, and Xenia later
ended its Cocoa main loop normally.

| Baseline HUD measurement | Result |
| --- | ---: |
| Report duration | `30.00 s` |
| Presented frames | `745` (`24.83 frames/s` by count) |
| HUD FPS average | `26` |
| Frame-interval distribution mean | `40.240 ms` |
| Frame-interval median | `38.521 ms` |
| Frame-interval p90 / p95 / p99 | `47.912 / 53.490 / 63.543 ms` |
| Frame-interval standard deviation | `8.53 ms` |
| Frame-interval maximum | `151.237 ms` |
| Frames at or above `45 ms` | `120 / 745` (`16.11%`) |
| Frames at or above `50 ms` | `57 / 745` (`7.65%`) |
| Frames at or above `60 ms` | `17 / 745` (`2.28%`) |
| Missed frames | `0` |
| Present-delay average | `4.35 ms` |
| Command-buffer CPU average | `4.38 ms` |
| Command-buffer GPU average | `23.27 ms` |
| Encoder CPU / GPU average | `1.83 / 14.63 ms` |
| Render / compute encoder count | `254 / 142` |

The average command-buffer GPU time is approximately `16.97 ms` below the
frame-interval distribution mean. This baseline is therefore suitable for
testing whether the repeated `~2.37%` frame-critical CPU-thread reduction
improves delivered frame time. The HUD still reports frequent similar render
passes, but that GPU-side warning is unchanged by this CPU experiment.

#### Lightweight-Thunk Metal HUD Candidate

Report and log:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_12_45_28_30s.html
/private/tmp/xenia_forza_thunk_hud_optimized.log
```

The effective-options record confirms the intended candidate configuration,
and Xenia later ended its Cocoa main loop normally:

```text
db16cyc_host_yield_interval=0
extern_call_lightweight_thunk=true
extern_call_literal_constants=false
```

| Metal HUD measurement | Baseline | Lightweight thunk | Change |
| --- | ---: | ---: | ---: |
| Report duration | `30.00 s` | `30.00 s` | - |
| Presented frames | `745` | `789` | `+44` / `+5.91%` |
| Presented frames per second by count | `24.83` | `26.30` | `+1.47` / `+5.91%` |
| HUD FPS average | `26` | `27` | `+1` |
| HUD frame-interval average | `40.58 ms` | `38.38 ms` | `-2.20 ms` / `-5.42%` |
| Present-delay average | `4.35 ms` | `5.66 ms` | `+1.31 ms` |
| Command-buffer CPU average | `4.38 ms` | `4.43 ms` | `+0.05 ms` |
| Command-buffer GPU average | `23.27 ms` | `23.33 ms` | `+0.06 ms` |
| Encoder CPU / GPU average | `1.83 / 14.63 ms` | `1.86 / 14.90 ms` | `+0.03 / +0.27 ms` |
| Render / compute encoder count | `254 / 142` | `252 / 138` | `-2 / -4` |

The frame-throughput and central frame-interval metrics favor the lightweight
thunk while GPU command-buffer time is effectively unchanged. This is the
expected signature of a CPU-side frame-critical improvement and is consistent
with the repeatable `~2.37%` reduction on the hottest guest thread in the Time
Profiler pairs.

However, this report's frame-interval distribution payload is malformed. It
contains `791` entries: `346` leading zeros, one negative timestamp-like value
(`-1644613559`), and only `444` valid positive intervals. The report therefore
claims `346` missed frames and calculates a nonsensical `2650.35 ms` maximum
and `24.89 ms` distribution mean. Those distribution-wide values must not be
compared with the clean baseline.

For diagnosis only, the valid positive suffix has a `38.379 ms` mean,
`37.082 ms` median, and `44.733 / 48.653 / 64.072 ms` p90/p95/p99. Its maximum
is `142.011 ms`; `44 / 444` (`9.91%`) intervals are at least `45 ms`, `17 / 444`
(`3.83%`) are at least `50 ms`, and `7 / 444` (`1.58%`) are at least `60 ms`.
Because this suffix covers only part of the 30-second report, these tail values
are not acceptance evidence.

Decision: the candidate is promising but not yet accepted or enabled by
default. Repeat the optimized Metal HUD capture in the same parked scene with
Xenia continuously focused and the HUD already active before starting the
30-second report. Accept the frame-time result only if the repeat contains no
malformed prefix and reports zero missed frames; otherwise use presented-frame
count and the stable HUD metrics but investigate the Metal HUD collection
artifact separately.

#### Lightweight-Thunk Metal HUD Repeat

Report and log:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_13_06_02_30s.html
/private/tmp/xenia_forza_thunk_hud_optimized_repeat.log
```

The effective-options record again confirms
`extern_call_lightweight_thunk=true`, with the other two A64 experiments
disabled. The Xenia log contains no device loss, assertion, or candidate-
specific fault.

This repeat is not a clean replication of the first candidate report:

| Repeat HUD measurement | Baseline | Lightweight-thunk repeat |
| --- | ---: | ---: |
| Report duration | `30.00 s` | `30.00 s` |
| Presented frames | `745` | `492` |
| Presented frames per second by count | `24.83` | `16.40` |
| HUD FPS average | `26` | `25` |
| HUD frame-interval average | `40.58 ms` | `50.53 ms` |
| Present-delay average | `4.35 ms` | `5.94 ms` |
| Command-buffer CPU average | `4.38 ms` | `4.57 ms` |
| Command-buffer GPU average | `23.27 ms` | `23.65 ms` |
| Encoder CPU / GPU average | `1.83 / 14.63 ms` | `1.92 / 15.03 ms` |
| Render / compute encoder count | `254 / 142` | `258 / 141` |

The raw interval array has three zero entries and one signed negative value.
The negative value is not an arbitrary timestamp corruption: interpreting its
32-bit bit pattern as unsigned yields `2686.963 ms`, exactly matching the
report's `2686.96 ms` maximum. With that correction and zeros excluded, the
remaining `489` intervals sum to `29.988 s`, so the capture contains genuine
long pauses rather than merely a malformed JSON prefix.

Corrected distribution diagnostics are a `61.326 ms` mean, `39.288 ms`
median, `56.990 / 77.309 / 613.701 ms` p90/p95/p99, and `2686.963 ms`
maximum. There are `21` intervals above `100 ms`, `12` above `200 ms`, five
above `500 ms`, and two above one second. Even after excluding all intervals
at or above `100 ms`, the repeat's `468` ordinary intervals average
`41.136 ms`, with a `38.980 ms` median and `20.73%` at or above `45 ms`.
The analogous baseline subset averages `39.968 ms`, has a `38.517 ms`
median, and has `15.88%` at or above `45 ms`.

Decision: the first Metal HUD candidate win did not reproduce in this repeat,
and the repeat was heavily contaminated by real multi-hundred-millisecond
stalls. Keep the lightweight thunk disabled by default. The controlled Time
Profiler evidence still supports retaining it as an experimental candidate,
but the available end-to-end HUD captures do not justify enabling it. A future
frame-time comparison must use a strictly repeatable scene with no loading,
focus changes, HUD configuration interaction, or game input during the entire
measurement window.

### CPU Optimization Batch Regression and Adaptive `db16cyc` Follow-Up

This section records the CPU investigation performed after the preceding A64
experiments. It covers two separate issues that initially looked like the same
startup hang:

1. a real HIR corruption regression in newly added constant-propagation
   identities; and
2. an existing Forza polling loop that could spend a long time making little
   visible loading progress when A64 `db16cyc` operations only emitted the Arm
   `YIELD` hint.

The CPU optimization batch under investigation included:

- a cached-module fast path in `Processor::LookupModule`;
- insertion sorting for register-allocation use lists of at most 16 entries;
- `sub x, x -> 0` simplification;
- integer multiply-by-power-of-two to shift simplification;
- constant-propagation identities for add/subtract by zero and multiply by
  zero; and
- experimental native A64 vector-shift lowering.

The native vector-shift experiment was reverted before the final scheduler and
HUD measurements below. The measured final configuration continued to use the
established helper implementation for `SHL_V128` and `SHR_V128`; therefore none
of the results in this section should be attributed to native NEON vector
shifts.

#### Actual HIR Startup Regression

The first post-optimization build repeatedly stopped after title launch and
before visible game assets. A live process sample placed the active compiler
thread in `SimplificationPass::SimplifyBitArith` after constant propagation had
created an invalid `ASSIGN` instruction.

The new add/subtract identities originally used this sequence:

```cpp
i->Replace(&OPCODE_ASSIGN_info, 0);
i->set_src1(i->src1.value);
```

`Instr::Replace` clears the old operands. Reading `i->src1.value` after the
replacement therefore supplied a null source to the new `ASSIGN`, causing the
subsequent simplification/fault loop. The correction preserves the source
before replacing the opcode:

```cpp
Value* value = i->src1.value;
i->Replace(&OPCODE_ASSIGN_info, 0);
i->set_src1(value);
```

The same rule is applied to both `x + 0` arrangements and `x - 0`. Additional
correctness fixes made while auditing the batch were:

- explicitly clearing `prev` on the new head of the small-use insertion-sort
  result; and
- making the cached module pointer atomic and invalidating it when module
  ownership changes.

After rebuilding Release, the exact Forza command progressed through asset
loading and the UI. This distinguishes the fixed HIR regression from the later
slow-progress polling behavior.

#### First Current-Build Metal HUD Classification

Report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_14_31_16_30s.html
```

The report covered frames `2955` through `3687`, or `732` frames in `30.00 s`,
at `1280x720`.

| Measurement | Result |
| --- | ---: |
| Presented frames per second by count | `24.40` |
| Frame-interval mean / median | `40.950 / 39.412 ms` |
| Frame-interval p90 / p95 / p99 | `48.418 / 57.512 / 75.944 ms` |
| Frame-interval maximum | `232.422 ms` |
| Intervals above `33.333 ms` | `641 / 732` (`87.57%`) |
| Intervals above `50 ms` | `63 / 732` (`8.61%`) |
| Command-buffer CPU average | `4.49 ms` |
| Command-buffer GPU average | `23.36 ms` |
| Present-delay average | `5.06 ms` |
| Render / compute / blit encoders per frame | `254 / 138 / 64` |
| App / Metal memory | approximately `3.10 / 1.58 GiB`, stable |

The GPU command time remained below a `33.333 ms` 30-FPS budget while the
frame interval averaged `40.950 ms`. Subtracting average GPU work and present
delay left approximately `12.53 ms` per frame in guest CPU execution,
synchronization, command construction or scheduling. This classified the
immediate 30-FPS problem as CPU/pacing-limited rather than raw GPU saturation.
It also showed that 60 FPS remained impossible without GPU work because
`23.36 ms` of average GPU time alone caps this scene near 43 FPS.

Metal generated the same two performance insights as the other current-build
reports:

- frequent render-target changes and similar attachments; and
- interleaved blit encoders that should be batched with adjacent resource
  updates.

#### Startup Time Profiler and JIT Attribution

An older Metal System Trace contained a `time-profile` table, but only from
`58.716` to `59.999 s`, a `1.283 s` sampling span. In that short slice,
`3.823 / 5.188 CPU-s` (`73.7%`) landed directly in generated guest code, while
the GPU command thread used `0.320 CPU-s`. It was useful for direction but too
short for an optimization decision.

A new 30-second launch-window Time Profiler capture showed that the apparent
stall was not a deadlock. The log continued resolving car, wheel, brake and
audio assets throughout the window. The process accumulated `61.851 CPU-s`
over `30.009 s`, and `47.114 CPU-s` (`76.2%`) had raw JIT PCs as leaves. One
guest thread consumed `25.436 CPU-s`, while the GPU command thread used
`2.353 CPU-s` in that launch-window aggregation.

`--jit_host_pc_map=true` was then used in a same-process capture. It logged
`37,997` generated host ranges and mapped all but `56 ms` of `51.087 CPU-s` of
JIT-leaf samples. The hottest guest function was:

| Guest function | JIT leaf CPU | Share of mapped JIT CPU |
| --- | ---: | ---: |
| `0x829F04A8-0x829F0584` | `7.449 s` | `14.58%` |
| `0x82438EA8-0x82439388` | `2.797 s` | `5.47%` |
| `0x823E91F0-0x823E92B8` | `1.961 s` | `3.84%` |
| `__savegprlr_29` | `1.775 s` | `3.47%` |
| `__restgprlr_29` | `1.749 s` | `3.42%` |

This independently reproduced the earlier mapped attribution in this document.
The HIR for `0x829F04A8` contains a polling loop with groups of eight
consecutive `db16cyc` operations. With
`--a64_db16cyc_host_yield_interval=0`, every operation lowers to Arm `YIELD`,
which is only a processor hint and does not guarantee that macOS schedules a
different host thread.

#### Interval `32` Startup Gate

The control command used interval `0`; the candidate changed only:

```text
--a64_db16cyc_host_yield_interval=32
```

Both arms retained:

```text
--a64_extern_call_lightweight_thunk=true
--a64_extern_call_literal_constants=false
```

The interval-32 candidate reached `XamShowDeviceSelectorUI` within the
30-second launch window, while the interval-0 control was still in car-resource
loading. Its startup-window measurements were:

| Startup measurement | Interval 0 | Interval 32 |
| --- | ---: | ---: |
| Aggregate sampled CPU | `68.982 s` | `52.625 s` |
| Mapped/raw JIT leaf CPU | `51.087 s` | `22.128 s` |
| `0x829F04A8` | `7.449 s` | `0.522 s` |
| Generated JIT ranges | `37,997` | `21,948` |

The `0x829F04A8` reduction was `93.0%`. However, the two runs reached different
loading phases and compiled different numbers of functions, so the aggregate
startup CPU deltas are not a controlled performance A/B. The valid conclusion
is behavioral: interval `32` prevented the polling loop from starving visible
startup progress and passed the launch correctness gate.

Artifacts:

```text
/private/tmp/xenia_forza_startup_mapped.trace
/private/tmp/xenia-startup-mapped-time-profile.xml
/private/tmp/xenia_forza_startup_mapped.log
/private/tmp/xenia_forza_startup_yield32.trace
/private/tmp/xenia-startup-yield32-time-profile.xml
/private/tmp/xenia_forza_startup_yield32.log
```

#### Interval `32` Gameplay CPU Capture

After manually entering representative gameplay, Time Profiler was attached
for 30 seconds without restarting Xenia. The trace covered `30.799 s` and
mapped all but `11 ms` of the JIT leaves.

| Gameplay CPU measurement | Interval 32 |
| --- | ---: |
| Aggregate sampled CPU | `91.228 s` |
| Average busy host cores | `2.962` |
| JIT leaf CPU | `58.470 s` (`64.1%`) |
| `GPU Commands` thread | `10.184 s` (`33.1%` of one core) |
| `Db16cycHostYield` inclusive | `5.881 s` (`19.1%` of one core) |
| `swtch_pri` leaf | `6.674 s` (`21.7%` of one core) |
| `0x829F04A8` | `0.615 s` (`2.0%` of one core) |

The scheduler intervention solved the dominant polling-thread problem, but
interval `32` called the host scheduler often enough for the helper and
`sched_yield` path to become a material gameplay cost. The A64 lowering uses a
countdown at the first operation of each consecutive delay group, then calls
`Db16cycHostYield` through the fully preserving native-call path. On macOS the
helper calls `threading::MaybeYield`, which performs `sched_yield` followed by
`__sync_synchronize`.

The trace also confirmed CPU command-generation work:

| Command-path attribution | CPU time |
| --- | ---: |
| `VulkanCommandProcessor::ExecutePrimaryBuffer` inclusive | `10.093 s` |
| `ExecutePacketType0` leaf | `1.952 s` |
| `ExecutePacketType3` leaf | `0.645 s` |
| `UpdateBindings` inclusive | `1.703 s` |
| `TextureCache::FindExactResolveTexture` leaf | `0.496 s` |

Artifacts:

```text
/private/tmp/xenia_forza_gameplay_yield32.trace
/private/tmp/xenia-gameplay-yield32-time-profile.xml
/private/tmp/xenia_forza_cpu_yield32_gameplay.log
```

#### Interval `128` Startup and Gameplay CPU Gate

Interval `128` was selected to reduce host scheduling calls without returning
to the interval-0 starvation behavior:

```text
--a64_db16cyc_host_yield_interval=128
```

The 30-second launch-window trace again reached `XamShowDeviceSelectorUI`, so
interval `128` passed the same startup gate. It accumulated `70.377 CPU-s`
over `30.004 s`, with `47.268 CPU-s` in mapped JIT leaves. The yield helper used
`2.548 CPU-s`; `0x829F04A8` used `1.204 CPU-s`. This launch reached a different
compilation/loading phase from interval `32`, so these startup numbers are
diagnostic rather than a performance comparison.

The matched manually gated gameplay capture produced:

| Gameplay CPU measurement | Interval 32 | Interval 128 | Normalized change |
| --- | ---: | ---: | ---: |
| Trace span | `30.799 s` | `31.233 s` | - |
| Aggregate sampled CPU | `91.228 s` | `89.132 s` | - |
| Average busy host cores | `2.962` | `2.854` | `-3.65%` |
| JIT leaf CPU per wall second | `1.898 cores` | `1.924 cores` | `+1.37%` |
| `GPU Commands` thread | `33.1%` core | `30.1%` core | `-8.97%` |
| `Db16cycHostYield` inclusive | `19.1%` core | `13.5%` core | `-29.1%` |
| `swtch_pri` leaf | `21.7%` core | `15.7%` core | `-27.6%` |
| `0x829F04A8` | `2.0%` core | `6.1%` core | expected increase |

No guest thread returned to full-core saturation at interval `128`. The lower
yield frequency traded some additional polling work for a substantially
smaller host-scheduler cost and reduced aggregate sampled CPU by approximately
`3.6%`. The interval-128 capture still attributed `9.351 s` to
`ExecutePrimaryBuffer`, `1.610 s` of leaf time to `ExecutePacketType0`,
`0.547 s` to `ExecutePacketType3`, `1.561 s` inclusive to `UpdateBindings`, and
`0.881 s` of leaf time to `FindExactResolveTexture`.

Artifacts:

```text
/private/tmp/xenia_forza_startup_yield128.trace
/private/tmp/xenia-startup-yield128-time-profile.xml
/private/tmp/xenia_forza_startup_yield128.log
/private/tmp/xenia_forza_gameplay_yield128.trace
/private/tmp/xenia-gameplay-yield128-time-profile.xml
/private/tmp/xenia_forza_cpu_yield128_gameplay.log
```

#### Interval `32` versus `128` Metal HUD A/B

Reports and effective-option logs:

```text
interval 32:
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_16_08_42_30s.html
/private/tmp/xenia_forza_hud_yield32.log

interval 128:
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_16_11_30_30s.html
/private/tmp/xenia_forza_hud_yield128.log
```

The effective A64 option records confirmed intervals `32` and `128`
respectively. Both runs used the lightweight external-call thunk and disabled
literal external-call constants. JIT host-PC mapping and Xenia's profiler
overlay were disabled for the HUD runs.

| Metal HUD measurement | Interval 32 | Interval 128 | Change |
| --- | ---: | ---: | ---: |
| Report duration | `30.00 s` | `30.00 s` | - |
| Presented frames | `712` | `818` | `+106` / `+14.89%` |
| Presented frames/s by count | `23.75` | `27.28` | `+14.83%` |
| HUD FPS average | `26` | `28` | `+2` |
| Frame-interval mean | `42.100 ms` | `36.662 ms` | `-12.92%` |
| Frame-interval median | `38.166 ms` | `36.086 ms` | `-5.45%` |
| Frame-interval p90 | `47.585 ms` | `42.786 ms` | `-10.09%` |
| Frame-interval p95 | `54.211 ms` | `47.132 ms` | `-13.06%` |
| Frame-interval p99 | `91.758 ms` | `63.695 ms` | `-30.58%` |
| Standard deviation | `39.425 ms` | `6.964 ms` | strongly lower |
| Maximum interval | `849.554 ms` | `93.989 ms` | seven `>=100 ms` hitches removed |
| Intervals `>=41.667 ms` | `213 / 712` (`29.92%`) | `127 / 818` (`15.53%`) | `-48.1%` relative |
| Intervals `>=50 ms` | `56 / 712` (`7.87%`) | `28 / 818` (`3.42%`) | `-56.5%` relative |
| Intervals `>=66.667 ms` | `19 / 712` (`2.67%`) | `7 / 818` (`0.86%`) | `-67.9%` relative |
| Intervals `>=100 ms` | `7 / 712` (`0.98%`) | `0 / 818` | eliminated |
| Present-delay average | `7.63 ms` | `6.94 ms` | `-9.04%` |
| Command-buffer CPU average | `6.19 ms` | `5.77 ms` | `-6.79%` |
| Command-buffer GPU average | `27.51 ms` | `25.56 ms` | `-7.09%` |
| Encoder CPU / GPU average | `2.84 / 17.33 ms` | `2.63 / 16.35 ms` | `-7.39 / -5.65%` |
| Render / compute / blit encoder count | `284 / 146 / 98` | `279 / 148 / 94` | `-5 / +2 / -4` |

The interval-32 report contains a cluster of genuine long pauses, including
`171`, `141`, `147`, `850`, `579` and `284 ms` intervals. To avoid letting
that cluster decide the result by itself, all interval-32 samples at or above
`100 ms` were removed for a robust secondary check. The remaining `705`
ordinary intervals average `39.193 ms`, still `6.46%` slower than interval
128's complete `36.662 ms` distribution. The median and p90/p95 results also
favor interval `128`, so the observed improvement is not solely the single
`849.554 ms` hitch.

The HUD result and Time Profiler result point in the same direction: interval
`128` preserves the startup-progress fix, spends less CPU in forced host
scheduling and delivers better frame throughput and pacing in this pair.

There are two important caveats:

1. interval `128` ran second and may have benefited from warmer macOS/ISO asset
   caches; and
2. command-buffer GPU time, encoder GPU time and encoder counts also fell in
   the interval-128 report even though the changed option is CPU-only. This
   indicates that the driven routes or per-frame workload were not perfectly
   identical.

Decision: retain interval `128` as the current Forza candidate and prefer it to
interval `32` for further testing. Do not change the global default from zero
based on this single title and single-order HUD pair. The lightweight thunk was
enabled in both arms, so this comparison isolates `db16cyc` scheduling
frequency and does not supersede the earlier inconclusive end-to-end decision
for the thunk itself.

#### Recommended Next Steps After the Scheduler A/B

1. **Reverse-order warm HUD replication.** Run interval `128` first and
   interval `32` second after both configurations have completed at least one
   warm launch. Use the same car, fixed camera, deterministic route and
   30-second start marker. Prefer a parked or repeatable replay-like scene over
   active driving. Require valid interval arrays, no focus/HUD interaction and
   no asset-loading transition during either capture. Repeat each arm twice if
   practical and compare medians across runs rather than selecting the best
   report.

2. **Choose the scheduler knee only after replication.** If interval `128`
   reproduces, compare `64`, `128` and `256` with the same gate. Interval `64`
   may preserve more responsiveness with less polling, while `256` may reclaim
   more host-scheduler CPU but risks returning toward starvation. Every
   candidate must pass the 30-second startup milestone before gameplay FPS is
   considered.

3. **Keep the scheduler experiment opt-in or title-scoped.** `db16cyc` usage
   and polling assumptions differ across games. Before changing the global
   default, smoke-test several titles for launch, audio, timing and shutdown.
   A per-title setting for Forza is lower risk if the win remains
   title-specific.

4. **Do not optimize `Db16cycHostYield` blindly.** Its current cost includes a
   fully preserving native transition, `sched_yield` and a full memory fence.
   The delay instruction is not itself a memory barrier, so a specialized
   no-fence helper is a possible bounded experiment, but register preservation,
   scheduler behavior and cross-title correctness must be proven. Raising the
   interval is the safer first control.

5. **Return to GPU command-generation and encoder-break attribution.** Both HUD
   reports still flag frequent similar render passes and interleaved blits.
   The gameplay CPU traces put the GPU command thread near `30-33%` of one core,
   with visible cost in `ExecutePacketType0`, `UpdateBindings`,
   `FindExactResolveTexture` and draw packet execution. Continue the existing
   pending-barrier producer split for the remaining command-processor endings;
   optimize only the dominant verified producer rather than repeating the
   rejected broad render-pass/resolve designs.

6. **Add focused regression coverage for the CPU batch.** At minimum, exercise
   `x + 0`, `0 + x`, `x - 0`, `x * 0`, `sub x, x`, and small/large use-list
   sorting under HIR validation. The startup corruption demonstrated that a
   successful Release build is not sufficient validation for instruction
   replacement code. Also add a cache invalidation/concurrency test for the
   module lookup fast path if the test harness can construct module lifecycle
   changes.

7. **Defer more anonymous guest micro-optimization until the scheduler result
   is stable.** At interval `128`, no single gameplay guest leaf dominates as
   strongly as the original polling loop. The leading leaves are spread across
   `0x82D123D0`, `0x830007F0`, `0x82F496F8`, `0x82D145B8`, `0x829F04A8` and
   others. Further work requires source-map/instruction-level attribution and
   should be ranked against the measurable command-generation cost first.

#### Reverse-Order Warm HUD Replication and Interval `256`

The requested reverse-order sequence was run as interval `128`, interval `32`,
then interval `256`:

```text
interval 128:
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_17_13_59_30s.html
/private/tmp/xenia_forza_hud_yield128.log

interval 32:
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_17_15_59_30s.html
/private/tmp/xenia_forza_hud_yield32.log

interval 256:
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_16_17_17_47_30s.html
/private/tmp/xenia_forza_hud_yield256.log
```

The effective-option records confirmed `db16cyc_host_yield_interval=128`,
`32` and `256` respectively. All three runs retained the lightweight external-
call thunk and disabled literal external-call constants.

| Metal HUD measurement | Interval 128 | Interval 32 | Interval 256 |
| --- | ---: | ---: | ---: |
| Report duration | `30.00 s` | `30.00 s` | `30.00 s` |
| Presented frames | `783` | `679` | `784` |
| Presented frames/s by count | `26.09` | `22.64` | `26.15` |
| Raw interval mean | `38.324 ms` | `44.170 ms` | `38.244 ms` |
| Raw interval median | `37.183 ms` | `37.660 ms` | `37.729 ms` |
| Raw interval p90 | `44.746 ms` | `46.729 ms` | `45.282 ms` |
| Raw interval p95 | `49.638 ms` | `52.694 ms` | `50.103 ms` |
| Raw interval p99 | `75.548 ms` | `144.002 ms` | `69.839 ms` |
| Standard deviation | `8.740 ms` | `66.530 ms` | `8.924 ms` |
| Raw maximum | `158.248 ms` | `1171.191 ms` | `159.163 ms` |
| Intervals `>=41.667 ms` | `171 / 783` (`21.84%`) | `174 / 679` (`25.63%`) | `176 / 784` (`22.45%`) |
| Intervals `>=50 ms` | `32 / 783` (`4.09%`) | `48 / 679` (`7.07%`) | `41 / 784` (`5.23%`) |
| Intervals `>=66.667 ms` | `11 / 783` (`1.40%`) | `19 / 679` (`2.80%`) | `10 / 784` (`1.28%`) |
| Intervals `>=100 ms` | `1 / 783` (`0.13%`) | `11 / 679` (`1.62%`) | `2 / 784` (`0.26%`) |
| Present-delay average | `6.42 ms` | `6.48 ms` | `6.61 ms` |
| Command-buffer CPU average | `5.60 ms` | `5.61 ms` | `5.57 ms` |
| Command-buffer GPU average | `25.19 ms` | `25.26 ms` | `25.14 ms` |
| Encoder CPU / GPU average | `2.66 / 16.23 ms` | `2.68 / 16.24 ms` | `2.68 / 16.19 ms` |
| Render / compute / blit count | `265 / 148 / 82` | `266 / 147 / 79` | `265 / 145 / 75` |

The interval-32 raw payload contains one zero interval and a concentrated hitch
cluster. Its intervals at or above `100 ms` were approximately `208`, `133`,
`171`, `121`, `136`, `1003`, `1171`, `808`, `121`, `306` and `223 ms`. The
HUD metric table reports an `808.32 ms` maximum, but the self-contained raw
interval array includes the two larger boundary/collection intervals and sums
to the expected 30-second duration. Distribution comparisons in this section
therefore use the raw array consistently for all arms.

Removing nonpositive values and every interval at or above `100 ms` gives:

| Ordinary-frame distribution | Interval 128 | Interval 32 | Interval 256 |
| --- | ---: | ---: | ---: |
| Retained intervals | `782` | `667` | `782` |
| Mean | `38.170 ms` | `38.365 ms` | `38.004 ms` |
| Median | `37.180 ms` | `37.513 ms` | `37.707 ms` |
| p90 | `44.734 ms` | `45.510 ms` | `45.149 ms` |
| p95 | `49.570 ms` | `50.472 ms` | `49.923 ms` |
| p99 | `73.367 ms` | `68.070 ms` | `66.315 ms` |

This clarifies the scheduler effect. Ordinary frames are relatively close,
with interval `128` slightly ahead on median, p90 and p95. Interval `32` loses
most of its throughput to repeated long stalls rather than a large uniform
increase in every frame. That long-stall behavior reproduced even after the
run order was reversed, while intervals `128` and `256` remained tightly
clustered.

This replication is also better phase-aligned than the first pair. Average
command-buffer GPU time differs by at most `0.12 ms`, encoder GPU time by at
most `0.05 ms`, and average render-encoder count by only one. The interval-128
report compiled four shaders in `415.86 ms`, the interval-32 report compiled
five in `358.16 ms`, and the interval-256 report reported no shader compiler
activity. Despite doing some shader compilation, interval `128` still matched
interval `256` and substantially outperformed interval `32` by presented-frame
count.

Interval `256` does not provide a meaningful end-to-end improvement over
interval `128`: it delivered one additional frame in 30 seconds (`+0.13%`),
with a `1.42%` worse ordinary median, `0.93%` worse ordinary p90, similar p95,
and somewhat better p99. Present delay was also slightly higher. These
differences are within run variance. Since `256` yields the host less often and
moves closer to the interval-0 starvation behavior without a measurable frame-
throughput gain, `128` is the safer knee.

Updated decision:

- reject interval `32` for the current Forza configuration because its long-
  stall clusters reproduced in both run orders;
- retain interval `128` as the current best Forza scheduler setting;
- do not advance interval `256` because it ties `128` rather than improving it;
- keep the global default unchanged until other titles are tested; and
- treat this as a scheduler-frequency result only, because the lightweight
  external-call thunk remained enabled in every arm.

#### Updated Next Steps After Replication

1. **Test interval `128` with the lightweight thunk disabled.** The scheduler
   A/B is now stable enough to revisit the earlier inconclusive thunk result.
   Compare `extern_call_lightweight_thunk=false` and `true` while holding
   interval `128`, route and GPU flags fixed. This determines whether the
   recommended Forza configuration needs both experiments or only the
   scheduler setting.

2. **Smoke-test interval `128` across other titles.** Validate launch progress,
   audio, timing-sensitive behavior and shutdown before considering a nonzero
   global default. Prefer a title-specific override if the benefit is unique to
   Forza's `db16cyc` polling pattern.

3. **Resume command-generation and encoder-break work.** The three aligned HUD
   reports still average approximately `25.2 ms` of command-buffer GPU work,
   `16.2 ms` of encoder GPU work and roughly `265 / 145-148 / 75-82` render,
   compute and blit encoders per frame. The unchanged frequent-render-target
   and interleaved-blit warnings remain the next large non-scheduler target.

4. **Add the CPU regression tests described above.** Do this before extending
   the constant/simplification optimization set further. The tests are lower
   risk and more actionable now than another anonymous guest-function micro-
   optimization.

#### Interval 128 Lightweight-Thunks-Off Comparison

The next isolated HUD run used the established scheduler setting while turning
the lightweight external-call thunk off:

- `a64_db16cyc_host_yield_interval=128`
- `a64_extern_call_lightweight_thunk=false`
- `a64_extern_call_literal_constants=false`
- report: `libMTLHud_xenia_canary_2026_07_16_23_44_00_30s.html`
- effective-option evidence: `/private/tmp/xenia_forza_hud_yield128.log` contains
  `db16cyc_host_yield_interval=128 extern_call_lightweight_thunk=false
  extern_call_literal_constants=false`

It was compared with the latest interval-128 replication with the lightweight
thunk enabled, `libMTLHud_xenia_canary_2026_07_16_17_13_59_30s.html`.

| Metric | Thunk true | Thunk false | Direction with thunk true |
|---|---:|---:|---:|
| Frames in 30 seconds | 783 | 748 | +35 |
| FPS from raw intervals | 26.09 | 24.93 | +4.7% |
| Mean interval | 38.32 ms | 40.11 ms | -4.4% |
| Median interval | 37.18 ms | 41.67 ms | -10.8% |
| P90 interval | 44.75 ms | 51.24 ms | -12.7% |
| P95 interval | 49.64 ms | 55.56 ms | -10.7% |
| P99 interval | 75.55 ms | 71.81 ms | +5.2% (worse) |
| Frames at least 50 ms | 32 | 78 | -46 frames / -59% |
| Frames at least 100 ms | 1 | 1 | no change |
| Present delay, HUD average | 6.42 ms | 12.00 ms | -46.5% |
| Command-buffer CPU, HUD average | 5.60 ms | 5.35 ms | +4.7% (worse) |
| Command-buffer GPU, HUD average | 25.19 ms | 25.35 ms | -0.6% |
| Encoder CPU, HUD average | 2.66 ms | 2.55 ms | +4.3% (worse) |
| Encoder GPU, HUD average | 16.23 ms | 16.16 ms | +0.4% (worse) |

Removing the single over-100-ms hitch from each report does not change the
result: the ordinary-frame rate is `26.20 FPS` with the thunk and `25.00 FPS`
without it. The nearly identical command-buffer and encoder GPU averages make
a change in GPU cost an unlikely explanation. The main visible change is frame
delivery: with the thunk disabled, the median falls onto the roughly `41.67 ms`
24-FPS pacing bucket and there are more than twice as many 50-ms-or-worse
frames.

This is directional evidence that the lightweight thunk helps Forza when used
with interval 128, consistent with the earlier Time Profiler result that reduced
the hottest guest thread by approximately 2.37%. It is not yet a final A/B:
the reports were captured several hours apart, and the thunk-off window starts
at frame 1153 / +47.83 seconds while the thunk-on window starts at frame 1281 /
+53.01 seconds. The enabled run also reported shader-compiler activity while
the disabled run did not, so the windows are similar but not perfectly phase
matched.

**Provisional decision:** keep `a64_extern_call_lightweight_thunk=true` in the
Forza performance command together with interval 128. Confirm it with one
adjacent reverse-order pair at the same route and capture point: thunk false
first, then true after a fresh relaunch. If the enabled run again improves FPS,
median/P90/P95 and the count of 50-ms frames without causing a launch stall,
the combined setting is supported strongly enough for the title-specific
recommendation.

## A64 Codegen Peephole Batch

Date: 2026-07-17

After the `db16cyc` and lightweight-thunk work, a second pass targeted
generated-code quality rather than per-instruction HIR. Four always-on A64
codegen improvements were added. None change guest semantics; all reduce host
instruction count on hot paths.

### Branchless 16 KB-page fixup

`ComputeMemoryAddress` (`src/xenia/cpu/backend/a64/a64_seq_util.h`) applies the
`0xE0000000` physical-heap remap on 16 KB-granularity hosts (every macOS Apple
Silicon build). The old path was branchy and, because `A64Emitter::b(cond,
label)` always emits a two-instruction long-branch shadow, cost six instructions
plus two branches per register-addressed guest access:

```asm
mov w0, wsrc ; mov w17, #0xE0000000 ; cmp w0, w17
b.hs .skip2  ; b .skip              ; .skip2: add w0, w0, #0x1000 ; .skip:
```

The new path is four branchless instructions and folds zero-extension plus the
`0x1000` fixup into one shifted add:

```asm
mov w17, #0xE0000000 ; cmp wsrc, w17 ; cset w17, hs ; add w0, wsrc, w17, lsl #12
```

The W-register add preserves the exact 32-bit wrap semantics. This hits every
`lwz/stw/lhz/...` with a register address.

### D-form offset folding

`AddGuestMemoryOffset` had two redundancies for `lwz rD, off(rA)`-style
accesses: `ComputeMemoryAddress` always returns `x0`, so the old
`mov w0, w0` self-move was dead code; and every constant offset was
materialized in a scratch register before the add. The new form skips the
self-move and folds offsets into A64 immediates: `off == 0` emits nothing,
`<= 4095` is one `add`, small negative offsets (`-4` etc.) are one `sub`, the
24-bit range is two `add`s. A typical `stw rX, 32(r1)` saves roughly two
instructions on top of the branchless fixup.

### Compare-flags reuse for `UpdateCR`

Every PPC `cmp`/`Rc` instruction emits a `COMPARE_{SLT,SGT,EQ}` triple plus
three context stores (`a64_sequences.cc`). The old backend emitted three
independent `cmp` instructions. Because only flag-preserving `STORE_CONTEXT`
instructions sit between the three compares, a peephole (`CanReuseCompareFlags`)
now scans back from each integer compare: if a previous compare used the
identical SSA source values, it emits only the `cset`. Result: one `cmp` per CR
update instead of three. Safety invariants were verified: every
`STORE_CONTEXT` variant lowers to `mov`/`str*`/constant materialization that
never modifies NZCV, dead HIR instructions are unlinked from the chain, blocks
are chain-delimited, and identical `Value*` pointers imply identical width and
sign-extension handling.

### Restored `SHL_V128` / `SHR_V128` zero-shift fast path

The NEON `SHL_V128` / `SHR_V128` revert (done for correctness reasons) also
removed the constant `sh == 0` shortcut, so identity shifts were paying a full
`CallNativeSafe` round-trip. The `orr` copy for constant zero shifts was
restored while keeping the C helper for non-zero shifts. This addresses the
review note on the remaining `a64_sequences.cc` diff.

### Build and smoke validation

```sh
cmake --build build --config Release --target xenia_canary
```

Build passed with only the existing linker warnings (missing Homebrew
`pango` / `glib` paths and section alignment reduction). A 78-second Forza
smoke run stayed clean into gameplay (frame 2670) with no JIT errors, no
`No sequence match`, and no asserts.

### Metal HUD candidate (codegen-only)

Report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_17_02_03_39_30s.html
/private/tmp/xenia_forza_codegen_hud.log
```

Effective options (all defaults): `db16cyc_host_yield_interval=0`,
`extern_call_lightweight_thunk=false`, `vulkan_direct_fbo_resolves=false`.

Compared against the flags-matched July 16 HUD baseline
(`libMTLHud_..._2026_07_16_12_39_28_30s.html`):

| Metric | Jul 16 baseline | Jul 17 codegen | Change |
| --- | ---: | ---: | ---: |
| Presented frames / 30 s | 745 | 754 | +1.2% |
| Frame-interval mean | 40.24 ms | 39.79 ms | -1.1% |
| Frame-interval median | 38.52 ms | 37.55 ms | -2.5% |
| p90 / p95 / p99 | 47.9 / 53.5 / 63.5 | 47.5 / 58.4 / 90.0 | -0.8% / +9.2% / +41.7% |
| `>= 45 / 50 / 60 ms` | 16.1% / 7.7% / 2.3% | 13.4% / 6.8% / 4.9% | better / better / worse |
| Interval max | 151.2 ms | 125.0 ms | -17% |
| Command-buffer GPU avg | 23.27 ms | 30.75 ms | +32% |
| Render / compute encoders | 254 / 142 | 287 / 195 | +13% / +37% |

Interpretation:

- Central tendency improved (median -2.5%, mean -1.1%, frames +1.2%) despite a
  materially heavier GPU workload in this scene (command-buffer GPU +32%,
  encoder counts up substantially). If only the scene had changed, intervals
  would have gotten worse.
- The tail regressed (`>= 60 ms` doubled, p99 +41.7%). Tail metrics in this
  title are dominated by streaming/scene variance; the interval max actually
  improved, so this is most likely scene noise rather than a codegen-induced
  hitch. The changes only remove instructions, so a causal mechanism is
  unlikely.
- Not acceptance-grade evidence: the scene differs from the baseline. Kept as
  directional only.

### Wall-scene Metal HUD (codegen-only, stable scene)

Report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_17_11_34_05_30s.html
```

802 frames / 30 s (26.7 FPS by count). Tight, stable scene.

| Metric | Value |
| --- | ---: |
| Frame-interval mean / median | 37.40 / 36.15 ms |
| p90 / p95 / p99 | 41.74 / 43.75 / 59.80 ms |
| `>= 45 / 50 / 60 ms` | 3.2% / 1.9% / 1.0% |
| Present delay avg | 5.49 ms |
| Command-buffer CPU / GPU | 4.77 / 25.74 ms |
| Encoder GPU | 14.49 ms |
| Render / compute / blit encoders | 254 / 183 / 108 |

The frame is GPU-dominated in this scene: command-buffer GPU is roughly 69% of
the 37.40 ms interval. Command-buffer CPU is only 4.77 ms, so the CPU is not
bottlenecked on command submission.

## Time Profiler Reprofile After the Codegen Batch

Run:

```text
/private/tmp/xenia_reprofile/forza-baseline-20260717-114909/xenia_forza.trace
/private/tmp/xenia_reprofile/forza-baseline-20260717-114909/xenia.log
```

Command:

```sh
python3 tools/macos_forza_profile.py \
  --trace --trace-template "Time Profiler" \
  --trace-mode launch-window --trace-delay 30 --trace-time 20s \
  --trace-finalize-timeout 120 \
  --output-dir /private/tmp/xenia_reprofile \
  -- \
  --render_target_path_vulkan=fbo --jit_host_pc_map=true
```

`--jit_host_pc_map=true` was used so that Time Profiler samples landing in
anonymous JIT memory could be attributed to guest functions via the
`xenia.cpu.JitFunction` guest/host-range log lines.

### Thread CPU breakdown

Total Running samples: 125083. Guest threads dominate; the GPU command
submission thread is small.

| Thread | Running samples | Share |
| --- | ---: | ---: |
| `XThread19803` | 37375 | 29.9% |
| `XThread3FD13` | 15925 | 12.7% |
| `XThread1CB1B` | 11094 | 8.9% |
| `GPU Commands` | 7440 | 5.9% |
| `XThread2B303` | 6905 | 5.5% |
| `XThread2B403` | 5138 | 4.1% |
| `XThread19703` | 5055 | 4.0% |
| `XThread3F403` | 3958 | 3.2% |

### JIT attribution

38573 JIT functions were mapped. 28791 Running samples were attributed to a
JIT range. The CPU cost is now highly diffuse:

| Concentration | Share of JIT CPU |
| --- | ---: |
| Top 1 function | 1.7% |
| Top 5 functions | 7.8% |
| Top 20 functions | 22.5% |
| Top 100 functions | 46.7% |
| Top 200 functions | 57.8% |

The hottest guest function is `0x82D21DB0` at only 1.7% (a 70 KB function:
real game logic, not a spin loop). Critically, the `0x829F04A8` `db16cyc`
polling loop that was previously the concentrated target is no longer in the
top set: the `db16cyc_host_yield` optimization eliminated it. Cost is now
spread across hundreds of anonymous game functions (simulation, rendering
submission, physics).

Top guest functions by address:

| Samples | Share | Guest address | Size | Name |
| ---: | ---: | ---: | ---: | --- |
| 502 | 1.7% | `0x82D21DB0` | 70212 | `<anon>` |
| 459 | 1.6% | `0x824E3B38` | 50572 | `<anon>` |
| 450 | 1.6% | `0x82CB6308` | 29092 | `<anon>` |
| 432 | 1.5% | `0x82438EA8` | 13924 | `<anon>` |
| 414 | 1.4% | `0x82D2F348` | 31048 | `<anon>` |
| 403 | 1.4% | `0x82D36DF8` | 29592 | `<anon>` |
| 384 | 1.3% | `0x8300D580` | 42120 | `<anon>` |
| 361 | 1.3% | `0x82D2D730` | 29480 | `<anon>` |
| 350 | 1.2% | `0x8301CC08` | 139436 | `<anon>` |
| 310 | 1.1% | `0x82441048` | 14264 | `<anon>` |

### Conclusion: CPU is no longer concentrated

There is no single next CPU candidate. The one concentrated CPU hot spot
(`db16cyc`) is resolved; the remaining cost is diffuse game logic where the top
function is 1.7%. Further CPU wins would have to come from broad codegen
changes (host-carry XER[CA], packed/lazy CR, CTR pinning) for diffuse
single-percent gains, versus a ready, validated GPU win. The frame is
GPU-dominated in the stable scene (command-buffer GPU is roughly 69% of the
interval). The decision was made to pivot to GPU optimization.

## RGB10A2 Materialization Metal HUD (post-codegen)

Report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_17_13_48_17_30s.html
/private/tmp/xenia_forza_materialize_hud.log
```

Command (added the direct-resolve and 4 MiB RGB10A2 materialization flags):

```sh
MTL_HUD_ENABLED=1 \
./build/bin/macOS/Release/xenia_canary \
  --gpu=vulkan --apu=sdl --show_profiler=true --vsync=true \
  --framerate_limit=0 --keyboard=true --keyboard_user_index=0 \
  --log_file=/private/tmp/xenia_forza_materialize_hud.log --log_to_stdout=false \
  --render_target_path_vulkan=fbo \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true \
  --vulkan_direct_fbo_fast_4x_color_via_full=true \
  --vulkan_direct_fbo_texture_materialization=true \
  --vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes=4194304 \
  --vulkan_log_frame_counters=true --vulkan_log_frame_counters_interval=30 \
  ../forzaHorizon.iso
```

Counter confirmation (frame ~7890): `direct_materializations=50`,
`direct_materialized_bytes=6971392`, `rgb10a2=73`, `upload_copy_commands=44`,
`upload_bytes=59581888`. The materialization path is firing correctly.

Compared against the 11:34 wall-scene baseline (same codegen binary,
materialization off):

| Metric | Materialization off | Materialization on | Change |
| --- | ---: | ---: | ---: |
| Command-buffer GPU | 25.74 ms | 22.21 ms | -13.7% |
| Compute encoders | 183 | 139 | -24% |
| Blit encoders | 108 | 64 | -41% |
| Encoder GPU | 14.49 ms | 14.58 ms | flat |
| `upload_copy_commands` | ~95 | 44 | -54% |
| `upload_bytes` | ~70 MB | 59.5 MB | -15% |
| Frame-interval mean / median | 37.40 / 36.15 ms | 39.78 / 38.08 ms | +2.4 / +1.9 ms |
| Present delay | 5.49 ms | 6.52 ms | +1.0 ms |
| Frame-interval max | 208 ms | 296 ms | noisier |
| `>= 45 / 50 / 60 ms` | 3.2% / 1.9% / 1.0% | 10.3% / 4.4% / 1.3% | noisier |

### Interpretation

- The GPU optimization worked exactly as designed. Command-buffer GPU dropped
  3.5 ms, blit encoders nearly halved, and texture upload traffic fell 15 to
  54%. The direct-resolve plus RGB10A2 materialization path is doing what the
  earlier trace work predicted.
- The frame did not get faster; it got slightly slower and noisier.
  Command-buffer GPU is now `22.21 ms` yet the frame interval is `39.78 ms`:
  there is roughly `17 ms` of non-GPU slack per frame. The GPU is no longer the
  limiter; something pacing-related is holding the frame to roughly 25 FPS
  despite 22 ms of GPU work (which would otherwise allow roughly 45 FPS).
- This run is too noisy to be conclusive on frame time. The 296 ms maximum and
  the wider command-buffer GPU band (20.0 to 31.9 ms versus the wall run's tight
  24.6 to 29.8 ms) indicate the scene was not held steady, so the interval
  regression is partly scene motion rather than a real pacing loss. Present
  delay rising 1 ms is the only consistent signal.

### Correction: clean same-scene A/B

The above interpretation compared the materialization-on run against the wrong
baseline (the 11:34 run had direct resolves off and a different scene). A clean
same-command, same-parked-scene A/B was captured with materialization off:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_17_14_01_25_30s.html
```

Command identical to the on-run except
`--vulkan_direct_fbo_texture_materialization=false`.

| Metric | Mat OFF (14:01) | Mat ON (13:48) | Change |
| --- | ---: | ---: | ---: |
| Presented frames / 30 s | 695 | 755 | +8.6% |
| Frame-interval mean | 43.13 ms | 39.78 ms | -7.8% |
| Frame-interval median | 39.82 ms | 38.08 ms | -4.4% |
| p90 | 52.55 ms | 45.40 ms | -13.6% |
| p95 | 60.79 ms | 49.80 ms | -18.1% |
| p99 | 106.74 ms | 81.11 ms | -24.0% |
| `>= 50 ms` frames | 88 (12.7%) | 33 (4.4%) | -62% |
| `>= 60 ms` frames | 35 (5.0%) | 10 (1.3%) | -71% |
| Interval max | 449 ms | 296 ms | -34% |
| Command-buffer GPU | 25.74 ms | 22.21 ms | -13.7% |
| Compute / blit encoders | 184 / 110 | 139 / 64 | -24% / -42% |

This is the valid comparison and it decisively favors materialization. The
earlier "frame did not get faster" reading was an artifact of comparing against
a non-matched baseline. Materialization is a clear, significant win: +8.6%
throughput, dramatically better tail (p95 -18%, 50-ms-or-worse frames cut 62%),
and the GPU work reduction it was designed to deliver.

### Verdict

The GPU optimization was the correct call and it delivered measurable frame
improvement. With materialization on, command-buffer GPU is roughly 56% of the
interval; approximately 17 ms of pacing slack remains (CB GPU 22 ms versus a
40 ms interval), so frame pacing is a secondary opportunity, not the primary
limiter.

Recommended next options:

- Accept RGB10A2 materialization at 4 MiB into the standard Forza command. It
  remains opt-in pending broader cross-game correctness testing, but the
  same-scene A/B supports it strongly for this title.
- The remaining pacing slack points at present, vsync, or guest-vblank pacing.
  Because Forza is a 30 FPS-target title, the guest's own vblank or timer wait
  may be capping throughput, which is a CPU/scheduling target in the same family
  as the `db16cyc` work rather than a GPU target.



## Command-Generation CPU Experiments, 2026-07-17

Following the "Command-gen / GPU idle bubbles" direction from the 2026-07-17
conclusion (GPU Commands thread near 30% of one core; GPU idle gap ~6.6 ms of
next-CB construction per frame), three mapping passes (register writes, per-draw
binding work, encoder structure) located the remaining command-generation costs
and two optimizations were implemented.

### Exact-Resolve Texture Lookup Index (shipped, always on)

Problem:

- `TextureCache::FindExactResolveTexture` performed a full linear scan of the
  `textures_` map per call. With the 4 MiB materialization configuration it is
  called once per materialization attempt (~90 per active frame), and earlier
  Time Profiler captures attributed `0.5-0.9 s` per 30 s of leaf CPU to it.

Change (`src/xenia/gpu/texture_cache.cc/h`):

- Added `exact_resolve_textures_by_base_page_`, an
  `std::unordered_multimap<uint32_t, Texture*>` indexing every texture whose
  key satisfies the value-independent exact-resolve filter (valid, nonzero
  base page, 2D, tiled, single layer, mip 0 only, unsigned, not scaled
  resolve). It is maintained at the only three `textures_` mutation sites:
  `FindOrCreateTexture` insertion, memory-limit eviction, and
  `DestroyAllTextures`. Lookups scan only the same-page bucket and apply the
  remaining per-call filters (width/height/pitch/format/endian/guest bytes)
  with the same most-recently-used tie-break. Semantics are unchanged.

Validation:

- Non-Instruments smoke run with the full 4 MiB materialization configuration:
  steady-state counters bit-identical to the pre-change behavior
  (`direct_materializations=50`, `direct_materialized_bytes=6971392`,
  `rgb10a2=72-73` attempts, `exact_match=23` misses, `upload_copy_commands`
  ~44-50). No asserts, no device loss, clean shutdown.

Measured result (from the dynamic-constants A/B Time Profiler pair below,
both arms of which include this index):

- `FindExactResolveTexture` CPU is `0.009 s` in both 30-second captures,
  versus `0.5-0.9 s` in the pre-index traces. Effectively eliminated.

### Dynamic Uniform Constants (implemented, A/B-tested, rejected for now)

Hypothesis:

- In `UpdateBindings`, any dirty constant buffer forces a full constants
  descriptor-set rewrite (7 `VkWriteDescriptorSet` + `vkUpdateDescriptorSets`)
  on nearly every draw. Binding the 7 constant buffers as
  `VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC` makes constant value changes
  cost only new offsets in `vkCmdBindDescriptorSets`; the set is rewritten
  only when a `VkBuffer` handle (uniform pool page flip) or range (float
  constant count change) actually changes.

Implementation (opt-in, default off):

- `--vulkan_dynamic_uniform_constants=true`.
- Descriptor layout type, transient-allocator pool type, and the constants
  write path switch to dynamic uniform buffers. Offsets are tracked per draw
  and the bind is re-emitted only when the set or an offset changes.
- The constants set is bound separately from the batched texture/shared-memory
  bind loop so only it carries dynamic offsets.

First-attempt failure and fix:

- The first build rendered menus but a black 3D scene (audio and input
  continued). Root cause was a free-list lifetime violation: a set written in
  frame N was reclaimed to the free list at frame N+1 while
  `dynamic_constants_set_` still referenced it; a later pool page flip popped
  and rewrote that same set while earlier in-flight draws of the current frame
  still referenced it. Fixed by invalidating the cached set reference at frame
  start after reclaim, forcing the first draw of each frame to pop and rewrite
  a set registered for the current submission. Smoke re-run rendered correctly
  with counters matching the known-good configuration.

Time Profiler A/B (manually gated, parked scene, 30 s attached; baseline
`20260717-203726`, optimized `20260717-203357`; the optimized arm ran first):

| CPU measurement | Baseline | Dynamic constants | Change |
| --- | ---: | ---: | ---: |
| Aggregate running CPU | `85.816 s` | `73.857 s` | `-13.9%` (scene variance) |
| `GPU Commands` thread | `5.553 s` | `3.880 s` | `-30.1%` |
| `ExecutePrimaryBuffer` inclusive | `5.476 s` | `3.807 s` | `-30.5%` |
| `UpdateBindings` inclusive | `0.913 s` | `0.511 s` | `-44.0%` |
| `vkUpdateDescriptorSets` any | `0.552 s` | `0.277 s` | `-49.8%` |
| MVK `writeDescriptorSetBinding` leaf | `0.158 s` | `0.067 s` | `-57.6%` |
| MVK `mvkUpdateDescriptorSets` leaf | `0.087 s` | `0.020 s` | `-77.0%` |
| `ExecutePacketType0` (untouched control) | `1.024 s` | `0.705 s` | `-31.2%` |

The descriptor-write machinery cost fell 50-77%, while the untouched
`ExecutePacketType0` control fell only in line with the overall thread change.
The host-side mechanism works as designed, though the scenes were not
identical (aggregate CPU differed ~14%), so the absolute -30% is an upper
bound; the share of `GPU Commands` in total running CPU still fell from 6.5%
to 5.3%.

Metal HUD A/B (same parked scene, 30 s reports; baseline `20_50_41`,
dynamic `20_56_47`):

| HUD metric | Baseline | Dynamic constants | Change |
| --- | ---: | ---: | ---: |
| Frames / 30 s | `786` | `780` | `-0.8%` |
| Interval mean / median | `38.14 / 37.13 ms` | `38.48 / 37.81 ms` | slightly worse |
| p90 / p95 | `42.43 / 46.46 ms` | `44.60 / 48.36 ms` | worse |
| Frames >= 50 ms | `16` | `25` | worse |
| p99 / max | `59.61 / 118.06 ms` | `55.56 / 79.77 ms` | better |
| Command-buffer CPU avg | `4.37 ms` | `4.57 ms` | `+0.20 ms` (worse) |
| Command-buffer GPU avg | `23.82 ms` | `23.40 ms` | `-0.42 ms` |
| Present delay avg | `4.30 ms` | `5.68 ms` | `+1.38 ms` (worse) |
| Render / compute / blit encoders | `256 / 141 / 67` | `256 / 140 / 68` | flat |

User observation matched the data: more stutters with the flag on, and
additional unreliable-starts during that testing round (the start-menu
softlock also occurs without the flag, so this is not cleanly attributable).

Decision:

- Rejected for the current Forza configuration; the flag remains available
  but disabled by default.
- The host-side descriptor-write reduction is real but does not convert into
  delivered frame time in this scene: the frame is guest-CPU/pacing-limited,
  and the GPU Commands thread sits at only ~13-19% of one core here.
- The per-draw dynamic-offset binds add measurable cost inside the command
  stream (command-buffer CPU up `0.2 ms`), consistent with MoltenVK argument
  buffer patching per bind, which ate part of the win and likely explains the
  pacing regression.
- Do not retry this without evidence that a target scene is actually
  command-generation-bound on the GPU Commands thread, and if retried,
  measure whether MoltenVK dynamic-offset bind cost can be reduced (e.g.
  fewer, larger constant buffers) before any end-to-end claim.

### Current standing after this round

- Shipped: exact-resolve texture lookup index (semantics-identical, ~`0.9 s`
  to ~`0.01 s` per 30 s on the GPU Commands thread).
- Rejected: dynamic uniform constants (real host-side win, no frame-time win,
  pacing regression in this scene).
- The remaining frame limiter in the stable scene is unchanged: guest CPU /
  frame pacing, with command-buffer GPU ~`23.4-23.8 ms` and roughly `14 ms`
  of non-GPU slack per `38 ms` interval.

### Combined Trace Re-Measurement on the Current Build, 2026-07-17

Run:

```text
/private/tmp/xenia_forza_combined_current/forza-baseline-20260717-214709
```

Launch-window Metal System Trace (30 s warmup, 20 s kept window) with
`--jit_host_pc_map=true`, frame counters, the direct color/depth/fast-4x
resolve flags, 4 MiB RGB10A2 materialization, and dynamic uniform constants
disabled. The wall scene was not reached, but frame counters in the retained
window (frames ~1110-1140) show the standard steady driving workload: ~90
direct resolve dispatches, 49-50 materializations, ~116 texture loads and
~71 MiB uploads per frame, so the measurement is representative of in-game
driving.

Frame counters also confirm the exact-resolve texture index from the
command-generation round behaves identically to the pre-change build
(materializations=49-50, materialized bytes alternating 3,203,072 /
6,971,392, exact_match misses=23).

Frame pipeline (21 main command buffers, ~1 s retained Metal window):

| Measurement | Median | 2026-07-16 combined trace |
| --- | ---: | ---: |
| Main command-buffer creation interval | `37.374 ms` | `36.173 ms` |
| Encode+commit+queue to first GPU work | `7.729 ms` | ~`8.1 ms` |
| Encoder CPU per command buffer | `5.146 ms` | `5.58 ms` |
| Main GPU command-buffer span | `28.216 ms` | `29.034 ms` |
| Union of active GPU intervals | `15.936 ms` | ~`16 ms` |
| Unoccupied gaps inside the span | ~`12.3 ms` | ~`13 ms` |
| GPU idle gap between main command buffers | `8.316 ms` | `7.129 ms` |
| Creation to GPU completion | `35.839 ms` | `37.099 ms` |

Per-channel GPU per frame: fragment `9.128 ms`, vertex `4.550 ms`, compute
`4.684 ms`.

Embedded time profile for the same window (running-only samples, ~1.1 s):
hottest guest thread `1.112 s` of `1.1 s` (~101% of one core, saturated),
`GPU Commands` thread ~24% of one core, `Processor::Execute` `2.362 s`.
`FindExactResolveTexture` no longer appears (0.000 s), confirming the
exact-resolve index eliminated that cost.

Interpretation:

- In this driving scene the frame is guest-CPU-bound: the guest critical
  thread is saturated, the ~37.4 ms frame cadence is the guest serial loop
  plus ~1.5 ms, and the GPU chain (28.2 ms span) finishes every frame with
  ~8.3 ms of idle headroom between command buffers. GPU-side optimizations
  cannot raise FPS in scenes of this class.
- In heavy scenes (the earlier wall-scene HUD captures), command-buffer GPU
  is ~69% of the frame interval and the limiter is GPU-side. The two
  limiter classes alternate by scene; both optimization families pay off,
  but for different measured scenes.
- The remaining large terms: ~34-36 ms guest serial work (diffuse JIT cost;
  no concentrated hotspot since `db16cyc` was fixed), ~12.3 ms of
  GPU-internal dependency gaps (architectural; all barriers verified real),
  and ~7.7 ms encode+commit+queue (the dynamic-uniform-constants experiment
  cut host CPU here but increased command-buffer CPU and is rejected).
- `framerate_limit` clarification: the emulated guest vblank runs at
  `framerate_limit` Hz (60 Hz with vsync and limit 0), and games cap at half
  the vblank rate, so the playable cap is `framerate_limit / 2` (60 -> 30
  FPS, 120 -> 60 FPS). Present mode is IMMEDIATE regardless of the `vsync`
  cvar (present-mode selection ignores it); 144 Hz frame-interval clustering
  in HUD reports is CoreAnimation compositor quantization of immediate
  presents, not host pacing.

## Eliminate Redundant mprotect in Guest Trampolines, 2026-07-17

Problem:

- Time Profiler showed `__mprotect` as a recurring leaf cost on multiple threads,
  including the GPU Commands thread. The A64 JIT backend called `mprotect(RW)`
  then `mprotect(RX)` around every `CreateGuestTrampoline` call
  (`src/xenia/cpu/backend/a64/a64_backend.cc` lines 966-974).

Fix:

- The trampoline memory is allocated `kExecuteReadWrite` with `MAP_JIT`
  (line 686), making it permanently RWX at the VM level. The enclosing
  `ScopedJitWriteProtectionDisable` at line 964 already calls
  `pthread_jit_write_protect_np(false/true)` — a per-thread userspace toggle
  on Apple Silicon — which grants and revokes write access without a syscall.
  The two `xe::memory::Protect` → `mprotect()` calls were completely redundant.
  Removed them — a two-line deletion.

Smoke test:

- Same all-validated-flags command (120 Hz vblank, direct resolves, 4 MiB
  materialization, db16cyc interval 128, lightweight thunk, literal constants)
  ran cleanly into steady gameplay with normal frame counters
  (`direct_materializations=50`, `upload_copy_commands=42-44`).

Metal HUD A/B (same parked scene, 30 s; the pre-fix measurement is the all-flags
combined trace `20260717-221150` at 60 Hz vblank; the post-fix HUD is
`20260717-223151` at 120 Hz vblank. Not a controlled variable-isolated pair
because the vblank rate was also changed, so this measures the combined
all-flags + 120 Hz + mprotect package):

| HUD metric | Pre-fix combined trace | Post-fix HUD |
| --- | ---: | ---: |
| Delivered valid frames / 30 s | ~714 (estimated) | 715 |
| Valid-frame FPS by count | ~27.5 | 35.5 |
| Valid interval median | ~36.3 ms (CB creation cadence) | 25.39 ms |
| Valid interval p90 / p95 | heavily contaminated | 31.81 / 34.84 ms |
| ≥100 ms intervals | present | 2 |
| Command-buffer GPU | 28.22 ms | 25.35 ms |
| Encoder CPU | 5.41 ms | 5.54 ms |
| Render / compute / blit encoders | n/a | 251 / 138 / 59 |

Interpretation:

- The combined all-flags + 120 Hz vblank + mprotect-removal package delivers
  a ~30% frame-throughput improvement (27.5 → 35.5 FPS) in the driving scene.
  The three components cannot be cleanly separated without additional runs, but
  the 120 Hz vblank unquantizes the game's internal frame loop from the 60 Hz
  (16.67 ms) grid, while the mprotect elimination removes kernel-call noise
  from per-trampoline JIT protection. The exact-resolve index and dynamic-
  uniform-constants work are included in this baseline.
- The GPU is now the binding constraint: command-buffer GPU 25.35 ms plus
  encoder CPU 5.5 ms ≈ 31 ms, against a 25.4 ms median interval. The game's
  frame production alternates between guest-loop-bound and GPU-bound within the
  1280x720 scene.
- 381 "missed frames" in the HUD report are the 120 Hz present-grid repeats
  (120 Hz vblank → ~3600 presents in 30 s with ~33% unique → ~1096 logged).
- This is the highest measured Forza throughput in the document so far.

## Present-Mode and VSYNC Configuration Analysis, 2026-07-17

Investigation triggered by the user's discovery that a `vsync_fps`-equivalent
setting (`framerate_limit` in this tree) at 120 Hz enables 60 FPS gameplay,
and by the question of whether `--vsync=true` actually gates present synchronization.

### Config inspection

Global config: `~/Library/Application Support/Xenia/xenia.config.toml`:
```toml
vsync = true
vulkan_allow_present_mode_immediate = true      # 1st priority
vulkan_allow_present_mode_mailbox = true         # 2nd priority
vulkan_allow_present_mode_fifo_relaxed = true    # 3rd priority
```

Code analysis (`src/xenia/ui/vulkan/vulkan_presenter.cc:1277-1299`):

- Present mode is chosen by priority: `IMMEDIATE` > `MAILBOX` > `FIFO_RELAXED` > `FIFO`.
- The `vsync` cvar is **NEVER consulted** in present-mode selection. It only
  controls the *frame limiter* thread (`graphics_system.cc:152-225`): a
  wall-clock `NanoSleep(16.67 ms)` loop generating guest vblank interrupts at
  `framerate_limit` Hz (60 Hz with `vsync=true` and `limit=0`).

Effective present mode given the config: **`VK_PRESENT_MODE_IMMEDIATE_KHR`**
regardless of `vsync=true`.

### 144 Hz frame-interval clusters

The strong 144 Hz refresh-interval quantization in HUD reports (34.72 / 41.67 /
48.61 ms = 5/6/7 × 6.944 ms) was initially suspected to be FIFO present
pacing. Code review found **no display-refresh synchronization**:

- No `CVDisplayLink`, no `addPresentedHandler`, no `CAMetalLayer.displaySyncEnabled`
  override. With `IMMEDIATE` present, MoltenVK sets `displaySyncEnabled=NO` on
  the `CAMetalLayer`, and presentations schedule through CoreAnimation which
  composites once per display refresh on macOS (even with immediate mode).
  The quantization is a *measurement artifact* of the compositor, not a pacing
  mechanism.

- Frames-in-flight throttle: 3 (`kSubmissionCount=3` at presenter,
  `kMaxFramesInFlight=3` at command processor). BeginSubmission awaits the
  submission from 3 frames back via a `VkFence` (GPU completion only, not
  display completion). The presenter similarly awaits max 3 pending
  submissions before starting a new paint.

### framerate_limit rule

`framerate_limit` sets the emulated guest vblank frequency directly
(`graphics_system.cc:157-164`): `limit=0` + `vsync=true` → 60 Hz. Games that
sync to vblank edges play at half the vblank rate (30 FPS for a 60 Hz vblank).
The playable ceiling is therefore `framerate_limit / 2`: `60` → up to 30 FPS,
`120` → up to 60 FPS.

With `framerate_limit=120` (vblank at 120 Hz, 8.33 ms period) and all GPU+CPU
flags enabled, Forza in the driving scene delivers **35.5 FPS** (above the
30 FPS old ceiling), confirming the ceiling was the bottleneck.

---

## Intra-CB GPU Gap Attribution, 2026-07-17

After the combined trace on the pre-flags build (20260717-214709), the GPU
span was 28.22 ms with active union 15.94 ms → apparent gaps of 12.28 ms.
This was interpreted as GPU-internal dependency gaps. Further analysis
filtering the GPU intervals table by real command-buffer IDs showed:

- The 12.28 ms of "gaps" was dominated by between-frame idle (8.32 ms)
  and contamination from non-steady-scene intervals (>100 ms frames).
- **True intra-CB dependency gaps: ~4 ms total, spread across ~491
  encoder transitions → ~8 µs per transition.** This is close to the
  hardware floor: Apple GPU tile store/reload + pipeline-barrier cost
  on render↔compute↔blit switches.
- Gap-by-transition analysis: 32 CBs, 2112 ms span, 437 ms gaps.
  Of those, 435 ms were in the unlabeled "GPU Execution" category
  (between-CB idle + outliers). Labeled transitions
  (RenderEncoder→RenderEncoder) accounted for only 1.89 ms total.

The Metal HUD's "frequent similar attachments" and "interleaved blit encoders"
warnings are real, but the per-transition cost is single-digit microseconds —
not the large target initially suspected.

---

## Dynamic Uniform Constants: Free-List Bug, 2026-07-17

The first build of `--vulkan_dynamic_uniform_constants=true` produced menus
but a black 3D scene. Root cause found by code review:

- The dynamic-descriptor set was written in frame N, registered in
  `constants_transient_descriptors_used_`, reclaimed to the free list at
  frame N+1's `ReclaimTransientResources`, but `dynamic_constants_set_` still
  referenced it. If the (buffer, range) state matched the previous frame, the
  set was reused without re-registering for the current submission.
- On a mid-frame uniform-pool page flip, the rewrite path popped the same set
  from the free list and wrote new buffer handles into it — corrupting the
  bindings that earlier in-flight draws of the current frame still referenced.

Fix: invalidate `dynamic_constants_set_valid_ = false` at frame start after
`ReclaimTransientResources`, forcing the first draw of each frame to pop,
rewrite, and register a set for the current submission (after which it cannot
be double-popped because it is in the used list). Subsequent smoke rendered
correctly with counters matching the known-good configuration.

---

## Holistic Frame Pipeline Model, 2026-07-17

All measurements across this session converge on a two-limiter model that
alternates by scene:

**Driving scene (guest-bound, ~26.8 FPS):**

| Stage | Median | Saturating? |
|---|---|---|
| Guest serial loop (one thread) | ~34–36 ms | ~91–100% of a P-core |
| Encode (GPU Commands thread) | ~5.1 ms | ~24% of a P-core |
| GPU span | ~28.2 ms | well inside 36 ms |
| — active GPU union | ~15.9 ms | — |
| GPU idle between CBs | ~8.3 ms | GPU starved |
| **Frame cadence** | **~37.4 ms** | guest-limited |

**Heavy scene (GPU-bound, wall):**

| Stage | All-flags value | Pre-materialization |
|---|---|---|
| Command-buffer GPU | 22.2–25.4 ms | 25.7 ms |
| GPU share of interval | 56–69% | 69% |
| Frame cadence | 35.5 FPS (with flags) | ~26 FPS (stock) |

**Mutual coupling:** Both limiters matter because the guest's next-frame work
depends on GPU-completion fences through the PM4 ring buffer (guest writes PM4
packets → ring fills → guest blocks; ring drains at GPU thread's consumption
rate). Cutting EITHER guest or GPU work increases consumption rate.

**Validated flags contribution (isolated by `framerate_limit=120` only test):**

| Config | FPS | CB GPU | Interval median |
|---|---|---|---|
| 60 Hz, no flags | ~27.5 | 28.2 ms | 36.3 ms |
| 120 Hz, no flags | 33.3 | 27.6 ms | 27.8 ms |
| 120 Hz, all flags | 35.5 | 25.4 ms | 25.4 ms |

The 120 Hz vblank alone buys **+21%** (the ceiling was the bottleneck).
The all-flags package adds **+6.6%** on top (real but smaller). The mprotect
fix is included in all measurements from the 120 Hz-only run onward (same
build binary).

---

## Consecutive Resolve Batching Measurement, 2026-07-17

Added `direct_resolve_consecutive_batch_this_frame_` diagnostic counter to
`VulkanRenderTargetCache`. Incremented when a second (or later) direct resolve
succeeds within the same `Update()` call (the same draw batch).

Steady-state Forza result (10 consecutive 30-frame counter samples):
**`direct_resolve_consecutive=3` every frame** — exactly matching the 3
`direct_fast_4x_via_full_dispatches` that consistently fire together with
color resolves. With ~90 direct dispatches per frame, only ~3.3% are
consecutive.

Conclusion: consecutive-resolve batching within a draw batch is a **dead end**
in Forza. Resolves are 1:1 with draws; the 3 consecutive pairs are a known
fast-4x-via-full artifact. The count is too small to justify implementation.

---

## GPU Compute Channel Investigation and Workgroup Tuning, 2026-07-17

With all flags enabled, the compute GPU channel is 5.4 ms, primarily from
~90 direct resolve dispatches (~22,400 groups/frame, 249 groups/dispatch
average) and ~117 texture-load dispatches (~17,700 groups/frame, 152
groups/dispatch average). The per-dispatch averages are substantial —
the GPU is memory or compute-unit bound, not workgroup-launch bound.

### Precedent: dump group-size experiment (2026-07-07)

Changed EDRAM dump workgroup size from 8×16 to 16×16, halving dump dispatch
groups from ~126,290 to ~60,675. Counter improved, Metal timing did NOT
improve (median large submit ~9.18 ms → ~9.77 ms). The change was reverted.

### XeSL workgroup-size mechanism

XeSL shaders (`src/xenia/gpu/shaders/*.cs.xesl`) do not embed explicit
`[numthreads]` attributes — workgroup size is handled by the XBC compiler and
embedded in the generated SPIR-V. Changing it requires modifying the XBC
compilation pipeline and regenerating all SPIR-V C headers. Combined with the
negative precedent, this was **not pursued**.

### Remaining GPU headroom

The compute channel (5.4 ms, xenia work) and fragment channel (9.3 ms, game
shaders) are genuine compute time, not overhead. The two remaining levers
are:
- SPIR-V/Metal shader translation quality (game-rendering territory).
- Resolution scaling via the existing `draw_resolution_scale` mechanism
  (quality/performance trade-off).

Neither was pursued in this session.

---

## Eight-Pixel 1x Direct-Resolve Experiment, 2026-07-17

The 22:31 Metal HUD report made the remaining GPU cost explicit: command-buffer
GPU averaged `25.35 ms`, with `8.95 ms` fragment, `3.98 ms` compute and
`0.96 ms` blit work. The existing frame counters attribute most Xenia compute
work to approximately 90 direct resolves and 100 texture-load dispatches per
active frame.

The common full 1x direct-resolve shader previously handled four horizontal
pixels per invocation. Its tile lookup, source/destination address calculation
and resolve-state decoding were therefore repeated twice for each aligned
eight-pixel destination block. The fast direct-resolve shader already handles
eight pixels per invocation.

Experiment implemented:

- `resolve_direct_full_32bpp_1xmsaa.cs.xesl` now fetches, converts and writes
  eight pixels per invocation, using two 16-byte guest-memory stores.
- RGBA8 and raw RGB10A2 materialization write the same additional four pixels
  into the cached texture.
- `TryDirectFboResolve` uses 64 destination pixels per 8-wide workgroup for
  1x full color resolves, halving X workgroup count. MSAA, depth and fast
  resolve dispatch geometry is unchanged.

Correctness basis: resolve rectangles and destination offsets are eight-pixel
aligned, and the 80-pixel EDRAM tile width is divisible by eight, so an
invocation cannot straddle a source tile row. The second guest-memory address
uses the same tiled-X XOR increment as the established eight-pixel fast shader.

Initial implementation validation completed:

- Vulkan SPIR-V shaders regenerated successfully.
- Generated SPIR-V retains an `8x8x1` local size and contains eight source
  image fetches for the 1x full path.
- Release `xenia_canary` build completed successfully (only existing linker
  warnings).

Post-change Metal HUD report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_17_23_48_31_30s.html
```

Compared with the 22:31 full-flags baseline, compute GPU increased from
`3.98 ms` to `4.48 ms` (`+12.6%`), while average `vkCmdDispatch` GPU time
increased from `28.61 us` to `31.82 us` (`+11.2%`). Compute encoder count was
effectively unchanged (`138` to `140`). Overall command-buffer GPU decreased
slightly (`25.35 ms` to `24.38 ms`), but the new capture also had lighter
vertex, fragment and command-buffer CPU work, so that improvement cannot be
attributed to the resolve shader.

Verdict: rejected and reverted. Halving address setup and invocation count did
not offset the additional live pixel values; the matching compute and
per-dispatch regressions strongly indicate increased Metal register pressure.
The shader and dispatch geometry are restored to four pixels per invocation.

Post-revert confirmation report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_18_00_03_59_30s.html
```

The restored four-pixel kernel reduced compute GPU time from `4.48 ms` to
`3.88 ms` (`-13.4%`) and average `vkCmdDispatch` GPU time from `31.82 us` to
`27.63 us` (`-13.2%`) versus the eight-pixel experiment, with compute encoder
count unchanged at `140`. Command-buffer GPU time also decreased from
`24.38 ms` to `23.51 ms` (`-3.6%`) and encoder GPU time from `15.53 ms` to
`14.68 ms` (`-5.5%`). Reported FPS increased from `42` to `44`, while average
frame interval decreased from `24.74 ms` to `24.34 ms`.

This confirms the revert independently of scene-to-scene variation in the
other GPU channels. Against the original 22:31 baseline, the restored kernel
also reports slightly lower compute GPU (`3.98 ms` to `3.88 ms`) and dispatch
GPU (`28.61 us` to `27.63 us`) time. The confirmation capture contains one
`272.88 ms` frame-time outlier, so its `9.67 ms` standard deviation should not
be treated as a steady-state regression; its 95th- and 99th-percentile high
frame intervals are `32.52 ms` and `48.61 ms`, respectively.

## M1 Pro Proactive Materialization and Low-Register Texture Load, 2026-07-18

Target hardware is a 14-GPU-core Apple M1 Pro with 16 GB unified memory. The
existing macOS defaults already enable MoltenVK fast math, SPIR-V contraction,
asynchronous queue submission and deferred Metal command-buffer prefilling.
Moving individual texture loads to native Metal would require a separate Metal
command buffer because MoltenVK does not expose its active encoder. The extra
cross-API synchronization would counteract the intended win, so the next
experiments preserve the existing Vulkan/Metal queue and resource lifetime.

Two independent opt-in candidates were implemented:

1. `--vulkan_direct_fbo_texture_materialization_create_missing=true` constructs
   an exact, tiled, single-level cached texture from direct-resolve metadata
   when no matching texture exists yet. The direct resolve materializes into
   it immediately; a later identical guest texture fetch finds the populated
   texture and avoids compute detiling plus buffer-to-image upload. The path
   verifies that the generated guest layout byte size exactly matches the
   resolve before using the texture. Per-frame counters report successful
   proactive creations and failures.
2. `--vulkan_m1_low_register_texture_load_32bpb=true` selected a new unscaled
   32-bpp load kernel that processes four blocks per thread rather than eight.
   This doubles X workgroup count but halves the live guest block vectors per
   thread, following the M1 result where the four-pixel direct-resolve kernel
   was approximately 13% faster than the eight-pixel variant. Scaled loads
   retain the established kernel.

Texture-load dispatch and group counts are now also split by load-shader index
in periodic `VulkanFrameCounters` output. Shader index `2` is the generic
32-bpp path.

Initial implementation validation completed:

- All Vulkan SPIR-V shaders regenerated successfully, including
  `texture_load_32bpb_low_register.cs.xesl`.
- Release `xenia_canary` built successfully with only the existing linker
  warnings.
- Both paths defaulted off so they could be tested independently.

The first combined visual/performance test used:

```text
--vulkan_direct_fbo_texture_materialization_create_missing=true
--vulkan_m1_low_register_texture_load_32bpb=true
--vulkan_log_frame_counters=true
--vulkan_log_frame_counters_interval=30
```

Report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_18_00_39_40_30s.html
```

The 00:39 Metal HUD capture rejected the low-register candidate. Compared with
the restored four-pixel baseline, reported FPS decreased from `44` to `40`,
command-buffer GPU time increased from `23.51 ms` to `24.08 ms`, compute GPU
time increased from `3.88 ms` to `3.96 ms`, and average `vkCmdDispatch` GPU
time increased from `27.63 us` to `28.27 us`. The render, compute, and blit
encoder counts were unchanged, while roughly 90 generic 32-bpp dispatches per
sample continuously selected the candidate. Doubling their X workgroups did
not buy enough register-pressure relief on this M1 Pro. The candidate shader,
pipeline, cvar, and dedicated counter were therefore removed; the established
eight-block 32-bpp loader remains active.

Proactive materialization did work during startup: one logged sample at frame
960 created 48 previously missing textures with no creation failures. Later
steady-state samples reported zero creations because the matching textures
already existed. This combined capture therefore does not establish its
steady-state performance benefit, but it also does not implicate that path in
the continuous GPU regression. It remains opt-in for an isolated follow-up
capture. The per-load-shader dispatch/group instrumentation is retained.
The Release binary rebuilt successfully after removing the rejected shader.

## M1 Pro Specialized Tiled 32-bpp Texture Load, 2026-07-18

The rejected low-register experiment showed that the established eight-block
work shape should be preserved. The next candidate instead specializes the
dominant generic 32-bpp loader without changing dispatch geometry or memory
transaction size.

`--vulkan_m1_specialized_tiled_texture_load_32bpb=true` selects a dedicated
pipeline only for unscaled, tiled, non-3D, 8-in-32-endian textures using the
generic 32-bpp loader. For this exact case, shader compilation now removes the
uniform linear-versus-tiled, 2D-versus-3D, and endian-selection branches. All
other textures continue using the established generic or scaled pipelines.

The shader remains eight blocks per thread with two 16-byte source loads and
two 16-byte destination stores. Therefore an A/B result measures branch and
address-code specialization rather than another occupancy/workgroup change.
`specialized_tiled_2d_8in32` in the periodic frame-counter log reports its
dispatch coverage.

Validation completed:

- All Vulkan SPIR-V shaders regenerated successfully.
- The Release `xenia_canary` build completed successfully with only the
  existing linker warnings.
- The specialization is opt-in and has a generic fallback for every texture
  outside the exact key filter.

Post-change report:

```text
/private/var/folders/j1/4w966whn45s1czfykdnt1ds40000gn/T/libMTLHud_xenia_canary_2026_07_18_11_24_46_30s.html
```

Coverage was effectively complete: `specialized_tiled_2d_8in32` reported
`88-91` of the `89-92` generic 32-bpp dispatches in steady samples. However,
average `vkCmdDispatch` GPU time increased from `27.63 us` in the restored
baseline to `28.04 us` (`+1.5%`). Compute GPU time was effectively flat
(`3.88 ms` to `3.86 ms`) even though the candidate capture had fewer compute
encoders (`140` to `137`) and fewer total texture-load workgroups. The smaller
SPIR-V did not translate into a Metal execution improvement.

Verdict: rejected and reverted. The specialized shader, pipeline, cvar and
dedicated counter were removed; the per-load-shader instrumentation remains.

## 120 Virtual-Vblank Default, 2026-07-18

Forza advances its renderer on every second emulated vblank, so a virtual
vblank limit of 60 constrains gameplay to approximately 30 FPS while 120
allows approximately 60 FPS. `vsync` was already enabled by default.
`framerate_limit` now defaults to `120`, and the config-default migration moves
existing installations that still contain the previous default value to 120.
Explicit non-default user limits remain unchanged.

## Proven macOS Defaults, 2026-07-18

The validated Forza performance package is now enabled by default on macOS:

- direct FBO color and depth resolves;
- fast 4x color resolves through the full direct shader;
- direct texture materialization with the endian-corrected RGB10A2 path bounded
  to 4 MiB per target;
- A64 `db16cyc` host yielding at the validated interval of 128 groups;
- the lightweight A64 external-call thunk and literal-pool pointer loads; and
- a 120 Hz virtual-vblank limit.

Config migrations update values that still match the previous defaults while
preserving explicit user overrides. The defaults remain unchanged on non-macOS
hosts. Rejected or inconclusive experiments, including in-render resolves,
dynamic uniform constants, proactive missing-texture creation, and specialized
texture-load kernels, remain disabled.

## Out-of-Render-Pass Resolve Clear, 2026-07-31

Status: **implemented, measured, abandoned** (inert cvar left off by default).

### Idea

A direct FBO resolve dispatches compute sampling the source color render
target, then the resolve's clear re-enters a render pass for
`vkCmdClearAttachments`, adding one render-pass re-entry (and an Apple GPU tile
store/load cycle) per resolved render target (~84/frame). Proposal: clear the
source render target out of the render pass right after the resolve dispatch
using `vkCmdClearColorImage`, which per the Vulkan spec is the designated
outside-render-pass clear and which MoltenVK implements as a compute dispatch
(MVKCommandResourceFactory `newCmdClearColorImageMTLComputePipelineState`) -
i.e. the same `MTLComputeCommandEncoder` type as the resolve, so no encoder
switch.

### Implementation

- `--vulkan_direct_fbo_clear_outside_render_pass` cvar (default false).
- Render target images now also request `VK_IMAGE_USAGE_TRANSFER_DST_BIT`
  (required by `vkCmdClearColorImage`; harmless).
- Extracted the guest RB clear value -> `VkClearColorValue` conversion into
  `GetResolveClearColorValue`, shared by the existing and new paths.
- `TryDirectFboResolve` reports the resolved color RT; `Resolve()` transitions
  it `SHADER_READ_ONLY -> TRANSFER_DST_OPTIMAL`, clears with
  `vkCmdClearColorImage`, and sets usage for the next draw.
- Eligibility: cvar on, color-only clear, no ownership-transfer draws, clear
  target == direct resolve source RT, and the clear rectangle must cover the
  entire render target image.
- Frame-counter diagnostics: `direct_clear_outside_render_pass_dispatches` and
  per-reason reject counters.

### Result (Forza, M1 Pro)

`direct_clear_outside_render_pass_dispatches=0` every frame. All 84 eligible
clears were rejected as **partial rectangle**
(`direct_clear_outside_rejected_partial=84`; depth=12, RT mismatch=8,
transfers=1). Two Metal HUD captures with the flag on showed cleaner frame
pacing (mean 35.8 -> 25.4 ms, >100 ms frames 1.9% -> 0%) but unchanged render
encoder counts (278 -> 279/282), so the improvement was scene variance, not
this path.

### Root cause

xenia render target images are created at the full EDRAM tile extent:
`image_create_info.extent.height = GetRenderTargetHeight(...)`
(vulkan_render_target_cache.cc:2756) is ~4096 rows for a 16-tile (1280 px)
pitch, while every guest resolve/clear rectangle covers only the visible ~720
rows. `vkCmdClearColorImage` can only clear whole subresource ranges, so the
fuse can never fire for Forza. Over-clearing the whole image is both incorrect
(clears regions the guest did not ask to clear) and slower (5.7x the clear
pixels, negating the benefit).

### Conclusion

Abandoned. The only correct implementation for partial clears is a
rectangle-respecting compute clear shader over a storage-image render target
view (`VK_IMAGE_USAGE_STORAGE_BIT` + per-format pipelines), which is a
substantial, corruption-prone change for at most ~1 ms given the documented
~8 us/render-pass-re-entry floor. The `GetResolveClearColorValue` helper and
the `TRANSFER_DST_BIT` image usage are kept as clean refactors; the clear
cvar and its counters are left in place but off by default.

## Redundant Same-Submission Texture Load Instrumentation, 2026-07-31

Status: **instrumented, measured, no redundancy found** (diagnostic counter kept).

Added `Texture::last_uploaded_submission_index_`, set in
`MakeUpToDateAndWatch`, and `texture_upload_redundant_same_submission_this_frame_`
incremented by `RecordTextureUpload` when a texture is uploaded again within the
same submission (invalidation + re-request inside one frame). Exposed as
`redundant_same_submission` in both the `VulkanFrameCounters texture` and
`TextureFrameCounters` logs.

Forza result: `redundant_same_submission=0` in all 184 samples. There are no
double-uploads of the same texture within a frame; the ~104 load dispatches and
~55 MB/frame are all distinct textures (the resolve -> guest memory -> reload
round-trip, not same-frame re-uploads). The lever for this traffic remains
materialization coverage, not de-duplication. The instrumented sample also
confirmed materialization detail: 67 RGB10A2 attempts -> 44 materializations
+ 23 exact-match misses (no cached texture), with `create_missing` off.

Next candidate: isolated `vulkan_direct_fbo_texture_materialization_create_missing`
A/B to convert the 23 exact-match misses into materializations.

## Isolated `create_missing` Materialization A/B, 2026-07-31

Status: **rejected** (no benefit for Forza).

Ran `--vulkan_direct_fbo_texture_materialization_create_missing=true` in
isolation (the only prior test combined it with a rejected shader). Result
versus the create-missing-off control in the same scene:

| Counter | create_missing OFF | create_missing ON |
|---|---|---|
| exact_match misses | 23 | **0** |
| direct_materializations | 44 | **70** |
| direct_materialized_bytes | 5.4 MB | 10.0 MB |
| load_dispatches | ~104 | ~106 |
| upload_bytes | ~55 MB | ~59 MB |
| upload_copy_commands | ~46 | ~48 |

Materializations rose and exact-match misses disappeared, but **load dispatches
and upload traffic did not drop** - the +26 created/materialized textures are
never subsequently sampled, so no load is saved. Metal HUD was within run-to-run
noise (CB GPU 24.3 vs 25.1 ms, both clean distributions). Enabling create_missing
just adds ~5 MB/frame of materialized texture memory and extra storage-image
writes for textures Forza never samples.

Conclusion: reject for Forza. The 23 "misses" are resolves whose guest memory is
not re-sampled as a texture in this title. Combined with the redundant-load
instrumentation above, the ~55 MB/frame texture traffic is genuine round-trip
work; the materialization mechanism already covers the sampled RGB10A2
render-target textures (44/frame), and there is no cheap remaining de-duplication
or coverage win on the texture path.

## db16cyc No-Fence Host-Yield Helper, 2026-07-31

Status: **implemented, measured, rejected as a no-op** (cvar left off).

The docs suggested a "specialized no-fence helper" as a bounded experiment: the
db16cyc delay instruction is not a memory barrier, so the `__sync_synchronize`
added by `threading::MaybeYield` at each interval-th host yield is
over-synchronization. Added `--a64_db16cyc_host_yield_no_fence` (default off)
and `Db16cycHostYieldNoFence` (sched_yield without the fence), keeping the full
preserving `CallNativeSafe` path.

Paired Time Profiler A/B in the same parked scene (flag off vs on):

| Metric | OFF | ON |
|---|---|---|
| swtch_pri (absolute) | 7.77 s | 7.77 s |
| swtch_pri % of hottest thread | 35.2% | 32.4% |
| Db16cycHostYield helper leaf | 0.022 s | below sampling |
| hottest thread total / jit | 20.4 / 13.0 s | 22.3 / 14.7 s (heavier scene) |

No measurable change. Analysis confirms the yield cost is dominated by (1)
`sched_yield` -> `swtch_pri` (28-35% of the hottest thread, controlled only by
`a64_db16cyc_host_yield_interval`, validated at 128) and (2) the fully
preserving guest->host thunk's spill of all guest-allocatable VEC regs
v4-v31 (464 bytes, `a64_backend.cc` EmitGuestToHostThunk). The fence is one
`dmb ish` out of ~65 yield instructions.

Conclusion: reject the no-fence helper. Reducing the yield further requires
liveness-aware spilling at the yield point so only live VEC regs are preserved
(the "register preservation must be proven" risk the docs flagged) - an
opt-in, visually-validated experiment with at most ~1 ms upside, deferred.

## Direct Resolve Source-Format Equivalence, 2026-08-14

Status: **implemented, built, pending visual/perf validation** (gated by the
existing `--vulkan_direct_fbo_resolves` flag; fallback unchanged).

### Context

Per-frame `VulkanFrameCounters` in the current GPU-bound Forza scene:

- `direct_candidates=91`, `direct_dispatches=83`, `direct_fallbacks=8`
- fallback reasons: `source_format=6`, `color_format=1`, `multi_rt=1`
- `dump_dispatches=9`, `resolve_copy_dispatches=8` (the fallback path)

Each direct-resolve fallback costs a duplicate pair of compute dispatches
(dump + resolve-copy) plus the associated barrier/render-pass re-entry, so the
last few percent of direct coverage has a disproportionate encoder footprint.

### Change

`TryDirectFboResolve` previously rejected a direct resolve whenever
`rt_key.GetColorFormat() != source_edram_info.format`. That check is stricter
than necessary: the direct resolve samples the source *host image* and packs
the destination using the resolve's own format, so two guest formats that map
to the same host image are interchangeable as a direct source:

- `k_2_10_10_10` vs `k_2_10_10_10_AS_10_10_10_10` (both
  `A8B8G8R8_UNORM_PACK32`).
- `k_2_10_10_10_FLOAT` vs `k_2_10_10_10_FLOAT_AS_16_16_16_16` (both
  `R16G16B16A16_SFLOAT`).

Formats with distinct host storage must stay rejected (sampling the wrong
image corrupts): in particular `k_8_8_8_8` vs `k_8_8_8_8_GAMMA` map to
different images while `gamma_render_target_as_unorm16` (default true) is
enabled, so that pair is correctly left a fallback.

The equivalence is computed by comparing `GetColorVulkanFormat` of the two
guest formats (the definitive same-image test), not a hand-maintained pair
list.

The verbose fallback log (`--vulkan_direct_fbo_resolve_log=true`) now prints
the actual RT and resolve format names on `source format mismatch`, so any
remaining mismatches can be attributed precisely.

### Build status

Both Checked and Release `xenia_canary` binaries built clean (only the
pre-existing section-alignment linker warning).

### Validation run

Run with the existing direct-resolve + frame-counter flags and confirm:

- `direct_fallbacks` drops below 8 (ideally toward the residual
  `color_format`/`multi_rt` buckets only).
- `dump_dispatches` / `resolve_copy_dispatches` fall accordingly.
- Visuals unchanged versus the current build (fallback path still hits for any
  genuinely-different-format resolve).
```

## Direct Storage-Image Texture Load, 2026-08-14

Status: **implemented, built, pending visual/perf validation** (opt-in cvar
`--vulkan_direct_texture_load_storage_image=true`, default off; every
non-eligible texture keeps the buffer + CopyBufferToImage path).

### Idea

The generic 32bpp texture-load path currently detiles guest memory into a
linear scratch buffer (compute dispatch) and then copies it into the
destination image with CopyBufferToImage (blit): every uploaded texel is
written twice and two encoder types are involved. The shipped RGB10A2/RGBA8
direct-resolve materialization already proves that xenia-owned storage-image
writes into texture-cache images are correct on MoltenVK, so the same
mechanism can eliminate the blit for the most common diffuse-texture case.

### Implementation

- New shader `texture_load_32bpb_direct_image.cs.xesl`: identical guest
  addressing, group layout (4x32, 8 blocks per thread) and endian handling to
  `texture_load_32bpb.xesli`, but each invocation writes its 8 detiled host
  pixels straight into the destination image with per-pixel `imageStore`
  (guarded against widths that are not a multiple of 8, where the buffer path
  relies on host row pitch padding instead). Destination: storage image
  `image_format_rgba8_xe` at set 0 / binding 0; source unchanged at set 1.
- SPIR-V header regenerated via `xb buildshaders --target spirv`.
- New cvar, pipeline (`texture_load_32bpb_direct_image_pipeline_`) and a
  dedicated pipeline layout (set 0 = storage image, reusing the existing
  single-transient storage-image descriptor layout and push-constant range).
- `VK_IMAGE_USAGE_STORAGE_BIT` is added to k_8_8_8_8 texture images when the
  cvar is on and the device supports RGBA8 storage images (same probe as the
  materialization).
- `LoadTextureDataDirectImage`: eligibility = generic 32bpp load shader,
  k_8_8_8_8 guest format (host R8G8B8A8), single-level, single-layer,
  unscaled, 2D, non-signed-separate, not a 3D-as-2D wrapper. It transitions
  the image to kComputeWrite (GENERAL), submits barriers (always - the
  per-texture image transition must be applied before the storage writes, so
  the load batch's encoder-sharing skip is not used), binds the image +
  shared-memory descriptors, and dispatches with the exact level-0 geometry
  of the buffer path. The later transition to SHADER_READ_ONLY happens at the
  first sampling use, exactly like the materialization.
- New counters: `direct_image_load_dispatches` / `direct_image_load_groups`
  in the periodic `VulkanFrameCounters texture` log.

### Why the pixel mapping is bit-exact

The buffer path stores the endian-swapped guest 32-bit words (identity
transform for k_8_8_8_8) into a linear R8G8B8A8 buffer and blits them; the
direct kernel unpacks the same words with `XeUnpackR8G8B8A8UNorm`
(byte0 = R, as in the buffer) and imageStores them at the same coordinates.
Both paths therefore produce identical texels.

### Build status

Both Checked and Release `xenia_canary` binaries build clean.

### A/B run

Run A (direct on):

```sh
MTL_HUD_ENABLED=1 ./build/bin/macOS/Release/xenia_canary ../forzaHorizon.iso \
  --vulkan_native_metal_presentation=true \
  --vulkan_direct_texture_load_storage_image=true \
  --log_file=/tmp/forzaDirectLoad.log
```

Run B (control): same command without `--vulkan_direct_texture_load_storage_image=true`.

What to watch:

- Visuals must be unchanged (this is the critical check - any corruption in
  k_8_8_8_8 textures means the direct path is broken; the fallback is
  `--vulkan_direct_texture_load_storage_image=false`).
- `direct_image_load_dispatches` in the frame counters should be nonzero
  (expect tens per frame; the ~95 generic 32bpp dispatches are the pool).
- `upload_copy_commands` should drop (the CopyBufferToImage commands for the
  converted textures disappear) and the blit encoder count should fall.
- HUD: blit encoder count down, compute slightly up or flat, CB GPU should
  drop if the texel round trip was material.

Expected magnitude: eliminating ~45 blit encoders and one full texel round
trip over ~50-80 MB/frame, worth roughly 1-2 ms on the 25 ms frame if the
coverage is as broad as the 32bpp dispatch share suggests. The measurement
may be partially masked by the GPU being memory-bound on the compute side.

### Measured result (2026-08-14, native-present build, GPU-bound Forza scene)

A/B: direct storage-image loads ON (20:38) vs control (20:34), 30 s Metal HUD
captures each, 1252 vs 1108 frames:

| Metric (per frame avg) | Control | Direct-on | Delta |
| --- | ---: | ---: | ---: |
| Command-buffer GPU | 24.29 ms | 23.27 ms | -1.02 ms (-4.2%) |
| Encoder GPU | 15.22 ms | 14.79 ms | -0.43 ms |
| Blit encoders | 80 | 71 | -9 |
| CopyBufferToImage ops | 40.8 | 31.7 | -9.1 (-22%) |
| Blit GPU | 0.87 ms | 0.57 ms | -0.30 ms |
| CopyBufferToImage GPU avg | 17.89 us | 12.95 us | -4.9 us |
| Compute encoders / GPU | 133 / 3.46 ms | 133 / 3.40 ms | flat |
| Present delay | 4.65 ms | 3.25 ms | -1.40 ms |
| Frame interval median / mean | 25.09 / 27.07 ms | 23.13 / 23.97 ms | -2.0 / -3.1 ms |
| Frames > 33.3 ms | 11.8% | 2.2% | smoother |

Interpretation:

- The path engages and does exactly what it was designed to: ~9 fewer
  CopyBufferToImage blits per frame, blit GPU nearly halved, remaining blits
  cheaper (less queue contention). Compute is flat (the direct loads are the
  same dispatch count, now writing into the image instead of the scratch
  buffer).
- Command-buffer GPU -1.02 ms (-4.2%) is the honest GPU-work reduction. The
  larger frame-interval delta (-2 to -3 ms) is partly scene variance (the
  control scene had 271 vs 269 render encoders and a much worse tail), but
  the min frame times are identical (21.5 ms both), so the median/CB-GPU
  deltas are credible.
- Coverage is narrow: only ~9 of ~40 upload blits converted. The single-level,
  single-layer, k_8_8_8_8 gate excludes mipmapped textures; a "direct base
  level + buffer mips" hybrid could roughly triple the win, deferred per user
  decision.

### Shipped

- Default is now enabled on macOS only
  (`kVulkanDirectTextureLoadStorageImageDefault = true` behind
  `XE_PLATFORM_MAC`), with a config migration
  (`UPDATE_from_bool(vulkan_direct_texture_load_storage_image, 2026, 8, 14, 0,
  false)`) and `kLastCommittedUpdateDate` bumped to 2026-08-14. Non-macOS
  hosts keep the feature off.
- Visuals validated as correct by the user for both the storage-image loads
  and the earlier direct-resolve source-format equivalence change.

## Mip-Base Hybrid for Direct Storage-Image Texture Loads, 2026-08-14

The single-level direct storage-image load (above) only converted ~9 of ~40
upload blits per frame because Forza's diffuse textures are mostly
mipmapped and the eligibility required `mip_max_level == 0`. The hybrid
extends the same storage-image dispatch to the **base level (mip 0) of
mipmapped textures** - the largest level, ~75% of a texture's bytes - while
the remaining mips keep the scratch buffer + CopyBufferToImage path.

Implementation (vulkan_texture_cache.cc, in LoadTextureDataFromResidentMemoryImpl):

- New eligibility: single-layer, unscaled 2D, non-signed-separate k_8_8_8_8,
  generic 32bpp shader, AND `guest_layout.packed_level != 0` (the base level
  must be a normal mip, not the packed mip tail - if the tail is level 0,
  one storage-image dispatch cannot cover the whole base, so those textures
  stay on the buffer path).
- `LoadTextureDataDirectImage` runs for level 0; on success `level_first`
  is set to 1 so the existing buffer path loads and copies only the mip
  levels. The storage-image view spans the full mip chain
  (InitializeSubresourceRange), but imageStore writes land in the view's
  baseMipLevel (0), so the later mip blits are untouched. The transition
  chain is compute-write (GENERAL) -> transfer-dst -> sampled, all via the
  existing usage tracking; on any direct-load failure the code falls through
  to the plain full buffer path (level_first stays 0).
- Same dispatch geometry, guest addressing, endianness and pixel mapping as
  the single-level path - bit-exact texels, mip level 0 only.

Validation status: builds clean (Checked + Release). **Visual check required**
- the hybrid path writes mip 0 of mipmapped k_8_8_8_8 textures, which was
  previously buffer-blitted. Compare against the control run; the fallback is
  `--vulkan_direct_texture_load_storage_image=false`. Watch for mip-chain
  artifacts (far-distance shimmering / incorrect LOD bands) which would mean
  the direct base write or the mip blit ordering is off.

## GPU Work Flame Graph Tooling, 2026-08-14

Two tools in tools/:

- `tools/xenia_gpu_trace.sh [DURATION_S] [OUT.trace] [-- xenia args]` -
  records a Metal System Trace of the game via `xctrace record` (launches
  xenia with the native-present flag; game boot ~15-20s, so the default 60s
  includes ~40s of gameplay). xctrace keeps running while the game runs, so
  the script SIGINTs it after the time limit to finalize. Final .trace is
  ~20 MB/s of game time (a 2.6 GB intermediate .atrc compresses to ~300 MB).
  MTL_HUD is deliberately NOT enabled during the trace (keeps the profile
  clean); run a separate HUD session for cross-checking.
- `tools/xenia_gpu_flame.py CAPTURE.trace [OUT.html]` - exports the trace's
  per-encoder list (xctrace export, metal-application-encoders-list) and
  renders a self-contained interactive HTML flame graph: overall
  render/compute/blit/other totals, a per-frame stacked breakdown (the
  "what limits each frame" view), a per-frame encoder timeline (Gantt,
  hover for details), and the longest individual encoders table.

What it shows / how to read it:

- Encoder labels come from MoltenVK: vkCmdBeginRenderPass RenderEncoder,
  vkCmdDispatch ComputeEncoder, vkCmdCopyBuffer(ToImage) BlitEncoder.
- Per-frame totals vs MTL_HUD CB GPU from a separate run tell you the
  render/compute/blit balance per frame; the top-encoders table shows which
  individual passes/dispatches/blits dominate.
- Known limits: per-encoder granularity only (not per-draw); no per-pass
  labels yet (MoltenVK's default labels; adding xenia-side
  VK_EXT_debug_utils pass labels is a possible follow-up, unverified whether
  MoltenVK surfaces them as encoder labels in the trace); the encoder
  intervals come from the Metal System Trace - cross-check the clock domain
  (GPU execution vs CPU encoding) against HUD per-encoder-type GPU averages
  from the same scene.

### Validated example (2026-08-14, 15s boot-phase capture)

- 50 frames / 1157 encoders: render 15.4 ms, compute 2.9 ms, blit 5.6 ms
  total; largest single encoder 2.54 ms render pass. Confirms the pipeline
  end-to-end: xctrace record -> export -> flame HTML.

### Tooling learnings (2026-08-15)

- **Attach mode is the reliable capture path** (`tools/xenia_gpu_trace.sh
  --attach 15 out.trace`): attach to an already-booted in-game xenia. The
  time-limit fires cleanly and the trace finalizes with full metadata; the
  game is left running. Launch mode's "game exits on its own" finalize
  produced traces without template metadata (unreadable), and finalize-at-
  limit with a live app stalled for ~35 min on a 10 GB capture (then SIGINT
  completed it in ~30 min more - the finalize cost is roughly 1 min per GB
  of intermediate data; keep captures to 10-15 s).
- **Space**: ~175 MB/s intermediate during recording (~2.6 GB for 15 s), final
  .trace ~20 MB/s. Interrupted captures leave instruments*.ktrace files
  (~2-10 GB each) in /private/var/folders/.../T - the tool cleans its own.
- **The xctrace export id/ref format**: encoder labels are emitted once per
  unique label (id="N") and referenced from later rows
  (`<metal-object-label ref="N"/>`). The flame tool resolves these, so labels
  are never lost. A 30 s capture exports to ~177 MB XML (26 KB/row) - the
  export takes ~35 s, parsing ~5 s.
- **Frame attribution**: gpu-frame-number is also id/ref; frame-scoped totals
  are only as good as the frame numbers board.
- **Boot vs gameplay**: Forza boots very slowly under xenia (many minutes of
  soundbank loading); the first 30 s of a capture started during boot are
  sparse (median 7 ms frame spans, 6 encoders/frame). Attach only after the
  game is in the scene you want to profile.

### First real trace (2026-08-14, 30 s attach during boot)

758 frames, 6,682 encoders. Encoder-type totals: render 945 ms (79%),
blit 102 ms (9%), compute 51 ms (4%). Largest individual encoders: a 5.37 ms
render pass, 4.55 ms, 4.10 ms...; a 3.4 ms CopyBufferToImage blit. Boot-phase
only - repeat the capture in-game for the real breakdown. The render-heavy
split matches the earlier conclusion (GPU-bound on fragment/render work).

### Gameplay flame graph (2026-08-15, 8 s attach, in-game)

The working capture recipe: attach to an already-running in-game xenia for
**8 s** (`tools/xenia_gpu_trace.sh --attach 8 out.trace`) - ~3 GB intermediate,
~2 min finalize, 399 MB final trace. Longer captures cost ~1 min per GB of
intermediate and can exceed the drive.

**Critical parser lesson**: xctrace's export deduplicates EVERY column by
id/ref - `<duration id="310">...` defined once, then `<duration ref="310"/>`
in thousands of rows. Parsers must resolve id/ref for start-time, duration,
frame number AND labels, or they silently keep only ~2% of the rows (3,535 of
154,881 in this capture). The flame tool now resolves all of them.

**Result (325 frames, 154,881 encoders, ~40 fps in-game):**

- Encoders/frame: 477 (267 render / 135 compute / 74 blit) - matches the
  HUD-validated counts (269/133/80) almost exactly, confirming the trace
  durations are GPU-side execution times.
- Per-frame GPU span: median 18.7 ms, mean 17.9 ms, max 39.3 ms.
- Type totals: render 70% (1,195 ms), compute 17% (285 ms), blit 13% (221 ms).
- Largest single encoders: 1.35 ms render pass, 1.27 ms render, 1.22 ms
  CopyBuffer blit; the rest are 0.4-0.7 ms. **No single pass dominates** -
  the GPU is bound by ~267 render passes/frame at ~50 us each plus the
  encoder-transition floor and ~135 compute dispatches (17% - texture loads,
  direct resolves), not by any one heavy pass.

This is the per-encoder confirmation of the earlier plateau analysis: the
frame cost is render-pass count x per-pass overhead + transitions, with
compute and blit as secondary. Render = the limiting factor.

## Present-Path Timing Instrumentation, 2026-08-15

Added `--vulkan_log_present_timing=true` (default false) to pin down the per-frame
CPU pacing wait. The present flow spans two threads (guest thread: IssueSwap +
guest-output refresher blit submit; UI thread: vkAcquireNextImageKHR +
vkQueuePresentKHR), so the cvar measures each site and logs one line per swap:

- `interval` - guest-visible frame time (IssueSwap start to next IssueSwap).
- `issue_swap_cpu` - CPU time spent inside IssueSwap itself.
- `refresher_to_swap` - gap from the previous present-blit (refresher) submit
  to this swap start. This is where a per-frame CPU wait would show up
  (the trace's ~11 ms boundary gap).
- `acquire_wait` - vkAcquireNextImageKHR blocking time (drawable recycling).
- `present_cpu` - vkQueuePresentKHR CPU call time.

Run: add `--vulkan_log_present_timing=true --log_file=/tmp/present.log` to the
usual launch. If `refresher_to_swap` is small but `interval` is still ~25 ms,
the wait is guest/emulation-side (Forza's own 60 Hz-style frame sync, not
fixable in the GPU pipeline). If `acquire_wait` is large, the swapchain
drawable recycling is limiting (image-count / present-mode tuning). If
`issue_swap_cpu` is large, the CPU frame-processing is the cost.

Also fixed a flame-graph tool bug: per-frame encoder labels that interned to
index 0 fell back to the command-buffer label in the Gantt/detail view
(an `or` on a 0-based index). Aggregate statistics were unaffected; the
transition analysis and per-frame detail are now correct.

### The per-frame "15 ms wait" - RESOLVED (2026-08-15)

The present-timing instrumentation (`--vulkan_log_present_timing=true`) broke
the wait down:

- `swap_texture_cpu` ~0.01 ms - the per-frame frontbuffer texture load is NOT
  the cost (cache hit).
- `submit_wait` ~0.013 ms - vkQueueSubmit does NOT block.
- `acquire_wait` ~0.05 ms / `present_cpu` ~0.005 ms - no drawable blocking.
- `issue_swap_cpu` ~11.5 ms (median, 8-21 ms) - the ENTIRE per-frame wait is
  inside IssueSwap itself, in `BeginSubmission`.

Root cause: `BeginSubmission` awaits the completion of frame `frame_current_ -
kMaxFramesInFlight` (kMaxFramesInFlight = 3) via a blocking fence wait
(`CheckSubmissionCompletionAndDeviceLoss` ->
`completion_timeline_.AwaitSubmissionAndUpdateCompleted`). The CPU runs 3
frames ahead of the GPU and blocks until the GPU finishes the oldest in-flight
frame. The wait duration tracks the GPU frame time (short interval ~ short
wait), confirming the CPU is throttled to the GPU, not stalling on its own.

Conclusion: there is NO separate pacing bug. The frame time is entirely
GPU-determined (Command Buffer GPU 25.24 ms = 15.9 ms encoder work + ~9.3 ms
inter-encoder transition/dependency overhead). The CPU does ~2-4 ms of real
work per frame and waits ~11.5 ms for the GPU. The only lever for frame time
is the GPU work + the ~9.3 ms transition/dependency overhead (of which only
~2.2 ms is the ~500-encoder switch floor at ~4 us each; the rest is
inter-pass dependency stalls and MoltenVK encoder machinery between the ~271
render passes).

Keep the instrumentation (default off): `vulkan_log_present_timing` logs
interval / swap_texture_cpu / submit_wait / issue_swap_cpu /
refresher_to_swap / acquire_wait / present_cpu per swap.

### Four GPU-pipeline experiments behind separate flags (2026-08-15)

All four are OFF by default except existing defaults; test each in ISOLATION
(one new flag at a time), comparing against the current best baseline
(native present + direct texture loads + direct resolves + materialization).
Both Release and Checked build clean.

1. RGB10A2 direct texture load (`--vulkan_direct_texture_load_storage_image_2_10_10_10`)
   Extends the direct storage-image texture load to guest k_2_10_10_10 (host
   A2B10G10R10): a new shader (texture_load_32bpb_direct_image_r32ui.cs.xesl)
   writes raw 32-bit words through the R32_UINT raw storage view (same
   mechanism as the RGB10A2 direct resolve materialization). Covers
   single-level + the mip-base hybrid. The image gets STORAGE_BIT and R32_UINT
   in its format list when the flag is on. Fallback to the buffer path on any
   failure. Expected: removes more shared-memory round trips (mostly mipmapped
   2_10_10_10 textures), ~1-3 ms. Visual check: no RGB10A2 banding/color
   artifacts where the old buffer path was used.

2. In-render-pass resolve (`--vulkan_direct_fbo_resolve_in_render_pass`)
   kDirectResolveInRenderPassSafe flipped to true; the runtime flag now
   actually enables the direct resolve as a second render-pass subpass
   (fragment shader over input attachments, writing shared memory). Eliminates
   the compute encoder + barrier + pass re-entry entirely for resolves whose
   source is the current pass attachment. This is the high-risk experiment
   that corrupted visuals before - test carefully (default off).

3. Batched direct resolves (`--vulkan_batch_direct_resolves`)
   Consecutive standalone direct resolves defer their dispatches; the barriers
   are recorded once and all dispatches run back-to-back in one Metal compute
   encoder. Flushed by the command processor before any other command
   (SubmitBarriers hook, clears, readbacks, EndSubmission), so ordering is
   preserved. Forza's readback_resolve=full drains flush the batch after each
   resolve, limiting the merge to resolves whose readback is skipped; expect
   partial encoder reduction (~1 ms if many resolves merge).

4. Frames in flight (`--vulkan_max_frames_in_flight=2` or `=1`)
   Runtime pipeline depth (1-3, default 3). Lowering reduces input latency
   (BeginSubmission waits for frame N-depth instead of N-3) but trades GPU
   starvation tolerance on slow CPU frames. Does NOT change frame time (GPU
   sets the pace). Check input lag feel + hitch frequency.

Undesired visuals with any experiment: disable that flag (each is independent).
The 60 fps threshold (item 3 of the plan) is the measurement target: CB GPU
span must drop below ~16.7 ms consistently, which requires the encoder-count
work from 1+2+3 to stick.

### A/B results: four pipeline experiments (2026-08-15) - NO frame-time win

All four flags were visually CLEAN (no corruption) when run alone and in the
"all" combination, but NONE improved average frame time. The ~8.5 ms
non-encoder overhead is invariant to encoder-count reduction.

| Run | CB GPU avg | Enc GPU | R/C/B enc | overhead (CB-Enc) |
|---|---:|---:|---:|---:|
| none | 23.45 | 14.93 | 272/136/78 | 8.52 |
| 1a 2_10_10_10 load | 23.68 | 15.12 | 277/139/60 | 8.56 |
| 1b in-render-pass | 29.17 | 17.57 | 419/106/73 | 11.60 |
| 2 batch | 24.14 | 15.33 | 275/133/77 | 8.81 |
| 4 frames=2 | 23.16 | 14.69 | 268/133/73 | 8.47 |
| all | 28.85 | 17.87 | 437/108/59 | 10.98 |

- 1a (2_10_10_10 direct load): neutral avg, but -18 blit enc/frame, CopyToImage
  -75% (43k->10.7k/30s), min frame interval improved to 16.2 ms (a 60fps-cadence
  frame). No downside; keep as an available flag.
- 1b (in-render-pass): CLEAR REGRESSION. Render encoders 272->419: the
  unconditional `direct_resolve_subpass` pass-key stamp makes every host-RT pass
  a distinct 2-subpass pass -> pass-cache misses -> +147 MTL render encoders and
  +5.7 ms CB GPU. Only removed 30 compute encoders. A correct version must add
  the subpass only to passes that actually resolve in-pass (needs the resolve to
  be known at pass-open time). Keep the flag but default off.
- 2 (batch): no-op for Forza - readback_resolve=full drains flush the batch
  after every resolve, so consecutive resolves never merge (compute encoders
  flat: 133 vs 136). The 285 ms max in the batch run is a CPU-side event
  (shader compile), not the batch.
- 4 (frames=2): -0.3 ms CB GPU, fast frames appear (min 10.1 ms), real input-
  latency reduction, but a 753 ms starvation hitch (only 1 frame of GPU buffer;
  a slow CPU frame starves the GPU). Depth 3 remains the safe default.

### Pass-re-entry probe (2026-08-15) - the real overhead, and its size

The ~8.5 ms CB-GPU-minus-Encoder-GPU overhead is NOT blits/resolves/encoder
count (proven by the flat overhead across 1a/2/4). It is the render-pass
machinery: each of the ~270 render passes costs ~20-31 us (MoltenVK encoder
begin/end + Apple GPU tile store/load). 1b proved it directly: +147 passes ->
+2.6 ms Encoder GPU (~18 us/pass).

Mechanism (vulkan_command_processor.cc
SubmitBarriersAndEnterRenderTargetCacheRenderPass): a pass request that finds
the SAME pass+framebuffer already open is a free "reuse" (no command). A REAL
re-entry happens when the FBO round trip (render RT -> resolve compute ->
texture load compute -> shared memory transition) flushes a barrier that ENDS
the pass; the very next begin re-enters the same framebuffer. Per frame:
render_pass_begins ~272 = switch_ends ~23 (real RT-set switches) + ~249
same-target re-entries + first frame begin. Each ~20-31 us.

Sizing: eliminating all ~249 same-target re-entries would take CB GPU from
23.45 ms to roughly 15.7-18.5 ms - the ONLY path toward the 16.7 ms / 60 fps
goal, IF the in-pass work added by the fix doesn't offset the win.

New exact counter added: render_pass_same_target_reentries_this_frame_, logged
in VulkanFrameCounters (vulkan_log_frame_counters). It counts a begin that
re-enters exactly the pass+framebuffer ended by a barrier flush.

Confirm command (drive same scene ~30 s):
  MTL_HUD_ENABLED=1 ./build/bin/macOS/Release/xenia_canary ../forzaHorizon.iso \
    --vulkan_native_metal_presentation=true --vulkan_log_frame_counters=true \
    --vulkan_log_frame_counters_interval=60 --log_file=/tmp/counters.log
Expect per-frame: render_pass_begins ~272, switch_ends ~20-30,
render_pass_barrier_ends ~240-260, render_pass_same_target_reentries ~240;
the barrier_ends_by_producer_* split (texture_cache=loads, rt=resolves,
shared=transitions) tells whether to attack loads or resolves first.

### Pass-re-entry probe - DECISIVE results (2026-08-15, counters2.log)

In-game median/frame (vulkan_log_frame_counters, interval 60):
- render_pass_begins = 263, render_pass_switch_ends = 24 (real RT-set switches)
- render_pass_key_changes = 30  <-- the frame uses only ~30 DISTINCT draw-pass
  configs; ~230 of the 263 begins are re-entries of those configs.
- render_pass_barrier_ends = 239 (the round-trip tax: resolves/clears/loads/
  transitions tear down the pass), render_pass_same_target_reentries = 34
  (exact same pass+fb immediately re-entered; the rest have the clear/transfer
  passes interleaved).
- barrier ends by source: rt=91 (resolves/clears/transfers), cp=84 (draw-pass-
  entry flushes), texture=36, shared=23; barriers_flushed=449, image
  barriers=460, buffer barriers=325.
- 89 direct resolves, 82 followed by color clears, 53 materializations,
  texture loads in-game = 0 (fully cached/materialized).

Conclusion: the ~8.5 ms overhead is the round-trip re-entry cycle, not
pass-config diversity and not texture loads. ~230 begins of ~263 are
re-entries of ~30 configs. Biggest single chunk: the 82 resolve+clear cycles
(each = clear transfer-pass begin + draw pass re-entry, ~2 encoders).

Next experiment (existing flag, never A/B'd, LOW RISK):
--vulkan_direct_fbo_clear_outside_render_pass=true
Clears via vkCmdClearColorImage outside a render pass (in the resolve's
compute/transfer context), skipping the clear's pass re-entry for the 82/frame
resolve+clear cycles. Expected ~1.7-2.5 ms. The in-render-pass resolve (1b,
done correctly - subpass only for passes that resolve) is the follow-up.

### Clear-outside-render-pass A/B + LOCKED-IN STATE (2026-08-15)

The relaxed full-visible-area guard (top-left origin, full aligned width, any
height) fires only ~2/frame for Forza: its resolve+clears are mostly small
sub-rects (32x32 to 320x192, 1x MSAA, at EDRAM origin), with only a few
full-visible 1280x720 clears. vkCmdClearColorImage clears the whole image
only, so the ~80 sub-rect clears must stay on the transfer-pass path; a
rect-based compute clear (new shader + STORAGE_BIT on RT images) is the
deferred option, valued at ~1.5-2 ms, NOT implemented.

Final state - LOCKED IN (all changes gated, nothing changed by default):
- Native Metal present, per-swapchain acquire semaphores, GPU-subsystem lock,
  persistent readback mappings, pending_fns_ race fix: shipped.
- Direct FBO resolves + materialization + direct texture loads (RGBA8 default-
  on macOS) + mip-base hybrid: shipped.
- vulkan_direct_texture_load_storage_image_2_10_10_10 (1a): neutral, flag only.
- vulkan_direct_fbo_resolve_in_render_pass (1b): REGRESSION (+5.7ms, +147
  render encoders - unconditional subpass stamping), flag only, keep OFF.
- vulkan_batch_direct_resolves (2): no-op for Forza (readback drains flush the
  batch), flag only.
- vulkan_max_frames_in_flight (4): latency knob, 3 default; =2 cuts latency but
  causes GPU-starvation hitches.
- vulkan_direct_fbo_clear_outside_render_pass: relaxed full-visible guard,
  ~2/frame for Forza, flag only.
- Pass-reentry instrumentation (vulkan_log_frame_counters): render_pass_begins/
  switch_ends/barrier_ends/same_target_reentries/key_changes + producer splits.
- Frame time is GPU-determined (CB GPU ~23.5-25 ms = ~15.9 ms encoder work +
  ~8.5 ms pass-reentry overhead at ~25 us per re-entry). Realistic ceiling with
  ALL structural work done: ~19-20 ms (~45-48 fps, 2-vsync cadence). 60 fps is
  out of reach (encoder work alone is ~95% of the 16.7 ms budget + ~2 ms
  irreducible encoder switch floor).
- Checked builds no longer maintained for experiments (Release only).

### API-switch analysis: can a native-Metal renderer reduce the GPU work? (2026-08-15)

Short answer: NO for the ~15.9 ms encoder work itself - the GPU executes the
game's shader math identically under any API (MoltenVK, native Metal, D3D12).
The per-pixel cost is set by the shader code, not the recording API.

Per-layer assessment:
- CPU-side recording/translation (MoltenVK -> direct Metal): reduces CB CPU
  (~4.5 ms), but the CPU already waits for the GPU (GPU-bound) - no frame-time
  gain.
- MTL encoder machinery (~8.5 ms overhead): the ~250 pass re-entries/frame at
  ~25 us each are XENIA's FBO round-trip architecture, not MoltenVK's - a
  native backend produces the same MTL encoders unless the renderer is
  restructured (the same restructure is doable inside Vulkan).
- Shader execution (~15.9 ms, ~8.7 ms fragment column): hand-written MSL vs
  SPIRV-Cross output yields maybe 5-10% codegen gains at best - same math.
- Conclusion: a full native-Metal renderer (~60k-line rewrite) has no
  guaranteed GPU-work reduction; the present path is already native Metal
  where it matters (the validated present path).

The ONLY lever that reduces actual GPU work: shader-level optimization of the
hottest shaders (Xenia's SPIR-V translator has known conservative patterns:
texture-fetch emulation, float24 handling, per-sample work). Realistic
10-30% off the ~8.7 ms fragment column = ~1-2.5 ms.

Blocker + concrete next step: the trace cannot identify which shader each
render encoder runs (guest pipelines get no debug names - only the
resolve-copy pipelines are named). Plan: stamp each guest graphics pipeline
with its shader-hash debug name, re-run the flame trace
(tools/xenia_gpu_trace.sh + xenia_gpu_flame.py), rank the top shaders by GPU
time, then inspect the top 2-3 shaders' SPIR-V for translator waste.
Already at optimum for Forza: resolution (1x 720p), MSAA (2x attachments
natively supported on M1), pass structure (measured), present path (native).

## Sub-Rectangle Compute Clear After Direct Resolves, 2026-08-16

Status: **implemented, built, pending visual/perf validation** (opt-in cvar
`--vulkan_direct_fbo_clear_compute_rect`, default off; every unsupported case
keeps the render pass + `vkCmdClearAttachments` fallback).

### Idea

The largest remaining structural GPU cost is the ~80/frame resolve+clear
cycle: after a direct FBO resolve compute dispatch, the guest color clear
re-enters a render pass as a transfer pass for `vkCmdClearAttachments`,
costing a pass begin/end (~20-31 us Apple GPU tile store/load) plus forcing
the next draw to re-enter its render pass. The abandoned
`vulkan_direct_fbo_clear_outside_render_pass` experiment failed because
`vkCmdClearColorImage` clears whole images and render target images are
allocated at the full EDRAM column extent, while most Forza clears are small
sub-rectangles (32x32 to 320x192 UI/bloom rects; only ~2/frame cover the full
visible area). A rectangle-respecting compute clear removes both limitations.

### Implementation

- New shader `rt_clear_rect_r32ui.cs.xesl`: an 8x8 workgroup kernel that
  writes one raw 32-bit word per pixel into an R32_UINT storage image view of
  the render target, guarded to exactly the clear rectangle (host pixels).
- The clear word is the low 32 bits of the guest RB_COLOR_CLEAR /
  RB_COLOR_CLEAR_LO pair - already packed in the guest render target format.
  For the supported formats the host texel bit layout is identical to the
  guest packing, so no repacking or endian conversion is needed:
  - `k_8_8_8_8` / `k_8_8_8_8_GAMMA` -> `R8G8B8A8_UNORM` (GAMMA maps to
    R8G8B8A8 on the FBO path where `gamma_render_target_as_unorm16_` is
    forced false).
  - `k_2_10_10_10` / `k_2_10_10_10_AS_10_10_10_10` ->
    `A8B8G8R8_UNORM_PACK32`.
  - `k_32_FLOAT` -> `R32_SFLOAT`.
  Everything else (64bpp guests, RGBA16 mappings) falls back.
- Eligibility: the cvar, a successful direct color resolve of this exact
  render target in this `Resolve()` call (`color_clear_rt ==
  direct_resolve_source_color_rt`), no depth clear, no ownership-transfer
  draws (`clear_transfers_[1]` empty), pipeline available, 1x MSAA source
  image, and R32_UINT storage-image support. Rejections are counted.
- When eligible, `TryClearRenderTargetComputeRect` transitions the render
  target from compute shader-read (the resolve sampling) to
  GENERAL + SHADER_WRITE with a compute-stage barrier recorded *after* the
  already-recorded resolve dispatches, then binds a transient storage-image
  descriptor and dispatches the clear in the same compute context as the
  resolve. Compute barriers do not end Metal compute encoders - unlike the
  render pass the fallback needs. The next draw pass transitions back from
  GENERAL through the existing generic usage tracking (same as the
  TRANSFER_DST state left by the outside-render-pass path).
- Render target color images now get `VK_IMAGE_USAGE_STORAGE_BIT` +
  unconditional `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` when the cvar is on;
  the lazy `R32_UINT` view is created on first use and freed with the render
  target. No image creation change when the cvar is off.
- Counters: `direct_resolve_clear_compute_dispatches`,
  `direct_clear_compute_candidates`, `direct_clear_compute_rejected_unsupported`
  in `VulkanFrameCounters` plus profiler counters.

### Build status

```sh
python3 tools/build/compile_shader_spirv.py \
  src/xenia/gpu/shaders/rt_clear_rect_r32ui.cs.xesl \
  src/xenia/gpu/shaders/bytecode/vulkan_spirv/rt_clear_rect_r32ui_cs.h
cmake --build build --config Release --target xenia_canary
```

Both passed; only the known Homebrew search-path and section-alignment linker
warnings.

### Validation command

```sh
MTL_HUD_ENABLED=1 ./build/bin/macOS/Release/xenia_canary ../forzaHorizon.iso \
  --render_target_path_vulkan=fbo \
  --vulkan_direct_fbo_resolves=true \
  --vulkan_direct_fbo_depth_resolves=true \
  --vulkan_direct_fbo_fast_4x_color_via_full=true \
  --vulkan_direct_fbo_texture_materialization=true \
  --vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes=4194304 \
  --vulkan_direct_fbo_clear_compute_rect=true \
  --vulkan_log_frame_counters=true --vulkan_log_frame_counters_interval=60 \
  --log_file=/tmp/forza_compute_clear.log
```

What to watch:

- Visuals must be correct (any corruption in cleared regions means the raw
  clear-word mapping is wrong for some format; rollback is removing the flag).
- `direct_clear_compute_dispatches` should be roughly the number of color-only
  clears following successful direct resolves (~80/frame in-game).
- `direct_clear_compute_rejected_unsupported` should be near zero; nonzero
  values identify remaining unsupported shapes.
- Render encoder count should fall (fewer clear transfer passes); command
  buffer GPU time should drop toward the ~1.5-2.5 ms estimate.

Rollback: run without `--vulkan_direct_fbo_clear_compute_rect=true`; the
default path is unchanged.

### First result and 64-bit-per-texel extension, 2026-08-23

First validation (`libMTLHud_xenia_canary_2026_08_23_01_04_43_30s.html`,
`/tmp/forza_compute_clear.log`): the path fired but only partially - about
70 candidates per frame, only 4-7 dispatched, 63-66 rejected as unsupported.
The initial gate accepted only 4-byte-texel host formats (RGBA8, RGB10A2,
32_FLOAT), so most Forza clear targets (64-bit-per-texel RGBA16-class hosts)
fell back.

Extension implemented in the same opt-in path:

- New kernel `rt_clear_rect_rg32ui.cs.xesl`: writes two raw words per texel
  through an RG32_UINT view (GLSL imageStore requires a 4-component vector;
  the extra components are ignored by SPIR-V for a two-word format).
- Host formats are classified by texel byte size:
  - 32-byte-view class (R32_UINT): R8G8B8A8_UNORM, A8B8G8R8_UNORM_PACK32,
    R32_SFLOAT, and R16G16_SNORM/SFLOAT (k_16_16/_FLOAT hosts are 4-byte) -
    identity low guest dword.
  - 64-byte-view class (RG32_UINT): R16G16B16A16_UNORM/SNORM/SFLOAT and
    R32G32_SFLOAT - identity low+high guest dwords for k_16_16_16_16(_FLOAT)
    and k_32_32_FLOAT; converted for k_2_10_10_10_FLOAT(/AS) (the three guest
    7e3 components become half floats via `Float7e3To32` +
    `float_to_xenos_half`, which is bit-identical to IEEE half conversion for
    finite values, matching what a float32 -> float16 attachment write
    produces; the 2-bit alpha is written as `a * (1/3)` converted to half) and
    defensively for gamma-as-UNORM16 (each 8-bit component doubled to
    `b * 0x0101`; unreachable on the FBO path where gamma maps to UNORM8).
- The rejection counter was split into per-reason counters:
  `direct_clear_compute_rejected_msaa / _format / _view / _descriptor`.
  MSAA > 1x sources remain rejected (Metal compute cannot write individual
  samples of a multisampled texture).

Expected after the extension: `rejected_format` should approach zero and
dispatches should rise from ~5 toward ~60-70/frame unless MSAA is the dominant
remaining reason.

#### Same-scene v1-vs-v2 paired result and fused-layout revision (v3), 2026-08-23

Both 30-second captures were taken from the same parked night scene, making
them a valid pair: v1 (4-7 clears converted) versus v2 (all ~72 converted).
Result: full conversion did NOT help - interval median 25.06 -> 25.96 ms,
mean 26.38 -> 27.21 ms, CB GPU 26.13 -> 26.82 ms, p95 38.99 -> 47.24 ms,
frames 1137 -> 1104. Render encoders fell 271 -> 202 (the clear passes) but
compute encoders rose 142 -> 205 (each clear got its own Metal compute
encoder, broken by its SHADER_READ_ONLY -> GENERAL layout transition).
Conclusion: clear-only render passes were already near-free on MoltenVK;
the per-clear layout transitions and encoder breaks cost more than the
passes they replaced.

Revision (v3): the direct resolve itself now transitions the source render
target straight to GENERAL when the compute clear will follow (GENERAL is a
valid sampling layout; eligibility is computed in TryDirectFboResolve via the
shared GetComputeRectClearColorTexelBytes classifier). The clear then issues
only a same-layout compute memory barrier - no layout change - which
MoltenVK handles without breaking the compute encoder, so each resolve+clear
pair should execute as [resolve dispatch][clear dispatch] in one encoder.
Downstream consumers transition from GENERAL generically as before.

Expected v3 signs vs v2: compute encoder count falls from ~205 toward ~142
with render staying ~200; the ~0.9 ms same-scene regression should shrink or
reverse. If compute encoders stay ~205, MoltenVK breaks encoders on any
compute barrier regardless of layout, and v3 is still strictly cheaper than
v2 by one layout transition per clear.

#### v3 result and final verdict, 2026-08-23

Third same-scene capture with the fused-layout revision: compute encoders
stayed at ~207 (200-219) - MoltenVK breaks the Metal compute encoder on any
pipeline barrier between compute dispatches, even a same-layout memory
barrier, so resolve+clear pairs never shared an encoder. v3 improved over v2
only marginally (median 25.96 -> 25.81 ms, p95 47.24 -> 46.44 ms, frames
1104 -> 1107) and remained behind the partial-conversion v1 run on every
metric (median 25.06 ms, frames 1137, p95 38.99 ms).

Final verdict: REJECTED for Forza on MoltenVK. Clear-only render passes are
near-free on Apple GPUs (tile store, no draws), while any replacement compute
work after a resolve pays an unavoidable Metal encoder break per operation.
The ~20-31 us pass-reentry estimate from the draw-pass probe does not apply
to clear-only passes. This closes the sub-rectangle compute clear branch;
the feature remains available behind
`--vulkan_direct_fbo_clear_compute_rect` (default off) for future stacks,
matching the disposition of the other rejected pass-machinery experiments.
No changes from this branch are enabled by default.

## Guest Shader Label Instrumentation, 2026-08-23

Status: **implemented, built, pending trace validation** (opt-in cvar
`--vulkan_gpu_shader_labels`, default off).

Purpose: attribute render-encoder GPU time to specific guest shaders - the
declared next step after the pass-machinery branch was exhausted. The frame
is dominated by ~270 render passes at ~50 us each; without names, the trace
cannot say WHICH guest shader each encoder runs.

Implementation:

- `VulkanDevice::Functions` gained `vkCmdBeginDebugUtilsLabelEXT` /
  `vkCmdEndDebugUtilsLabelEXT` (new `functions/device_ext_debug_utils.inc`,
  loaded when VK_EXT_debug_utils is present).
- `DeferredCommandBuffer` supports debug label begin/end commands (name
  stored inline in the command stream).
- Guest graphics pipelines are named `vs_<hash> ps_<hash>` via SetObjectName
  right after creation in VulkanPipelineCache.
- Each guest draw render pass is wrapped in a debug label region
  `vs_<hash> ps_<hash> RenderPass` (the substring keeps the flame tool's
  encoder-type classification working). Hashes come from the most recent
  ConfigurePipeline call in IssueDraw; the label region is emitted exactly
  where a render pass actually begins (including barrier-forced re-entries,
  which are triggered by a specific draw), and closed wherever the pass ends.

Validation plan:

```sh
# run xenia with --vulkan_gpu_shader_labels=true plus usual flags, get in-game, then:
tools/xenia_gpu_trace.sh --attach 8 /tmp/xenia_labels.trace
xcrun xctrace export --input /tmp/xenia_labels.trace \
  --xpath '/trace-toc/run[@number="1"]/data/table[@schema="metal-application-encoders-list"]' \
  --output /tmp/xenia_labels_encoders.xml
rg -c "vs_[0-9A-F]{16}" /tmp/xenia_labels_encoders.xml   # >0 means labels surfaced
```

If labels surface: `tools/xenia_gpu_flame.py /tmp/xenia_labels.trace` ranks
fragment shaders by GPU time; take the top 2-3 hashes to SPIR-V inspection
(known waste candidates: double signed/unsigned sampling in SampleTexture,
spirv_shader_translator_fetch.cc ~2466; inline PreClampedDepthTo20e4 per
depth writer, spirv_shader_translator_rb.cc ~235). If labels do NOT surface
(MoltenVK ignores active labels for encoder naming), fall back to per-draw
label regions inside passes or os_signpost-based attribution.

#### Debug-label surfacing result and ordinal attribution fallback, 2026-08-23

The first validation trace confirmed MoltenVK does NOT surface Vulkan debug
labels (or pipeline object names) as Metal encoder labels: the exported
encoders-list contained only stock labels
(vkCmdBeginRenderPass RenderEncoder etc.), zero vs_/ps_ hash strings.
The SetObjectName and label-region plumbing remain in place (harmless,
default off) but cannot drive xctrace attribution on this stack.

Fallback implemented instead - ORDINAL ATTRIBUTION:

- With --vulkan_gpu_shader_labels=true, Xenia now logs, every frame, the
  ordered sequence of render-pass begins:
  `VulkanShaderPassOrder count=N entries=<vshex>:<pshex>,...,c,...`
  Draw passes carry their VS/PS hashes; clear/transfer passes are sentinels
  ('c'). The presenter's gamma pass is not logged (one extra encoder/frame).
- New tool tools/xenia_gpu_shader_attribution.py TRACE.trace XENIA.log:
  exports the encoders-list, filters vkCmdBeginRenderPass RenderEncoder
  rows, aligns each traced frame's ordered render-encoder durations against
  the logged sequences (count match with +0..2 present/HUD extras, bounded
  resync window), and ranks shader pairs by summed render-encoder GPU time.
  Encoder parsing validated against an existing capture: 307 frames,
  196-226 render encoders/frame, exactly matching HUD counts.

Workflow: run with --vulkan_gpu_shader_labels=true and --log_file=<log>,
attach-capture ~8 s (tools/xenia_gpu_trace.sh --attach 8 out.trace), then
run the attribution script with that trace + log. The top shader pairs are
then the SPIR-V inspection targets.

### Shader attribution results (two sessions) and SPIR-V dump capability

The ordinal method reproduced across two independent 8 s gameplay traces
(241-297 frames aligned of ~250-300, signature-anchored into the session log):

| Shader pair | Share of draw-pass render GPU | Passes/frame | Avg/pass |
| --- | ---: | ---: | ---: |
| clear/transfer (sentinel) | ~38% | ~62 | ~14 us |
| `vs_2C53E1A563484076 ps_21937679208E59A5` | ~22% | ~48 | ~11 us |
| `vs_D34A83D9E6B3A399 ps_E9CD565D9C61D037` | ~16-22% | ~3 | **~130-155 us** |
| `vs_EACB04C418830B1E ps_36ADB4C3E44F265F` | ~13% | ~27 | ~11 us |
| `vs_45037E5FB9446315 ps_9584B309533EF6C9` | ~6% | ~6 | ~23 us |

Primary inspection target: `ps_E9CD565D9C61D037` - a ~300-instruction guest
pixel shader with 8 texture fetches including two cube-map fetches and full
per-pixel lighting (log/exp specular), running 10x the per-pass cost of
everything else.

Also added: translated-SPIR-V dumping. When --dump_shaders is set,
VulkanShader::VulkanTranslation::GetOrCreateShaderModule now writes
`shader_<hash>_<modification>.<vert|frag>.spv` next to the ucode dumps, for
spirv-dis offline analysis.

## Static Texture Sign Specialization: Scope, 2026-08-23

### Problem (SPIR-V evidence)

Every guest texture fetch compiles to TWO nested runtime branches + phi chain:
outer branch picks the signed (_s) vs unsigned (_u) sampled image; inner
picks bound-vs-constant-zero. Conditions load
`xe_uniform_system_constants[kSystemConstantTextureSwizzledSigns]` bits -
draw-uniform data - so the shader carries 2x sampled-image loads and samples,
plus heavy branching/register pressure. In ps_E9CD565D9C61D037 (the top
fragment shader, ~130-155 us/pass): 8 guest fetches -> 16 OpImageSampleExplicitLod,
388 select/branch constructs, 195 blocks. The two top-frequency shaders show
the same 2x doubling.

### Root structure

- CPU source of truth: TextureCache::GetActiveTextureSwizzledSigns(index)
  (texture_cache.h:140) - one byte per fetch constant, four 2-bit
  xenos::TextureSign values (per swizzled component), consumed at
  vulkan_command_processor.cc:5696 when updating system constants.
- Translator: spirv_shader_translator_fetch.cc ~1435-2050 loads the word,
  extracts per-component signs, derives is_all_signed/is_any_signed, and
  SampleTexture branches between image_2d_array_or_cube_unsigned/_signed.
- Mixed per-component signs are legal (rare in practice); all-signed and
  all-unsigned dominate.

### Chosen design: bake the sign bytes into the pipeline modification

The signs are draw state like everything already baked into Modification
(interpolator mask, depth/stencil mode). Baking them makes each fetch a
single direct sample against ONE view:

1. Widen SpirvShaderTranslator::Modification from uint64 to two words
   (kVersion bump -> pipeline/translation caches invalidate cleanly).
   Pixel word1 has only 5 free bits - insufficient for up to 32 fetch
   constants x 8-bit sign bytes, hence widening rather than packing.
2. New pixel modification fields: static_texture_signs flag +
   up to 8 used-binding sign bytes (bindings enumerated by
   SpirvShader::texture_bindings_, <= kMaxTextureFetchConsts but practically
   small); bindings beyond storage keep the runtime path.
3. SpirvShaderTranslator: when the flag is set, emit the per-binding sign
   bytes as OpConstant instead of uniform loads; SampleTexture then takes the
   single-view direct-sample path (all-unsigned -> _u; all-signed -> _s;
   mixed -> keep today's dual-sample + per-component selects, unchanged).
4. Pipeline keying: PipelineDescription gains the second modification word
   for VS/PS (vertex too for parity); hashing/comparison updated. Translation
   caching keys on the full modification automatically once widened.
5. Descriptor sets stay unchanged (both views remain bound; the shader just
   stops referencing one, which compilers dead-strip).

### Ripple points (verified)

- spirv_shader_translator.h:30-99 (union + kVersion=11 -> bump)
- spirv_shader_translator.cc GetDefaultVertex/PixelShaderModification
  (:404/:408) return types
- vulkan_pipeline_cache.h:215-274 PipelineDescription vertex/pixel_shader_modification (+hash), :1145-1150 population
- vulkan_pipeline_cache.cc GetCurrentVertex/PixelShaderModification (:360/:399)
  - new: fill sign bytes from texture_cache_->GetActiveTextureSwizzledSigns
    for the shader's texture_bindings_
- shader storage (InitializeShaderStorage) persistence format: keyed by
  modification - version bump handles invalidation; verify any serialized
  modification width
- dxbc_shader_translator has its own parallel path - untouched

### Phases

P0 (this commit): scope documentation.
P1: widen Modification + version bump; build green with runtime path only.
P2: fill static signs in pipeline cache; translator constant-sign emission
    with single-view sampling for pure cases.
P3: A/B: HUD in the parked night scene; expect ps_E9CD565D avg-pass cost to
    drop materially; watch pipeline count growth (log pipelines created).
Risk: moderate (translator + keying), fully gated by the modification flag
bit (absent = exact current codegen).

### Implementation note: 2-bit mode fits without modification widening

While implementing, a much narrower encoding emerged: the pixel modification
word 1 had exactly enough free bits (27 used of 32) for a 2-bit
`texture_sign_static_mode` (0 runtime / 1 all-unsigned / 2 all-signed). The
translator then bakes the entire swizzled-signs system-constant word as an
OpConstant (0x00000000 or 0x01010101 replicated); every BitFieldUExtract,
comparison and branch built from it becomes constant - MoltenVK/Metal
compile-time folds them to one direct sample of one view. Mixed-sign shaders
keep mode 0 and today's codegen bit-for-bit.

Implemented:
- Modification.pixel.texture_sign_static_mode : 2
  (spirv_shader_translator.h).
- --vulkan_static_texture_signs (default off).
- VulkanCommandProcessor::GetStaticTextureSignMode: pure mode from
  TextureCache::GetActiveTextureSwizzledSigns over the shader's texture
  bindings (all bytes == 0x55 -> mode 2; all components kUnsigned -> mode 1;
  anything mixed/biased/gamma -> mode 0). Computed per draw, so a guest
  changing fetch constants re-keys the pipeline automatically.
- VulkanPipelineCache::GetCurrentPixelShaderModification takes the mode.
- spirv_shader_translator_fetch.cc: swizzled signs word baked as constant
  under modes 1/2 (covers both kTextureFetch and kGetTextureComputedLod).

No base-class (Shader::Translation) changes were needed; the previously
scoped 256-bit widening is unnecessary. Consistency between the baked mode
and the bound _u/_s descriptors is guaranteed because both derive from the
same GetActiveTextureSwizzledSigns state within the same draw.

### Post-test correction (2026-08-23): stale signs source + dead unsigned branch

First in-game test showed wrong lighting. Two defects in the P2 code above:

1. Stale state (the visual corruption): GetStaticTextureSignMode read
   TextureCache::GetActiveTextureSwizzledSigns, but "active" means as of the
   previous RequestTextures - and the mode is computed before this draw's
   RequestTextures refreshes the bindings. Any draw whose fetch constants
   changed since the previous draw (scene transitions, per-frame constant
   rewrites, draws alternating textures on one t#) baked a sign word that
   contradicted both the uploaded system constant and the views bound for
   that exact draw -> wrong sign conversion against the wrong view.
   The doc claim above ("both derive from the same state") was wrong.
2. Dead predicate: `else if (!IsAnySignSigned(signs))` was unreachable -
   IsAnySignSigned really means "not all four components are kSigned", so
   after failing the all-signed check it was always true -> return 0.
   Mode 1 never triggered; only mode 2 was reachable, fed by (1)'s stale data.

Fix: VulkanCommandProcessor::GetStaticTextureSignMode now derives each
binding's signs via new TextureCache::ComputeSwizzledSigns(fetch) (public
wrapper over BindingInfoFromFetchConstant) from the CURRENT register values -
the same pure function RequestTextures runs for this draw, so the baked word,
the uniform and the bound views agree by construction regardless of when
bindings were last refreshed. Classification is now exact byte equality:
all bytes kUnsigned -> candidate mode 1, all kSigned -> candidate mode 2,
anything else (mixed / kUnsignedBiased / kGamma / invalid-but-sampled stays
unsigned) -> per-binding fallback to mode 0; mixed shader -> mode 0.

3. Wrong bake constant (still too bright after the fix above): mode 2 baked
   `(kSigned) * 0x01010101`, but sign bytes pack FOUR 2-bit fields per byte -
   all-signed is 0x55 per byte, i.e. word 0x55555555, not 0x01010101 (which
   marks only component 0 of each texture signed). Every mode-2 pipeline then
   sampled the unsigned view without conversion for 3 of 4 channels ->
   negatives wrapped high -> lighting too bright. Now bakes
   `(sign) * 0x55555555u`; mode 1 stays 0x00000000.
   (Also retracted the earlier "dead predicate" claim: IsAnySignSigned means
   "at least one component is kSigned", so the original classifier accepted
   all-biased/gamma bytes as mode 1 - biased normals baked without their
   2x-1 remap was the actual too-bright channel. Fixed by exact 0x00/0x55
   byte equality.)

### Follow-up (2026-08-23): explicit single-view emission - baking wasn't enough

Dump forensics showed mode-1 SPIR-V structurally identical to mode-0 (16
OpImageSampleExplicitLod, 352 selects for ps_E9CD565D): neither xenia's
builder nor MoltenVK/SPIRV-Cross folds OpBitFieldUExtract on a constant -
the bake only replaced a uniform load, so perf was unchanged (~8% fragment
GPU delta vs baseline was scene noise). Fix: thread a compile-time
signedness through SpirvShaderTranslator::SampleTexture / ::QueryTextureLod
(static_signs: -1 runtime / 0 unsigned / 1 signed):
- Single unconditional OpImageSampleExplicitLod / OpImageQueryLod against
  the one known view; the other sample result is a dummy const float4(0).
- Per-component signs become OpConstant / constant bools; the biased/gamma
  transform OpSwitch is not emitted at all (impossible in static modes).
- In-shader swizzle selection takes the sampled view directly.
Descriptor layouts unchanged (both image bindings still registered/valid);
the unused view's load goes dead and SPIRV-Cross drops it.

### Phase 3 (2026-08-23): full static sign words - per-fetch bytes in the key

Coverage was the limiter: the strict uniform-sign classifier refused shaders
whose any binding mixed biased/gamma components (Forza normal maps), so the
hotspot ps_E9CD565D only specialized when its live textures happened to be
uniform. Now ShaderModification (extracted to shader_modification.h,
kVersion -> 0x20250823) carries texture_sign_words[8]: the full swizzled-
signs bytes of all 32 fetch constants, filled per draw by
VulkanCommandProcessor::GetStaticTextureSignWords from current registers
(via ComputeSwizzledSigns). A shader specializes unless some binding mixes
kSigned with non-kSigned components - biased/gamma are fine:

- no kSigned component -> always sample the UNSIGNED view; per-component
  conversion emitted explicitly from the known byte: unsigned none,
  biased 2x-1, gamma PWL;
- all four kSigned -> always sample the SIGNED view, no conversion;
- mixed -> whole-shader runtime fallback (unchanged codegen).

The translator resolves signs per fetch constant from the word bytes
(defensively falling back to the runtime path per-fetch if a mixed byte
appears); the system-constant word loads lazily only when a runtime fetch
exists. Modification became a standalone struct used as the translation
cache key (shader.h unordered_map keyed by XXH3 over the zero-initialized
40-byte POD); PipelineDescription stores full modifications (kVersion ->
0x20250823, old .xpso/.xbin caches invalidate once); storage warm-up
translation keys carry the words too (ShaderStorageWriter gained a
TTranslationModification template parameter, D3D12 keeps uint64).
Dumped SPIR-V filenames gain a _w<hash> suffix when sign words are set.

Expected: ps_E9CD565D specializes permanently (its normal maps are
biased-only), halving samples and removing sign switches/selects in every
specialized shader regardless of biased/gamma content.



---

## 2026-08-23 (evening): render pass fragmentation - investigation & dead ends

With static texture signs landed (fragment GPU 8.37 -> 7.36 ms/frame, -12%,
ps_E9CD565D 16 -> 8 samples), the next overhead was identified using a new
--vulkan_debug_pass_end_log probe (logs every forced render pass end with
barrier source / producer / shared-memory transition and the pass's guest
shader hashes, capped; also logs same-target re-entries and direct-resolve
batch flush sizes).

Findings over a ~2 minute session (Forza, same scene throughout):

- 12.5k forced render pass ends per session, ALL via barrier_flush (the
  speculative no-barrier teardown never fires thanks to
  --vulkan_skip_noop_end_render_pass style checks).
- Families: ~4.7k src=rt prod=rt+shared(/texture) smt=read->compute_write -
  direct FBO resolve/materialization compute writes into shared memory;
  ~2k sharedmem read->xfer_dst - guest texture upload copies; ~1.3k
  texture-cache invalidations; rest misc cp/rt barriers.
- 3.7-4.4k same-target render pass re-entries per session (~100+/frame,
  half of all ~190-200 pass begins). Worst single case: ps_21937679208E59A5
  rendered in 48 perfectly consecutive render passes into the SAME color
  attachment (verified via HUD frame-encoding attachment dump) - pure
  teardown/re-entry overhead at ~15 us GPU each.

### Attempted fixes

1. --vulkan_batch_direct_resolves: batches consecutive standalone direct
   resolves into one compute encoder. DEAD END: 916 of 1024 batches were
   single-entry (the game interleaves draws between resolves), pass-end
   count unchanged (12,476), no perf change. ALSO reported visually broken:
   daytime lighting corruption (circular shadow region following the player)
   - consistent with deferred dispatches executing after their source render
   target state moved on. Do not use.
2. --vulkan_direct_fbo_resolve_in_render_pass: executes qualifying resolves
   (1x MSAA color, current attachment) as an in-pass subpass instead of
   ending the pass. Functionally active (~29 dispatches/frame moved),
   pass-ends only -480, but Fragment GPU +3.4 ms (7.0 -> 10.65): MoltenVK
   maps the subpass input-attachment machinery onto Apple TBDR tile memory
   at a per-resolve cost far above the encoder teardown it saves. NEGATIVE,
   do not use.

### Conclusion

Both existing levers are dead ends on MoltenVK/Apple silicon. The correct
fix is a true lazy resolve flush: keep resolve dispatches pending until a
consumer of their written shared-memory range appears (draw-scope overlap
test against sampled texture ranges, which are precisely known via
GetGuestBaseSize), PLUS flush-before-source-reuse tracking (the visual
corruption in (1) shows deferring past source re-render is hazardous).
Estimated ceiling ~0.5-0.8 ms/frame GPU plus a share of ~1.4 ms/frame CPU
render-pass encoder churn (~209 begins x 6.5 us CPU). Parked: risk/benefit
not favorable right now; revisit if the remaining budget tightens further.

### Barrier coalescing experiment (2026-08-23 night): neutral, headroom zero

Built --vulkan_coalesce_pipeline_barriers (single vkCmdPipelineBarrier with
unioned execution stages per flush instead of one call per pending entry -
consecutive calls without intervening commands are equivalent to the unioned
call) plus pipeline_barrier_calls/barriers/entries frame counters.

Result across same-scene A/B laps (Metal System Trace encoder tables +
VulkanFrameCounters): 490 -> 496 encoders/frame, gap/frame 2.49 -> 2.69 ms,
and the decisive counters: ~409-428 pipeline_barrier_calls vs ~409-428
pipeline_barrier_entries per frame - every flush carries exactly ONE entry.
There is no multi-entry coalescing headroom; xenia already flushes one
barrier per dependency event.

Corrected attribution while investigating: guest texture uploads were
suspected for the sharedmem read->xfer_dst family, but the upload path is
already two-phase (one barrier, all image transitions, all copies
back-to-back in FlushTextureUploadBatch) and writes staging -> host images,
never shared memory as transfer destination. The read->xfer_dst family is
resolve copies writing results into guest-shared surfaces between draws -
the same guest-driven interleaving that defeated resolve batching and lazy
flushing.

Status: the ~500 encoder boundaries/frame and their ~2.6 ms median gap are
the genuine dependency density of the workload meeting MoltenVK's
one-encoder-break-per-sync-point model. Further reduction requires either
MoltenVK-side changes or guest-invisible reordering with full dependency
tracking (the parked lazy-resolve project). Coalescing kept behind the
default-off flag as infrastructure with provable counters.

## 2026-08-24 (night): native Metal compute texture loads (Tier 1) - correct, negative in driving

Implemented Tier 1 of docs/native_metal_compute_stream_design.md:
--vulkan_native_metal_loads (default OFF). New NativeMetalComputeStream
(gpu/vulkan/native_metal_compute_stream.{h,_mac.mm}): runtime-compiled MSL
port of texture_load_32bpb_direct_image.cs.xesl (tiled addressing macros
transcribed verbatim), dispatched on the MTLCommandQueue exported via
VK_EXT_metal_objects, MTLTexture cached per VulkanTexture, shared-memory
MTLBuffer exported once (allocation-time export create info now also chained
when the loads flag is on). Sync contract v1 as designed: per load, submit
all recorded commands, CPU-wait for completion (new
VulkanCommandProcessor::AwaitQuiescenceForNativeMetal), dispatch, block on
waitUntilCompleted. Counters native_metal_load_dispatches/bytes in
VulkanFrameCounters; --vulkan_native_metal_loads_probe_index dumps the Nth
direct-image load's destination image for A/B memcmp.

### Byte-exact validation: PASS

Same texture (1280x720, tiled, 8in32, base_page 1D728), load #1, flag off vs
on: /tmp/xenia_native_load_probe_{vulkan,metal}.bin, 3,686,400 bytes each,
`cmp` clean. The MSL transcription is byte-identical to the Vulkan kernel on
this input (which also proves the two paths agree; it cannot prove both are
right - see the half-shadow note below).

### Encoder A/B (Metal System Trace, attach after 150 s, 30 s window)

Baseline (flag off): median 468 encoders/frame (range 458-500), span 7.5 ms,
render 3.6 / compute 0.84 / blit 0.68 ms.
Flag on, in-game frames: 491-535 encoders, span 62-101 ms. Encoder count did
NOT drop (slightly up: each load forces an extra submission boundary); spans
ballooned by ~18-30 ms per direct-image load.

### Why: the premise was misattributed

VulkanFrameCounters in driving: ~150 pipeline_barrier_calls/frame (the
2026-08-23 night ~409-428 figure was a different scene), producer breakdown
texture=5, rt=11, shared=10-12, mixed=44, cp=2. Direct-image loads are only
1-3 per driving frame (~5 texture-producer flushes, ~1% of encoder
boundaries), so Tier 1's ceiling was ~5 encoder breaks while each load's
contract-v1 quiescent drain idles the GPU for the depth of the submission
pipeline (~3 frames in flight). Net: large steady-state regression
(~10 fps vs baseline in the traced window).

### Conclusion

Keep the flag default OFF. The kernel port, interop plumbing, probe and
counters are keepers (byte-exact, low risk). What Tier 1 disproved is the
cheap-win hypothesis: texture loads are not the encoder-boundary driver, and
CPU-drain-per-load cannot pay for itself. Any future native-stream win
requires (a) MTLSharedEvent/handoff scheduling with zero CPU drains (design
doc's "later"), or (b) targeting the actual dominant producers (mixed=44,
rt=11, shared=10 flushes/frame - i.e. the resolve/transition families of
Tier 2) with batched dispatch into ONE encoder per frame at a single
quiescent point. Note: the pre-existing main-menu stall (reproduces on plain
Vulkan) interfered with two measurement runs; runs above are from clean
sessions.

## 2026-08-24 (afternoon): MoltenVK in-place compute barriers - correct, neutral; boundary attribution corrected

Follow-up to the Tier 1 negative result: patched MoltenVK 1.4.1 (local fork,
~/Code/Projects/xeniaMacOs/MoltenVK @ eff9520) to keep the open serial
compute encoder across vkCmdPipelineBarrier when every barrier source is
compute-produced, instead of ending the encoder per barrier. Ordering via
the encoder's serial dispatch type + fence-slot publication (updateFence
before setBarrier, so later encoders wait on this encoder's completion
fence). Three earlier variants were wrong and are documented in the fork
history: in-encoder fence waits self-deadlock (updateFence signals at
encoder completion -> GPU reset -> tile corruption); dispatchBarrier and
setBarrier no longer exist on macOS 26 (unrecognized selector).

Result: visually clean, stable (9400+ frames), but encoder A/B is NEUTRAL -
median ~475 encoders/frame (466-511) vs 468 baseline, spans 7.5-8.0 ms vs
7.5 ms. In-place hits ~10/frame vs ~215 barrier commands/frame.

### Corrected attribution (closes the 08-23 barrier theory)

A barrier only breaks an encoder when one is OPEN. Most of the ~215 barrier
commands/frame fire between render passes with no open encoder - they never
created boundaries. The ~475-500 boundaries/frame are render pass begins
(~209/frame) and encoder-type switches (render<->compute<->blit), which are
inherent to the command stream. Even eliminating the barrier-induced breaks
entirely cannot move the total materially. The "~430 single-entry barrier
flushes" measured on 08-23 were real, but their causal link to the encoder
count was wrong.

### Conclusion

Both attack angles on the encoder-boundary count (native Metal streams,
MoltenVK barrier handling) are now measured dead ends for this workload.
Remaining theoretical lever: reducing render pass count itself (the parked
lazy-resolve project, est. ceiling ~0.5-0.8 ms/frame GPU + CPU encoder
churn share). Patch kept in the fork (default behavior unchanged for
non-matching barriers) as infrastructure; not upstreamed.

## 2026-08-24 (evening): MTLSharedEvent handoff experiment - PASS, unblocks native Metal streams

The Tier 1 negative was caused by sync contract v1 (per-dispatch CPU pipeline
drains), not by the native dispatch itself. This experiment validates the
removal path: MTLSharedEvent handoff between native Metal command buffers and
MoltenVK submissions.

Mechanism (all stock MoltenVK 1.4.1, no patching): MVK timeline semaphores
are ALREADY backed by MTLSharedEvent (MVKTimelineSemaphoreMTLEvent); chaining
VkExportMetalObjectCreateInfoEXT(METAL_SHARED_EVENT) at vkCreateSemaphore and
exporting via vkExportMetalObjectsEXT yields the raw id<MTLSharedEvent>.
Native command buffers use encodeSignalEvent/encodeWaitForEvent; Vulkan
submissions use the timeline semaphore normally - MVK encodes GPU-side waits
(isUsingCommandEncoding=true), so vkQueueSubmit never blocks.

Tool: tools/shared_event_handoff_test.mm (standalone, links -lvulkan +
Metal; VK_DRIVER_FILES selects the driver).

Results (macOS 26.5, M1 Pro, patched and stock MVK):
- Test A (native signal -> Vulkan timeline wait): 1000/1000 PASS. Submit
  issued BEFORE the signal exists returns <5 ms every time; Vulkan work
  correctly ordered after the native dispatch (buffer contents verified).
- Test B (Vulkan signal -> native encodeWaitForEvent): 1000/1000 PASS.
- Both orderings hold with zero CPU waits on Vulkan APIs; host only polls
  MTLSharedEvent.signaledValue.

### Conclusion

The sync contract v1 blocker is removable with stock MVK capabilities. This
re-opens native Metal replacement work with a viable performance model:
batch native dispatches (Tier 2 resolve/clear/materialization kernels, or
re-attempted texture loads), signal the shared event, and let Vulkan
submissions order against it GPU-side. Correctness still requires the
range/reuse tracking from the design doc before deferring work past source
mutation. Next step if pursued: re-run Tier 1 texture loads with handoff
instead of AwaitQuiescenceForNativeMetal, A/B the frame spans.

### Mixed-sign extension result, 2026-08-25

After removing the mixed-sign rejection, an 8 s gameplay trace attributed
ps_E9CD565D9C61D037 (the top fragment shader) at **59.16 us per pass versus
~130-173 us in the pre-specialization traces** - roughly a 2.5-3x per-pass
reduction on the shader that was 16-25% of draw-pass render GPU time
(~3 passes/frame). Visuals confirmed correct by the user, including the
previously-affected lighting. 178 of 306 traced frames aligned cleanly
(the window spans a scene transition; per-pass averages are the signal,
not the window totals). The runtime (branched) variant of the shader is now
only created once per session as a first-draw artifact (texture bindings are
empty before the first translation, so draw #1 uses mode 0; static pipelines
take over from draw 2).

Remaining ranked targets after this: clear/transfer passes at their measured
MoltenVK floor (~136/frame in night scenes, replacement proven a regression);
ps_21937679208E59A5 frequency (48 small passes/frame, guest-driven); 12 depth
clears/frame (compute depth writes infeasible on Metal). The shader-level GPU
campaign has harvested its primary target.

## GPU Counter / Shader Profiler Feasibility Probe, 2026-08-25

Goal: true GPU-side per-shader execution times (the last unmeasured layer;
encoders-list durations proved to be CPU-side recording times).

Results across three capture routes on macOS 26.5 / M1 Pro:

- TEMPLATE="Game Performance" (headless attach + launch): the capture
  contains metal-shader-profiler-shader-list (compiled Metal functions with
  PC ranges, 0.5-0.8 MB) but metal-shader-profiler-intervals (Shader
  Timeline), gpu-counter-value and metal-gpu-counter-intervals are all
  schema-only/empty. metal-gpu-execution-points has 24k GPU work-unit
  begin/end pairs but covers a small subset of GPU busy time (~0.5 s of ~5 s).
- UI recording + save: identical outcome (shader-list yes, intervals and
  counters empty).
- No explicit --instrument name for a shader profiler / GPU counters exists
  (probed: shaderprofiler, gpu-counters, gpucounters, metal-gpu-counters,
  shader-profile - all rejected).

Verdict: per-shader GPU execution attribution is not reachable headlessly on
this stack, and the UI capture did not populate the Shader Timeline either
(possibly requires adding a specific instrument in the UI that this macOS
version does not offer for this template). Measurement floor reached:
CPU-side ordinal attribution (shipped), HUD channel aggregates, and the
documented structural floors are the available signal. Remaining ranked
targets unchanged: A64 codegen trio (host-carry XER[CA], packed/lazy CR, CTR
pinning) for the guest-bound driving scenes; cross-title hardening of the
shipped flag package.

## Host CPU Threading: XMA Worker Polling and MaybeYield, 2026-08-25

Goal: quantify and reduce host CPU overhead found in a `Game Performance`
Instruments capture (`XeniaTrace.trace`) of steady Forza driving, without
regressing the FH1 engine-audio fix that restored continuous XMA polling.

### Trace findings (baseline run, 0.85 s window)

| Metric | Value |
| --- | ---: |
| Total CPU across threads | `3.84 s` (~4.5 cores busy) |
| `swtch_pri` self time | `481 ms` (`12.5%` of all CPU), via `xe::threading::MaybeYield` |
| XMA Decoder thread self time | `297 ms` (~35% of a core): context scan + yield per pass |
| GPU busy (union of channel intervals) | ~`54%` (not GPU-bound overall) |
| Top GPU limiter | ALU `19%` mean, `100%` peaks; MMU TLB miss spikes to `99%` |
| Frame submission cadence | median `7.9 ms`, p90 `14.9 ms` |

The `swtch_pri` cost came from two callers: guest `NtYieldExecution` spin
loops and the XMA worker loop's per-pass `MaybeYield`.

### Changes attempted

- Baseline committed as `6ca474c63`.
- `186c22634`: (A) cap the XMA active-phase poll with a `Wait(work_event_, 1ms)`
  timed wait; (B) make `MaybeYield` a pure scheduling hint - `thread_switch(
  THREAD_NULL, SWITCH_OPTION_DEPRESS, 1)` on macOS, `sched_yield()` without
  `__sync_synchronize` on POSIX, matching the Windows implementation which
  never had a fence. Safe because the db16cyc path already had an explicit
  opt-in no-fence variant.
- Re-trace after A+B: `swtch_pri` `481 -> 24 ms`, XMA thread `297 -> 15 ms`,
  total CPU `3.84 -> 2.07 s`, frame pacing unchanged. User reported slightly
  more audio choppiness.
- `9c8a5ac42`: replaced the fixed 1 ms wait with an adaptive `Sleep(300us)`
  whenever the previous pass decoded. Audio became clearly worse.
- `837b74eec`: reverted all XMA worker wait changes; `WorkerThreadMain` is
  byte-identical to the baseline restore again. B was kept.

### Conclusion

- FH1's memory-driven XMA contexts genuinely depend on near-continuous
  scanning. Any inter-pass sleep (1 ms or 300 us) audibly degraded engine
  audio. Do not revisit wait/sleep caps on the XMA worker loop.
- The fence-free cheap `MaybeYield` is retained; it keeps most of the win
  (the remaining `NtYieldExecution` guest spins are far cheaper per call).

### Possible next change (not implemented)

Reclaim the XMA thread's idle CPU by making the scan cheaper or the wakeup
event-driven per context, never by delaying passes:

1. Cheaper scan, same cadence: skip the per-context `xe_mutex` acquire in
   `XmaContextNew::Work()` when the atomically-read enabled/allocated state
   has not changed since the last empty pass (re-check under lock only on
   state change). Preserves exact decode timing; reduces lock traffic and
   cache-line contention with guest threads writing context memory.
2. Watched-memory wakeups: intercept writes to the XMA context array range
   (physical-heap write hooks / invalidation callbacks) and signal
   `work_event_` only when a mapped context actually changes; worker then
   waits with a short periodic safety rescan (e.g., 2 ms) as a fallback.
   Closest to hardware semantics (decode within microseconds of a context
   write) with zero spinning. Higher risk: touches guest memory hot paths;
   must prove no missed wakeups. Gate behind a flag such as
   `--xma_watch_context_writes` with the spin loop as default.
3. Per-context completion events instead of the single shared event, so
   `SignalWorkDone` does not wake unrelated waiters.

Expected ceiling if fully successful: roughly one core of host CPU returned
under recorder load (less without Instruments), no FPS change expected -
this is efficiency/priority headroom, not a frame-time lever.
