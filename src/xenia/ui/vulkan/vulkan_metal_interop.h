/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_VULKAN_VULKAN_METAL_INTEROP_H_
#define XENIA_UI_VULKAN_VULKAN_METAL_INTEROP_H_

#include <cstdint>

#include "xenia/ui/vulkan/vulkan_device.h"

namespace xe {
namespace ui {
namespace vulkan {

class VulkanMetalInterop {
 public:
  explicit VulkanMetalInterop(const VulkanDevice* vulkan_device);

  static bool IsSupported(const VulkanDevice& vulkan_device);
  static void* ExportBuffer(const VulkanDevice& vulkan_device,
                            VkDeviceMemory memory);
  static void* ExportTexture(const VulkanDevice& vulkan_device, VkImage image,
                             VkImageView image_view = VK_NULL_HANDLE,
                             VkBufferView buffer_view = VK_NULL_HANDLE,
                             VkImageAspectFlagBits plane =
                                 VK_IMAGE_ASPECT_COLOR_BIT);

  bool Initialize(uint32_t queue_family_index, uint32_t queue_index = 0);

  bool is_initialized() const { return initialized_; }
  void* metal_device() const { return metal_device_; }
  void* metal_command_queue() const { return metal_command_queue_; }

 private:
  const VulkanDevice* vulkan_device_ = nullptr;
  bool initialized_ = false;
  void* metal_device_ = nullptr;
  void* metal_command_queue_ = nullptr;
};

}  // namespace vulkan
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_VULKAN_VULKAN_METAL_INTEROP_H_
