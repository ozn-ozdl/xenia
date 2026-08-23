/**
 ******************************************************************************
 * Xenia
 ******************************************************************************
 * Copyright (c) 2023 Ben Vanik. All rights reserved.
 * Licensed under BSD-style license, see LICENSE file.
 ******************************************************************************
 */

#ifndef XENIA_GPU_SHADER_MODIFICATION_H_
#define XENIA_GPU_SHADER_MODIFICATION_H_

#include <cstring>

#include "xenia/base/hash.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {

// Type of the vertex shader on the host - shader interface depends on in, so
// it must be known at translation time. If values are changed, INVALIDATE
// SHADER STORAGES (increase their version constexpr) where those are stored!
// And check bit count where this is packed. This is : uint32_t for simplicity
// of packing in bit fields.
enum class HostVertexShaderType : uint32_t {
  kVertex,

  kDomainStart,
  kLineDomainCPIndexed = kDomainStart,
  kLineDomainPatchIndexed,
  kTriangleDomainCPIndexed,
  kTriangleDomainPatchIndexed,
  kQuadDomainCPIndexed,
  kQuadDomainPatchIndexed,
  kDomainEnd,

  // For implementation without unconditional support for memory writes from
  // vertex shaders, vertex shader converted to a compute shader doing only
  // memory export.
  kMemExportCompute,

  // 4 host vertices for 1 guest vertex, for implementations without
  // unconditional geometry shader support.
  kPointListAsTriangleStrip,
  // 3 guest vertices processed by the host shader invocation to choose the
  // strip orientation, for implementations without unconditional geometry
  // shader support.
  kRectangleListAsTriangleStrip,
};
// For packing HostVertexShaderType in bit fields.
constexpr uint32_t kHostVertexShaderTypeBitCount = 4;

// Bitfields describing how to translate a shader for the current draw state.
// Previously nested in SpirvShaderTranslator - kept as an alias there for
// source compatibility. This is a standalone struct so it can be used as a
// translation cache key (including the static texture signs words) without
// circular header dependencies.
struct ShaderModification {
  // If anything in this structure is changed in a way not compatible with
  // the previous layout, invalidate the pipeline storages by increasing this
  // version number (0xYYYYMMDD)!
  // TODO(Triang3l): Change to 0xYYYYMMDD once it's out of the rapid
  // prototyping stage (easier to do small granular updates with an
  // incremental counter).
  static constexpr uint32_t kVersion = 0x20250823;

  enum class DepthStencilMode : uint32_t {
    kNoModifiers,
    // Early fragment tests - enable if alpha test and alpha to coverage are
    // disabled; ignored if anything in the shader blocks early Z writing.
    kEarlyHint,
    // TODO(Triang3l): Unorm24 (rounding) and float24 (truncating and
    // rounding) output modes.
  };

  struct VertexShaderModification {
      // uint32_t 0.
      // Interpolators written by the vertex shader and needed by the pixel
      // shader.
      uint32_t interpolator_mask : xenos::kMaxInterpolators;
      // For HostVertexShaderType kPointListAsTriangleStrip, whether to output
      // the point coordinates.
      // For other HostVertexShaderTypes (though truly reachable only for
      // kVertex), whether to output the point size.
      uint32_t output_point_parameters : 1;
      // Dynamically indexable register count from SQ_PROGRAM_CNTL.
      uint32_t dynamic_addressable_register_count : 8;
      // Pipeline stage and input configuration.
      HostVertexShaderType host_vertex_shader_type
          : kHostVertexShaderTypeBitCount;
      // User clip plane count, number of clip planes enabled (0-6).
      uint32_t user_clip_plane_count : 3;
      // If user_clip_plane_count is non-zero, whether they should be cull
      // distances instead of clip distances.
      uint32_t user_clip_plane_cull : 1;
    };

  struct PixelShaderModification {
      // uint32_t 0.
      // Interpolators written by the vertex shader and needed by the pixel
      // shader.
      uint32_t interpolator_mask : xenos::kMaxInterpolators;
      uint32_t interpolators_centroid : xenos::kMaxInterpolators;
      // uint32_t 1.
      // Dynamically indexable register count from SQ_PROGRAM_CNTL.
      uint32_t dynamic_addressable_register_count : 8;
      uint32_t param_gen_enable : 1;
      uint32_t param_gen_interpolator : 4;
      // If param_gen_enable is set, this must be set for point primitives, and
      // must not be set for other primitive types - enables the point sprite
      // coordinates input, and also effects the flag bits in PsParamGen.
      uint32_t param_gen_point : 1;
      // For host render targets - depth / stencil output mode.
      DepthStencilMode depth_stencil_mode : 3;
      // For host render targets with MIN/MAX blend op - the source blend factor
      // to pre-multiply the shader output by (since Vulkan/D3D12 MIN/MAX
      // ignores blend factors, but Xbox 360 applies them). kOne means no
      // pre-multiply. Only RT0 is supported for now.
      xenos::BlendFactor rt0_blend_rgb_factor_for_premult : 5;
      xenos::BlendFactor rt0_blend_a_factor_for_premult : 5;
      // Static texture sign resolution (--vulkan_static_texture_signs):
      // 0 = runtime branches on the swizzled signs system constant (default),
      // non-zero = texture_sign_words below contain the swizzled signs for all
      // texture fetch constants, emitted as constants (with direct sampling of
      // one image view whenever possible).
      uint32_t texture_sign_static_mode : 2;
  };

  union {
    VertexShaderModification vertex;
    PixelShaderModification pixel;
    uint64_t value = 0;
  };
  static_assert(sizeof(value) == 8);

  // Static texture sign resolution (--vulkan_static_texture_signs): swizzled
  // TextureSign values (four 2-bit fields per byte, one byte per texture fetch
  // constant, guest destination swizzle applied) for all the texture fetch
  // constants, exactly as in the texture_swizzled_signs system constants.
  // Valid when pixel.texture_sign_static_mode is non-zero, all zeros
  // otherwise.
  uint32_t texture_sign_words[xenos::kTextureFetchConstantCount / 4];

  ShaderModification() {
    value = 0;
    std::memset(texture_sign_words, 0, sizeof(texture_sign_words));
  }
  explicit ShaderModification(uint64_t modification_value) {
    value = modification_value;
    std::memset(texture_sign_words, 0, sizeof(texture_sign_words));
  }

  bool AnyTextureSignWordNonZero() const {
    for (uint32_t word : texture_sign_words) {
      if (word) {
        return true;
      }
    }
    return false;
  }

  bool operator==(const ShaderModification& other) const {
    return value == other.value &&
           std::memcmp(texture_sign_words, other.texture_sign_words,
                       sizeof(texture_sign_words)) == 0;
  }
  bool operator!=(const ShaderModification& other) const {
    return !(*this == other);
  }
  bool operator<(const ShaderModification& other) const {
    if (value != other.value) {
      return value < other.value;
    }
    return std::memcmp(texture_sign_words, other.texture_sign_words,
                       sizeof(texture_sign_words)) < 0;
  }

  struct Hasher {
    size_t operator()(const ShaderModification& modification) const {
      // All bytes are initialized (no padding), so hashing the raw bytes is
      // stable.
      return XXH3_64bits(&modification, sizeof(modification));
    }
  };
};

static_assert_size(ShaderModification, 40);

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_SHADER_MODIFICATION_H_