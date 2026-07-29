/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/trace_dump.h"

#include <cstdio>
#include <cstdlib>

#if XE_PLATFORM_WIN32
#include <stdlib.h>
#else
#include <unistd.h>
#endif

#include "third_party/stb/stb_image_write.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/profiling.h"
#include "xenia/base/string.h"
#include "xenia/base/threading.h"
#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/memory.h"
#include "xenia/ui/file_picker.h"
#include "xenia/ui/presenter.h"
#include "xenia/ui/window.h"
#include "xenia/xbox.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#undef _CRT_SECURE_NO_WARNINGS
#undef _CRT_NONSTDC_NO_DEPRECATE
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
#include "third_party/stb/stb_image_write.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif

DEFINE_path(target_trace_file, "", "Specifies the trace file to load.", "GPU");
DEFINE_path(trace_dump_path, "", "Output path for dumped files.", "GPU");
DEFINE_bool(
    trace_dump_shader_cache, true,
    "Initialize persistent shader storage before replaying (using the same "
    "default cache root as the game), so repeat trace dumps reuse compiled "
    "shaders instead of recompiling everything from scratch every run.",
    "GPU");
DEFINE_bool(
    trace_dump_fast_exit, true,
    "Exit the process immediately after writing outputs, skipping emulator "
    "teardown, which can hang in GraphicsSystem shutdown for headless "
    "replays. Persistent shader artifacts are flushed as they are stored, so "
    "the shader cache survives the early exit.",
    "GPU");
DEFINE_int32(trace_dump_capture_delay_ms, 0,
             "Sleep this many milliseconds after playback completes before "
             "capturing the framebuffer, to let in-flight GPU work drain "
             "before the readback (diagnostic for capture races).",
             "GPU");
DEFINE_string(trace_dump_memory, "",
              "If set to 'hex_base,hex_length', dump that guest physical "
              "memory range to <output>.mem after playback (diagnostic for "
              "verifying resolve output placement).",
              "GPU");

namespace xe {
namespace gpu {

using namespace xe::gpu::xenos;

TraceDump::TraceDump() = default;

TraceDump::~TraceDump() = default;

int TraceDump::Main(const std::vector<std::string>& args) {
  // Grab path from the flag or unnamed argument.
  std::filesystem::path path;
  std::filesystem::path output_path;
  if (!cvars::target_trace_file.empty()) {
    // Passed as a named argument.
    // TODO(benvanik): find something better than gflags that supports
    // unicode.
    path = cvars::target_trace_file;
  } else if (args.size() >= 2) {
    // Passed as an unnamed argument.
    path = xe::to_path(args[1]);

    if (args.size() >= 3) {
      output_path = xe::to_path(args[2]);
    }
  }

  if (path.empty()) {
    XELOGE("No trace file specified");
    return 5;
  }

  // Normalize the path and make absolute.
  auto abs_path = std::filesystem::absolute(path);
  XELOGI("Loading trace file {}...", abs_path);

  if (!Setup()) {
    XELOGE("Unable to setup trace dump tool");
    return 4;
  }
  if (!Load(std::move(abs_path))) {
    XELOGE("Unable to load trace file; not found?");
    return 5;
  }

  // Root file name for outputs.
  if (output_path.empty()) {
    base_output_path_ = cvars::trace_dump_path;
    auto output_name = path.filename().replace_extension();

    base_output_path_ = base_output_path_ / output_name;
  } else {
    base_output_path_ = output_path;
  }

  // Ensure output path exists.
  xe::filesystem::CreateParentFolder(base_output_path_);

  return Run();
}

bool TraceDump::Setup() {
  // Create the emulator but don't initialize so we can setup the window.
  emulator_ = std::make_unique<Emulator>("", "", "", "");
  X_STATUS result = emulator_->Setup(
      nullptr, nullptr, false, nullptr,
      [this]() { return CreateGraphicsSystem(); }, nullptr, true);
  if (XFAILED(result)) {
    XELOGE("Failed to setup emulator: {:08X}", result);
    return false;
  }
  graphics_system_ = emulator_->graphics_system();
  // Trace tools don't run a title, so the kernel never supplies the display
  // aspect ratio. A zero aspect disables the presenter's guest-output mailbox
  // and makes the otherwise successful replay impossible to capture.
  graphics_system_->SetScaledAspectRatio(16, 9);
  player_ = std::make_unique<TracePlayer>(graphics_system_);
  return true;
}

bool TraceDump::Load(const std::filesystem::path& trace_file_path) {
  trace_file_path_ = trace_file_path;

  if (!player_->Open(xe::path_to_utf8(trace_file_path_))) {
    XELOGE("Could not load trace file");
    return false;
  }

  InitializeShaderStorage();
  return true;
}

void TraceDump::InitializeShaderStorage() {
  if (!cvars::trace_dump_shader_cache || !graphics_system_) {
    return;
  }
  // Trace tools never launch a title, so Emulator never initializes shader
  // storage - without this, every run recompiles all shaders from scratch.
  // Use the same default cache root as xenia_main (storage root/cache_host)
  // so replays share the shader cache with live game runs.
  uint32_t title_id = 0;
  auto file = filesystem::OpenFile(trace_file_path_, "rb");
  if (file) {
    TraceHeader header = {};
    if (std::fread(&header, sizeof(header), 1, file) == 1) {
      title_id = header.title_id;
    }
    std::fclose(file);
  }
  std::filesystem::path cache_root =
      xe::filesystem::GetUserFolder() / "Xenia" / "cache_host";
  XELOGI("TraceDump: initializing shader storage at {} (title {:08X})",
         xe::path_to_utf8(cache_root), title_id);
  // Block until cached pipelines are prewarmed so the replay itself hits the
  // cache deterministically.
  graphics_system_->InitializeShaderStorage(cache_root, title_id, true);
}

int TraceDump::Run() {
  BeginHostCapture();
  player_->SeekFrame(0);
  player_->SeekCommand(
      static_cast<int>(player_->current_frame()->commands.size() - 1));
  player_->WaitOnPlayback();
  EndHostCapture();

  if (cvars::trace_dump_capture_delay_ms > 0) {
    xe::threading::Sleep(
        std::chrono::milliseconds(cvars::trace_dump_capture_delay_ms));
  }

  // Capture.
  int result = 0;
  ui::Presenter* presenter = graphics_system_->presenter();
  ui::RawImage raw_image;
  if (presenter && presenter->CaptureGuestOutput(raw_image)) {
    // Save framebuffer png.
    auto png_path = base_output_path_.replace_extension(".png");
    auto handle = filesystem::OpenFile(png_path, "wb");
    auto callback = [](void* context, void* data, int size) {
      fwrite(data, 1, size, (FILE*)context);
    };
    stbi_write_png_to_func(callback, handle, static_cast<int>(raw_image.width),
                           static_cast<int>(raw_image.height), 4,
                           raw_image.data.data(),
                           static_cast<int>(raw_image.stride));
    fclose(handle);
  } else {
    result = 1;
  }

  if (!cvars::trace_dump_memory.empty()) {
    uint32_t mem_base = 0;
    uint32_t mem_length = 0;
    if (std::sscanf(cvars::trace_dump_memory.c_str(), "%x,%x", &mem_base,
                    &mem_length) == 2 &&
        mem_length) {
      auto mem_path = base_output_path_.replace_extension(".mem");
      if (auto mem_handle = filesystem::OpenFile(mem_path, "wb")) {
        const uint8_t* translated =
            graphics_system_->memory()->TranslatePhysical(mem_base);
        std::fwrite(translated, 1, mem_length, mem_handle);
        std::fclose(mem_handle);
        XELOGI("TraceDump: wrote {} bytes of guest memory at 0x{:08X} to {}",
               mem_length, mem_base, xe::path_to_utf8(mem_path));
      }
    }
  }

  if (cvars::trace_dump_fast_exit) {
    // GraphicsSystem::Shutdown can hang waiting on a condition that is never
    // signaled for headless replays, adding minutes or blocking the tool
    // entirely. Outputs (and the shader cache, which is flushed per store)
    // are already on disk at this point.
    XELOGI("TraceDump: fast exit, skipping emulator teardown");
    xe::ShutdownLogging();
    std::fflush(stdout);
    std::fflush(stderr);
    _exit(result);
  }

  player_.reset();
  emulator_.reset();
  return result;
}

}  //  namespace gpu
}  //  namespace xe
