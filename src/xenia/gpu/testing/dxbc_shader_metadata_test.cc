/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/dxbc_shader.h"

#include "third_party/catch/include/catch.hpp"

namespace xe::gpu::test {

TEST_CASE("DXBC translation metadata round trip", "[gpu][dxbc][metal]") {
  const uint32_t ucode[] = {0};
  DxbcShader shader(xenos::ShaderType::kVertex, 0x1234, ucode,
                    xe::countof(ucode), std::endian::little);

  DxbcShader::TranslationMetadata metadata;
  metadata.texture_bindings.push_back(
      {3, 7, xenos::FetchOpDimension::k2D, true});
  metadata.sampler_bindings.push_back(
      {4, 7, xenos::TextureFilter::kLinear, xenos::TextureFilter::kPoint,
       xenos::TextureFilter::kBaseMap, xenos::AnisoFilter::kMax_4_1});
  metadata.used_texture_mask = uint32_t(1) << 7;
  metadata.used_cbuffer_mask = 0b10101;
  metadata.fetch_constant_dword_mask[1] = 0x80000001;

  shader.SetTranslationMetadata(metadata);
  DxbcShader::TranslationMetadata restored = shader.GetTranslationMetadata();

  REQUIRE(restored.texture_bindings.size() == 1);
  REQUIRE(restored.texture_bindings[0].bindless_descriptor_index == 3);
  REQUIRE(restored.texture_bindings[0].fetch_constant == 7);
  REQUIRE(restored.texture_bindings[0].dimension ==
          xenos::FetchOpDimension::k2D);
  REQUIRE(restored.texture_bindings[0].is_signed);
  REQUIRE(restored.sampler_bindings.size() == 1);
  REQUIRE(restored.sampler_bindings[0].bindless_descriptor_index == 4);
  REQUIRE(restored.used_texture_mask == metadata.used_texture_mask);
  REQUIRE(restored.used_cbuffer_mask == metadata.used_cbuffer_mask);
  REQUIRE(restored.fetch_constant_dword_mask ==
          metadata.fetch_constant_dword_mask);
}

}  // namespace xe::gpu::test
