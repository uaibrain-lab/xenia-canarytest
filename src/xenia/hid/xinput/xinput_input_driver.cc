/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/hid/xinput/xinput_input_driver.h"

// Must be included before xinput.h to avoid windows.h conflicts:
#include "xenia/base/platform_win.h"

#include <xinput.h>  // NOLINT(build/include_order)
#include <algorithm>
#include <cmath>

#include "xenia/base/clock.h"
#include "xenia/base/logging.h"
#include "xenia/hid/hid_flags.h"
namespace xe {
namespace hid {
namespace xinput {

XInputInputDriver::XInputInputDriver(xe::ui::Window* window,
                                     size_t window_z_order)
    : InputDriver(window, window_z_order),
      module_(nullptr),
      XInputGetCapabilities_(nullptr),
      XInputGetState_(nullptr),
      XInputGetStateEx_(nullptr),
      XInputGetKeystroke_(nullptr),
      XInputSetState_(nullptr),
      XInputEnable_(nullptr) {}

XInputInputDriver::~XInputInputDriver() {
  if (embedded_controls_.load(std::memory_order_acquire) & 0x80u)
    SetEmbeddedInputBlocked(true);
  if (module_) {
#if !defined(XENIA_XINPUT_UWP)
    FreeLibrary((HMODULE)module_);
#endif
    module_ = nullptr;
    XInputGetCapabilities_ = nullptr;
    XInputGetState_ = nullptr;
    XInputGetStateEx_ = nullptr;
    XInputGetKeystroke_ = nullptr;
    XInputSetState_ = nullptr;
    XInputEnable_ = nullptr;
  }
}

X_STATUS XInputInputDriver::Setup() {
  if (XInputGetState_) return X_STATUS_SUCCESS;
#if defined(XENIA_XINPUT_UWP)
  // The Store SDK exposes XInput 1.4 as an import library. Avoid desktop
  // LoadLibrary and the undocumented guide-button ordinal in AppContainer.
  XInputGetCapabilities_ = reinterpret_cast<void*>(&::XInputGetCapabilities);
  XInputGetState_ = reinterpret_cast<void*>(&::XInputGetState);
  XInputGetKeystroke_ = reinterpret_cast<void*>(&::XInputGetKeystroke);
  XInputSetState_ = reinterpret_cast<void*>(&::XInputSetState);
  return X_STATUS_SUCCESS;
#else
  HMODULE module = LoadLibraryW(L"xinput1_4.dll");
  if (!module) {
    return X_STATUS_DLL_NOT_FOUND;
  }

  // Support guide button with XInput using XInputGetStateEx
  // https://source.winehq.org/git/wine.git/?a=commit;h=de3591ca9803add117fbacb8abe9b335e2e44977
  auto const XInputGetStateEx = (LPCSTR)100;

  // Required.
  auto xigc = GetProcAddress(module, "XInputGetCapabilities");
  auto xigs = GetProcAddress(module, "XInputGetState");
  auto xigsEx = GetProcAddress(module, XInputGetStateEx);
  auto xigk = GetProcAddress(module, "XInputGetKeystroke");
  auto xiss = GetProcAddress(module, "XInputSetState");

  // Not required.
  auto xie = GetProcAddress(module, "XInputEnable");

  // Only fail when we don't have the bare essentials;
  if (!xigc || !xigs || !xigk || !xiss) {
    FreeLibrary(module);
    return X_STATUS_PROCEDURE_NOT_FOUND;
  }

  module_ = module;
  XInputGetCapabilities_ = xigc;
  XInputGetState_ = xigs;
  XInputGetStateEx_ = xigsEx;
  XInputGetKeystroke_ = xigk;
  XInputSetState_ = xiss;
  XInputEnable_ = xie;

  return X_STATUS_SUCCESS;
#endif
}

KeystrokeDrainStatus XInputInputDriver::ReadAndDiscardNativeKeystroke() {
  if (!XInputGetKeystroke_) return KeystrokeDrainStatus::kError;
  XINPUT_KEYSTROKE discarded{};
  auto read = reinterpret_cast<decltype(&XInputGetKeystroke)>(XInputGetKeystroke_);
  const DWORD status = read(XUserIndexAny, 0, &discarded);
  if (status == ERROR_SUCCESS) return KeystrokeDrainStatus::kEvent;
  if (status == ERROR_EMPTY || status == ERROR_DEVICE_NOT_CONNECTED)
    return KeystrokeDrainStatus::kEmpty;
  return KeystrokeDrainStatus::kError;
}

void XInputInputDriver::SetEmbeddedControls(uint32_t flags, uint32_t deadzone,
                                            uint32_t sensitivity, uint32_t rumble) {
  std::lock_guard<std::mutex> lock(keystroke_mutex_);
  if (!(embedded_controls_.load(std::memory_order_acquire) & 0x80u)) {
    // A new guest must not receive queued presses from the previous session.
    embedded_keystroke_gate_.RequireDrain();
    embedded_keystroke_gate_.TryDrain(
        [this]() { return ReadAndDiscardNativeKeystroke(); });
  }
  embedded_controls_.store(0x80u | flags | (deadzone << 8) |
                           (sensitivity << 16) | (rumble << 24), std::memory_order_release);
}

void XInputInputDriver::SetEmbeddedInputBlocked(bool blocked) {
  std::scoped_lock lock(vibration_mutex_, keystroke_mutex_);
  if (embedded_controls_.load(std::memory_order_acquire) & 0x80u) {
    if (blocked) {
      embedded_keystroke_gate_.RequireDrain();
    } else {
      // The guest was paused and could not consume native queued key events.
      // Flush while input is still blocked, before permitting guest reads.
      embedded_keystroke_gate_.TryDrain(
          [this]() { return ReadAndDiscardNativeKeystroke(); });
    }
  }
  embedded_input_blocked_.store(blocked, std::memory_order_release);
  if (blocked && XInputSetState_) {
    XINPUT_VIBRATION zero{};
    auto set = reinterpret_cast<decltype(&XInputSetState)>(XInputSetState_);
    for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) set(i, &zero);
  }
}

namespace {
void ScaleEmbeddedStick(SHORT& x, SHORT& y, uint32_t deadzone, uint32_t sensitivity,
                        bool invert_x, bool invert_y) {
  float fx = float(x) / 32768.0f, fy = float(y) / 32768.0f;
  const float length = std::hypot(fx, fy);
  const float dz = float(deadzone) / 100.0f;
  if (length <= dz || length == 0.0f) { x = y = 0; return; }
  const float target = std::clamp((length - dz) / (1.0f - dz) *
                                 float(sensitivity) / 100.0f, 0.0f, 1.0f);
  const float factor = target / length;
  fx *= factor * (invert_x ? -1.0f : 1.0f);
  fy *= factor * (invert_y ? -1.0f : 1.0f);
  x = static_cast<SHORT>(std::clamp(std::lround(fx * 32768.0f), -32768l, 32767l));
  y = static_cast<SHORT>(std::clamp(std::lround(fy * 32768.0f), -32768l, 32767l));
}
WORD SwapFaceButtons(WORD buttons) {
  const WORD a = XINPUT_GAMEPAD_A, b = XINPUT_GAMEPAD_B;
  const WORD x = XINPUT_GAMEPAD_X, y = XINPUT_GAMEPAD_Y;
  return static_cast<WORD>((buttons & ~(a | b | x | y)) |
      ((buttons & a) ? b : 0) | ((buttons & b) ? a : 0) |
      ((buttons & x) ? y : 0) | ((buttons & y) ? x : 0));
}
}  // namespace

constexpr uint64_t SKIP_INVALID_CONTROLLER_TIME = 1100;
uint32_t XInputInputDriver::ShouldSkip(uint32_t user_index) {
  if (user_index >= XUSER_MAX_COUNT) return ERROR_DEVICE_NOT_CONNECTED;
  const uint64_t time = last_invalid_time_[user_index].load(std::memory_order_relaxed);
  if (time) {
    uint64_t deltatime = xe::Clock::QueryHostUptimeMillis() - time;

    if (deltatime < SKIP_INVALID_CONTROLLER_TIME) {
      return ERROR_DEVICE_NOT_CONNECTED;
    }
    auto expected = time;
    last_invalid_time_[user_index].compare_exchange_strong(expected, 0, std::memory_order_relaxed);
  }
  return 0;
}

void XInputInputDriver::SetSkip(uint32_t user_index) {
  if (user_index >= XUSER_MAX_COUNT) return;
  last_invalid_time_[user_index].store(xe::Clock::QueryHostUptimeMillis(), std::memory_order_relaxed);
}

X_RESULT XInputInputDriver::GetCapabilities(uint32_t user_index, uint32_t flags,
                                            X_INPUT_CAPABILITIES* out_caps) {
  DWORD skipper = ShouldSkip(user_index);
  if (skipper) {
    return skipper;
  }
  XINPUT_CAPABILITIES native_caps;
  auto xigc = (decltype(&XInputGetCapabilities))XInputGetCapabilities_;
  DWORD result =
      xigc(user_index, flags & ~X_INPUT_DEVTYPE::XINPUT_DEVTYPE_KEYBOARD,
           &native_caps);
  if (result) {
    if (result == ERROR_DEVICE_NOT_CONNECTED) {
      SetSkip(user_index);
    }
    return result;
  }

  out_caps->type = native_caps.Type;
  out_caps->sub_type = native_caps.SubType;
  out_caps->flags = native_caps.Flags;
  out_caps->gamepad.buttons = native_caps.Gamepad.wButtons;
  out_caps->gamepad.left_trigger = native_caps.Gamepad.bLeftTrigger;
  out_caps->gamepad.right_trigger = native_caps.Gamepad.bRightTrigger;
  out_caps->gamepad.thumb_lx = native_caps.Gamepad.sThumbLX;
  out_caps->gamepad.thumb_ly = native_caps.Gamepad.sThumbLY;
  out_caps->gamepad.thumb_rx = native_caps.Gamepad.sThumbRX;
  out_caps->gamepad.thumb_ry = native_caps.Gamepad.sThumbRY;
  out_caps->vibration.left_motor_speed = native_caps.Vibration.wLeftMotorSpeed;
  out_caps->vibration.right_motor_speed =
      native_caps.Vibration.wRightMotorSpeed;

  return result;
}

X_RESULT XInputInputDriver::GetState(uint32_t user_index,
                                     X_INPUT_STATE* out_state) {
  DWORD skipper = ShouldSkip(user_index);
  if (skipper) {
    return skipper;
  }

  // Added padding in case we are using XInputGetStateEx
  struct {
    XINPUT_STATE state;
    unsigned int dwPaddingReserved;
  } native_state;

  // If the guide button is enabled use XInputGetStateEx, otherwise use the
  // default XInputGetState.
  auto xigs = cvars::guide_button && XInputGetStateEx_
                  ? (decltype(&XInputGetState))XInputGetStateEx_
                                  : (decltype(&XInputGetState))XInputGetState_;

  DWORD result = xigs(user_index, &native_state.state);
  if (result) {
    if (result == ERROR_DEVICE_NOT_CONNECTED) {
      SetSkip(user_index);
    }
    return result;
  }

  const auto policy = embedded_controls_.load(std::memory_order_acquire);
  if (policy & 0x80u) {
    auto& pad = native_state.state.Gamepad;
    if (embedded_input_blocked_.load(std::memory_order_acquire)) {
      pad = {};
    } else {
      if (policy & 1u) pad.wButtons = SwapFaceButtons(pad.wButtons);
      const WORD chord = XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK;
      if ((pad.wButtons & chord) == chord)
        pad.wButtons = static_cast<WORD>(pad.wButtons & ~chord);
      const uint32_t dz = (policy >> 8) & 0xffu;
      ScaleEmbeddedStick(pad.sThumbLX, pad.sThumbLY, dz, 100, false, false);
      ScaleEmbeddedStick(pad.sThumbRX, pad.sThumbRY, dz, (policy >> 16) & 0xffu,
                         (policy & 2u) != 0, (policy & 4u) != 0);
    }
  }
  out_state->packet_number = native_state.state.dwPacketNumber;
  out_state->gamepad.buttons = native_state.state.Gamepad.wButtons;
  out_state->gamepad.left_trigger = native_state.state.Gamepad.bLeftTrigger;
  out_state->gamepad.right_trigger = native_state.state.Gamepad.bRightTrigger;
  out_state->gamepad.thumb_lx = native_state.state.Gamepad.sThumbLX;
  out_state->gamepad.thumb_ly = native_state.state.Gamepad.sThumbLY;
  out_state->gamepad.thumb_rx = native_state.state.Gamepad.sThumbRX;
  out_state->gamepad.thumb_ry = native_state.state.Gamepad.sThumbRY;

  return result;
}

X_RESULT XInputInputDriver::SetState(uint32_t user_index,
                                     X_INPUT_VIBRATION* vibration) {
  DWORD skipper = ShouldSkip(user_index);
  if (skipper) {
    return skipper;
  }
  // Serialize physical vibration writes with focus loss and shutdown so
  // a racing guest cannot re-enable a motor after the zero command.
  std::lock_guard<std::mutex> lock(vibration_mutex_);
  XINPUT_VIBRATION native_vibration;
  native_vibration.wLeftMotorSpeed = vibration->left_motor_speed;
  native_vibration.wRightMotorSpeed = vibration->right_motor_speed;
  const auto policy = embedded_controls_.load(std::memory_order_acquire);
  if (policy & 0x80u) {
    const uint32_t strength = embedded_input_blocked_.load(std::memory_order_acquire)
                                  ? 0 : policy >> 24;
    native_vibration.wLeftMotorSpeed = static_cast<WORD>(std::min(
        65535u, uint32_t(native_vibration.wLeftMotorSpeed) * strength / 100u));
    native_vibration.wRightMotorSpeed = static_cast<WORD>(std::min(
        65535u, uint32_t(native_vibration.wRightMotorSpeed) * strength / 100u));
  }
  auto xiss = (decltype(&XInputSetState))XInputSetState_;
  DWORD result = xiss(user_index, &native_vibration);
  if (result == ERROR_DEVICE_NOT_CONNECTED) {
    SetSkip(user_index);
  }
  return result;
}

X_RESULT XInputInputDriver::GetKeystroke(uint32_t user_index, uint32_t flags,
                                         X_INPUT_KEYSTROKE* out_keystroke) {
  std::lock_guard<std::mutex> lock(keystroke_mutex_);
  if ((embedded_controls_.load(std::memory_order_acquire) & 0x80u) &&
      !embedded_keystroke_gate_.AllowRead(
          embedded_input_blocked_.load(std::memory_order_acquire),
          [this]() { return ReadAndDiscardNativeKeystroke(); })) {
    return ERROR_EMPTY;
  }
  // We may want to filter flags/user_index before sending to native.
  // flags is reserved on desktop.
  DWORD result;

  // XInputGetKeystroke on Windows has a bug where it will return
  // ERROR_SUCCESS (0) even if the device is not connected:
  // https://stackoverflow.com/questions/23669238/xinputgetkeystroke-returning-error-success-while-controller-is-unplugged
  //
  // So we first check if the device is connected via XInputGetCapabilities, so
  // we are not passing back an uninitialized X_INPUT_KEYSTROKE structure.
  // If any user (0xFF) is polled this bug does not occur but GetCapabilities
  // would fail so we need to skip it.
  if (user_index != XUserIndexAny) {
    if (user_index >= XUSER_MAX_COUNT) return ERROR_DEVICE_NOT_CONNECTED;
    XINPUT_CAPABILITIES caps;
    auto xigc = (decltype(&XInputGetCapabilities))XInputGetCapabilities_;
    result = xigc(user_index, 0, &caps);
    if (result) {
      return result;
    }
  }

  XINPUT_KEYSTROKE native_keystroke;
  auto xigk = (decltype(&XInputGetKeystroke))XInputGetKeystroke_;
  result = xigk(user_index, 0, &native_keystroke);
  if (result) {
    return result;
  }

  const auto policy = embedded_controls_.load(std::memory_order_acquire);
  if (policy & 0x80u) {
    if (embedded_input_blocked_.load(std::memory_order_acquire)) return ERROR_EMPTY;
    if (policy & 1u) {
      switch (native_keystroke.VirtualKey) {
        case VK_PAD_A: native_keystroke.VirtualKey = VK_PAD_B; break;
        case VK_PAD_B: native_keystroke.VirtualKey = VK_PAD_A; break;
        case VK_PAD_X: native_keystroke.VirtualKey = VK_PAD_Y; break;
        case VK_PAD_Y: native_keystroke.VirtualKey = VK_PAD_X; break;
      }
    }
  }
  out_keystroke->virtual_key = native_keystroke.VirtualKey;
  out_keystroke->unicode = native_keystroke.Unicode;
  out_keystroke->flags = native_keystroke.Flags;
  out_keystroke->user_index = native_keystroke.UserIndex;
  out_keystroke->hid_code = native_keystroke.HidCode;
  // X_ERROR_EMPTY if no new keys
  // X_ERROR_DEVICE_NOT_CONNECTED if no device
  // X_ERROR_SUCCESS if key
  return result;
}

InputType XInputInputDriver::GetInputType() const {
  return InputType::Controller;
}

}  // namespace xinput
}  // namespace hid
}  // namespace xe
