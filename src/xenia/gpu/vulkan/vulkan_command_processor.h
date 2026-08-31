/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_VULKAN_VULKAN_COMMAND_PROCESSOR_H_
#define XENIA_GPU_VULKAN_VULKAN_COMMAND_PROCESSOR_H_

#include <array>
#include <climits>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/hash.h"
#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/spirv_shader_translator.h"
#include "xenia/gpu/vulkan/deferred_command_buffer.h"
#include "xenia/gpu/vulkan/vulkan_graphics_system.h"
#include "xenia/gpu/vulkan/vulkan_pipeline_cache.h"
#include "xenia/gpu/vulkan/vulkan_primitive_processor.h"
#include "xenia/gpu/vulkan/vulkan_render_target_cache.h"
#include "xenia/gpu/vulkan/vulkan_shader.h"
#include "xenia/gpu/vulkan/vulkan_shared_memory.h"
#include "xenia/gpu/vulkan/vulkan_texture_cache.h"
#include "xenia/gpu/xenos.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/ui/vulkan/linked_type_descriptor_set_allocator.h"
#include "xenia/ui/vulkan/vulkan_gpu_completion_timeline.h"
#include "xenia/ui/vulkan/vulkan_metal_interop.h"
#include "xenia/ui/vulkan/vulkan_presenter.h"
#include "xenia/ui/vulkan/vulkan_provider.h"
#include "xenia/ui/vulkan/vulkan_upload_buffer_pool.h"

namespace xe {
namespace gpu {
namespace vulkan {

class VulkanCommandProcessor final : public CommandProcessor {
 protected:
#define OVERRIDING_BASE_CMDPROCESSOR
#include "../pm4_command_processor_declare.h"
#undef OVERRIDING_BASE_CMDPROCESSOR
 public:
  // Single-descriptor layouts for use within a single frame.
  enum class SingleTransientDescriptorLayout {
    kStorageBufferCompute,
    kStorageImageCompute,
    kCount,
  };

  class ScratchBufferAcquisition {
   public:
    explicit ScratchBufferAcquisition() = default;
    explicit ScratchBufferAcquisition(VulkanCommandProcessor& command_processor,
                                      VkBuffer buffer,
                                      VkPipelineStageFlags stage_mask,
                                      VkAccessFlags access_mask)
        : command_processor_(&command_processor),
          buffer_(buffer),
          stage_mask_(stage_mask),
          access_mask_(access_mask) {}

    ScratchBufferAcquisition(const ScratchBufferAcquisition& acquisition) =
        delete;
    ScratchBufferAcquisition& operator=(
        const ScratchBufferAcquisition& acquisition) = delete;

    ScratchBufferAcquisition(ScratchBufferAcquisition&& acquisition) {
      command_processor_ = acquisition.command_processor_;
      buffer_ = acquisition.buffer_;
      stage_mask_ = acquisition.stage_mask_;
      access_mask_ = acquisition.access_mask_;
      acquisition.command_processor_ = nullptr;
      acquisition.buffer_ = VK_NULL_HANDLE;
      acquisition.stage_mask_ = 0;
      acquisition.access_mask_ = 0;
    }
    ScratchBufferAcquisition& operator=(
        ScratchBufferAcquisition&& acquisition) {
      if (this == &acquisition) {
        return *this;
      }
      command_processor_ = acquisition.command_processor_;
      buffer_ = acquisition.buffer_;
      stage_mask_ = acquisition.stage_mask_;
      access_mask_ = acquisition.access_mask_;
      acquisition.command_processor_ = nullptr;
      acquisition.buffer_ = VK_NULL_HANDLE;
      acquisition.stage_mask_ = 0;
      acquisition.access_mask_ = 0;
      return *this;
    }

    ~ScratchBufferAcquisition() {
      if (buffer_ != VK_NULL_HANDLE) {
        assert_true(command_processor_->scratch_buffer_used_);
        assert_true(command_processor_->scratch_buffer_ == buffer_);
        command_processor_->scratch_buffer_last_stage_mask_ = stage_mask_;
        command_processor_->scratch_buffer_last_access_mask_ = access_mask_;
        command_processor_->scratch_buffer_last_usage_submission_ =
            command_processor_->GetCurrentSubmission();
        command_processor_->scratch_buffer_used_ = false;
      }
    }

    // VK_NULL_HANDLE if failed to acquire or if moved.
    VkBuffer buffer() const { return buffer_; }

    VkPipelineStageFlags GetStageMask() const { return stage_mask_; }
    VkPipelineStageFlags SetStageMask(VkPipelineStageFlags new_stage_mask) {
      VkPipelineStageFlags old_stage_mask = stage_mask_;
      stage_mask_ = new_stage_mask;
      return old_stage_mask;
    }
    VkAccessFlags GetAccessMask() const { return access_mask_; }
    VkAccessFlags SetAccessMask(VkAccessFlags new_access_mask) {
      VkAccessFlags old_access_mask = access_mask_;
      access_mask_ = new_access_mask;
      return old_access_mask;
    }

   private:
    VulkanCommandProcessor* command_processor_ = nullptr;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkPipelineStageFlags stage_mask_ = 0;
    VkAccessFlags access_mask_ = 0;
  };

  VulkanCommandProcessor(VulkanGraphicsSystem* graphics_system,
                         kernel::KernelState* kernel_state);
  ~VulkanCommandProcessor();

  void ClearCaches() override;

  void TracePlaybackWroteMemory(uint32_t base_ptr, uint32_t length) override;

  void InitializeShaderStorage(
      const std::filesystem::path& cache_root, uint32_t title_id, bool blocking,
      std::function<void()> completion_callback = nullptr) override;

  void RestoreEdramSnapshot(const void* snapshot) override;

  ui::vulkan::VulkanDevice* GetVulkanDevice() const {
    return static_cast<const ui::vulkan::VulkanProvider*>(
               graphics_system_->provider())
        ->vulkan_device();
  }

  // Returns the deferred drawing command list for the currently open
  // submission.
  DeferredCommandBuffer& deferred_command_buffer() {
    assert_true(submission_open_);
    return deferred_command_buffer_;
  }

  bool submission_open() const { return submission_open_; }
  uint64_t GetCurrentSubmission() const {
    return completion_timeline_.GetUpcomingSubmission();
  }

  // Metal interop (VK_EXT_metal_objects exports), initialized when any
  // vulkan_native_metal_* cvar is enabled; null otherwise.
  ui::vulkan::VulkanMetalInterop* metal_interop() const {
    return metal_interop_.get();
  }
  // Native Metal texture-load accounting for VulkanFrameCounters.
  void OnNativeMetalTextureLoad(uint64_t bytes) {
    ++native_metal_load_dispatches_this_frame_;
    native_metal_load_bytes_this_frame_ += bytes;
  }
  uint32_t native_metal_load_dispatches_this_frame() const {
    return native_metal_load_dispatches_this_frame_;
  }
  uint64_t native_metal_load_bytes_this_frame() const {
    return native_metal_load_bytes_this_frame_;
  }
  // Quiescent point for native Metal compute streams
  // (--vulkan_native_metal_loads, sync contract v1): submits everything
  // recorded in the currently open submission (if any) and CPU-waits until it
  // completes, so no in-flight MoltenVK work can mutate memory concurrently
  // with natively dispatched work; then resumes recording. Returns false if a
  // new submission couldn't be opened.
  bool AwaitQuiescenceForNativeMetal();
  uint64_t GetCompletedSubmission() const {
    return completion_timeline_.GetCompletedSubmissionFromLastUpdate();
  }
  uint64_t GetCurrentTransientSubmission() const {
    return GetCurrentSubmission();
  }
  uint64_t GetCompletedTransientSubmission() const {
    return GetCompletedSubmission();
  }

  // Sparse binds are:
  // - In a single submission, all submitted in one vkQueueBindSparse.
  // - Sent to the queue without waiting for a semaphore.
  // Thus, multiple sparse binds between the completed and the current
  // submission, and within one submission, must not touch any overlapping
  // memory regions.
  void SparseBindBuffer(VkBuffer buffer, uint32_t bind_count,
                        const VkSparseMemoryBind* binds,
                        VkPipelineStageFlags wait_stage_mask);

  uint64_t GetCurrentFrame() const { return frame_current_; }
  uint64_t GetCompletedFrame() const { return frame_completed_; }

  enum class BarrierSubmitSource : uint32_t {
    kCommandProcessor,
    kRenderTargetCache,
    kTextureCache,
    kSharedMemory,
    kCount,
  };

  // The subsystem that requested a pending barrier. This is tracked
  // separately from BarrierSubmitSource because barriers may be accumulated by
  // one subsystem and flushed later by another one before guest drawing.
  enum class BarrierProducer : uint32_t {
    kCommandProcessor,
    kPrimitiveProcessor,
    kRenderTargetCache,
    kTextureCache,
    kSharedMemory,
    kCount,
  };
  static constexpr size_t kBarrierProducerMaskCount =
      size_t(1) << size_t(BarrierProducer::kCount);
  static constexpr size_t kSharedMemoryUsageCount = 4;
  static constexpr size_t kSharedMemoryUsageTransitionCount =
      kSharedMemoryUsageCount * kSharedMemoryUsageCount;

  // Submission must be open to insert barriers. If no pipeline stages access
  // the resource in a synchronization scope, the stage masks should be 0 (top /
  // bottom of pipe should be specified only if explicitly needed). Returning
  // true if the barrier has actually been inserted and not dropped.
  bool PushBufferMemoryBarrier(
      VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
      VkPipelineStageFlags src_stage_mask, VkPipelineStageFlags dst_stage_mask,
      VkAccessFlags src_access_mask, VkAccessFlags dst_access_mask,
      uint32_t src_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
      uint32_t dst_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
      bool skip_if_equal = true) {
    return PushBufferMemoryBarrier(
        BarrierProducer::kCommandProcessor, buffer, offset, size,
        src_stage_mask, dst_stage_mask, src_access_mask, dst_access_mask,
        src_queue_family_index, dst_queue_family_index, skip_if_equal);
  }
  bool PushBufferMemoryBarrier(
      BarrierProducer producer, VkBuffer buffer, VkDeviceSize offset,
      VkDeviceSize size, VkPipelineStageFlags src_stage_mask,
      VkPipelineStageFlags dst_stage_mask, VkAccessFlags src_access_mask,
      VkAccessFlags dst_access_mask,
      uint32_t src_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
      uint32_t dst_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
      bool skip_if_equal = true);
  bool PushImageMemoryBarrier(
      VkImage image, const VkImageSubresourceRange& subresource_range,
      VkPipelineStageFlags src_stage_mask, VkPipelineStageFlags dst_stage_mask,
      VkAccessFlags src_access_mask, VkAccessFlags dst_access_mask,
      VkImageLayout old_layout, VkImageLayout new_layout,
      uint32_t src_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
      uint32_t dst_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
      bool skip_if_equal = true) {
    return PushImageMemoryBarrier(
        BarrierProducer::kCommandProcessor, image, subresource_range,
        src_stage_mask, dst_stage_mask, src_access_mask, dst_access_mask,
        old_layout, new_layout, src_queue_family_index, dst_queue_family_index,
        skip_if_equal);
  }
  bool PushImageMemoryBarrier(
      BarrierProducer producer, VkImage image,
      const VkImageSubresourceRange& subresource_range,
      VkPipelineStageFlags src_stage_mask, VkPipelineStageFlags dst_stage_mask,
      VkAccessFlags src_access_mask, VkAccessFlags dst_access_mask,
      VkImageLayout old_layout, VkImageLayout new_layout,
      uint32_t src_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
      uint32_t dst_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
      bool skip_if_equal = true);
  // Associates a shared-memory usage transition with the currently pending
  // barrier batch for diagnostic attribution. The usage indices correspond to
  // VulkanSharedMemory::Usage and are deliberately passed as integers here to
  // avoid coupling the command processor header to the shared-memory class.
  void NotePendingSharedMemoryBarrierTransition(uint32_t source_usage,
                                                uint32_t destination_usage);
  // Returns whether any barriers have been submitted - if true is returned, the
  // render pass will also be closed.
  bool SubmitBarriers(
      bool force_end_render_pass,
      BarrierSubmitSource source = BarrierSubmitSource::kCommandProcessor);

  // If not started yet, begins a render pass from the render target cache.
  // Submission must be open.
  void SubmitBarriersAndEnterRenderTargetCacheRenderPass(
      VkRenderPass render_pass,
      const VulkanRenderTargetCache::Framebuffer* framebuffer,
      bool has_direct_resolve_subpass = false, bool from_draw = false);
  bool IsRenderTargetCacheRenderPassOpen(
      VkRenderPass render_pass,
      const VulkanRenderTargetCache::Framebuffer* framebuffer) const {
    return current_render_pass_ == render_pass &&
           current_framebuffer_ == framebuffer;
  }
  bool EnterDirectResolveSubpass();
  // Must be called before doing anything outside the render pass scope,
  // including adding pipeline barriers that are not a part of the render pass
  // scope. Submission must be open.
  void EndRenderPass();

  // Computes the static texture sign words for the pixel shader modification
  // (--vulkan_static_texture_signs): fills sign_words (indexed like
  // texture_swizzled_signs system constants - one swizzled signs byte per
  // texture fetch constant) from the current fetch constant values and returns
  // true if every texture binding of the shader is statically encodable - all
  // four components kSigned, or no kSigned component at all (unsigned, biased
  // and gamma components are all emitted as explicit constant-driven code).
  // Returns false if any binding mixes kSigned and non-kSigned components
  // (runtime sign branches kept for the whole shader), or the feature is
  // disabled. The signs are computed from the current fetch constant values,
  // not the active texture bindings, because this is called before this
  // draw's RequestTextures updates them.
  bool GetStaticTextureSignWords(const SpirvShader& pixel_shader,
                                 uint32_t (&sign_words)[8]) const;

  VkDescriptorSetLayout GetSingleTransientDescriptorLayout(
      SingleTransientDescriptorLayout transient_descriptor_layout) const {
    return descriptor_set_layouts_single_transient_[size_t(
        transient_descriptor_layout)];
  }
  // A frame must be open.
  VkDescriptorSet AllocateSingleTransientDescriptor(
      SingleTransientDescriptorLayout transient_descriptor_layout);

  // The returned reference is valid until a cache clear.
  VkDescriptorSetLayout GetTextureDescriptorSetLayout(bool is_vertex,
                                                      size_t texture_count,
                                                      size_t sampler_count);
  // The returned reference is valid until a cache clear.
  const VulkanPipelineCache::PipelineLayoutProvider* GetPipelineLayout(
      size_t texture_count_pixel, size_t sampler_count_pixel,
      size_t texture_count_vertex, size_t sampler_count_vertex);

  // Returns a single temporary GPU-side buffer within a submission for tasks
  // like texture untiling and resolving. May push a buffer memory barrier into
  // the initial usage. Submission must be open.
  ScratchBufferAcquisition AcquireScratchGpuBuffer(
      VkDeviceSize size, VkPipelineStageFlags initial_stage_mask,
      VkAccessFlags initial_access_mask);

  // Binds a graphics pipeline for host-specific purposes, invalidating the
  // affected state. keep_dynamic_* must be false (to invalidate the dynamic
  // state after binding the pipeline with the same state being static, or if
  // the caller changes the dynamic state bypassing the VulkanCommandProcessor)
  // unless the caller has these state variables as dynamic and uses the
  // tracking in VulkanCommandProcessor to modify them.
  void BindExternalGraphicsPipeline(VkPipeline pipeline,
                                    bool keep_dynamic_depth_bias = false,
                                    bool keep_dynamic_blend_constants = false,
                                    bool keep_dynamic_stencil_mask_ref = false);
  void BindExternalComputePipeline(VkPipeline pipeline);
  void SetViewport(const VkViewport& viewport);
  void SetScissor(const VkRect2D& scissor);

  // Returns the text to display in the GPU backend name in the window title.
  std::string GetWindowTitleText() const;

 protected:
  bool SetupContext() override;
  void ShutdownContext() override;
  XE_FORCEINLINE
  void WriteRegister(uint32_t index, uint32_t value) override;
  XE_FORCEINLINE
  virtual void WriteRegistersFromMem(uint32_t start_index, uint32_t* base,
                                     uint32_t num_registers) override;
  XE_FORCEINLINE
  void WriteRegisterRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                                  uint32_t num_registers) override;
  XE_NOINLINE
  void WriteRegisterRangeFromRing_WraparoundCase(xe::RingBuffer* ring,
                                                 uint32_t base,
                                                 uint32_t num_registers);
  XE_NOINLINE
  void WriteOneRegisterFromRing(uint32_t base, uint32_t num_times);

  XE_FORCEINLINE
  void WriteALURangeFromRing(xe::RingBuffer* ring, uint32_t base,
                             uint32_t num_times);
  XE_FORCEINLINE
  void WriteFetchRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                               uint32_t num_times);
  XE_FORCEINLINE
  void WriteBoolRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                              uint32_t num_times);
  XE_FORCEINLINE
  void WriteLoopRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                              uint32_t num_times);
  XE_FORCEINLINE
  void WriteREGISTERSRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                                   uint32_t num_times);

  void OnGammaRamp256EntryTableValueWritten() override;
  void OnGammaRampPWLValueWritten() override;
  // Last known-complete gamma ramp content. Games may stream a DC_LUT rewrite
  // over many swaps, so presentation must not consume the live arrays until
  // the sequential write index wraps at the end of the table.
  reg::DC_LUT_30_COLOR gamma_ramp_256_entry_table_stable_[256] = {};
  reg::DC_LUT_PWL_DATA gamma_ramp_pwl_rgb_stable_[128][3] = {};
  bool gamma_ramp_256_entry_table_write_seen_ = false;
  bool gamma_ramp_pwl_write_seen_ = false;

  void IssueSwap(uint32_t frontbuffer_ptr, uint32_t frontbuffer_width,
                 uint32_t frontbuffer_height) override;

  Shader* LoadShader(xenos::ShaderType shader_type, uint32_t guest_address,
                     const uint32_t* host_address,
                     uint32_t dword_count) override;

  bool IssueDraw(xenos::PrimitiveType prim_type, uint32_t index_count,
                 IndexBufferInfo* index_buffer_info,
                 bool major_mode_explicit) override;
  bool IssueCopy() override;

  void InitializeTrace() override;

 private:
  struct CommandBuffer {
    VkCommandPool pool;
    VkCommandBuffer buffer;
  };

  struct SparseBufferBind {
    VkBuffer buffer;
    size_t bind_offset;
    uint32_t bind_count;
  };

  union TextureDescriptorSetLayoutKey {
    uint32_t key;
    struct {
      // If texture and sampler counts are both 0, use
      // descriptor_set_layout_empty_ instead as these are owning references.
      uint32_t texture_count : 16;
      uint32_t sampler_count : 15;
      uint32_t is_vertex : 1;
    };

    TextureDescriptorSetLayoutKey() : key(0) {
      static_assert_size(*this, sizeof(key));
    }

    struct Hasher {
      size_t operator()(const TextureDescriptorSetLayoutKey& key) const {
        return std::hash<decltype(key.key)>{}(key.key);
      }
    };
    bool operator==(const TextureDescriptorSetLayoutKey& other_key) const {
      return key == other_key.key;
    }
    bool operator!=(const TextureDescriptorSetLayoutKey& other_key) const {
      return !(*this == other_key);
    }
  };

  union PipelineLayoutKey {
    uint64_t key;
    struct {
      // Pixel textures in the low bits since those are varied much more
      // commonly.
      uint16_t texture_count_pixel;
      uint16_t sampler_count_pixel;
      uint16_t texture_count_vertex;
      uint16_t sampler_count_vertex;
    };

    PipelineLayoutKey() : key(0) { static_assert_size(*this, sizeof(key)); }

    struct Hasher {
      size_t operator()(const PipelineLayoutKey& key) const {
        return std::hash<decltype(key.key)>{}(key.key);
      }
    };
    bool operator==(const PipelineLayoutKey& other_key) const {
      return key == other_key.key;
    }
    bool operator!=(const PipelineLayoutKey& other_key) const {
      return !(*this == other_key);
    }
  };

  class PipelineLayout : public VulkanPipelineCache::PipelineLayoutProvider {
   public:
    explicit PipelineLayout(
        VkPipelineLayout pipeline_layout,
        VkDescriptorSetLayout descriptor_set_layout_textures_vertex_ref,
        VkDescriptorSetLayout descriptor_set_layout_textures_pixel_ref)
        : pipeline_layout_(pipeline_layout),
          descriptor_set_layout_textures_vertex_ref_(
              descriptor_set_layout_textures_vertex_ref),
          descriptor_set_layout_textures_pixel_ref_(
              descriptor_set_layout_textures_pixel_ref) {}
    VkPipelineLayout GetPipelineLayout() const override {
      return pipeline_layout_;
    }
    VkDescriptorSetLayout descriptor_set_layout_textures_vertex_ref() const {
      return descriptor_set_layout_textures_vertex_ref_;
    }
    VkDescriptorSetLayout descriptor_set_layout_textures_pixel_ref() const {
      return descriptor_set_layout_textures_pixel_ref_;
    }

   private:
    VkPipelineLayout pipeline_layout_;
    VkDescriptorSetLayout descriptor_set_layout_textures_vertex_ref_;
    VkDescriptorSetLayout descriptor_set_layout_textures_pixel_ref_;
  };

  struct UsedSingleTransientDescriptor {
    uint64_t submission;
    SingleTransientDescriptorLayout layout;
    VkDescriptorSet set;
  };

  struct UsedTextureTransientDescriptorSet {
    uint64_t submission;
    TextureDescriptorSetLayoutKey layout;
    VkDescriptorSet set;
  };

  struct FastReadbackBatchBuffer;
  struct ReadbackBuffer;

  enum SwapApplyGammaDescriptorSet : uint32_t {
    kSwapApplyGammaDescriptorSetRamp,
    kSwapApplyGammaDescriptorSetSource,

    kSwapApplyGammaDescriptorSetCount,
  };

  // Framebuffer for the current presenter's guest output image revision, and
  // its usage tracking.
  struct SwapFramebuffer {
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    uint64_t version = UINT64_MAX;
    uint64_t last_submission = 0;
  };

  // BeginSubmission and EndSubmission may be called at any time. If there's an
  // open non-frame submission, BeginSubmission(true) will promote it to a
  // frame. EndSubmission(true) will close the frame no matter whether the
  // submission has already been closed.
  // Unlike on Direct3D 12, submission boundaries do not imply any memory
  // barriers aside from an incoming host write (but not outgoing host read)
  // dependency.

  // Rechecks submission number and reclaims per-submission resources. Pass 0 as
  // the submission to await to simply check status, or pass
  // GetCurrentSubmission() to wait for all queue operations to be completed.
  void CheckSubmissionCompletionAndDeviceLoss(uint64_t await_submission);
  // If is_guest_command is true, a new full frame - with full cleanup of
  // resources and, if needed, starting capturing - is opened if pending (as
  // opposed to simply resuming after mid-frame synchronization). Returns
  // whether a submission is open currently and the device is not lost.
  bool BeginSubmission(bool is_guest_command);
  // If is_swap is true, a full frame is closed - with, if needed, cache
  // clearing and stopping capturing. Returns whether the submission was done
  // successfully, if it has failed, leaves it open.
  bool EndSubmission(bool is_swap);
  bool AwaitAllQueueOperationsCompletion() {
    CheckSubmissionCompletionAndDeviceLoss(GetCurrentSubmission());
    return !submission_open_ &&
           GetCompletedSubmission() + 1u >= GetCurrentSubmission();
  }

  // Requests a readback buffer for CPU access to GPU data.
  VkBuffer RequestReadbackBuffer(uint32_t size);
  bool PrepareReadbackResolveWriteBuffer(ReadbackBuffer& readback_buffer,
                                         uint32_t write_index, uint32_t size);
  bool PrepareFastReadbackBatchBuffer(FastReadbackBatchBuffer& batch_buffer,
                                      uint32_t size);
  bool QueueFastReadbackResolve(uint64_t resolve_key,
                                ReadbackBuffer& readback_buffer,
                                uint32_t write_index, uint32_t address,
                                uint32_t length);
  void SubmitQueuedFastReadbackResolves();
  void DestroyReadbackBuffer(ReadbackBuffer& readback_buffer);
  void DestroyFastReadbackBatchBuffer(FastReadbackBatchBuffer& batch_buffer);
  uint64_t GetReadbackBuffersTotalSize() const;
  uint64_t GetFastReadbackBatchBuffersTotalSize() const;
  void TrimReadbackBufferCache(uint64_t extra_size_needed = 0);

  void ClearTransientDescriptorPools();
  void ReclaimTransientResources();
  void UpdateTransientDescriptorPoolCounters() const;

  void SplitPendingBarrier();

  void DestroyScratchBuffer();

  void UpdateDynamicState(const draw_util::ViewportInfo& viewport_info,
                          bool primitive_polygonal,
                          reg::RB_DEPTHCONTROL normalized_depth_control,
                          uint32_t draw_resolution_scale_x,
                          uint32_t draw_resolution_scale_y);
  void UpdateSystemConstantValues(
      bool primitive_polygonal,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      bool shader_32bit_index_dma, const draw_util::ViewportInfo& viewport_info,
      uint32_t used_texture_mask, reg::RB_DEPTHCONTROL normalized_depth_control,
      uint32_t normalized_color_mask);
  bool UpdateBindings(const VulkanShader* vertex_shader,
                      const VulkanShader* pixel_shader);
  void ClearTextureDescriptorSetReuseState(uint32_t descriptor_set_index);
  void InvalidateTextureDescriptorSetForLayout(uint32_t descriptor_set_index);
  // Allocates a descriptor set and fills one or two VkWriteDescriptorSet
  // structure instances (for images and samplers).
  // The descriptor set layout must be the one for the given is_vertex,
  // texture_count, sampler_count (from GetTextureDescriptorSetLayout - may be
  // already available at the moment of the call, no need to locate it again).
  // Returns how many VkWriteDescriptorSet structure instances have been
  // written, or 0 if there was a failure to allocate the descriptor set or no
  // bindings were requested.
  uint32_t WriteTransientTextureBindings(
      bool is_vertex, uint32_t texture_count, uint32_t sampler_count,
      VkDescriptorSetLayout descriptor_set_layout,
      const VkDescriptorImageInfo* texture_image_info,
      const VkDescriptorImageInfo* sampler_image_info,
      VkWriteDescriptorSet* descriptor_set_writes_out);

  bool device_lost_ = false;

  bool cache_clear_requested_ = false;

  // Host shader types that guest shaders can be translated into - they can
  // access the shared memory (via vertex fetch, memory export, or manual index
  // buffer reading) and textures.
  VkPipelineStageFlags guest_shader_pipeline_stages_ = 0;
  VkShaderStageFlags guest_shader_vertex_stages_ = 0;

  std::vector<VkSemaphore> semaphores_free_;

  ui::vulkan::VulkanGPUCompletionTimeline completion_timeline_;
  bool submission_open_ = false;
  // In case vkQueueSubmit fails after something like a successful
  // vkQueueBindSparse, to wait correctly on the next attempt.
  std::vector<VkSemaphore> current_submission_wait_semaphores_;
  std::vector<VkPipelineStageFlags> current_submission_wait_stage_masks_;
  std::deque<std::pair<uint64_t, VkSemaphore>>
      submissions_in_flight_semaphores_;

  static constexpr uint32_t kMaxFramesInFlight = 3;
  // Runtime-tunable pipeline depth (1-3, clamped), defaulting to
  // kMaxFramesInFlight. Lowering it reduces input latency but hurts tolerance
  // of slow CPU frames (GPU starvation). Resource arrays are sized for
  // kMaxFramesInFlight regardless.
  static uint32_t GetFramesInFlight() {
    return std::min<uint32_t>(std::max<uint32_t>(
                                  cvars::vulkan_max_frames_in_flight, 1),
                              kMaxFramesInFlight);
  }
  bool frame_open_ = false;
  // Guest frame index, since some transient resources can be reused across
  // submissions. Values updated in the beginning of a frame.
  uint64_t frame_current_ = 1;
  uint64_t frame_completed_ = 0;
  // Submission indices of frames that have already been submitted.
  uint64_t closed_frame_submissions_[kMaxFramesInFlight] = {};

  // <Submission where last used, resource>, sorted by the submission number.
  std::deque<std::pair<uint64_t, VkDeviceMemory>> destroy_memory_;
  std::deque<std::pair<uint64_t, VkBuffer>> destroy_buffers_;
  std::deque<std::pair<uint64_t, VkFramebuffer>> destroy_framebuffers_;

  std::vector<CommandBuffer> command_buffers_writable_;
  std::deque<std::pair<uint64_t, CommandBuffer>> command_buffers_submitted_;
  DeferredCommandBuffer deferred_command_buffer_;

  std::vector<VkSparseMemoryBind> sparse_memory_binds_;
  std::vector<SparseBufferBind> sparse_buffer_binds_;
  // SparseBufferBind converted to VkSparseBufferMemoryBindInfo to this buffer
  // on submission (because pBinds should point to a place in std::vector, but
  // it may be reallocated).
  std::vector<VkSparseBufferMemoryBindInfo> sparse_buffer_bind_infos_temp_;
  VkPipelineStageFlags sparse_bind_wait_stage_mask_ = 0;

  // Temporary storage with reusable memory for creating descriptor set layouts.
  std::vector<VkDescriptorSetLayoutBinding> descriptor_set_layout_bindings_;
  // Temporary storage with reusable memory for writing image and sampler
  // descriptors.
  std::vector<VkDescriptorImageInfo> descriptor_write_image_info_;

  std::unique_ptr<ui::vulkan::VulkanUploadBufferPool> uniform_buffer_pool_;

  // Descriptor set layouts used by different shaders.
  VkDescriptorSetLayout descriptor_set_layout_empty_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout descriptor_set_layout_constants_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSetLayout,
             size_t(SingleTransientDescriptorLayout::kCount)>
      descriptor_set_layouts_single_transient_{};
  VkDescriptorSetLayout descriptor_set_layout_shared_memory_and_edram_ =
      VK_NULL_HANDLE;

  // Descriptor set layouts are referenced by pipeline_layouts_.
  std::unordered_map<TextureDescriptorSetLayoutKey, VkDescriptorSetLayout,
                     TextureDescriptorSetLayoutKey::Hasher>
      descriptor_set_layouts_textures_;
  // Pipeline layouts are referenced by VulkanPipelineCache.
  std::unordered_map<PipelineLayoutKey, PipelineLayout,
                     PipelineLayoutKey::Hasher>
      pipeline_layouts_;

  // No specific reason for 32768, just the "too much" descriptor count from
  // Direct3D 12 PIX warnings.
  static constexpr uint32_t kLinkedTypeDescriptorPoolSetCount = 32768;
  static const VkDescriptorPoolSize kDescriptorPoolSizeUniformBuffer;
  static const VkDescriptorPoolSize kDescriptorPoolSizeUniformBufferDynamic;
  static const VkDescriptorPoolSize kDescriptorPoolSizeStorageBuffer;
  static const VkDescriptorPoolSize kDescriptorPoolSizeStorageImage;
  static const VkDescriptorPoolSize kDescriptorPoolSizeTextures[2];
  ui::vulkan::LinkedTypeDescriptorSetAllocator
      transient_descriptor_allocator_uniform_buffer_;
  ui::vulkan::LinkedTypeDescriptorSetAllocator
      transient_descriptor_allocator_storage_buffer_;
  ui::vulkan::LinkedTypeDescriptorSetAllocator
      transient_descriptor_allocator_storage_image_;
  std::deque<UsedSingleTransientDescriptor> single_transient_descriptors_used_;
  std::array<std::vector<VkDescriptorSet>,
             size_t(SingleTransientDescriptorLayout::kCount)>
      single_transient_descriptors_free_;
  // <Usage frame, set>.
  std::deque<std::pair<uint64_t, VkDescriptorSet>>
      constants_transient_descriptors_used_;
  std::vector<VkDescriptorSet> constants_transient_descriptors_free_;

  // vulkan_dynamic_uniform_constants experiment state. The descriptor set is
  // only rewritten when a constant buffer's VkBuffer handle (uniform pool page
  // flip) or range (float constant count change) changes; constant value
  // updates only change the offsets passed to vkCmdBindDescriptorSets.
  bool dynamic_constants_set_valid_ = false;
  VkDescriptorSet dynamic_constants_set_ = VK_NULL_HANDLE;
  VkDescriptorBufferInfo dynamic_constants_set_buffers_
      [SpirvShaderTranslator::kConstantBufferCount] = {};
  // The last set and offsets actually bound on the deferred command buffer.
  bool dynamic_constants_bound_valid_ = false;
  VkDescriptorSet dynamic_constants_bound_set_ = VK_NULL_HANDLE;
  uint32_t dynamic_constants_bound_offsets_
      [SpirvShaderTranslator::kConstantBufferCount] = {};

  ui::vulkan::LinkedTypeDescriptorSetAllocator
      transient_descriptor_allocator_textures_;
  std::deque<UsedTextureTransientDescriptorSet>
      texture_transient_descriptor_sets_used_;
  std::unordered_map<TextureDescriptorSetLayoutKey,
                     std::vector<VkDescriptorSet>,
                     TextureDescriptorSetLayoutKey::Hasher>
      texture_transient_descriptor_sets_free_;

  std::unique_ptr<VulkanSharedMemory> shared_memory_;

  std::unique_ptr<VulkanPrimitiveProcessor> primitive_processor_;

  std::unique_ptr<ui::vulkan::VulkanMetalInterop> metal_interop_;

  std::unique_ptr<VulkanRenderTargetCache> render_target_cache_;

  std::unique_ptr<VulkanPipelineCache> pipeline_cache_;

  std::unique_ptr<VulkanTextureCache> texture_cache_;

  VkDescriptorPool shared_memory_and_edram_descriptor_pool_ = VK_NULL_HANDLE;
  VkDescriptorSet shared_memory_and_edram_descriptor_set_;

  // Bytes 0x0...0x3FF - 256-entry gamma ramp table with B10G10R10X2 data (read
  // as R10G10B10X2 with swizzle).
  // Bytes 0x400...0x9FF - 128-entry PWL R16G16 gamma ramp (R - base, G - delta,
  // low 6 bits of each are zero, 3 elements per entry).
  // kMaxFramesInFlight pairs of gamma ramps if in host-visible memory and
  // uploaded directly, one otherwise.
  VkDeviceMemory gamma_ramp_buffer_memory_ = VK_NULL_HANDLE;
  VkBuffer gamma_ramp_buffer_ = VK_NULL_HANDLE;
  // kMaxFramesInFlight pairs, only when the gamma ramp buffer is not
  // host-visible.
  VkDeviceMemory gamma_ramp_upload_buffer_memory_ = VK_NULL_HANDLE;
  VkBuffer gamma_ramp_upload_buffer_ = VK_NULL_HANDLE;
  VkDeviceSize gamma_ramp_upload_memory_size_;
  uint32_t gamma_ramp_upload_memory_type_;
  // Mapping of either gamma_ramp_buffer_memory_ (if it's host-visible) or
  // gamma_ramp_upload_buffer_memory_ (otherwise).
  void* gamma_ramp_upload_mapping_;
  std::array<VkBufferView, 2 * kMaxFramesInFlight> gamma_ramp_buffer_views_{};
  // UINT32_MAX if outdated.
  uint32_t gamma_ramp_256_entry_table_current_frame_ = UINT32_MAX;
  uint32_t gamma_ramp_pwl_current_frame_ = UINT32_MAX;

  VkDescriptorSetLayout swap_descriptor_set_layout_sampled_image_ =
      VK_NULL_HANDLE;
  VkDescriptorSetLayout swap_descriptor_set_layout_uniform_texel_buffer_ =
      VK_NULL_HANDLE;

  // Descriptor pool for allocating descriptors needed for presentation, such as
  // the destination images and the gamma ramps.
  VkDescriptorPool swap_descriptor_pool_ = VK_NULL_HANDLE;
  // Interleaved 256-entry table and PWL texel buffer descriptors.
  // kMaxFramesInFlight pairs of gamma ramps if in host-visible memory and
  // uploaded directly, one otherwise.
  std::array<VkDescriptorSet, 2 * kMaxFramesInFlight>
      swap_descriptors_gamma_ramp_;
  // Sampled images.
  std::array<VkDescriptorSet, kMaxFramesInFlight> swap_descriptors_source_;

  VkPipelineLayout swap_apply_gamma_pipeline_layout_ = VK_NULL_HANDLE;
  // Has no dependencies on specific pipeline stages on both ends to simplify
  // use in different scenarios with different pipelines - use explicit barriers
  // for synchronization.
  VkRenderPass swap_apply_gamma_render_pass_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_256_entry_table_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_pwl_pipeline_ = VK_NULL_HANDLE;

  std::array<SwapFramebuffer,
             ui::vulkan::VulkanPresenter::kMaxActiveGuestOutputImageVersions>
      swap_framebuffers_;

  // Pending pipeline barriers.
  std::vector<VkBufferMemoryBarrier> pending_barriers_buffer_memory_barriers_;
  std::vector<VkImageMemoryBarrier> pending_barriers_image_memory_barriers_;
  struct PendingBarrier {
    VkPipelineStageFlags src_stage_mask = 0;
    VkPipelineStageFlags dst_stage_mask = 0;
    size_t buffer_memory_barriers_offset = 0;
    size_t image_memory_barriers_offset = 0;
  };
  std::vector<PendingBarrier> pending_barriers_;
  PendingBarrier current_pending_barrier_;
  uint32_t pending_barrier_producer_mask_ = 0;
  uint32_t pending_shared_memory_usage_transition_mask_ = 0;

  // GPU-local scratch buffer.
  static constexpr VkDeviceSize kScratchBufferSizeIncrement = 16 * 1024 * 1024;
  VkDeviceMemory scratch_buffer_memory_ = VK_NULL_HANDLE;
  VkBuffer scratch_buffer_ = VK_NULL_HANDLE;
  VkDeviceSize scratch_buffer_size_ = 0;
  VkPipelineStageFlags scratch_buffer_last_stage_mask_ = 0;
  VkAccessFlags scratch_buffer_last_access_mask_ = 0;
  uint64_t scratch_buffer_last_usage_submission_ = 0;
  bool scratch_buffer_used_ = false;

  // The current dynamic state of the graphics pipeline bind point. Note that
  // binding any pipeline to the bind point with static state (even if it's
  // unused, like depth bias being disabled, but the values themselves still not
  // declared as dynamic in the pipeline) invalidates such dynamic state.
  VkViewport dynamic_viewport_;
  VkRect2D dynamic_scissor_;
  // Dynamic fixed-function depth bias, blend constants, stencil state are
  // applicable only to the render target implementations where they are
  // actually involved.
  float dynamic_depth_bias_constant_factor_;
  float dynamic_depth_bias_slope_factor_;
  float dynamic_blend_constants_[4];
  // The stencil values are pre-initialized (to D3D11_DEFAULT_STENCIL_*, and the
  // initial values for front and back are the same for portability subset
  // safety) because they're updated conditionally to avoid changing the back
  // face values when stencil is disabled and the primitive type is changed
  // between polygonal and non-polygonal.
  uint32_t dynamic_stencil_compare_mask_front_ = UINT8_MAX;
  uint32_t dynamic_stencil_compare_mask_back_ = UINT8_MAX;
  uint32_t dynamic_stencil_write_mask_front_ = UINT8_MAX;
  uint32_t dynamic_stencil_write_mask_back_ = UINT8_MAX;
  uint32_t dynamic_stencil_reference_front_ = 0;
  uint32_t dynamic_stencil_reference_back_ = 0;
  bool dynamic_viewport_update_needed_;
  bool dynamic_scissor_update_needed_;
  bool dynamic_depth_bias_update_needed_;
  bool dynamic_blend_constants_update_needed_;
  bool dynamic_stencil_compare_mask_front_update_needed_;
  bool dynamic_stencil_compare_mask_back_update_needed_;
  bool dynamic_stencil_write_mask_front_update_needed_;
  bool dynamic_stencil_write_mask_back_update_needed_;
  bool dynamic_stencil_reference_front_update_needed_;
  bool dynamic_stencil_reference_back_update_needed_;

  // Currently used samplers.
  std::vector<std::pair<VulkanTextureCache::SamplerParameters, VkSampler>>
      current_samplers_vertex_;
  std::vector<std::pair<VulkanTextureCache::SamplerParameters, VkSampler>>
      current_samplers_pixel_;

  // Cache render pass currently started in the command buffer with the
  // framebuffer.
  VkRenderPass current_render_pass_;
  bool current_render_pass_has_direct_resolve_subpass_ = false;
  // Whether the current render pass was entered for a guest draw (render pass
  // fragmentation debug log attribution).
  bool current_render_pass_from_draw_ = false;
  // Pipeline barrier emission counters for the frame (--vulkan_coalesce_
  // pipeline_barriers A/B): vkCmdPipelineBarrier calls vs individual barriers.
  uint32_t pipeline_barrier_calls_this_frame_ = 0;
  uint32_t pipeline_barriers_this_frame_ = 0;
  // Pending barrier entries summed over all flushes - compared against
  // pipeline_barrier_calls to see whether flushes actually carry multiple
  // entries (coalescing headroom).
  uint32_t pipeline_barrier_entries_this_frame_ = 0;
  // Native Metal compute texture loads (--vulkan_native_metal_loads A/B):
  // dispatches that bypassed MoltenVK recording, and guest bytes detiled.
  uint32_t native_metal_load_dispatches_this_frame_ = 0;
  uint64_t native_metal_load_bytes_this_frame_ = 0;
  bool current_render_pass_in_direct_resolve_subpass_ = false;
  // vulkan_gpu_shader_labels: hashes of the most recently configured draw's
  // shaders (for render pass label attribution), and whether an open debug
  // label region must be closed when the current render pass ends.
  uint64_t draw_label_vertex_hash_ = 0;
  uint64_t draw_label_pixel_hash_ = 0;
  bool render_pass_shader_label_open_ = false;
  // vulkan_gpu_shader_labels: the ordered per-frame sequence of render pass
  // begins for ordinal shader attribution in trace analysis. Draw passes
  // carry their shader hashes; other passes (clears, transfers) are sentinels
  // with zero hashes.
  struct ShaderPassOrderEntry {
    bool from_draw;
    uint64_t vertex_hash;
    uint64_t pixel_hash;
  };
  std::vector<ShaderPassOrderEntry> shader_pass_order_this_frame_;
  const VulkanRenderTargetCache::Framebuffer* current_framebuffer_;
  uint32_t render_pass_begins_this_frame_ = 0;
  uint32_t render_pass_reuses_this_frame_ = 0;
  uint32_t render_pass_ends_this_frame_ = 0;
  uint32_t render_pass_switch_ends_this_frame_ = 0;
  uint32_t render_pass_barrier_ends_this_frame_ = 0;
  // The render pass + framebuffer ended by the most recent barrier flush
  // (EndRenderPass from SubmitBarriers), and the count of times a begin
  // re-entered exactly that pass+framebuffer right after such an end - the
  // FBO round-trip "same-pass re-entry" (each costs a full render-pass
  // teardown/begin and an Apple GPU tile store/load cycle on MoltenVK).
  VkRenderPass last_barrier_ended_render_pass_ = VK_NULL_HANDLE;
  const VulkanRenderTargetCache::Framebuffer* last_barrier_ended_framebuffer_ =
      nullptr;
  uint32_t render_pass_same_target_reentries_this_frame_ = 0;
  // Present-timing instrumentation for vulkan_log_present_timing: wall-clock
  // start of the previous IssueSwap (for the frame interval), nanoseconds.
  uint64_t last_issue_swap_start_ns_ = 0;
  // Accumulated wall time of vkQueueSubmit during the last swap (the
  // MoltenVK in-flight throttle shows up here), nanoseconds.
  uint64_t last_swap_submit_wait_ns_ = 0;
  std::array<uint32_t, size_t(BarrierSubmitSource::kCount)>
      render_pass_barrier_ends_by_source_this_frame_ = {};
  // One bucket per sole producer, plus one bucket for batches containing
  // barriers requested by multiple producers.
  std::array<uint32_t, size_t(BarrierProducer::kCount) + 1>
      render_pass_barrier_ends_by_producer_this_frame_ = {};
  std::array<std::array<uint32_t, kBarrierProducerMaskCount>,
             size_t(BarrierSubmitSource::kCount)>
      render_pass_barrier_ends_by_source_and_producer_mask_this_frame_ = {};
  // One bucket per exact shared-memory usage transition, plus one for a batch
  // with no transition metadata or multiple distinct transitions.
  std::array<uint32_t, kSharedMemoryUsageTransitionCount + 1>
      render_pass_barrier_ends_shared_only_by_transition_this_frame_ = {};
  uint32_t render_pass_submission_ends_this_frame_ = 0;
  uint32_t copy_buffer_gamma_ramp_this_frame_ = 0;
  uint32_t copy_buffer_memexport_this_frame_ = 0;
  uint32_t copy_buffer_readback_resolve_this_frame_ = 0;
  uint32_t copy_buffer_fast_readback_this_frame_ = 0;
  uint32_t barriers_flushed_this_frame_ = 0;
  uint32_t buffer_memory_barriers_this_frame_ = 0;
  uint32_t image_memory_barriers_this_frame_ = 0;

  // Currently bound graphics pipeline, either from the pipeline cache (with
  // potentially deferred creation - current_external_graphics_pipeline_ is
  // VK_NULL_HANDLE in this case) or a non-Xenos one
  // (current_guest_graphics_pipeline_ is VK_NULL_HANDLE in this case).
  // TODO(Triang3l): Change to a deferred compilation handle.
  VkPipeline current_guest_graphics_pipeline_;
  VkPipeline current_external_graphics_pipeline_;
  VkPipeline current_external_compute_pipeline_;

  // Pipeline layout of the current guest graphics pipeline.
  const PipelineLayout* current_guest_graphics_pipeline_layout_;
  bool current_index_buffer_valid_ = false;
  VkBuffer current_index_buffer_ = VK_NULL_HANDLE;
  VkDeviceSize current_index_buffer_offset_ = 0;
  VkIndexType current_index_buffer_type_ = VK_INDEX_TYPE_UINT16;
  VkDescriptorBufferInfo current_constant_buffer_infos_
      [SpirvShaderTranslator::kConstantBufferCount];
  // Whether up-to-date data has been written to constant (uniform) buffers, and
  // the buffer infos in current_constant_buffer_infos_ point to them.
  uint32_t current_constant_buffers_up_to_date_;
  VkDescriptorSet current_graphics_descriptor_sets_
      [SpirvShaderTranslator::kDescriptorSetCount];
  // Whether descriptor sets in current_graphics_descriptor_sets_ point to
  // up-to-date data.
  uint32_t current_graphics_descriptor_set_values_up_to_date_;
  struct TextureDescriptorSetReuseState {
    bool valid = false;
    VkDescriptorSetLayout descriptor_set_layout = VK_NULL_HANDLE;
    uint32_t texture_count = 0;
    uint32_t sampler_count = 0;
    std::vector<VkImageView> texture_image_views;
    std::vector<VkSampler> samplers;
    std::vector<VkImageView> pending_texture_image_views;
    std::vector<VkSampler> pending_samplers;
  };
  std::array<TextureDescriptorSetReuseState, 2>
      texture_descriptor_set_reuse_states_;
  // Whether the descriptor sets currently bound to the command buffer - only
  // low bits for the descriptor set layouts that remained the same are kept
  // when changing the pipeline layout. May be out of sync with
  // current_graphics_descriptor_set_values_up_to_date_, but should be ensured
  // to be a subset of it at some point when it becomes important; bits for
  // non-existent descriptor set layouts may also be set, but need to be ignored
  // when they start to matter.
  uint32_t current_graphics_descriptor_sets_bound_up_to_date_;
  static_assert(
      SpirvShaderTranslator::kDescriptorSetCount <=
          sizeof(current_graphics_descriptor_set_values_up_to_date_) * CHAR_BIT,
      "Bit fields storing descriptor set validity must be large enough");
  static_assert(
      SpirvShaderTranslator::kDescriptorSetCount <=
          sizeof(current_graphics_descriptor_sets_bound_up_to_date_) * CHAR_BIT,
      "Bit fields storing descriptor set validity must be large enough");

  // Float constant usage masks of the last draw call.
  uint64_t current_float_constant_map_vertex_[4];
  uint64_t current_float_constant_map_pixel_[4];

  // Vertex buffer residency caching - avoids redundant RequestRange calls.
  // Bit is set when the vertex buffer at that index has been validated and
  // is resident in shared memory with the current address/size.
  uint64_t vertex_buffers_in_sync_[2] =
      {};  // 96 bits for 96 vertex fetch constants
  // Cached address and size for each vertex fetch constant to detect changes.
  struct VertexBufferState {
    uint32_t address = 0;
    uint32_t size = 0;
  };
  std::array<VertexBufferState, 96> vertex_buffer_states_ = {};

  // System shader constants.
  SpirvShaderTranslator::SystemConstants system_constants_;

  // Clip plane constants.
  SpirvShaderTranslator::ClipPlaneConstants clip_plane_constants_;

  // Temporary storage for memexport stream constants used in the draw.
  std::vector<draw_util::MemExportRange> memexport_ranges_;

  static constexpr uint32_t kReadbackResolveSlotCount = kMaxFramesInFlight;
  static constexpr uint32_t kFastReadbackBatchOffsetAlignment = 256;

  struct FastReadbackBatchBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    // Persistent host mapping (mapped once at allocation, never per-read).
    void* mapping = nullptr;
    uint32_t memory_type = UINT32_MAX;
    uint32_t size = 0;
    uint64_t submission = 0;
    uint64_t generation = 0;
  };

  // Per-resolve readback ring for delayed sync.
  struct ReadbackBuffer {
    VkBuffer buffers[kReadbackResolveSlotCount] = {};
    VkDeviceMemory memories[kReadbackResolveSlotCount] = {};
    // Persistent host mappings of the corresponding buffers (owned buffers are
    // mapped once at creation; batch-buffer slots borrow the batch buffer's
    // persistent mapping, generation-gated on read).
    void* mappings[kReadbackResolveSlotCount] = {};
    uint32_t memory_types[kReadbackResolveSlotCount] = {};
    uint32_t sizes[kReadbackResolveSlotCount] = {};
    uint32_t offsets[kReadbackResolveSlotCount] = {};
    uint64_t submissions[kReadbackResolveSlotCount] = {};
    uint32_t batch_slots[kReadbackResolveSlotCount] = {};
    uint64_t batch_generations[kReadbackResolveSlotCount] = {};
    bool owns_buffers[kReadbackResolveSlotCount] = {};
    uint32_t current_index = 0;
    uint64_t last_used_frame = 0;

    uint64_t allocated_size() const {
      uint64_t size = 0;
      for (uint32_t i = 0; i < kReadbackResolveSlotCount; ++i) {
        if (owns_buffers[i]) {
          size += sizes[i];
        }
      }
      return size;
    }
  };
  // Map: (written_address << 32 | written_length) -> ReadbackBuffer
  std::unordered_map<uint64_t, ReadbackBuffer> readback_buffers_;
  FastReadbackBatchBuffer
      fast_readback_batch_buffers_[kReadbackResolveSlotCount] = {};
  uint32_t fast_readback_batch_next_slot_ = 0;
  struct PendingFastReadbackResolve {
    uint64_t key;
    uint32_t address;
    uint32_t length;
    uint32_t write_index;
  };
  std::vector<PendingFastReadbackResolve> pending_fast_readback_resolves_;
  std::unordered_map<uint64_t, size_t> pending_fast_readback_resolve_indices_;
  uint64_t readback_resolve_fast_budget_frame_ = 0;
  uint32_t readback_resolve_fast_copies_this_frame_ = 0;
  uint32_t readback_resolve_fast_bytes_this_frame_ = 0;
  uint32_t readback_resolve_fast_skipped_large_this_frame_ = 0;
  uint32_t readback_resolve_fast_skipped_budget_this_frame_ = 0;

  // Simple single buffer for memexport (always syncs, no double-buffering)
  VkBuffer memexport_readback_buffer_ = VK_NULL_HANDLE;
  VkDeviceMemory memexport_readback_buffer_memory_ = VK_NULL_HANDLE;
  // Persistent host mapping of memexport_readback_buffer_memory_.
  void* memexport_readback_buffer_mapping_ = nullptr;
  uint32_t memexport_readback_buffer_memory_type_ = UINT32_MAX;
  uint32_t memexport_readback_buffer_size_ = 0;
};

}  // namespace vulkan
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_VULKAN_VULKAN_COMMAND_PROCESSOR_H_
