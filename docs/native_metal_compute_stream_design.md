# Native Metal compute stream - Tier 1 design (texture-load kernels)

Status: IMPLEMENTED 2026-08-24 (--vulkan_native_metal_loads, default OFF).
Byte-exact vs the Vulkan kernel (probe memcmp). A/B result: NEGATIVE in
steady-state driving - see forza_macos_performance_experiments.md 2026-08-24
entry: texture loads are only 1-3/frame (~5 texture-producer barrier flushes)
and the contract-v1 CPU drain costs ~18-30 ms GPU idle per load. Keepers: the
MSL kernel, interop plumbing, probe, counters. A win requires MTLSharedEvent
handoff (no CPU drains) or Tier-2 producers (mixed/rt/shared dominate).
Written 2026-08-23 late evening after the
barrier/encoder investigation; capture the derivation before it evaporates.

## Goal

Replace selected Vulkan compute dispatches (currently via MoltenVK) with
native Metal compute encoded into ONE persistent MTLComputeCommandEncoder,
using dispatchBarrier between phases instead of vkCmdPipelineBarrier (which
MoltenVK turns into an encoder break). First target: the direct-image 32bpp
texture load kernel family.

## Why this can win where the API switch couldn't

Metal compute encoders support in-encoder memory ordering
([encodeBarrier]/dispatchBarrier between dispatches) which Vulkan-on-MVK
cannot express: every vkCmdPipelineBarrier outside a render pass ends the
Metal encoder on Apple silicon (measured: ~430 single-entry barrier flushes
per frame -> ~500 encoder boundaries -> ~2.6 ms/frame median gap).

## Existing building blocks (verified present)

- src/xenia/ui/vulkan/vulkan_metal_interop.{h,cc}: VK_EXT_metal_objects
  export of MTLDevice / MTLCommandQueue / MTLTexture (from VkImage+ImageView)
  / MTLBuffer (from VkDeviceMemory). Officially supported interop.
- Kernel sources in XESL: src/xenia/gpu/shaders/texture_load*.xesl/.xesli,
  compiled offline to SPIR-V headers under shaders/bytecode/vulkan_spirv/.
- Vulkan side entry point: VulkanTextureCache::LoadTextureDataDirectImage
  (vulkan_texture_cache.cc:2648) - eligibility enforced CPU-side (base level,
  unscaled, 2D, k_8_8_8_8 or k_2_10_10_10, storage-capable); writes storage
  image view from shared-memory SSBO; push constants = the load constants
  below; one thread = 8 host pixels along X.

## Kernel semantics to port (32bpb direct image)

Push constants (b0, std140-ish, see texture_load.xesli push_const block):
- u32 is_tiled_3d_endian_scale: bit0 is_tiled, bit1 is_3d, bits2:3 endian_32,
  (bits4..9 resolution scale xy when scaled variant - not in v1)
- u32 guest_offset (bytes), guest_pitch_aligned (blocks),
  guest_z_stride_block_rows_aligned (3D only)
- uint3 size_blocks (host blocks, packed-mip-tile aligned), host_offset,
  host_pitch (bytes), height_texels

Addressing (XeTextureLoadSourceAddress, bytes_per_block_log2=2):
- linear: addr = (x + pitch_aligned*(y + z_stride*z)) << 2
- tiled 2D: guest_position decomposed per texture_address.xesli macros
  (XenosTextureTiledAddressXInMacroXor etc.) - TRANSCRIBE THESE EXACTLY
  from texture_address.xesli + the tiled branch at
  texture_load.xesli:135-166 during implementation; do not improvise.
Local X stride after first 4 blocks: XeTextureLoadLocalXAddressXor(4,2,tiled).

Endian (XeEndianSwap32 per u32): 8in16/8in32 -> byte-pair swap within u16/u32;
16in32/8in32 -> u32 rotate 16.

Output: unpack each u32 via R8G8B8A8 UNorm to float4, imageStore per pixel,
guarded against width%8 (8 stores per invocation, second group of 4 after
adding LocalXAddressXor(4)).

## Sync contract v1 (conservative, correctness first)

Native stream runs ONLY at quiescent points: after the command processor has
awaited completion of prior submissions (existing resource-recycling fence
wait) and before any new MoltenVK commands referencing the destination images
are recorded/submitted. Implementation: caller (texture cache) invokes the
stream where RequestTextures would have dispatched the Vulkan kernel; the
stream enqueues its buffer on the exported MTLCommandQueue and CPU-waits via
[MTLCommandBuffer waitUntilCompleted] before returning (GPU-bound workload -
bounded stall acceptable for v1). Later: batch across draws + MTLSharedEvent
handoff instead of CPU waits.

Hazard note: this contract exists because deferring GPU work past source
mutation produced the batch-resolve lighting corruption (see fragmentation
doc section). Do not relax without range/reuse tracking.

## Integration

- Flag --vulkan_native_metal_loads (default off).
- In LoadTextureDataDirectImage head: if flag && stream ready && kernel
  available for format -> native path, return true; else existing Vulkan path.
- Destination MTLTexture obtained once per image via ExportTexture and cached
  on VulkanTexture (invalidate never - images are persistent).
- Shared memory MTLBuffer via ExportBuffer once at init.
- Counters: native_metal_load_dispatches_this_frame_ +
  native_metal_load_bytes_this_frame_, logged in VulkanFrameCounters.

## Validation protocol

1. Visual parity lap (day + night scenes) flag off vs on.
2. Determinism probe: debug dump of one known texture loaded both ways
   (memcmp) before trusting visuals alone.
3. Encoder-gap A/B using tools/macos_forza_profile.py + xenia_gpu_flame.py:
   expect render->compute gap family and empty compute encoder count to drop;
   VulkanFrameCounters pipeline_barrier_calls should fall by the number of
   replaced loads (~2 barriers each).
4. Only then extend to resolve/clear/materialization kernels (same encoder,
   dispatchBarrier between them - the actual encoder-count win scales there).

## Effort estimate

Kernel port + class + integration: focused day. Tile-addressing transcription
is the risk spot - copy the macros verbatim from texture_address.xesli.
