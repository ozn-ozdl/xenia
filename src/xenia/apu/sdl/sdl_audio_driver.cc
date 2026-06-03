/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/apu/sdl/sdl_audio_driver.h"

#include <cstring>

#include "xenia/apu/apu_flags.h"
#include "xenia/apu/conversion.h"
#include "xenia/base/assert.h"
#include "xenia/base/logging.h"
#include "xenia/base/profiling.h"
#include "xenia/helper/sdl/sdl_helper.h"

namespace xe {
namespace apu {
namespace sdl {
namespace {

void UpdateHighWater(std::atomic<uint32_t>& high_water, uint32_t value) {
  uint32_t previous = high_water.load(std::memory_order_relaxed);
  while (value > previous &&
         !high_water.compare_exchange_weak(previous, value,
                                           std::memory_order_relaxed,
                                           std::memory_order_relaxed)) {
  }
}

}  // namespace

SDLAudioDriver::SDLAudioDriver(xe::threading::Semaphore* semaphore,
                               uint32_t frequency, uint32_t channels,
                               bool need_format_conversion)
    : semaphore_(semaphore),
      frame_frequency_(frequency),
      frame_channels_(channels),
      need_format_conversion_(need_format_conversion) {
  switch (frame_channels_) {
    case 6:
      channel_samples_ = 256;
      break;
    case 2:
      channel_samples_ = 768;
      break;
    default:
      assert_unhandled_case(frame_channels_);
  }
  frame_size_ = sizeof(float) * frame_channels_ * channel_samples_;
  assert_true(frame_size_ <= kFrameSizeMax);
  assert_true(!need_format_conversion_ || frame_channels_ == 6);
}

SDLAudioDriver::~SDLAudioDriver() {
  assert_true(frames_queued_.empty());
  assert_true(frames_unused_.empty());
};

bool SDLAudioDriver::Initialize() {
  SDL_version ver = {};
  SDL_GetVersion(&ver);
  if ((ver.major < 2) || (ver.major == 2 && ver.minor == 0 && ver.patch < 8)) {
    XELOGW(
        "SDL library version {}.{}.{} is outdated. "
        "You may experience choppy audio.",
        ver.major, ver.minor, ver.patch);
  }

  if (!xe::helper::sdl::SDLHelper::Prepare()) {
    return false;
  }
  if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
    return false;
  }
  sdl_initialized_ = true;

  // Preallocate frame buffers so SubmitFrame never hits the heap at runtime.
  const size_t samples_per_frame = frame_channels_ * channel_samples_;
  for (size_t i = 0; i < kMaxQueuedFrames; ++i) {
    frames_unused_.push(new float[samples_per_frame]);
  }

  SDL_AudioSpec desired_spec = {};
  SDL_AudioSpec obtained_spec;
  desired_spec.freq = frame_frequency_;
  desired_spec.format = AUDIO_F32;
  desired_spec.channels = frame_channels_;
  desired_spec.samples = channel_samples_;
  desired_spec.callback = SDLCallback;
  desired_spec.userdata = this;
  // Allow the hardware to decide between 5.1 and stereo,
  // unless the input is stereo
  int allowed_change =
      frame_channels_ != 2 ? SDL_AUDIO_ALLOW_CHANNELS_CHANGE : 0;
  for (int i = 0; i < 2; i++) {
    sdl_device_id_ = SDL_OpenAudioDevice(nullptr, 0, &desired_spec,
                                         &obtained_spec, allowed_change);
    if (sdl_device_id_ <= 0) {
      XELOGE("SDL_OpenAudioDevice() failed.");
      return false;
    }
    if (obtained_spec.channels == 2 || obtained_spec.channels == 6) {
      break;
    }
    // If the system is 4 or 7.1, let SDL convert
    allowed_change = 0;
    SDL_CloseAudioDevice(sdl_device_id_);
    sdl_device_id_ = -1;
  }
  if (sdl_device_id_ <= 0) {
    XELOGE("Failed to get a compatible SDL Audio Device.");
    return false;
  }
  sdl_device_channels_ = obtained_spec.channels;

  SDL_PauseAudioDevice(sdl_device_id_, 0);

  return true;
}

void SDLAudioDriver::SubmitFrame(float* frame) {
  float* output_frame = nullptr;
  {
    std::unique_lock<std::mutex> guard(frames_mutex_);

    // Drop the oldest frame when the queue is full to bound latency.
    if (frames_queued_.size() >= kMaxQueuedFrames) {
      output_frame = frames_queued_.front();
      frames_queued_.pop();
      frames_dropped_.fetch_add(1, std::memory_order_relaxed);
    }

    if (!output_frame) {
      if (frames_unused_.empty()) {
        // All preallocated buffers are in the queue; drop the incoming frame.
        frames_dropped_.fetch_add(1, std::memory_order_relaxed);
        COUNT_profile_set("apu/sdl/frames_queued", frames_queued_.size());
        COUNT_profile_set("apu/sdl/frames_dropped", frames_dropped_.load());
        return;
      }
      output_frame = frames_unused_.top();
      frames_unused_.pop();
    }
  }

  std::memcpy(output_frame, frame, frame_size_);

  {
    std::unique_lock<std::mutex> guard(frames_mutex_);
    frames_queued_.push(output_frame);
    frames_submitted_.fetch_add(1, std::memory_order_relaxed);
    UpdateHighWater(frames_queued_high_water_,
                    uint32_t(frames_queued_.size()));
    COUNT_profile_set("apu/sdl/frames_queued", frames_queued_.size());
    COUNT_profile_set("apu/sdl/frames_queued_high_water",
                      frames_queued_high_water_.load());
    COUNT_profile_set("apu/sdl/frames_submitted", frames_submitted_.load());
    COUNT_profile_set("apu/sdl/frames_dropped", frames_dropped_.load());
  }
}

void SDLAudioDriver::Pause() { SDL_PauseAudioDevice(sdl_device_id_, 1); }

void SDLAudioDriver::Resume() { SDL_PauseAudioDevice(sdl_device_id_, 0); }

void SDLAudioDriver::Shutdown() {
  if (sdl_device_id_ > 0) {
    SDL_CloseAudioDevice(sdl_device_id_);
    sdl_device_id_ = -1;
  }
  if (sdl_initialized_) {
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    sdl_initialized_ = false;
  }
  std::unique_lock<std::mutex> guard(frames_mutex_);
  while (!frames_unused_.empty()) {
    delete[] frames_unused_.top();
    frames_unused_.pop();
  };
  while (!frames_queued_.empty()) {
    delete[] frames_queued_.front();
    frames_queued_.pop();
  };
}

void SDLAudioDriver::SDLCallback(void* userdata, Uint8* stream, int len) {
  SCOPE_profile_cpu_f("apu");
  if (!userdata || !stream) {
    XELOGE("SDLAudioDriver::sdl_callback called with nullptr.");
    return;
  }
  const auto driver = static_cast<SDLAudioDriver*>(userdata);
  assert_true(len == sizeof(float) * driver->channel_samples_ *
                         driver->sdl_device_channels_);

  std::unique_lock<std::mutex> guard(driver->frames_mutex_);
  if (driver->frames_queued_.empty()) {
    std::memset(stream, 0, len);
    driver->frames_underrun_.fetch_add(1, std::memory_order_relaxed);
    COUNT_profile_set("apu/sdl/frames_queued", 0);
    COUNT_profile_set("apu/sdl/underruns",
                      driver->frames_underrun_.load());
    return;
  }

  auto buffer = driver->frames_queued_.front();
  driver->frames_queued_.pop();
  if (cvars::mute) {
    std::memset(stream, 0, len);
  } else if (driver->need_format_conversion_) {
    switch (driver->sdl_device_channels_) {
      case 2:
        conversion::sequential_6_BE_to_interleaved_2_LE(
            reinterpret_cast<float*>(stream), buffer,
            driver->channel_samples_);
        break;
      case 6:
        conversion::sequential_6_BE_to_interleaved_6_LE(
            reinterpret_cast<float*>(stream), buffer,
            driver->channel_samples_);
        break;
      default:
        assert_unhandled_case(driver->sdl_device_channels_);
        break;
    }
  } else {
    assert_true(driver->sdl_device_channels_ == driver->frame_channels_);
    if (driver->volume_ != 1.0f) {
      std::memset(stream, 0, len);
      SDL_MixAudioFormat(
          stream, reinterpret_cast<Uint8*>(buffer), AUDIO_F32, len,
          static_cast<int>(driver->volume_ * SDL_MIX_MAXVOLUME));
    } else {
      std::memcpy(stream, buffer, len);
    }
  }
  driver->frames_unused_.push(buffer);
  driver->frames_consumed_.fetch_add(1, std::memory_order_relaxed);
  COUNT_profile_set("apu/sdl/frames_queued", driver->frames_queued_.size());
  COUNT_profile_set("apu/sdl/frames_consumed",
                    driver->frames_consumed_.load());

  auto ret = driver->semaphore_->Release(1, nullptr);
  assert_true(ret);
};
}  // namespace sdl
}  // namespace apu
}  // namespace xe
