/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/vulkan/vulkan_metal_interop.h"

#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/platform.h"

DEFINE_bool(
    vulkan_native_metal_uploads, false,
    "Experimental macOS path: make shared-memory upload resources exportable "
    "to Metal for native upload/blit batching.",
    "Vulkan");
DEFINE_bool(
    vulkan_native_metal_resolves, false,
    "Experimental macOS path: make resolve and texture resources exportable to "
    "Metal for native copy/clear/resolve experiments.",
    "Vulkan");
DEFINE_bool(
    vulkan_native_metal_presentation, false,
    "Experimental macOS path: make presentation resources exportable to Metal "
    "for native presentation/gamma experiments.",
    "Vulkan");
DEFINE_bool(
    vulkan_native_metal_metalfx, false,
    "Experimental macOS path: use MetalFX spatial scaling for guest output "
    "upscaling when the internal resolution is lower than the window size. "
    "Requires macOS 13.0+ and vulkan_native_metal_presentation.",
    "Vulkan");
DEFINE_int32(
    vulkan_native_metal_metalfx_color_processing, 0,
    "MetalFX color processing mode: 0=perceptual, 1=linear.",
    "Vulkan");

namespace xe {
namespace ui {
namespace vulkan {

VulkanMetalInterop::VulkanMetalInterop(const VulkanDevice* vulkan_device)
    : vulkan_device_(vulkan_device) {
  assert_not_null(vulkan_device);
}

bool VulkanMetalInterop::IsSupported(const VulkanDevice& vulkan_device) {
#if XE_PLATFORM_MAC
  return vulkan_device.extensions().ext_EXT_metal_objects &&
         vulkan_device.functions().vkExportMetalObjectsEXT != nullptr;
#else
  (void)vulkan_device;
  return false;
#endif
}

void* VulkanMetalInterop::ExportBuffer(const VulkanDevice& vulkan_device,
                                       VkDeviceMemory memory) {
#if XE_PLATFORM_MAC
  if (memory == VK_NULL_HANDLE || !IsSupported(vulkan_device)) {
    return nullptr;
  }

  VkExportMetalBufferInfoEXT buffer_info = {
      VK_STRUCTURE_TYPE_EXPORT_METAL_BUFFER_INFO_EXT};
  buffer_info.memory = memory;
  VkExportMetalObjectsInfoEXT objects_info = {
      VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT};
  objects_info.pNext = &buffer_info;
  vulkan_device.functions().vkExportMetalObjectsEXT(vulkan_device.device(),
                                                    &objects_info);
  return buffer_info.mtlBuffer;
#else
  (void)vulkan_device;
  (void)memory;
  return nullptr;
#endif
}

void* VulkanMetalInterop::ExportTexture(const VulkanDevice& vulkan_device,
                                        VkImage image, VkImageView image_view,
                                        VkBufferView buffer_view,
                                        VkImageAspectFlagBits plane) {
#if XE_PLATFORM_MAC
  if (image == VK_NULL_HANDLE || !IsSupported(vulkan_device)) {
    return nullptr;
  }

  VkExportMetalTextureInfoEXT texture_info = {
      VK_STRUCTURE_TYPE_EXPORT_METAL_TEXTURE_INFO_EXT};
  texture_info.image = image;
  texture_info.imageView = image_view;
  texture_info.bufferView = buffer_view;
  texture_info.plane = plane;
  VkExportMetalObjectsInfoEXT objects_info = {
      VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT};
  objects_info.pNext = &texture_info;
  vulkan_device.functions().vkExportMetalObjectsEXT(vulkan_device.device(),
                                                    &objects_info);
  return texture_info.mtlTexture;
#else
  (void)vulkan_device;
  (void)image;
  (void)image_view;
  (void)buffer_view;
  (void)plane;
  return nullptr;
#endif
}

bool VulkanMetalInterop::Initialize(uint32_t queue_family_index,
                                    uint32_t queue_index) {
  initialized_ = false;
  metal_device_ = nullptr;
  metal_command_queue_ = nullptr;

#if XE_PLATFORM_MAC
  if (!IsSupported(*vulkan_device_)) {
    XELOGW(
        "Native Metal partial GPU paths requested, but VK_EXT_metal_objects "
        "is not available");
    return false;
  }

  VkExportMetalCommandQueueInfoEXT queue_info = {
      VK_STRUCTURE_TYPE_EXPORT_METAL_COMMAND_QUEUE_INFO_EXT};
  {
    VulkanDevice::Queue::Acquisition queue_acquisition =
        vulkan_device_->AcquireQueue(queue_family_index, queue_index);
    queue_info.queue = queue_acquisition.queue();

    VkExportMetalDeviceInfoEXT device_info = {
        VK_STRUCTURE_TYPE_EXPORT_METAL_DEVICE_INFO_EXT};
    device_info.pNext = &queue_info;
    VkExportMetalObjectsInfoEXT objects_info = {
        VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT};
    objects_info.pNext = &device_info;

    vulkan_device_->functions().vkExportMetalObjectsEXT(
        vulkan_device_->device(), &objects_info);

    metal_device_ = device_info.mtlDevice;
    metal_command_queue_ = queue_info.mtlCommandQueue;
  }

  initialized_ = metal_device_ != nullptr && metal_command_queue_ != nullptr;
  if (!initialized_) {
    XELOGW("Native Metal partial GPU paths disabled: Metal export failed");
    metal_device_ = nullptr;
    metal_command_queue_ = nullptr;
    return false;
  }

  XELOGI("Native Metal interop initialized through VK_EXT_metal_objects");
  return true;
#else
  (void)queue_family_index;
  (void)queue_index;
  XELOGW("Native Metal partial GPU paths are only available on macOS");
  return false;
#endif
}

}  // namespace vulkan
}  // namespace ui
}  // namespace xe
