# Native Metal backend on macOS

The native Metal backend is an opt-in backend for Apple Silicon on macOS 15 or
newer. It was ported from the Xenios `xenios` branch at commit `87b176a07`, with
the shared GPU, Vulkan, frame-tracing, ARM64, and macOS surface code in this tree
merged rather than replaced.

The rendering path is Xenos microcode to the existing DXBC translator, DXBC to
DXIL through `dxilconv`, DXIL to Metal IR through Apple Metal Shader Converter,
then cached Metal functions and render pipeline states. Vulkan through MoltenVK
remains the default and permanent fallback during the compatibility rollout.

## Building and running

Install Xcode and its separately distributed Metal toolchain, if necessary:

```sh
xcodebuild -downloadComponent MetalToolchain
```

Configure and build the arm64 target normally. The build compiles helper
metallibs into the build directory and builds only the required `dxilconv`
target with two nested build jobs. The executable is not an application bundle;
`libmetalirconverter.dylib` and `libdxilconv.dylib` are copied beside it and are
resolved through `@executable_path`.

Select Metal explicitly:

```sh
./build/bin/macOS/Release/xenia_canary --gpu=metal
```

Use `--gpu=vulkan` to return to the current tuned MoltenVK backend, or
`--gpu=null` for the null graphics backend.

## Configuration

The correctness defaults enable `metal_direct_host_resolve`,
`metal_shader_disk_cache`, `metal_pipeline_binary_archive`, Metal heaps, private
texture storage, and blit uploads. Pipeline creation uses an automatic worker
count; set `metal_pipeline_creation_threads=0` for synchronous diagnostic
compilation. `metal_force_bc_decompress` enables the BC-format debug fallback.

Presentation keeps `metal_presenter_use_metalfx=false`. Retina drawable sizing
uses the existing `macos_surface_high_dpi` setting. Ten-bit guest output and
tearing controls are exposed as `metal_presenter_force_10bpc` and
`metal_allow_tearing`.

Metal shader artifacts, pipeline descriptions, and binary archives are stored
under the normal per-title Xenia cache root, below a `metal/<device>/<abi>`
directory. Cache entries include the converter, translator, root-signature,
device, OS target, and pipeline ABI information; incompatible or corrupt entries
are rejected and rebuilt.

## Regression baseline

The tuned Vulkan/MoltenVK Forza baseline recorded before this port is 28.52 ms
average GPU time, 44.14 ms average frame interval, and 41.667 ms median frame
interval. Treat its rendered output, frame traces, screenshots, resolve behavior,
and counters as the reference when validating Metal or changing shared GPU code.
Metal remains opt-in until deterministic trace comparisons, a 30-minute live
Forza run, and the Vulkan regression profile have been repeated successfully on
the target machine.

## Validation and diagnostics

Enable the Metal API validation layer from Xcode's scheme or the standard Metal
validation environment variables. `metal_presenter_debug_markers` adds presenter
markers, and `metal_backend_telemetry` reports backend decision counters. Logs
identify the selected device, supported GPU family, converter status, cache
state, and backend.

Known rollout limitations are Apple Silicon and macOS 15+ only. Intel macOS,
iOS, Metal 4, MetalFX as part of the correctness path, and Xenios preview/native
MSL work are outside this port. The guest-visible ZPD policy intentionally
remains the current shared fake-query mode while the native Metal visibility
pool is available for later policy work. Keep Vulkan as the fallback for any
title with shader conversion failures, visual differences, or Metal validation
errors.
