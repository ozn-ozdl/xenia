/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/gpu_flags.h"

#include "xenia/base/platform.h"

DEFINE_path(trace_gpu_prefix, "scratch/gpu/",
            "Prefix path for GPU trace files.", "GPU");
DEFINE_bool(trace_gpu_stream, false, "Trace all GPU packets.", "GPU");

DEFINE_path(
    dump_shaders, "",
    "For shader debugging, path to dump GPU shaders to as they are compiled.",
    "GPU");

DEFINE_bool(vsync, true, "Enable VSYNC.", "GPU");

DEFINE_uint64(framerate_limit, 120,
              "Maximum virtual vblanks per second. On games that render on "
              "every second vblank, 120 allows 60 FPS. 0 uses 60 while VSYNC "
              "is enabled, or is unlimited while VSYNC is disabled.",
              "GPU");
UPDATE_from_uint64(framerate_limit, 2024, 8, 31, 20, 60);
UPDATE_from_uint64(framerate_limit, 2026, 7, 18, 9, 0);

DEFINE_bool(
    gpu_allow_invalid_fetch_constants, true,
    "Allow texture and vertex fetch constants with invalid type - generally "
    "unsafe because the constant may contain completely invalid values, but "
    "may be used to bypass fetch constant type errors in certain games until "
    "the real reason why they're invalid is found.",
    "GPU");
DEFINE_bool(
    gpu_allow_invalid_upload_range, true,
    "Allows games to read data from pages that are marked as no access.",
    "GPU");

DEFINE_bool(
    non_seamless_cube_map, true,
    "Disable filtering between cube map faces near edges where possible "
    "(Vulkan with VK_EXT_non_seamless_cube_map) to reproduce the Direct3D 9 "
    "behavior.",
    "GPU");

// Extremely bright screen borders in 4D5307E6.
// Reading between texels with half-pixel offset in 58410954.
DEFINE_bool(
    half_pixel_offset, true,
    "Enable support of vertex half-pixel offset (D3D9 PA_SU_VTX_CNTL "
    "PIX_CENTER). Generally games are aware of the half-pixel offset, and "
    "having this enabled is the correct behavior (disabling this may "
    "significantly break post-processing in some games), but in certain games "
    "it might have been ignored, resulting in slight blurriness of UI "
    "textures, for instance, when they are read between texels rather than "
    "at texel centers, or the leftmost/topmost pixels may not be fully covered "
    "when MSAA is used with fullscreen passes.",
    "GPU");

DEFINE_int32(query_occlusion_sample_lower_threshold, 80,
             "If set to -1 no sample counts are written, games may hang. Else, "
             "the sample count of every tile will be incremented on every "
             "EVENT_WRITE_ZPD by this number. Setting this to 0 means "
             "everything is reported as occluded.",
             "GPU");
DEFINE_int32(
    query_occlusion_sample_upper_threshold, 100,
    "Set to higher number than query_occlusion_sample_lower_threshold. This "
    "value is ignored if query_occlusion_sample_lower_threshold is set to -1.",
    "GPU");

DEFINE_int32(anisotropic_override, -1,
             "Forces anisotropic filtering (AF) for eligible textures.\n"
             "Higher values keep textures sharper at oblique angles at the "
             "cost of GPU bandwidth, though most GPUs handle up to 16x fine.\n"
             "In rare cases, forcing AF can introduce visual artifacts.\n"
             " -1 = No override\n"
             "  0 = Disable anisotropic filtering\n"
             "  1 = Force 1x anisotropic filtering\n"
             "  2 = Force 2x anisotropic filtering\n"
             "  3 = Force 4x anisotropic filtering\n"
             "  4 = Force 8x anisotropic filtering\n"
             "  5 = Force 16x anisotropic filtering",
             "GPU");

constexpr uint32_t kPM4WaitRegMemYieldIntervalDefault = 8;
DEFINE_uint32(pm4_wait_reg_mem_yield_interval,
              kPM4WaitRegMemYieldIntervalDefault,
              "Number of PM4 WAIT_REG_MEM poll misses before yielding the GPU "
              "command thread. 1 restores the old yield-on-every-miss "
              "behavior.",
              "GPU");
DEFINE_bool(pm4_wait_reg_mem_event, true,
            "Use physical memory write callbacks to wake PM4 WAIT_REG_MEM "
            "memory waits instead of only scheduler-yield polling.",
            "GPU");
DEFINE_uint32(
    pm4_wait_reg_mem_log_spins, 0,
    "Log PM4 WAIT_REG_MEM packets that miss at least this many polls. "
    "0 disables logging.",
    "GPU");
DEFINE_uint32(pm4_wait_reg_mem_log_limit, 128,
              "Maximum number of PM4 WAIT_REG_MEM spin logs per run.", "GPU");
DEFINE_uint32(
    pm4_memory_write_log_address, 0,
    "Log PM4 memory writes to this physical dword address. 0 disables logging.",
    "GPU");
DEFINE_bool(vulkan_log_frame_counters, false,
            "Log Vulkan per-frame profiling counters periodically.", "GPU");
DEFINE_uint32(vulkan_log_frame_counters_interval, 60,
              "Frame interval for Vulkan per-frame profiling counter logs. "
              "Values below 1 log every frame.",
              "GPU");
DEFINE_bool(vulkan_resolve_skip_redundant_edram_dumps, false,
            "Skip repeated host render target to EDRAM dumps for identical "
            "resolve tile ranges until a host render target write invalidates "
            "the cached dump.",
            "GPU");
#if XE_PLATFORM_MAC
constexpr bool kVulkanDirectFboResolvesDefault = true;
constexpr bool kVulkanDirectFboDepthResolvesDefault = true;
constexpr bool kVulkanDirectFboTextureMaterializationDefault = true;
constexpr uint32_t
    kVulkanDirectFboTextureMaterializationRgb10a2MaxBytesDefault = 4 * 1024 *
                                                                  1024;
#else
constexpr bool kVulkanDirectFboResolvesDefault = false;
constexpr bool kVulkanDirectFboDepthResolvesDefault = false;
constexpr bool kVulkanDirectFboTextureMaterializationDefault = false;
constexpr uint32_t
    kVulkanDirectFboTextureMaterializationRgb10a2MaxBytesDefault = 0;
#endif

DEFINE_bool(vulkan_direct_fbo_resolves, kVulkanDirectFboResolvesDefault,
            "Resolve simple Vulkan FBO color render targets "
            "directly into guest memory without first dumping to the EDRAM "
            "storage buffer. Unsupported cases fall back to the normal path.",
            "GPU");
DEFINE_bool(vulkan_direct_fbo_resolve_in_render_pass, false,
            "Experiment: perform eligible direct FBO color resolves in a "
            "second render-pass subpass instead of a compute dispatch. "
            "Requires vulkan_direct_fbo_resolves.",
            "GPU");
DEFINE_bool(vulkan_direct_fbo_depth_resolves,
            kVulkanDirectFboDepthResolvesDefault,
            "Include simple depth render targets in direct "
            "Vulkan FBO resolves. Requires vulkan_direct_fbo_resolves.",
            "GPU");
DEFINE_bool(vulkan_direct_fbo_fast_4x_color_via_full, true,
            "Experiment: run fast 4x MSAA color FBO resolves through the full "
            "32bpp direct resolve shader to avoid EDRAM dump/copy fallback. "
            "This is less bit-exact than the old fast copy path.",
            "GPU");
DEFINE_bool(vulkan_direct_fbo_texture_materialization,
            kVulkanDirectFboTextureMaterializationDefault,
            "While performing eligible direct Vulkan FBO color "
            "resolves to 8_8_8_8 textures, also update an exact matching "
            "cached texture image in the same compute dispatch. This can "
            "avoid the subsequent texture detile and buffer-to-image upload. "
            "Requires "
            "vulkan_direct_fbo_resolves.",
            "GPU");
DEFINE_uint32(
    vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes,
    kVulkanDirectFboTextureMaterializationRgb10a2MaxBytesDefault,
    "Maximum guest byte size of an individual 2_10_10_10 direct "
    "FBO texture materialization. 0 disables 2_10_10_10 materialization. "
    "Use a small value first because unrestricted 2_10_10_10 storage-image "
    "materialization has produced visual corruption on MoltenVK.",
    "GPU");
UPDATE_from_bool(vulkan_direct_fbo_resolves, 2026, 7, 19, 0, false);
UPDATE_from_bool(vulkan_direct_fbo_depth_resolves, 2026, 7, 19, 1, false);
UPDATE_from_bool(vulkan_direct_fbo_texture_materialization, 2026, 7, 19, 2,
                 false);
UPDATE_from_uint32(
    vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes, 2026, 7, 18,
    10, 0);
DEFINE_bool(vulkan_direct_fbo_resolve_log, false,
            "Log direct Vulkan FBO resolve candidate fallback reasons.", "GPU");
DEFINE_uint32(vulkan_direct_fbo_resolve_log_limit, 256,
              "Maximum number of direct Vulkan FBO resolve diagnostic log "
              "entries per run. 0 disables the cap.",
              "GPU");
DEFINE_bool(
    vulkan_direct_fbo_clear_outside_render_pass, false,
    "When a direct Vulkan FBO color resolve is immediately followed by "
    "clearing the entire source render target (no depth clear, no associated "
    "transfers), clear it with vkCmdClearColorImage outside of a render pass "
    "instead of re-entering a render pass for vkCmdClearAttachments. Avoids a "
    "render-pass re-entry and the Apple GPU tile load/store cycle per resolved "
    "render target. Requires vulkan_direct_fbo_resolves.",
    "GPU");
DEFINE_bool(
    vulkan_direct_fbo_clear_compute_rect, false,
    "When a direct Vulkan FBO color resolve is immediately followed by "
    "clearing that render target (no depth clear, no associated transfers), "
    "clear exactly the guest clear rectangle with a compute dispatch writing "
    "the packed clear word through an R32_UINT storage view of the render "
    "target image. Unlike vulkan_direct_fbo_clear_outside_render_pass, this "
    "also covers sub-rectangle clears, and it stays in the compute encoder of "
    "the resolve instead of re-entering a render pass for "
    "vkCmdClearAttachments. Requires vulkan_direct_fbo_resolves.",
    "GPU");
DEFINE_bool(vulkan_gpu_shader_labels, false,
            "Name guest graphics pipelines (vertex / pixel shader hashes) and "
            "wrap guest draw render passes in VK_EXT_debug_utils label "
            "regions carrying the shader hashes, so GPU profilers (Metal "
            "System Trace encoder labels, flame graph tooling) can attribute "
            "render encoder time to specific guest shaders.", "GPU");
DEFINE_bool(vulkan_coalesce_pipeline_barriers, false,
            "Emit one vkCmdPipelineBarrier per barrier flush (unioned "
            "execution stages) instead of one call per pending entry. "
            "Consecutive barrier calls with no intervening commands are "
            "equivalent to a single unioned call; MoltenVK maps each barrier "
            "call to a Metal encoder boundary on Apple silicon, so this "
            "directly reduces GPU encoder switches across all stages.", "GPU");
DEFINE_bool(vulkan_debug_pass_end_log, false,
            "Log the first render pass ends and same-target re-entries per "
            "process with the requesting barrier source / producer and the "
            "shader hashes of the pass - for diagnosing render pass "
            "fragmentation (many short render passes into the same render "
            "target per frame).", "GPU");
DEFINE_bool(vulkan_static_texture_signs, false,
            "Resolve texture signedness at pipeline creation instead of "
            "runtime shader branches: when all textures used by a pixel "
            "shader have uniformly signed or uniformly unsigned swizzled "
            "signs for this draw, the pipeline bakes that choice and each "
            "texture fetch compiles to one direct sample instead of dual "
            "signed/unsigned branches. Falls back to the runtime path for "
            "mixed signs.", "GPU");

DEFINE_bool(vulkan_direct_texture_load_storage_image_2_10_10_10, false,
            "Extend direct storage-image texture loads to guest 2_10_10_10 "
            "(host A2B10G10R10) textures, both single-level and the mip-base "
            "hybrid, writing raw 32-bit words through an R32_UINT view (the "
            "same mechanism as the RGB10A2 direct resolve materialization). "
            "Requires vulkan_direct_texture_load_storage_image (default on "
            "macOS). Experimental: verify visuals, disable if corruption.",
            "GPU");
DEFINE_bool(
    vulkan_batch_direct_resolves, false,
    "Batch consecutive direct Vulkan FBO resolves that are not resolved "
    "inside a render pass into a single Metal compute encoder by deferring "
    "their dispatches and submitting all barriers once. Reduces compute "
    "encoder machinery cost per frame. Requires vulkan_direct_fbo_resolves. "
    "Experimental: verify visuals, disable if corruption.",
    "GPU");
DEFINE_uint32(
    vulkan_max_frames_in_flight, 3,
    "Maximum number of frames the CPU may stay ahead of the GPU before "
    "blocking in BeginSubmission (pipeline depth). Lowering to 1-2 reduces "
    "input latency at the cost of GPU starvation tolerance on slow CPU "
    "frames; it does not change frame time (the GPU sets the pace). Must be "
    "1-3 (resource arrays are sized for 3).",
    "GPU");

DEFINE_bool(no_discard_stencil_in_transfer_pipelines, false,
            "Skip stencil bit discard in render target transfer pipelines. "
            "May improve performance on some GPUs.",
            "GPU");

DEFINE_bool(gpu_3d_to_2d_texture, true,
            "Handle shaders that sample 3D textures as 2D by creating a 2D "
            "texture from slice 0 of the guest memory.",
            "GPU");

DEFINE_bool(
    async_shader_compilation, true,
    "Compile shaders and create pipelines asynchronously in background "
    "threads. "
    "Eliminates shader compilation stutter but may cause brief rendering "
    "artifacts while pipelines are being created. When disabled, pipelines are "
    "created synchronously which causes stutter but no visual artifacts.",
    "GPU");

DEFINE_bool(vulkan_debug_draw_log, false,
            "Log Vulkan guest draw primitive, host primitive, pipeline, render "
            "target, depth and blend state for diagnosing draw artifacts.",
            "GPU");

DEFINE_int32(
    vulkan_debug_line_draw_filter, 0,
    "Temporary Vulkan line draw artifact diagnostic filter.\n"
    "0 = do not discard line draws.\n"
    "1 = discard guest line-list and line-strip draws before primitive "
    "processing, matching the existing MoltenVK Forza Horizon workaround.\n"
    "2 = discard draws whose host topology is line-like, including converted "
    "line strips, quad-list adjacency input, or line polygon mode.",
    "GPU");

DEFINE_bool(vulkan_debug_disable_depth_bias, false,
            "For Vulkan draw artifact debugging, force dynamic depth bias to "
            "zero in the FBO render target path.",
            "GPU");

DEFINE_bool(
    vulkan_debug_depth_draw_log, false,
    "For Vulkan FBO draw artifact debugging, log each unique combination of "
    "guest depth/stencil state, render pass depth attachment presence, and "
    "the bound host depth render target, plus creation of new host depth "
    "render target images and depth render target ownership transfers.",
    "GPU");

DEFINE_int32(vulkan_debug_host_vertex_shader_draw_filter, 0,
             "Temporary Vulkan host vertex shader draw diagnostic filter.\n"
             "0 = do not discard by host vertex shader type.\n"
             "1 = discard point-list-as-triangle-strip draws.\n"
             "2 = discard rectangle-list-as-triangle-strip draws.\n"
             "3 = discard point-list-as-triangle-strip and "
             "rectangle-list-as-triangle-strip draws.",
             "GPU");

DEFINE_int32(vulkan_debug_guest_primitive_draw_filter, -1,
             "Temporary Vulkan guest primitive draw diagnostic filter.\n"
             "-1 = do not discard by guest primitive type.\n"
             "Other values = discard draw if the guest primitive type matches "
             "the filter.",
             "GPU");

DEFINE_int32(
    vulkan_debug_interpolator_sampling_override, -1,
    "Temporary Vulkan pixel interpolator sampling diagnostic override.\n"
    "-1 = use guest interpolator sampling registers.\n"
    "0 = force all active pixel interpolators to centroid sampling.\n"
    "1 = force all active pixel interpolators to center sampling.",
    "GPU");

DEFINE_uint32(
    vulkan_debug_interpolator_center_mask, 0,
    "Temporary Vulkan pixel interpolator sampling diagnostic bit mask. Bits "
    "set "
    "here force matching interpolators to center sampling while leaving other "
    "interpolators at the guest-selected sampling location.",
    "GPU");

DEFINE_bool(vulkan_debug_force_1x_msaa, false,
            "Temporary Vulkan render diagnostic override. Forces guest MSAA "
            "sample count handling to 1x in render target, pipeline and shader "
            "state.",
            "GPU");

DEFINE_bool(vulkan_debug_force_1x_msaa_shader_state, false,
            "Temporary Vulkan render diagnostic override. Keeps render target "
            "MSAA layout unchanged, but makes shader interpolation and FSI "
            "system constants see 1x MSAA.",
            "GPU");
