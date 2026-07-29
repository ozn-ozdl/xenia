/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_HID_GIP_GIP_INPUT_DRIVER_H_
#define XENIA_HID_GIP_GIP_INPUT_DRIVER_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>

#include "xenia/hid/input_driver.h"

struct libusb_context;
struct libusb_device_handle;

namespace xe::hid::gip {

// Userspace USB driver for the original, non-Bluetooth Xbox One controller.
// Its vendor-specific GIP interface is not exposed by macOS GameController.
class GipInputDriver final : public InputDriver {
 public:
  explicit GipInputDriver(xe::ui::Window* window, size_t window_z_order);
  ~GipInputDriver() override;

  X_STATUS Setup() override;
  X_RESULT GetCapabilities(uint32_t user_index, uint32_t flags,
                           X_INPUT_CAPABILITIES* out_caps) override;
  X_RESULT GetState(uint32_t user_index, X_INPUT_STATE* out_state) override;
  X_RESULT SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) override;
  X_RESULT GetKeystroke(uint32_t user_index, uint32_t flags,
                        X_INPUT_KEYSTROKE* out_keystroke) override;
  InputType GetInputType() const override;

 private:
  bool EnsureConnectedLocked();
  bool OpenControllerLocked();
  void CloseControllerLocked();
  void InputThreadMain();
  void HandlePacketLocked(const uint8_t* data, int size);
  bool SendPacketLocked(uint8_t* data, int size, int timeout_ms = 100);
  void SendAckLocked(const uint8_t* data, int size);

  std::mutex mutex_;
  std::mutex state_mutex_;
  std::thread input_thread_;
  std::atomic<bool> stop_requested_ = false;
  std::atomic<bool> connected_ = false;
  libusb_context* usb_context_ = nullptr;
  libusb_device_handle* controller_ = nullptr;
  uint8_t input_endpoint_ = 0;
  uint8_t output_endpoint_ = 0;
  uint8_t sequence_ = 1;
  bool input_report_logged_ = false;
  bool active_input_logged_ = false;
  std::chrono::steady_clock::time_point last_open_attempt_{};
  X_INPUT_STATE state_{};
};

}  // namespace xe::hid::gip

#endif  // XENIA_HID_GIP_GIP_INPUT_DRIVER_H_
