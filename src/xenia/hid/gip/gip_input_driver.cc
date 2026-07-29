/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/hid/gip/gip_input_driver.h"

#include <libusb.h>

#include <algorithm>
#include <array>
#include <cstring>

#include "xenia/base/logging.h"

namespace xe::hid::gip {
namespace {

constexpr uint16_t kMicrosoftVendorId = 0x045E;
constexpr uint16_t kOriginalXboxOneControllerProductId = 0x02D1;
constexpr uint8_t kGipCommandAck = 0x01;
constexpr uint8_t kGipCommandGuide = 0x07;
constexpr uint8_t kGipCommandInput = 0x20;
constexpr uint32_t kControllerUserIndex = 0;

uint16_t ReadLE16(const uint8_t* data) {
  return uint16_t(data[0]) | (uint16_t(data[1]) << 8);
}

int16_t ReadLES16(const uint8_t* data) {
  return static_cast<int16_t>(ReadLE16(data));
}

}  // namespace

GipInputDriver::GipInputDriver(xe::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order) {}

GipInputDriver::~GipInputDriver() {
  stop_requested_ = true;
  if (input_thread_.joinable()) {
    input_thread_.join();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  CloseControllerLocked();
  if (usb_context_) {
    libusb_exit(usb_context_);
    usb_context_ = nullptr;
  }
}

X_STATUS GipInputDriver::Setup() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const int result = libusb_init(&usb_context_);
    if (result != LIBUSB_SUCCESS) {
      XELOGE("GIP: libusb initialization failed: {}",
             libusb_error_name(result));
      return X_STATUS_UNSUCCESSFUL;
    }
    XELOGI(
        "GIP: USB driver initialized for original Xbox One controller "
        "(045e:02d1); hot-plug enabled");
    if (!OpenControllerLocked()) {
      XELOGI("GIP: waiting for Xbox One USB controller (045e:02d1)");
    }
  }
  stop_requested_ = false;
  input_thread_ = std::thread(&GipInputDriver::InputThreadMain, this);
  return X_STATUS_SUCCESS;
}

bool GipInputDriver::EnsureConnectedLocked() {
  if (connected_) {
    return true;
  }
  const auto now = std::chrono::steady_clock::now();
  if (last_open_attempt_.time_since_epoch().count() != 0 &&
      now - last_open_attempt_ < std::chrono::seconds(1)) {
    return false;
  }
  last_open_attempt_ = now;
  return OpenControllerLocked();
}

bool GipInputDriver::OpenControllerLocked() {
  if (!usb_context_ || controller_) {
    return connected_;
  }

  controller_ = libusb_open_device_with_vid_pid(
      usb_context_, kMicrosoftVendorId, kOriginalXboxOneControllerProductId);
  if (!controller_) {
    return false;
  }

  libusb_set_auto_detach_kernel_driver(controller_, 1);
  int result = libusb_claim_interface(controller_, 0);
  if (result != LIBUSB_SUCCESS) {
    XELOGE("GIP: unable to claim Xbox controller USB interface: {}",
           libusb_error_name(result));
    CloseControllerLocked();
    return false;
  }

  libusb_config_descriptor* config = nullptr;
  result = libusb_get_active_config_descriptor(libusb_get_device(controller_),
                                               &config);
  if (result != LIBUSB_SUCCESS || !config || config->bNumInterfaces == 0) {
    XELOGE("GIP: unable to read Xbox controller USB endpoints: {}",
           libusb_error_name(result));
    if (config) {
      libusb_free_config_descriptor(config);
    }
    CloseControllerLocked();
    return false;
  }

  const libusb_interface& interface = config->interface[0];
  if (interface.num_altsetting > 0) {
    const libusb_interface_descriptor& descriptor = interface.altsetting[0];
    for (uint8_t i = 0; i < descriptor.bNumEndpoints; ++i) {
      const libusb_endpoint_descriptor& endpoint = descriptor.endpoint[i];
      if ((endpoint.bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) !=
          LIBUSB_TRANSFER_TYPE_INTERRUPT) {
        continue;
      }
      if ((endpoint.bEndpointAddress & LIBUSB_ENDPOINT_DIR_MASK) ==
          LIBUSB_ENDPOINT_IN) {
        input_endpoint_ = endpoint.bEndpointAddress;
      } else {
        output_endpoint_ = endpoint.bEndpointAddress;
      }
    }
  }
  libusb_free_config_descriptor(config);

  if (!input_endpoint_ || !output_endpoint_) {
    XELOGE("GIP: Xbox controller has no usable interrupt endpoints");
    CloseControllerLocked();
    return false;
  }

  connected_ = true;
  sequence_ = 1;
  input_report_logged_ = false;
  active_input_logged_ = false;
  {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    state_ = {};
  }

  // Wait for the controller to announce itself before entering input mode.
  // The original 02d1 firmware resets if output arrives while it is still
  // enumerating. Newer firmware is more forgiving here.
  std::array<uint8_t, 64> announce{};
  for (int attempt = 0; attempt < 5; ++attempt) {
    int transferred = 0;
    result =
        libusb_interrupt_transfer(controller_, input_endpoint_, announce.data(),
                                  int(announce.size()), &transferred, 100);
    if (result == LIBUSB_SUCCESS) {
      HandlePacketLocked(announce.data(), transferred);
      if (transferred >= 4 && announce[0] == 0x02) {
        break;
      }
      continue;
    }
    if (result == LIBUSB_ERROR_TIMEOUT) {
      break;
    }
    if (result == LIBUSB_ERROR_NO_DEVICE || result == LIBUSB_ERROR_NOT_FOUND) {
      CloseControllerLocked();
      return false;
    }
    break;
  }

  // Enter input mode. LED and rumble setup are deliberately deferred until
  // the application requests output, minimizing traffic during startup.
  uint8_t start[] = {0x05, 0x20, sequence_++, 0x01, 0x00};
  if (!SendPacketLocked(start, sizeof(start))) {
    XELOGE("GIP: failed to start Xbox controller input mode");
    CloseControllerLocked();
    return false;
  }

  XELOGI("GIP: connected original Xbox One USB controller (045e:02d1)");
  return true;
}

void GipInputDriver::CloseControllerLocked() {
  if (controller_) {
    libusb_release_interface(controller_, 0);
    libusb_close(controller_);
    controller_ = nullptr;
  }
  if (connected_) {
    XELOGI("GIP: Xbox One USB controller disconnected");
  }
  connected_ = false;
  input_report_logged_ = false;
  active_input_logged_ = false;
  input_endpoint_ = 0;
  output_endpoint_ = 0;
  {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    state_ = {};
  }
}

bool GipInputDriver::SendPacketLocked(uint8_t* data, int size, int timeout_ms) {
  if (!controller_ || !output_endpoint_) {
    return false;
  }
  int transferred = 0;
  const int result = libusb_interrupt_transfer(
      controller_, output_endpoint_, data, size, &transferred, timeout_ms);
  if (result == LIBUSB_ERROR_NO_DEVICE || result == LIBUSB_ERROR_NOT_FOUND) {
    CloseControllerLocked();
  }
  return result == LIBUSB_SUCCESS && transferred == size;
}

void GipInputDriver::SendAckLocked(const uint8_t* data, int size) {
  if (size < 4 || (data[1] & 0x30) != 0x30) {
    return;
  }
  uint8_t ack[] = {kGipCommandAck, 0x20, data[2], 0x09, 0x00, data[0], 0x20,
                   data[3],        0x00, 0x00,    0x00, 0x00, 0x00};
  if (data[0] == 0x04 && data[1] == 0xF0) {
    ack[11] = 0x80;
  }
  SendPacketLocked(ack, sizeof(ack));
}

void GipInputDriver::HandlePacketLocked(const uint8_t* data, int size) {
  if (size < 5) {
    return;
  }

  SendAckLocked(data, size);
  if (!connected_) {
    return;
  }
  std::lock_guard<std::mutex> state_lock(state_mutex_);
  X_INPUT_GAMEPAD gamepad = state_.gamepad;

  if (data[0] == kGipCommandGuide) {
    if (data[4] & 0x01) {
      gamepad.buttons = uint16_t(gamepad.buttons) | X_INPUT_GAMEPAD_GUIDE;
    } else {
      gamepad.buttons = uint16_t(gamepad.buttons) & ~X_INPUT_GAMEPAD_GUIDE;
    }
  } else if (data[0] == kGipCommandInput && size >= 18) {
    if (!input_report_logged_) {
      XELOGI("GIP: receiving Xbox One controller input reports");
      input_report_logged_ = true;
    }
    uint16_t buttons = 0;
    buttons |= (data[5] & 0x01) ? X_INPUT_GAMEPAD_DPAD_UP : 0;
    buttons |= (data[5] & 0x02) ? X_INPUT_GAMEPAD_DPAD_DOWN : 0;
    buttons |= (data[5] & 0x04) ? X_INPUT_GAMEPAD_DPAD_LEFT : 0;
    buttons |= (data[5] & 0x08) ? X_INPUT_GAMEPAD_DPAD_RIGHT : 0;
    buttons |= (data[4] & 0x04) ? X_INPUT_GAMEPAD_START : 0;
    buttons |= (data[4] & 0x08) ? X_INPUT_GAMEPAD_BACK : 0;
    buttons |= (data[5] & 0x40) ? X_INPUT_GAMEPAD_LEFT_THUMB : 0;
    buttons |= (data[5] & 0x80) ? X_INPUT_GAMEPAD_RIGHT_THUMB : 0;
    buttons |= (data[5] & 0x10) ? X_INPUT_GAMEPAD_LEFT_SHOULDER : 0;
    buttons |= (data[5] & 0x20) ? X_INPUT_GAMEPAD_RIGHT_SHOULDER : 0;
    buttons |= uint16_t(gamepad.buttons) & X_INPUT_GAMEPAD_GUIDE;
    buttons |= (data[4] & 0x10) ? X_INPUT_GAMEPAD_A : 0;
    buttons |= (data[4] & 0x20) ? X_INPUT_GAMEPAD_B : 0;
    buttons |= (data[4] & 0x40) ? X_INPUT_GAMEPAD_X : 0;
    buttons |= (data[4] & 0x80) ? X_INPUT_GAMEPAD_Y : 0;
    gamepad.buttons = buttons;

    gamepad.left_trigger =
        static_cast<uint8_t>(std::min<uint16_t>(ReadLE16(data + 6) >> 2, 255));
    gamepad.right_trigger =
        static_cast<uint8_t>(std::min<uint16_t>(ReadLE16(data + 8) >> 2, 255));
    gamepad.thumb_lx = ReadLES16(data + 10);
    gamepad.thumb_ly = ReadLES16(data + 12);
    gamepad.thumb_rx = ReadLES16(data + 14);
    gamepad.thumb_ry = ReadLES16(data + 16);

    if (!active_input_logged_ &&
        (uint16_t(gamepad.buttons) != 0 || gamepad.left_trigger > 30 ||
         gamepad.right_trigger > 30 || int16_t(gamepad.thumb_lx) > 8000 ||
         int16_t(gamepad.thumb_lx) < -8000 ||
         int16_t(gamepad.thumb_ly) > 8000 ||
         int16_t(gamepad.thumb_ly) < -8000 ||
         int16_t(gamepad.thumb_rx) > 8000 ||
         int16_t(gamepad.thumb_rx) < -8000 ||
         int16_t(gamepad.thumb_ry) > 8000 ||
         int16_t(gamepad.thumb_ry) < -8000)) {
      XELOGI(
          "GIP: active input buttons={:04X} LT={} RT={} LX={} LY={} RX={} "
          "RY={}",
          uint16_t(gamepad.buttons), uint8_t(gamepad.left_trigger),
          uint8_t(gamepad.right_trigger), int16_t(gamepad.thumb_lx),
          int16_t(gamepad.thumb_ly), int16_t(gamepad.thumb_rx),
          int16_t(gamepad.thumb_ry));
      active_input_logged_ = true;
    }
  } else {
    return;
  }

  if (std::memcmp(&state_.gamepad, &gamepad, sizeof(gamepad)) != 0) {
    state_.gamepad = gamepad;
    state_.packet_number = uint32_t(state_.packet_number) + 1;
  }
}

void GipInputDriver::InputThreadMain() {
  std::array<uint8_t, 64> data{};
  while (!stop_requested_) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!EnsureConnectedLocked()) {
      lock.unlock();
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }

    int transferred = 0;
    const int result =
        libusb_interrupt_transfer(controller_, input_endpoint_, data.data(),
                                  int(data.size()), &transferred, 100);
    if (result == LIBUSB_SUCCESS) {
      HandlePacketLocked(data.data(), transferred);
      continue;
    }
    if (result == LIBUSB_ERROR_TIMEOUT) {
      continue;
    }
    if (result == LIBUSB_ERROR_NO_DEVICE || result == LIBUSB_ERROR_NOT_FOUND) {
      CloseControllerLocked();
      continue;
    }
    XELOGW("GIP: Xbox controller read failed: {}", libusb_error_name(result));
    CloseControllerLocked();
  }
}

X_RESULT GipInputDriver::GetCapabilities(uint32_t user_index, uint32_t flags,
                                         X_INPUT_CAPABILITIES* out_caps) {
  if (!out_caps || user_index >= XUserMaxUserCount) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  if (user_index != kControllerUserIndex) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  if (!connected_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  std::memset(out_caps, 0, sizeof(*out_caps));
  out_caps->type = XINPUT_DEVTYPE_GAMEPAD;
  out_caps->sub_type = XINPUT_DEVSUBTYPE_GAMEPAD;
  // Output reports repeatedly reset the original 02d1 firmware through
  // macOS's USB stack. Advertise input-only support so games don't send
  // vibration updates that interrupt the input stream.
  out_caps->flags = 0;
  out_caps->gamepad.buttons = 0xF7FF;
  out_caps->gamepad.left_trigger = 0xFF;
  out_caps->gamepad.right_trigger = 0xFF;
  out_caps->gamepad.thumb_lx = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_ly = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_rx = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_ry = static_cast<int16_t>(0xFFFFu);
  out_caps->vibration.left_motor_speed = 0;
  out_caps->vibration.right_motor_speed = 0;
  return X_ERROR_SUCCESS;
}

X_RESULT GipInputDriver::GetState(uint32_t user_index,
                                  X_INPUT_STATE* out_state) {
  if (!out_state || user_index >= XUserMaxUserCount) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  if (user_index != kControllerUserIndex) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  if (!connected_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  std::lock_guard<std::mutex> state_lock(state_mutex_);
  if (!connected_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  *out_state = state_;
  return X_ERROR_SUCCESS;
}

X_RESULT GipInputDriver::SetState(uint32_t user_index,
                                  X_INPUT_VIBRATION* vibration) {
  if (!vibration || user_index >= XUserMaxUserCount) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  if (user_index != kControllerUserIndex) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Acknowledge the request without sending it to the controller. See the
  // capabilities note above; input stability is more important than rumble.
  return connected_ ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT GipInputDriver::GetKeystroke(uint32_t user_index, uint32_t flags,
                                      X_INPUT_KEYSTROKE* out_keystroke) {
  const bool any_user = user_index == XUserIndexAny;
  if (!out_keystroke || (!any_user && user_index >= XUserMaxUserCount)) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  if (!any_user && user_index != kControllerUserIndex) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  return connected_ ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
}

InputType GipInputDriver::GetInputType() const { return InputType::Controller; }

}  // namespace xe::hid::gip
