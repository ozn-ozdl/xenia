/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/vulkan/vulkan_shader.h"
#include "xenia/base/hash.h"

#include <cstdint>
#include <cstdio>

#include "xenia/base/assert.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/string_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/ui/vulkan/vulkan_provider.h"

namespace xe {
namespace gpu {
namespace vulkan {

VulkanShader::VulkanTranslation::~VulkanTranslation() {
  if (shader_module_) {
    const ui::vulkan::VulkanDevice* const vulkan_device =
        static_cast<const VulkanShader&>(shader()).vulkan_device_;
    vulkan_device->functions().vkDestroyShaderModule(vulkan_device->device(),
                                                     shader_module_, nullptr);
  }
}

VkShaderModule VulkanShader::VulkanTranslation::GetOrCreateShaderModule() {
  if (!is_valid()) {
    return VK_NULL_HANDLE;
  }
  if (shader_module_ != VK_NULL_HANDLE) {
    return shader_module_;
  }
  const ui::vulkan::VulkanDevice* const vulkan_device =
      static_cast<const VulkanShader&>(shader()).vulkan_device_;
  // Dump the translated SPIR-V for offline inspection when requested
  // (--dump_shaders), alongside the guest ucode dumps.
  if (!cvars::dump_shaders.empty() && !translated_binary().empty()) {
    const char* type_extension =
        shader().type() == xenos::ShaderType::kVertex ? "vert" : "frag";
    std::string spv_file_name =
        modification().AnyTextureSignWordNonZero()
            ? fmt::format("shader_{:016X}_{:016X}_w{:016X}.{}.spv",
                          shader().ucode_data_hash(), modification().value,
                          XXH3_64bits(modification().texture_sign_words,
                                      sizeof(modification().texture_sign_words)),
                          type_extension)
            : fmt::format("shader_{:016X}_{:016X}.{}.spv",
                          shader().ucode_data_hash(), modification().value,
                          type_extension);
    std::filesystem::path spv_path = cvars::dump_shaders / spv_file_name;
    FILE* spv_file = xe::filesystem::OpenFile(spv_path, "wb");
    if (spv_file) {
      fwrite(translated_binary().data(), 1, translated_binary().size(),
             spv_file);
      fclose(spv_file);
    }
  }
  VkShaderModuleCreateInfo shader_module_create_info;
  shader_module_create_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  shader_module_create_info.pNext = nullptr;
  shader_module_create_info.flags = 0;
  shader_module_create_info.codeSize = translated_binary().size();
  shader_module_create_info.pCode =
      reinterpret_cast<const uint32_t*>(translated_binary().data());
  if (vulkan_device->functions().vkCreateShaderModule(
          vulkan_device->device(), &shader_module_create_info, nullptr,
          &shader_module_) != VK_SUCCESS) {
    XELOGE(
        "VulkanShader::VulkanTranslation: Failed to create a Vulkan shader "
        "module for shader {:016X} modification {:016X}",
        shader().ucode_data_hash(), modification().value);
    MakeInvalid();
    return VK_NULL_HANDLE;
  }
  return shader_module_;
}

VulkanShader::VulkanShader(const ui::vulkan::VulkanDevice* const vulkan_device,
                           const xenos::ShaderType shader_type,
                           const uint64_t ucode_data_hash,
                           const uint32_t* const ucode_dwords,
                           const size_t ucode_dword_count,
                           const std::endian ucode_source_endian)
    : SpirvShader(shader_type, ucode_data_hash, ucode_dwords, ucode_dword_count,
                  ucode_source_endian),
      vulkan_device_(vulkan_device) {
  assert_not_null(vulkan_device);
}

Shader::Translation* VulkanShader::CreateTranslationInstance(
    const ShaderModification& modification) {
  return new VulkanTranslation(*this, modification);
}

}  // namespace vulkan
}  // namespace gpu
}  // namespace xe
