/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_VULKAN_NATIVE_METAL_COMPUTE_STREAM_H_
#define XENIA_GPU_VULKAN_NATIVE_METAL_COMPUTE_STREAM_H_

#include <cstdint>

namespace xe {
namespace gpu {
namespace vulkan {

// Push constants for the native texture-load kernels. Field order and byte
// layout are identical to TextureCache::LoadConstants (protected there), whose
// std140-compatible layout the MSL flat-scalar struct mirrors exactly; the
// caller memcpy's between them (see the static_asserts in
// vulkan_texture_cache.cc).
struct NativeMetalLoadPushConstants {
  uint32_t is_tiled_3d_endian_scale;
  uint32_t guest_offset;
  uint32_t guest_pitch_aligned;
  uint32_t guest_z_stride_block_rows_aligned;
  uint32_t size_blocks[3];
  uint32_t host_offset;
  // - vector boundary -
  uint32_t host_pitch;
  uint32_t height_texels;
};

// Native Metal compute dispatch of texture-load kernels through
// VK_EXT_metal_objects interop, bypassing MoltenVK command recording.
//
// Tier 1 (this class): the direct-image 32bpp texture load kernel family,
// replacing single vkCmdPipelineBarrier + compute dispatch pairs that each
// break the Metal encoder on Apple silicon.
//
// Sync contract v1: callers must invoke Dispatch* only at quiescent points -
// after all prior Vulkan submissions have been submitted and completed on the
// CPU side (see VulkanTextureCache::LoadTextureDataDirectImageNative), so no
// in-flight MoltenVK submission can mutate the guest memory range or the
// destination image concurrently with the native read/write. Every dispatch
// blocks via [MTLCommandBuffer waitUntilCompleted] before returning; do NOT
// relax this without the range/reuse tracking described in
// docs/native_metal_compute_stream_design.md.
//
// The implementation lives in native_metal_compute_stream_mac.mm (Objective-
// C++); call sites are guarded by XE_PLATFORM_MAC, matching the
// vulkan_native_present convention.
class NativeMetalComputeStream {
 public:
  NativeMetalComputeStream() = default;
  ~NativeMetalComputeStream();

  NativeMetalComputeStream(const NativeMetalComputeStream&) = delete;
  NativeMetalComputeStream& operator=(const NativeMetalComputeStream&) = delete;

  // metal_device / metal_command_queue are MTLDevice / MTLCommandQueue handles
  // exported from VulkanMetalInterop (the MoltenVK graphics/compute queue).
  // Compiles the MSL library and creates pipeline states lazily-safe: returns
  // false if compilation fails, in which case callers must fall back to the
  // Vulkan path.
  bool Initialize(void* metal_device, void* metal_command_queue);
  void Shutdown();
  bool is_initialized() const { return initialized_; }

  // Exports (once) and caches the id<MTLBuffer> for the shared memory
  // allocation. Returns nullptr if the export fails (for instance when the
  // allocation was not created with VkExportMetalObjectCreateInfoEXT).
  bool SetSharedMemoryMetalBuffer(void* mtl_buffer);
  void* shared_memory_mtl_buffer() const { return shared_memory_mtl_buffer_; }

  // Dispatches xe_texture_load_32bpb_direct_image (R8G8B8A8 storage image,
  // one thread = 8 host pixels) and blocks until completion. Push constants
  // are byte-identical to the Vulkan path's LoadConstants except that
  // guest_offset must carry the base page offset normally present in the
  // source descriptor.
  // Returns false on failure - the caller must fall back to the Vulkan
  // dispatch for this texture.
  bool DispatchTextureLoad32bpbDirectImage(
      void* dest_mtl_texture,
      const NativeMetalLoadPushConstants& load_constants,
      uint32_t group_count_x, uint32_t group_count_y);

 private:
  bool initialized_ = false;
  void* metal_device_ = nullptr;         // id<MTLDevice>, borrowed.
  void* metal_command_queue_ = nullptr;  // id<MTLCommandQueue>, borrowed.
  void* shared_memory_mtl_buffer_ = nullptr;  // id<MTLBuffer>, retained here.
  // Opaque implementation object (MTLLibrary + MTLComputePipelineStates),
  // defined in native_metal_compute_stream_mac.mm.
  void* impl_ = nullptr;
};

}  // namespace vulkan
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_VULKAN_NATIVE_METAL_COMPUTE_STREAM_H_
