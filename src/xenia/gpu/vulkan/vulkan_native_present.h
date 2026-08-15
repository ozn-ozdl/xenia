/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_VULKAN_VULKAN_NATIVE_PRESENT_H_
#define XENIA_GPU_VULKAN_VULKAN_NATIVE_PRESENT_H_

#include <cstdint>

// C-linkage bridge from C++ Vulkan code to Metal Objective-C present blit.
// Avoids the Vulkan/MoltenVK gamma render pass overhead by using a Metal
// blit or compute command encoder directly.
#if defined(__OBJC__) || defined(__cplusplus)
extern "C" {
#endif

// Blits source MTLTexture to dest MTLTexture using native Metal.
// Auto-detects pixel format compatibility:
//  - Same format: uses a fast MTLBlitCommandEncoder (hardware copy).
//  - Different format: uses a compute shader with format conversion
//    (BGRA<->RGBA swap, sRGB encode/decode).
//
// metal_command_queue: MTLCommandQueue handle from VulkanMetalInterop.
// source_texture:      MTLTexture exported from the swap source VkImage.
// dest_texture:        MTLTexture exported from the guest output VkImage.
// width, height:       Dimensions of the blit in pixels.
// force_swap_rb:       Authoritative R<->B channel swap, taken from the swap
//                      texture VkImageView's component swizzle (the Metal
//                      export does not carry view swizzles). NOT derived from
//                      pixel format byte order - shader sampling normalizes
//                      channel order, and the hardware blit path is only used
//                      for identical source/destination formats.
// wait_for_completion: If true (default), blocks until the GPU completes the
//                      blit. If false, commits the command buffer and returns
//                      immediately - the caller must ensure the destination
//                      is consumed in queue order on the same MTLCommandQueue
//                      and that the source/destination lifetimes are covered
//                      by the submission that follows.
//
// Returns true on success.
bool MetalNativePresentBlit(void* metal_command_queue,
                            void* source_texture,
                            void* dest_texture,
                            uint32_t width, uint32_t height,
                            bool force_swap_rb,
                            bool wait_for_completion = true);

// Clears an MTLTexture to a solid color using a native Metal blit encoder.
// Faster than a Vulkan render pass for simple clears.
//
// metal_command_queue: MTLCommandQueue handle from VulkanMetalInterop.
// texture:             MTLTexture to clear.
// width, height:       Dimensions to clear.
// r, g, b, a:          Clear color (0.0 - 1.0).
//
// Returns true on success.
bool MetalNativeClearTexture(void* metal_command_queue,
                             void* texture,
                             uint32_t width, uint32_t height,
                             float r, float g, float b, float a);

// Resolves a multisampled source MTLTexture to a single-sampled dest
// MTLTexture using a native Metal render pass. Bypasses MoltenVK render
// pass resolve overhead.
//
// metal_command_queue: MTLCommandQueue handle from VulkanMetalInterop.
// source_texture:      Multisampled MTLTexture.
// dest_texture:        Single-sampled MTLTexture (resolve target).
// width, height:       Dimensions of the resolve in pixels.
//
// Returns true on success.
bool MetalNativeResolveTexture(void* metal_command_queue,
                               void* source_texture,
                               void* dest_texture,
                               uint32_t width, uint32_t height);

// Upscales a source MTLTexture to a larger dest MTLTexture using MetalFX
// spatial scaling (requires macOS 13.0+). Falls back to a bilinear blit
// if MetalFX is unavailable. The source and dest pixel formats must match.
//
// metal_command_queue: MTLCommandQueue handle from VulkanMetalInterop.
// source_texture:      Source MTLTexture (lower resolution).
// dest_texture:        Dest MTLTexture (higher resolution).
// src_width, src_height:     Source dimensions in pixels.
// dst_width, dst_height:     Destination dimensions in pixels.
// color_processing_mode: 0=perceptual, 1=linear.
//
// Returns true on success.
bool MetalNativeUpscaleTexture(void* metal_command_queue,
                               void* source_texture,
                               void* dest_texture,
                               uint32_t src_width, uint32_t src_height,
                               uint32_t dst_width, uint32_t dst_height,
                               uint32_t color_processing_mode);

#if defined(__OBJC__) || defined(__cplusplus)
}
#endif

#endif  // XENIA_GPU_VULKAN_VULKAN_NATIVE_PRESENT_H_
