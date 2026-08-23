/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/vulkan/native_metal_compute_stream.h"

#include "xenia/base/logging.h"

#import <Metal/Metal.h>

// ---------------------------------------------------------------------------
// Native Metal compute stream - Tier 1: direct-image 32bpp texture loads.
//
// The MSL below is a verbatim port of
//   src/xenia/gpu/shaders/texture_load_32bpb_direct_image.cs.xesl
// (+ texture_load.xesli, texture_address.xesli, endian.xesli,
// pixel_formats.xesli).
// The tiled addressing math is transcribed token-for-token - do NOT simplify
// it (a wrong XOR here previously caused shadow-blob corruption).
//
// Differences from the Vulkan/SPIR-V path are structural only:
//  - Push constants are declared as flat scalars so the Metal struct layout is
//    byte-identical to gpu::LoadConstants (its size_blocks[3] C array is
//    contiguous at offsets 16..27, matching std140 uvec3 placement).
//  - guest_offset carries the base page byte offset normally placed in the
//    source SSBO descriptor offset.
// ---------------------------------------------------------------------------

namespace xe {
namespace gpu {
namespace vulkan {
namespace {

const char* kTextureLoadKernelSource = R"msl(
#include <metal_stdlib>
using namespace metal;

// ---- texture_address.xesli ----
#define XENOS_TEXTURE_MACRO_TILE_WIDTH_LOG2 5
#define XENOS_TEXTURE_MACRO_TILE_HEIGHT_2D_LOG2 5
#define XENOS_TEXTURE_MACRO_TILE_HEIGHT_3D_LOG2 4
#define XENOS_TEXTURE_MACRO_TILE_DEPTH_LOG2 2

int XenosTextureTiledAddressCombine(const int outer_inner_bytes, const int bank,
                                    const int pipe, const int y_lsb) {
  return (y_lsb << 4) | (pipe << 6) | (bank << 11) | (outer_inner_bytes & 0xF) |
         (((outer_inner_bytes >> 4) & 0x1) << 5) |
         (((outer_inner_bytes >> 5) & 0x7) << 8) |
         (outer_inner_bytes >> 8 << 12);
}

int XenosTextureTiledAddress2D(const int2 p, const uint pitch_macro_tiles,
                               const uint bytes_per_block_log2) {
  const int outer_blocks =
      ((p.y >> XENOS_TEXTURE_MACRO_TILE_HEIGHT_2D_LOG2) *
           int(pitch_macro_tiles) +
       (p.x >> XENOS_TEXTURE_MACRO_TILE_WIDTH_LOG2))
      << 6;
  const int inner_blocks = (((p.y >> 1) & 0x7) << 3) | (p.x & 0x7);
  const int outer_inner_bytes = (outer_blocks | inner_blocks)
                                << bytes_per_block_log2;
  const int bank = (p.y >> 4) & 0x1;
  const int pipe = ((p.x >> 3) & 0x3) ^ (((p.y >> 3) & 0x1) << 1);
  return XenosTextureTiledAddressCombine(outer_inner_bytes, bank, pipe,
                                         p.y & 1);
}

int XenosTextureTiledAddress3D(const int3 p, const uint pitch_macro_tiles,
                               const uint height_macro_tiles,
                               const uint bytes_per_block_log2) {
  const int outer_blocks =
      ((((p.z >> XENOS_TEXTURE_MACRO_TILE_DEPTH_LOG2) *
             int(height_macro_tiles) +
         (p.y >> XENOS_TEXTURE_MACRO_TILE_HEIGHT_3D_LOG2)) *
        int(pitch_macro_tiles)) +
       (p.x >> XENOS_TEXTURE_MACRO_TILE_WIDTH_LOG2))
      << 7;
  const int inner_blocks =
      ((p.z & 0x3) << 5) | (((p.y >> 1) & 0x3) << 3) | (p.x & 0x7);
  const int outer_inner_bytes = (outer_blocks | inner_blocks)
                                << bytes_per_block_log2;
  const int bank = ((p.y >> 3) ^ (p.z >> 2)) & 0x1;
  const int pipe = ((p.x >> 3) & 0x3) ^ (bank << 1);
  return XenosTextureTiledAddressCombine(outer_inner_bytes, bank, pipe,
                                         p.y & 1);
}

// XOR to apply to the tiled address to flip the bits corresponding to the given
// X coordinate bits within the width of a macro tile.
// Note that in a tiled address, bit 7 is X[4] ^ Y[3] ^ Z[2], not X[4] alone.
int XenosTextureTiledAddressXInMacroXor(const int x,
                                        const uint bytes_per_block_log2) {
  return XenosTextureTiledAddressCombine((x & 0x7) << bytes_per_block_log2, 0,
                                         (x >> 3) & 0x3, 0);
}

// ---- texture_load.xesli (unscaled variant) ----
struct XeTextureLoadInfo {
  bool is_tiled;
  bool is_3d;
  uint endian_32;
  uint guest_offset;
  uint guest_pitch_aligned;
  uint guest_z_stride_block_rows_aligned;
  uint size_blocks_x;
  uint size_blocks_y;
  uint size_blocks_z;
  uint host_offset;
  uint host_pitch;
  uint height_texels;
};

// Push constants, flat-scalar layout matching gpu::LoadConstants exactly.
struct TextureLoadPushConsts {
  uint xe_texture_load_is_tiled_3d_endian_scale;  // 0
  uint xe_texture_load_guest_offset;              // 4
  uint xe_texture_load_guest_pitch_aligned;       // 8
  uint xe_texture_load_guest_z_stride_block_rows_aligned;  // 12
  uint xe_texture_load_size_blocks_x;             // 16
  uint xe_texture_load_size_blocks_y;             // 20
  uint xe_texture_load_size_blocks_z;             // 24
  uint xe_texture_load_host_offset;               // 28
  uint xe_texture_load_host_pitch;                // 32
  uint xe_texture_load_height_texels;             // 36
};

uint XeTextureLoadSourceAddress(const XeTextureLoadInfo load_info,
                                const uint3 host_position,
                                const uint bytes_per_block_log2) {
  uint address;
  uint3 guest_position = host_position;
  if (!load_info.is_tiled) {
    address = (guest_position.x +
               load_info.guest_pitch_aligned *
                   (guest_position.y +
                    load_info.guest_z_stride_block_rows_aligned *
                        guest_position.z))
              << bytes_per_block_log2;
  } else {
    if (load_info.is_3d) {
      address = uint(XenosTextureTiledAddress3D(
          int3(guest_position),
          load_info.guest_pitch_aligned >>
              XENOS_TEXTURE_MACRO_TILE_WIDTH_LOG2,
          load_info.guest_z_stride_block_rows_aligned >>
              XENOS_TEXTURE_MACRO_TILE_HEIGHT_3D_LOG2,
          bytes_per_block_log2));
    } else {
      address = uint(XenosTextureTiledAddress2D(
          int2(guest_position.xy),
          load_info.guest_pitch_aligned >>
              XENOS_TEXTURE_MACRO_TILE_WIDTH_LOG2,
          bytes_per_block_log2));
    }
  }
  address += load_info.guest_offset;
  return address;
}

uint XeTextureLoadLocalXAddressXor(const uint x,
                                   const uint bytes_per_block_log2,
                                   const bool is_tiled) {
  uint x_address_xor;
  if (is_tiled) {
    x_address_xor =
        uint(XenosTextureTiledAddressXInMacroXor(int(x), bytes_per_block_log2));
  } else {
    x_address_xor = x << bytes_per_block_log2;
  }
  return x_address_xor;
}

// ---- endian.xesli ----
constant uint kXenosEndian_None = 0u;
constant uint kXenosEndian_8in16 = 1u;
constant uint kXenosEndian_8in32 = 2u;
constant uint kXenosEndian_16in32 = 3u;

// Can also swap two packed 16-bit values.
uint4 XeEndianSwap32(uint4 value, uint endian) {
  if (endian == kXenosEndian_8in16 || endian == kXenosEndian_8in32) {
    value = ((value & 0x00FF00FFu) << 8u) | ((value & 0xFF00FF00u) >> 8u);
  }
  if (endian == kXenosEndian_8in32 || endian == kXenosEndian_16in32) {
    value = (value << 16u) | (value >> 16u);
  }
  return value;
}

// ---- pixel_formats.xesli ----
float4 XeUnpackR8G8B8A8UNorm(uint p) {
  return float4((uint4(p) >> uint4(0u, 8u, 16u, 24u)) & 255u) *
         (1.0f / 255.0f);
}

// ---- texture_load_32bpb_direct_image.cs.xesl ----
// 128 threads per group laid out as 4x32 (one guest tile along Y),
// one thread = 8 consecutive host blocks (pixels) along X starting at
// in_global_thread_id.x << 3.
kernel void xe_texture_load_32bpb_direct_image(
    constant TextureLoadPushConsts& push_consts [[buffer(0)]],
    texture2d<float, access::write> xe_texture_load_dest_image [[texture(0)]],
    const device uchar* xe_texture_load_source [[buffer(1)]],
    uint3 in_global_thread_id [[thread_position_in_grid]]) {
  XeTextureLoadInfo load_info;
  uint is_tiled_3d_endian_scale = push_consts.xe_texture_load_is_tiled_3d_endian_scale;
  load_info.is_tiled = (is_tiled_3d_endian_scale & 1u) != 0u;
  load_info.is_3d = (is_tiled_3d_endian_scale & (1u << 1u)) != 0u;
  load_info.endian_32 = (is_tiled_3d_endian_scale >> 2u) & 3u;
  load_info.guest_offset = push_consts.xe_texture_load_guest_offset;
  load_info.guest_pitch_aligned = push_consts.xe_texture_load_guest_pitch_aligned;
  load_info.guest_z_stride_block_rows_aligned =
      push_consts.xe_texture_load_guest_z_stride_block_rows_aligned;
  load_info.size_blocks_x = push_consts.xe_texture_load_size_blocks_x;
  load_info.size_blocks_y = push_consts.xe_texture_load_size_blocks_y;
  load_info.size_blocks_z = push_consts.xe_texture_load_size_blocks_z;
  load_info.host_offset = push_consts.xe_texture_load_host_offset;
  load_info.host_pitch = push_consts.xe_texture_load_host_pitch;
  load_info.height_texels = push_consts.xe_texture_load_height_texels;

  uint3 block_index = in_global_thread_id << uint3(3u, 0u, 0u);
  uint2 size_blocks = uint2(load_info.size_blocks_x, load_info.size_blocks_y);
  if (any(block_index.xy >= size_blocks)) {
    return;
  }
  uint2 pixel_base = uint2(block_index.x, block_index.y);
  uint block_offset_guest =
      XeTextureLoadSourceAddress(load_info, block_index, 2u);
  // 16-byte aligned by construction: for both linear and tiled addressing the
  // low bits of the block offset are X[1:0] << 2, which are zero at
  // pixel_base.x % 8 == 0, and the second-half XOR preserves this.
  uint4 guest_blocks = XeEndianSwap32(
      *(const device uint4*)(xe_texture_load_source + block_offset_guest),
      load_info.endian_32);
  // 8 pixels per invocation; guard every store because the texture width may
  // not be a multiple of 8 (the buffer path instead relies on host row pitch
  // padding, which imageStore cannot overrun).
  if (pixel_base.x < size_blocks.x) {
    xe_texture_load_dest_image.write(XeUnpackR8G8B8A8UNorm(guest_blocks.x),
                                     pixel_base);
  }
  if (pixel_base.x + 1u < size_blocks.x) {
    xe_texture_load_dest_image.write(XeUnpackR8G8B8A8UNorm(guest_blocks.y),
                                     pixel_base + uint2(1u, 0u));
  }
  if (pixel_base.x + 2u < size_blocks.x) {
    xe_texture_load_dest_image.write(XeUnpackR8G8B8A8UNorm(guest_blocks.z),
                                     pixel_base + uint2(2u, 0u));
  }
  if (pixel_base.x + 3u < size_blocks.x) {
    xe_texture_load_dest_image.write(XeUnpackR8G8B8A8UNorm(guest_blocks.w),
                                     pixel_base + uint2(3u, 0u));
  }
  block_offset_guest +=
      XeTextureLoadLocalXAddressXor(4u, 2u, load_info.is_tiled);
  guest_blocks = XeEndianSwap32(
      *(const device uint4*)(xe_texture_load_source + block_offset_guest),
      load_info.endian_32);
  if (pixel_base.x + 4u < size_blocks.x) {
    xe_texture_load_dest_image.write(XeUnpackR8G8B8A8UNorm(guest_blocks.x),
                                     pixel_base + uint2(4u, 0u));
  }
  if (pixel_base.x + 5u < size_blocks.x) {
    xe_texture_load_dest_image.write(XeUnpackR8G8B8A8UNorm(guest_blocks.y),
                                     pixel_base + uint2(5u, 0u));
  }
  if (pixel_base.x + 6u < size_blocks.x) {
    xe_texture_load_dest_image.write(XeUnpackR8G8B8A8UNorm(guest_blocks.z),
                                     pixel_base + uint2(6u, 0u));
  }
  if (pixel_base.x + 7u < size_blocks.x) {
    xe_texture_load_dest_image.write(XeUnpackR8G8B8A8UNorm(guest_blocks.w),
                                     pixel_base + uint2(7u, 0u));
  }
}
)msl";

struct StreamImpl {
  id<MTLLibrary> library = nil;
  id<MTLComputePipelineState> pso_texture_load_32bpb_direct_image = nil;
};

}  // namespace

NativeMetalComputeStream::~NativeMetalComputeStream() { Shutdown(); }

bool NativeMetalComputeStream::Initialize(void* metal_device,
                                          void* metal_command_queue) {
  Shutdown();
  @autoreleasepool {
    id<MTLDevice> device = (__bridge id<MTLDevice>)metal_device;
    id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)metal_command_queue;
    if (!device || !queue) {
      return false;
    }

    NSError* error = nil;
    NSString* source = [NSString stringWithUTF8String:kTextureLoadKernelSource];
    id<MTLLibrary> library = [device newLibraryWithSource:source
                                                  options:nil
                                                    error:&error];
    if (!library) {
      XELOGE("NativeMetalComputeStream: MSL compilation failed: %s",
             error.localizedDescription.UTF8String ?: "unknown error");
      return false;
    }

    id<MTLFunction> function =
        [library newFunctionWithName:@"xe_texture_load_32bpb_direct_image"];
    if (!function) {
      XELOGE("NativeMetalComputeStream: kernel function lookup failed");
      [library release];
      return false;
    }
    id<MTLComputePipelineState> pipeline_state =
        [device newComputePipelineStateWithFunction:function error:&error];
    [function release];
    if (!pipeline_state) {
      XELOGE("NativeMetalComputeStream: pipeline state creation failed: %s",
             error.localizedDescription.UTF8String ?: "unknown error");
      [library release];
      return false;
    }

    auto* impl = new StreamImpl;
    impl->library = library;
    impl->pso_texture_load_32bpb_direct_image = pipeline_state;
    impl_ = impl;
    metal_device_ = metal_device;
    metal_command_queue_ = metal_command_queue;
    initialized_ = true;
    XELOGI("NativeMetalComputeStream initialized "
           "(xe_texture_load_32bpb_direct_image)");
    return true;
  }
}

void NativeMetalComputeStream::Shutdown() {
  if (shared_memory_mtl_buffer_) {
    [(__bridge id)shared_memory_mtl_buffer_ release];
    shared_memory_mtl_buffer_ = nullptr;
  }
  if (impl_) {
    auto* impl = static_cast<StreamImpl*>(impl_);
    [impl->pso_texture_load_32bpb_direct_image release];
    [impl->library release];
    delete impl;
    impl_ = nullptr;
  }
  metal_device_ = nullptr;
  metal_command_queue_ = nullptr;
  initialized_ = false;
}

bool NativeMetalComputeStream::SetSharedMemoryMetalBuffer(void* mtl_buffer) {
  if (shared_memory_mtl_buffer_) {
    return true;
  }
  if (!mtl_buffer) {
    return false;
  }
  // Balance whatever ownership the exporter handed out with our own retain;
  // released in Shutdown.
  [(__bridge id)mtl_buffer retain];
  shared_memory_mtl_buffer_ = mtl_buffer;
  return true;
}

bool NativeMetalComputeStream::DispatchTextureLoad32bpbDirectImage(
    void* dest_mtl_texture,
    const NativeMetalLoadPushConstants& load_constants,
    uint32_t group_count_x, uint32_t group_count_y) {
  if (!initialized_) {
    return false;
  }
  @autoreleasepool {
    auto* impl = static_cast<StreamImpl*>(impl_);
    id<MTLCommandQueue> queue =
        (__bridge id<MTLCommandQueue>)metal_command_queue_;
    id<MTLTexture> dest_texture = (__bridge id<MTLTexture>)dest_mtl_texture;
    id<MTLBuffer> source_buffer =
        (__bridge id<MTLBuffer>)shared_memory_mtl_buffer_;
    if (!queue || !dest_texture || !source_buffer || !impl ||
        !impl->pso_texture_load_32bpb_direct_image) {
      return false;
    }

    id<MTLCommandBuffer> command_buffer = [queue commandBuffer];
    if (!command_buffer) {
      return false;
    }
    command_buffer.label = @"XeniaNativeTextureLoads";

    id<MTLComputeCommandEncoder> encoder = [command_buffer computeCommandEncoder];
    if (!encoder) {
      return false;
    }
    encoder.label = @"XeniaTextureLoad32bpbDirectImage";

    [encoder setComputePipelineState:impl->pso_texture_load_32bpb_direct_image];
    [encoder setBytes:&load_constants
                length:sizeof(NativeMetalLoadPushConstants)
              atIndex:0];
    [encoder setTexture:dest_texture atIndex:0];
    [encoder setBuffer:source_buffer offset:0 atIndex:1];

    // Group geometry identical to the Vulkan path: LOCAL_SIZE_X/Y/Z = 4/32/1
    // (texture_load.xesli), group counts computed by the caller from the same
    // constants.
    MTLSize threadgroups = MTLSizeMake(group_count_x, group_count_y, 1);
    MTLSize threads_per_threadgroup = MTLSizeMake(4, 32, 1);
    [encoder dispatchThreadgroups:threadgroups
            threadsPerThreadgroup:threads_per_threadgroup];
    [encoder endEncoding];

    [command_buffer commit];
    // Sync contract v1: CPU-wait before returning - the caller must be able to
    // assume the destination image contents are final and visible to any
    // subsequently submitted MoltenVK work.
    [command_buffer waitUntilCompleted];
    if (command_buffer.status == MTLCommandBufferStatusError) {
      XELOGE("Native Metal texture load command buffer failed: %s",
             command_buffer.error.localizedDescription.UTF8String
                 ?: "unknown error");
      return false;
    }
    return true;
  }
}

}  // namespace vulkan
}  // namespace gpu
}  // namespace xe
