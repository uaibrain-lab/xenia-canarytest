/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_HID_XINPUT_XINPUT_INPUT_DRIVER_H_
#define XENIA_HID_XINPUT_XINPUT_INPUT_DRIVER_H_

#include <array>
#include <atomic>
#include <mutex>
#include "xenia/hid/input_driver.h"
#include "xenia/hid/xinput/embedded_keystroke_gate.h"

namespace xe {
namespace hid {
namespace xinput {

class XInputInputDriver final : public InputDriver {
 public:
  explicit XInputInputDriver(xe::ui::Window* window, size_t window_z_order);
  ~XInputInputDriver() override;

  X_STATUS Setup() override;
  // Only the embedded host enables this policy; standalone remains unchanged.
  void SetEmbeddedControls(uint32_t flags, uint32_t deadzone, uint32_t sensitivity, uint32_t rumble);
  void SetEmbeddedInputBlocked(bool blocked);

  X_RESULT GetCapabilities(uint32_t user_index, uint32_t flags,
                           X_INPUT_CAPABILITIES* out_caps) override;
  X_RESULT GetState(uint32_t user_index, X_INPUT_STATE* out_state) override;
  X_RESULT SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) override;
  X_RESULT GetKeystroke(uint32_t user_index, uint32_t flags,
                        X_INPUT_KEYSTROKE* out_keystroke) override;
  virtual InputType GetInputType() const override;

 private:
  uint32_t ShouldSkip(uint32_t user_index);
  void SetSkip(uint32_t user_index);
  // Disconnected-controller backoff belongs to this driver, not the DLL.
  std::array<std::atomic<uint64_t>, 4> last_invalid_time_{};
  std::mutex vibration_mutex_;
  std::mutex keystroke_mutex_;
  EmbeddedKeystrokeGate embedded_keystroke_gate_;
  KeystrokeDrainStatus ReadAndDiscardNativeKeystroke();
  std::atomic<uint32_t> embedded_controls_{0};
  std::atomic<bool> embedded_input_blocked_{false};
  void* module_;
  void* XInputGetCapabilities_;
  void* XInputGetState_;
  void* XInputGetStateEx_;
  void* XInputGetKeystroke_;
  void* XInputSetState_;
  void* XInputEnable_;
};

}  // namespace xinput
}  // namespace hid
}  // namespace xe

#endif  // XENIA_HID_XINPUT_XINPUT_INPUT_DRIVER_H_
