// Released under the BSD license - see LICENSE in the root.
#pragma once

#include <filesystem>
#include <memory>
#include "xenia/launcher/embedded_core_window.h"
#include "xenia/launcher/xenia_backend.h"
#include "xenia/kernel/xam/arara_achievement_events.h"

namespace xe::hid::xinput { class XInputInputDriver; }

namespace xe::launcher {

class EmbeddedMenuOverlay;

// UI-thread owned, one guest session. The host must relinquish its own
// swap chain before Launch and resume presentation after Shutdown succeeds.
// A new instance is required for every title.
class EmbeddedXeniaRuntime final : public RuntimeBackend {
 public:
  EmbeddedXeniaRuntime(IUnknown* core_window, uint32_t width, uint32_t height,
                       std::filesystem::path storage_root);
  ~EmbeddedXeniaRuntime() override;
  ExecutionMode mode() const override { return ExecutionMode::kEmulated; }
  bool IsAvailable(std::string* reason) const override;
  LaunchResult Launch(const LaunchRequest& request) override;
  XeniaBackend::SessionState Tick(uint32_t width, uint32_t height, bool focused);
  // False retains the running runtime; do not restore the host swap chain.
  bool Shutdown();
  // Host focus pause; do not resume an independently paused/crashed guest.
  bool SetHostPaused(bool paused);
  bool SetControls(uint32_t flags, uint32_t deadzone, uint32_t sensitivity, uint32_t rumble);
  // UI-thread-only, packed RGBA supplied by the launcher. No second surface.
  bool SetMenuImage(const uint8_t* rgba, uint32_t width, uint32_t height);
  // A small picture over the running title, at these fractions of the surface.
  // Null and zero sizes take it away.
  bool SetNoticeImage(const uint8_t* rgba, uint32_t width, uint32_t height,
                      float left, float top, float right, float bottom);
  bool CaptureMenuBackdrop(uint8_t* rgba, size_t capacity,
                           uint32_t* width, uint32_t* height);
  // Pre-boot only: 0 = engine default, 30 or 60 = guest frame pacing.
  bool SetFrameLimit(uint32_t fps);
  // Pre-boot only: the one account signed in while this title runs.
  bool SetProfile(uint64_t xuid, std::string gamertag);
  // After a successful launch: that account is signed in and can save.
  bool ProfileReady() const { return profile_ready_; }
  // Pre-boot only. No call arrives after Shutdown succeeds.
  bool SetAchievementSink(kernel::xam::arara_achievement::Sink sink, void* context);
  bool SetDisplay(uint32_t effect, uint32_t sharpness, uint32_t flags);
  bool SetBootGraphics(uint32_t flags, int32_t anisotropy);

 private:
  void ReleaseRuntime();
  EmbeddedAppContext context_;
  EmbeddedCoreWindow window_;
  std::filesystem::path storage_root_;
  std::unique_ptr<Emulator> emulator_;
  std::unique_ptr<XeniaBackend> backend_;
  std::unique_ptr<EmbeddedMenuOverlay> menu_overlay_;
  std::unique_ptr<EmbeddedMenuOverlay> notice_overlay_;
  ui::RawImage menu_backdrop_;
  bool frame_limit_overridden_ = false;
  uint64_t profile_xuid_ = 0;
  std::string profile_name_;
  bool profile_ready_ = false;
  bool host_paused_ = false;
  hid::xinput::XInputInputDriver* input_driver_ = nullptr;
  uint32_t control_flags_ = 0, deadzone_ = 12, sensitivity_ = 100, rumble_ = 100;
  uint32_t display_effect_ = 0, display_sharpness_ = 50, display_flags_ = 0;
  bool boot_graphics_overridden_ = false;
  bool used_ = false;
  bool released_ = false;
  bool logging_owned_ = false;
};

}  // namespace xe::launcher
