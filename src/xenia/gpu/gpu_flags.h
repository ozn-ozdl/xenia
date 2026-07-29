/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_GPU_FLAGS_H_
#define XENIA_GPU_GPU_FLAGS_H_
#include "xenia/base/cvar.h"

DECLARE_path(trace_gpu_prefix);
DECLARE_bool(trace_gpu_stream);

DECLARE_path(dump_shaders);

DECLARE_bool(vsync);

DECLARE_uint64(framerate_limit);

DECLARE_bool(gpu_allow_invalid_fetch_constants);

DECLARE_bool(non_seamless_cube_map);

DECLARE_bool(half_pixel_offset);

DECLARE_int32(query_occlusion_sample_lower_threshold);

DECLARE_int32(query_occlusion_sample_upper_threshold);

DECLARE_int32(anisotropic_override);

DECLARE_bool(disassemble_pm4);

DECLARE_uint32(pm4_wait_reg_mem_yield_interval);
DECLARE_bool(pm4_wait_reg_mem_event);
DECLARE_uint32(pm4_wait_reg_mem_log_spins);
DECLARE_uint32(pm4_wait_reg_mem_log_limit);
DECLARE_uint32(pm4_memory_write_log_address);
DECLARE_bool(vulkan_log_frame_counters);
DECLARE_uint32(vulkan_log_frame_counters_interval);
DECLARE_bool(vulkan_resolve_skip_redundant_edram_dumps);
DECLARE_bool(vulkan_direct_fbo_resolves);
DECLARE_bool(vulkan_direct_fbo_resolve_in_render_pass);
DECLARE_bool(vulkan_direct_fbo_depth_resolves);
DECLARE_bool(vulkan_direct_fbo_fast_4x_color_via_full);
DECLARE_bool(vulkan_direct_fbo_texture_materialization);
DECLARE_uint32(vulkan_direct_fbo_texture_materialization_rgb10a2_max_bytes);
DECLARE_bool(vulkan_direct_fbo_resolve_log);
DECLARE_uint32(vulkan_direct_fbo_resolve_log_limit);

DECLARE_bool(no_discard_stencil_in_transfer_pipelines);

DECLARE_bool(async_shader_compilation);
DECLARE_bool(submit_on_primary_buffer_end);

DECLARE_bool(gpu_3d_to_2d_texture);
DECLARE_bool(occlusion_query_log);

DECLARE_bool(metal_shader_disk_cache);
DECLARE_bool(metal_msc_debug_validation);
DECLARE_bool(metal_native_msl_debug_validation);
DECLARE_bool(metal_native_msl_fast_math);
DECLARE_int32(metal_native_msl_max_control_flow_cases);
DECLARE_bool(metal_pipeline_binary_archive);
DECLARE_int32(metal_draw_ring_count);
DECLARE_bool(metal_use_heaps);
DECLARE_int32(metal_heap_min_bytes);
DECLARE_bool(metal_texture_cache_use_private);
DECLARE_bool(metal_texture_upload_via_blit);
DECLARE_string(metal_residency_sets);
DECLARE_bool(metal_backend_telemetry);
DECLARE_int32(metal_backend_telemetry_interval);
DECLARE_bool(metal_root_rebuild_detail_telemetry);
DECLARE_bool(metal_disable_broken_optimizations);

DECLARE_bool(ac6_ground_fix);

DECLARE_bool(vulkan_debug_draw_log);

DECLARE_int32(vulkan_debug_line_draw_filter);

DECLARE_bool(vulkan_debug_disable_depth_bias);

DECLARE_int32(vulkan_debug_host_vertex_shader_draw_filter);

DECLARE_int32(vulkan_debug_guest_primitive_draw_filter);

DECLARE_int32(vulkan_debug_interpolator_sampling_override);

DECLARE_uint32(vulkan_debug_interpolator_center_mask);

DECLARE_bool(vulkan_debug_force_1x_msaa);
DECLARE_bool(metal_debug_force_1x_msaa);

DECLARE_bool(edram_float10_stats);
DECLARE_bool(resolve_dest_stats);

DECLARE_bool(vulkan_debug_force_1x_msaa_shader_state);

#define XE_GPU_FINE_GRAINED_DRAW_SCOPES 1

#endif  // XENIA_GPU_GPU_FLAGS_H_
