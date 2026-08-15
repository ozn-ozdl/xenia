/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/vulkan/vulkan_native_present.h"

#import <Metal/Metal.h>

// ---------------------------------------------------------------------------
// Embedded Metal Shading Language source for format-converting texture copy.
// Ported from XeniOS MetalPresenter::EnsureCopyTextureConvertPipelines.
// Metal's blit encoder requires identical pixel formats; this kernel handles
// BGRA<->RGBA channel swap and sRGB encode/decode when formats differ.
// ---------------------------------------------------------------------------
static const char* kCopyConvertKernelSource = R"(
#include <metal_stdlib>
using namespace metal;

struct CopyConstants {
  uint width;
  uint height;
  uint slice;
  uint flags;
};

constant uint kCopyFlagSwapRB     = 1u;
constant uint kCopyFlagDecodeSRGB = 2u;
constant uint kCopyFlagEncodeSRGB = 4u;

float3 SrgbToLinear(float3 c) {
  float3 lo = c / 12.92;
  float3 hi = pow((c + 0.055) / 1.055, float3(2.4));
  return select(hi, lo, c <= 0.04045);
}

float3 LinearToSrgb(float3 c) {
  c = clamp(c, 0.0, 1.0);
  float3 lo = c * 12.92;
  float3 hi = 1.055 * pow(c, float3(1.0 / 2.4)) - 0.055;
  return select(hi, lo, c <= 0.0031308);
}

kernel void xe_copy_texture_convert_2d(
    texture2d<float, access::read>  src [[texture(0)]],
    texture2d<float, access::write> dst [[texture(1)]],
    constant CopyConstants& c      [[buffer(0)]],
    uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= c.width || gid.y >= c.height) return;
  float4 v = src.read(gid);
  if (c.flags & kCopyFlagSwapRB)     v = v.bgra;
  if (c.flags & kCopyFlagDecodeSRGB) v.rgb = SrgbToLinear(v.rgb);
  if (c.flags & kCopyFlagEncodeSRGB) v.rgb = LinearToSrgb(v.rgb);
  dst.write(v, gid);
}

kernel void xe_copy_texture_convert_2d_array(
    texture2d_array<float, access::read>  src [[texture(0)]],
    texture2d<float, access::write>       dst [[texture(1)]],
    constant CopyConstants& c             [[buffer(0)]],
    uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= c.width || gid.y >= c.height) return;
  float4 v = src.read(gid, c.slice);
  if (c.flags & kCopyFlagSwapRB)     v = v.bgra;
  if (c.flags & kCopyFlagDecodeSRGB) v.rgb = SrgbToLinear(v.rgb);
  if (c.flags & kCopyFlagEncodeSRGB) v.rgb = LinearToSrgb(v.rgb);
  dst.write(v, gid);
}
)";

// ---------------------------------------------------------------------------
// Cached pipeline states, compiled lazily on first use.
// ---------------------------------------------------------------------------
static id<MTLComputePipelineState> g_copyConvertPipeline2D = nil;
static id<MTLComputePipelineState> g_copyConvertPipeline2DArray = nil;
static dispatch_once_t g_copyConvertOnce;

static const uint32_t kCopyFlagSwapRB     = 1u;
static const uint32_t kCopyFlagDecodeSRGB = 2u;
static const uint32_t kCopyFlagEncodeSRGB = 4u;

static void EnsureCopyConvertPipelines(id<MTLDevice> device) {
  dispatch_once(&g_copyConvertOnce, ^{
    NSError* error = nil;
    id<MTLLibrary> library =
        [device newLibraryWithSource:[NSString stringWithUTF8String:kCopyConvertKernelSource]
                             options:nil
                               error:&error];
    if (!library) {
      NSLog(@"xenia MetalPresent: failed to compile copy-convert library: %@",
            error);
      return;
    }
    id<MTLFunction> fn2d =
        [library newFunctionWithName:@"xe_copy_texture_convert_2d"];
    id<MTLFunction> fn2dArr =
        [library newFunctionWithName:@"xe_copy_texture_convert_2d_array"];
    if (fn2d) {
      g_copyConvertPipeline2D =
          [device newComputePipelineStateWithFunction:fn2d error:&error];
      if (!g_copyConvertPipeline2D) {
        NSLog(@"xenia MetalPresent: failed to create 2D convert pipeline: %@",
              error);
      }
      [fn2d release];
    }
    if (fn2dArr) {
      NSError* error2 = nil;
      g_copyConvertPipeline2DArray =
          [device newComputePipelineStateWithFunction:fn2dArr error:&error2];
      if (!g_copyConvertPipeline2DArray) {
        NSLog(@"xenia MetalPresent: failed to create 2D-array convert pipeline: %@",
              error2);
      }
      [fn2dArr release];
    }
    [library release];
  });
}

// ---------------------------------------------------------------------------
// Helper: detect if a Metal pixel format is sRGB.
// ---------------------------------------------------------------------------
static bool IsSRGBFormat(MTLPixelFormat fmt) {
  switch (fmt) {
    case MTLPixelFormatRGBA8Unorm_sRGB:
    case MTLPixelFormatBGRA8Unorm_sRGB:
      return true;
#ifdef MTLPixelFormatRGB10A2Unorm_sRGB
    case MTLPixelFormatRGB10A2Unorm_sRGB:
      return true;
#endif
    default:
      return false;
  }
}

// ---------------------------------------------------------------------------
// Helper: strip the sRGB suffix from a Metal pixel format.
// ---------------------------------------------------------------------------
static MTLPixelFormat LinearFormatForSRGB(MTLPixelFormat fmt) {
  switch (fmt) {
    case MTLPixelFormatRGBA8Unorm_sRGB:
      return MTLPixelFormatRGBA8Unorm;
    case MTLPixelFormatBGRA8Unorm_sRGB:
      return MTLPixelFormatBGRA8Unorm;
#ifdef MTLPixelFormatRGB10A2Unorm_sRGB
    case MTLPixelFormatRGB10A2Unorm_sRGB:
      return MTLPixelFormatRGB10A2Unorm;
#endif
    default:
      return fmt;
  }
}

// ===========================================================================
// MetalNativePresentBlit
// ===========================================================================
bool MetalNativePresentBlit(void* metal_command_queue,
                            void* source_texture,
                            void* dest_texture,
                            uint32_t width, uint32_t height,
                            bool force_swap_rb,
                            bool wait_for_completion) {
  @autoreleasepool {
    id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)metal_command_queue;
    id<MTLTexture> src = (__bridge id<MTLTexture>)source_texture;
    id<MTLTexture> dst = (__bridge id<MTLTexture>)dest_texture;

    if (!queue || !src || !dst || !width || !height) {
      return false;
    }

    id<MTLCommandBuffer> cmd = [queue commandBuffer];
    if (!cmd) {
      return false;
    }
    cmd.label = @"XeniaNativePresent";

    MTLPixelFormat srcFormat = src.pixelFormat;
    MTLPixelFormat dstFormat = dst.pixelFormat;

    // Normalize sRGB for comparison — Metal blit can copy between sRGB and
    // non-sRGB views of the same underlying format.
    MTLPixelFormat srcLinear = IsSRGBFormat(srcFormat) ? LinearFormatForSRGB(srcFormat) : srcFormat;
    MTLPixelFormat dstLinear = IsSRGBFormat(dstFormat) ? LinearFormatForSRGB(dstFormat) : dstFormat;

    // Determine if we need a shader-based conversion.
    bool format_differs = srcLinear != dstLinear;
    // The R<->B swap is AUTHORITATIVE here, passed down from the swap
    // texture view's component swizzle (guest fetch swizzle composed with the
    // host format swizzle), which the Metal export does not carry. It must
    // NOT be derived from the src/dst pixel format byte order: sampling a
    // texture in a shader normalizes channel order to logical RGBA regardless
    // of storage format, so the shader path below only needs to compensate
    // for the lost view swizzle, never for format byte order. The hardware
    // blit path (byte-for-byte copy) is only reached when srcLinear ==
    // dstLinear, i.e. identical storage, so it needs no swap either.
    bool need_swap_rb = force_swap_rb;
    bool decode_srgb = IsSRGBFormat(srcFormat) && !IsSRGBFormat(dstFormat);
    bool encode_srgb = !IsSRGBFormat(srcFormat) && IsSRGBFormat(dstFormat);
    bool need_shader = format_differs || need_swap_rb || decode_srgb || encode_srgb;

    // For 2D-array sources, always use shader (blit doesn't handle array->2D).
    if (src.textureType == MTLTextureType2DArray) {
      need_shader = true;
    }

    // -----------------------------------------------------------------------
    // Fast path: same format → native Metal blit encoder.
    // This is dramatically faster than a compute kernel on Apple GPUs
    // because it uses dedicated DMA hardware instead of shader cores.
    // -----------------------------------------------------------------------
    if (!need_shader) {
      id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
      if (!blit) {
        return false;
      }
      blit.label = @"XeniaPresentBlit";

      [blit copyFromTexture:src
                sourceSlice:0
                sourceLevel:0
               sourceOrigin:MTLOriginMake(0, 0, 0)
                 sourceSize:MTLSizeMake(width, height, 1)
                  toTexture:dst
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:MTLOriginMake(0, 0, 0)];

      [blit endEncoding];
      [cmd commit];
      if (wait_for_completion) {
        [cmd waitUntilCompleted];
        return cmd.status != MTLCommandBufferStatusError;
      }
      return true;
    }

    // -----------------------------------------------------------------------
    // Slow path: format conversion via compute shader.
    // -----------------------------------------------------------------------
    EnsureCopyConvertPipelines(queue.device);
    if (!g_copyConvertPipeline2D) {
      // Fallback: try blit anyway (may produce wrong colors but better than
      // showing nothing).
      id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
      if (blit) {
        [blit copyFromTexture:src
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(width, height, 1)
                    toTexture:dst
             destinationSlice:0
             destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
        [blit endEncoding];
      }
      [cmd commit];
      if (wait_for_completion) {
        [cmd waitUntilCompleted];
        return cmd.status != MTLCommandBufferStatusError;
      }
      return true;
    }

    id<MTLComputePipelineState> pipeline =
        (src.textureType == MTLTextureType2DArray)
            ? g_copyConvertPipeline2DArray
            : g_copyConvertPipeline2D;
    if (!pipeline) {
      pipeline = g_copyConvertPipeline2D;
    }

    id<MTLComputeCommandEncoder> compute = [cmd computeCommandEncoder];
    if (!compute) {
      return false;
    }
    compute.label = @"XeniaPresentConvert";

    [compute setComputePipelineState:pipeline];
    [compute setTexture:src atIndex:0];
    [compute setTexture:dst atIndex:1];

    struct {
      uint32_t w;
      uint32_t h;
      uint32_t slice;
      uint32_t flags;
    } constants;
    constants.w = width;
    constants.h = height;
    constants.slice = 0;
    constants.flags = (need_swap_rb ? kCopyFlagSwapRB : 0u) |
                      (decode_srgb ? kCopyFlagDecodeSRGB : 0u) |
                      (encode_srgb ? kCopyFlagEncodeSRGB : 0u);
    [compute setBytes:&constants length:sizeof(constants) atIndex:0];

    MTLSize threadGroupSize = MTLSizeMake(16, 16, 1);
    MTLSize threadGroups = MTLSizeMake(
        (width + 15) / 16, (height + 15) / 16, 1);
    [compute dispatchThreadgroups:threadGroups
            threadsPerThreadgroup:threadGroupSize];
    [compute endEncoding];

    [cmd commit];
    if (wait_for_completion) {
      [cmd waitUntilCompleted];
      return cmd.status != MTLCommandBufferStatusError;
    }
    return true;
  }
}

// ===========================================================================
// MetalNativeClearTexture
// ===========================================================================
bool MetalNativeClearTexture(void* metal_command_queue,
                             void* texture,
                             uint32_t width, uint32_t height,
                             float r, float g, float b, float a) {
  @autoreleasepool {
    id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)metal_command_queue;
    id<MTLTexture> tex = (__bridge id<MTLTexture>)texture;

    if (!queue || !tex || !width || !height) {
      return false;
    }

    id<MTLCommandBuffer> cmd = [queue commandBuffer];
    if (!cmd) {
      return false;
    }
    cmd.label = @"XeniaNativeClear";

    id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
    if (!blit) {
      return false;
    }

    // Use the blit encoder's fillWithColor if available (iOS 16+/macOS 13+),
    // otherwise fall back to encoding a clear via a render pass.
    // MTLBlitCommandEncoder doesn't have a direct clear method on older OS,
    // so we use a render command encoder with loadAction=clear.
    [blit endEncoding];

    MTLRenderPassDescriptor* desc =
        [MTLRenderPassDescriptor renderPassDescriptor];
    desc.colorAttachments[0].texture = tex;
    desc.colorAttachments[0].loadAction = MTLLoadActionClear;
    desc.colorAttachments[0].storeAction = MTLStoreActionStore;
    desc.colorAttachments[0].clearColor =
        MTLClearColorMake(r, g, b, a);

    id<MTLRenderCommandEncoder> enc =
        [cmd renderCommandEncoderWithDescriptor:desc];
    [enc endEncoding];

    [cmd commit];
    [cmd waitUntilCompleted];

    return cmd.status != MTLCommandBufferStatusError;
  }
}

// ===========================================================================
// MetalNativeResolveTexture
// ===========================================================================
bool MetalNativeResolveTexture(void* metal_command_queue,
                               void* source_texture,
                               void* dest_texture,
                               uint32_t width, uint32_t height) {
  @autoreleasepool {
    id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)metal_command_queue;
    id<MTLTexture> src = (__bridge id<MTLTexture>)source_texture;
    id<MTLTexture> dst = (__bridge id<MTLTexture>)dest_texture;

    if (!queue || !src || !dst || !width || !height) {
      return false;
    }

    id<MTLCommandBuffer> cmd = [queue commandBuffer];
    if (!cmd) {
      return false;
    }
    cmd.label = @"XeniaNativeResolve";

    // Use a render pass with storeAction=multisampleResolve for MSAA resolve.
    MTLRenderPassDescriptor* desc =
        [MTLRenderPassDescriptor renderPassDescriptor];
    desc.colorAttachments[0].texture = src;
    desc.colorAttachments[0].resolveTexture = dst;
    desc.colorAttachments[0].loadAction = MTLLoadActionLoad;
    desc.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;

    id<MTLRenderCommandEncoder> enc =
        [cmd renderCommandEncoderWithDescriptor:desc];
    [enc endEncoding];

    [cmd commit];
    [cmd waitUntilCompleted];

    return cmd.status != MTLCommandBufferStatusError;
  }
}

// ===========================================================================
// MetalNativeUpscaleTexture (MetalFX spatial scaling)
// Ported from XeniOS MetalPresenter MetalFX integration.
// ===========================================================================
#if __has_include(<MetalFX/MetalFX.h>)
#import <MetalFX/MetalFX.h>
#define XE_METALFX_AVAILABLE 1
#else
#define XE_METALFX_AVAILABLE 0
#endif

#if XE_METALFX_AVAILABLE
static id<MTLFXSpatialScaler> g_metalfxScaler = nil;
static id<MTLTexture> g_metalfxOutputTexture = nil;
static uint32_t g_metalfxInputW = 0;
static uint32_t g_metalfxInputH = 0;
static uint32_t g_metalfxOutputW = 0;
static uint32_t g_metalfxOutputH = 0;
static uint32_t g_metalfxFormat = 0;
static uint32_t g_metalfxColorMode = 0;
#endif

bool MetalNativeUpscaleTexture(void* metal_command_queue,
                               void* source_texture,
                               void* dest_texture,
                               uint32_t src_width, uint32_t src_height,
                               uint32_t dst_width, uint32_t dst_height,
                               uint32_t color_processing_mode) {
#if XE_METALFX_AVAILABLE
  @autoreleasepool {
    id<MTLCommandQueue> queue =
        (__bridge id<MTLCommandQueue>)metal_command_queue;
    id<MTLTexture> src = (__bridge id<MTLTexture>)source_texture;
    id<MTLTexture> dst = (__bridge id<MTLTexture>)dest_texture;

    if (!queue || !src || !dst || !src_width || !src_height ||
        !dst_width || !dst_height) {
      return false;
    }

    id<MTLDevice> device = queue.device;
    if (!device) {
      return false;
    }

    if (![MTLFXSpatialScalerDescriptor supportsDevice:device]) {
      id<MTLCommandBuffer> cmd = [queue commandBuffer];
      id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
      [blit copyFromTexture:src
                sourceSlice:0 sourceLevel:0
               sourceOrigin:MTLOriginMake(0, 0, 0)
                 sourceSize:MTLSizeMake(src_width, src_height, 1)
                  toTexture:dst
           destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0, 0, 0)];
      [blit endEncoding];
      [cmd commit];
      [cmd waitUntilCompleted];
      return cmd.status != MTLCommandBufferStatusError;
    }

    MTLPixelFormat colorFormat = src.pixelFormat;
    bool recreate = !g_metalfxScaler || !g_metalfxOutputTexture ||
                    g_metalfxInputW != src_width ||
                    g_metalfxInputH != src_height ||
                    g_metalfxOutputW != dst_width ||
                    g_metalfxOutputH != dst_height ||
                    g_metalfxFormat != uint32_t(colorFormat) ||
                    g_metalfxColorMode != color_processing_mode;

    if (recreate) {
      if (g_metalfxScaler) {
        [g_metalfxScaler release];
        g_metalfxScaler = nil;
      }
      if (g_metalfxOutputTexture) {
        [g_metalfxOutputTexture release];
        g_metalfxOutputTexture = nil;
      }

      MTLFXSpatialScalerDescriptor* desc = [MTLFXSpatialScalerDescriptor new];
      desc.inputWidth = src_width;
      desc.inputHeight = src_height;
      desc.outputWidth = dst_width;
      desc.outputHeight = dst_height;
      desc.colorTextureFormat = colorFormat;
      desc.outputTextureFormat = colorFormat;
      desc.colorProcessingMode =
          color_processing_mode == 1
              ? MTLFXSpatialScalerColorProcessingModeLinear
              : MTLFXSpatialScalerColorProcessingModePerceptual;

      g_metalfxScaler = [desc newSpatialScalerWithDevice:device];
      [desc release];

      if (g_metalfxScaler) {
        MTLTextureDescriptor* texDesc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:colorFormat
                                                               width:dst_width
                                                              height:dst_height
                                                           mipmapped:NO];
        texDesc.usage = MTLTextureUsageRenderTarget |
                        MTLTextureUsageShaderRead |
                        MTLTextureUsageShaderWrite;
        texDesc.storageMode = MTLStorageModePrivate;
        g_metalfxOutputTexture = [device newTextureWithDescriptor:texDesc];
      }

      g_metalfxInputW = src_width;
      g_metalfxInputH = src_height;
      g_metalfxOutputW = dst_width;
      g_metalfxOutputH = dst_height;
      g_metalfxFormat = uint32_t(colorFormat);
      g_metalfxColorMode = color_processing_mode;
    }

    if (!g_metalfxScaler || !g_metalfxOutputTexture) {
      return false;
    }

    id<MTLCommandBuffer> cmd = [queue commandBuffer];
    cmd.label = @"XeniaMetalFX";

    g_metalfxScaler.colorTexture = src;
    g_metalfxScaler.outputTexture = g_metalfxOutputTexture;
    g_metalfxScaler.inputContentWidth = src_width;
    g_metalfxScaler.inputContentHeight = src_height;
    [g_metalfxScaler encodeToCommandBuffer:cmd];

    id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
    [blit copyFromTexture:g_metalfxOutputTexture
              sourceSlice:0 sourceLevel:0
             sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake(dst_width, dst_height, 1)
                toTexture:dst
         destinationSlice:0 destinationLevel:0
        destinationOrigin:MTLOriginMake(0, 0, 0)];
    [blit endEncoding];

    [cmd commit];
    [cmd waitUntilCompleted];

    return cmd.status != MTLCommandBufferStatusError;
  }
#else
  (void)metal_command_queue;
  (void)source_texture;
  (void)dest_texture;
  (void)src_width;
  (void)src_height;
  (void)dst_width;
  (void)dst_height;
  (void)color_processing_mode;
  return false;
#endif
}
