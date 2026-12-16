// Released under the BSD license - see LICENSE in the root.
#include "xenia/launcher/embedded_xenia_runtime.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <future>
#include <utility>
#include "xenia/apu/xaudio2/xaudio2_audio_system.h"
#include "xenia/config.h"
#include "xenia/base/logging.h"
#include "xenia/emulator.h"
#include "xenia/apu/audio_system.h"
#include "xenia/cpu/processor.h"
#include "xenia/gpu/d3d12/d3d12_graphics_system.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/hid/input_driver.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/xam/profile_manager.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/hid/xinput/xinput_input_driver.h"
#include "xenia/launcher/embedded_ui_drain.h"
#include "xenia/launcher/game_upload_contract.h"
#include "xenia/ui/graphics_provider.h"
#include "xenia/ui/d3d12/d3d12_provider.h"
#include "xenia/ui/d3d12/d3d12_gpu_completion_timeline.h"
#include "xenia/ui/immediate_drawer.h"

namespace xe::launcher {
namespace {

// Match the standalone setup thread while keeping the borrowed window's UI
// context serviced. Always join before accessing or destroying guest state.
template <typename Work>
auto RunWithUIPump(EmbeddedAppContext& context, Work&& work,
                   bool propagate_callback_failure = true) {
  auto task = std::async(std::launch::async, std::forward<Work>(work));
  std::exception_ptr callback_failure;
  while (task.wait_for(std::chrono::milliseconds(2)) !=
         std::future_status::ready) {
    try {
      // Drain unconditionally: a throwing deferred callback can leave more
      // entries queued without a new pending notification.
      context.ExecutePendingFunctionsFromUIThread();
    } catch (...) {
      if (!callback_failure) callback_failure = std::current_exception();
    }
  }
  auto result = task.get();
  if (callback_failure && propagate_callback_failure)
    std::rethrow_exception(callback_failure);
  return result;
}

cvar::ConfigVar<uint64_t>* FrameLimitCvar() {
  if (!cvar::ConfigVars) return nullptr;
  const auto it = cvar::ConfigVars->find("framerate_limit");
  return it == cvar::ConfigVars->end()
             ? nullptr
             : dynamic_cast<cvar::ConfigVar<uint64_t>*>(it->second);
}

}  // namespace

// The host renders its own shared menu into CPU RGBA. This adapter uploads
// and draws it through the guest's existing presenter on its UI thread.
class EmbeddedMenuOverlay final : public ui::UIDrawer {
 public:
  EmbeddedMenuOverlay(ui::Presenter& presenter, ui::GraphicsProvider& provider,
                      size_t z_order = 1000)
      : presenter_(presenter),
        z_order_(z_order),
        drawer_(provider.CreateImmediateDrawer()) {
    if (drawer_) drawer_->SetPresenter(&presenter_);
  }
  ~EmbeddedMenuOverlay() {
    if (registered_) presenter_.RemoveUIDrawerFromUIThread(this);
    if (drawer_) drawer_->SetPresenter(nullptr);
    texture_.reset();
  }

  bool Set(const uint8_t* rgba, uint32_t width, uint32_t height) {
    if (!drawer_) return false;
    if (texture_ && texture_->width == width && texture_->height == height) {
      if (!drawer_->UpdateTexture(texture_.get(), 0, 0, width, height,
                                  rgba, size_t(width) * 4)) return false;
    } else {
      auto texture = drawer_->CreateTexture(width, height,
          ui::ImmediateTextureFilter::kLinear, false, rgba);
      if (!texture) return false;
      texture_ = std::move(texture);
    }
    if (!registered_) {
      presenter_.AddUIDrawerFromUIThread(this, z_order_);
      registered_ = true;
    }
    presenter_.RequestUIPaintFromUIThread();
    return true;
  }

  void Place(float left, float top, float right, float bottom) {
    left_ = left;
    top_ = top;
    right_ = right;
    bottom_ = bottom;
  }

  void Draw(ui::UIDrawContext& context) override {
    if (!texture_) return;
    // Normalized coordinates stretch the menu to the actual current surface.
    const ui::ImmediateVertex vertices[] = {
        {left_, top_, 0, 0, UINT32_MAX}, {right_, top_, 1, 0, UINT32_MAX},
        {right_, bottom_, 1, 1, UINT32_MAX}, {left_, bottom_, 0, 1, UINT32_MAX}};
    const uint16_t indices[] = {0, 1, 2, 0, 2, 3};
    ui::ImmediateDrawBatch batch;
    batch.vertices = vertices;
    batch.vertex_count = 4;
    batch.indices = indices;
    batch.index_count = 6;
    ui::ImmediateDraw draw;
    draw.count = 6;
    draw.texture = texture_.get();
    drawer_->Begin(context, 1.0f, 1.0f);
    drawer_->BeginDrawBatch(batch);
    drawer_->Draw(draw);
    drawer_->EndDrawBatch();
    drawer_->End();
  }

 private:
  ui::Presenter& presenter_;
  const size_t z_order_;
  float left_ = 0, top_ = 0, right_ = 1, bottom_ = 1;
  std::unique_ptr<ui::ImmediateDrawer> drawer_;
  std::unique_ptr<ui::ImmediateTexture> texture_;
  bool registered_ = false;
};

EmbeddedXeniaRuntime::EmbeddedXeniaRuntime(
    IUnknown* core_window, uint32_t width, uint32_t height,
    std::filesystem::path storage_root)
    : window_(context_, core_window, width, height),
      storage_root_(std::move(storage_root)) {}

EmbeddedXeniaRuntime::~EmbeddedXeniaRuntime() {
  // Destroying a live guest is not a supported recovery path.
  if (!Shutdown()) std::terminate();
}

bool EmbeddedXeniaRuntime::IsAvailable(std::string* reason) const {
  const char* error = nullptr;
  if (!context_.IsInUIThread()) error = "Xenia requires the host UI thread.";
  else if (used_ || released_) error = "Create a new Xenia session for another title.";
  else if (!storage_root_.is_absolute()) error = "Invalid Xenia storage root.";
  else if (!gpu::d3d12::D3D12GraphicsSystem::IsAvailable())
    error = "D3D12 unavailable.";
  if (error && reason) *reason = error;
  return !error;
}

namespace {
template <typename T>
cvar::ConfigVar<T>* EmbeddedGraphicsCvar(const char* name) {
  if (!cvar::ConfigVars) return nullptr;
  const auto it = cvar::ConfigVars->find(name);
  return it == cvar::ConfigVars->end() ? nullptr
      : dynamic_cast<cvar::ConfigVar<T>*>(it->second);
}
}

bool EmbeddedXeniaRuntime::SetBootGraphics(uint32_t flags, int32_t anisotropy) {
  if (!context_.IsInUIThread() || used_ || released_ || flags > 3 ||
      anisotropy < -1 || anisotropy > 5) return false;
  auto* vsync = EmbeddedGraphicsCvar<bool>("vsync");
  auto* async = EmbeddedGraphicsCvar<bool>("async_shader_compilation");
  auto* af = EmbeddedGraphicsCvar<int32_t>("anisotropic_override");
  if (!vsync || !async || !af) return false;
  boot_graphics_overridden_ = true;
  vsync->SetCommandLineValue((flags & 1u) != 0);
  async->SetCommandLineValue((flags & 2u) != 0);
  af->SetCommandLineValue(anisotropy);
  return true;
}

bool EmbeddedXeniaRuntime::SetDisplay(uint32_t effect, uint32_t sharpness,
                                      uint32_t flags) {
  if (!context_.IsInUIThread() || released_ || effect > 2 ||
      sharpness > 100 || flags > 7) return false;
  display_effect_ = effect;
  display_sharpness_ = sharpness;
  display_flags_ = flags;
  if (!emulator_ || !emulator_->graphics_system()) return !used_;
  auto* presenter = emulator_->graphics_system()->presenter();
  if (!presenter) return false;
  using Effect = ui::Presenter::GuestOutputPaintConfig::Effect;
  auto config = presenter->GetGuestOutputPaintConfigFromUIThread();
  config.SetEffect(effect == 0 ? Effect::kBilinear :
                   effect == 1 ? Effect::kCas : Effect::kFsr);
  config.SetCasAdditionalSharpness(float(sharpness) / 100.0f);
  config.SetFsrSharpnessReduction(2.0f * (1.0f - float(sharpness) / 100.0f));
  config.SetAllowOverscanCutoff((flags & 1u) != 0);
  config.SetDither((flags & 2u) != 0);
  presenter->SetGuestOutputPaintConfigFromUIThread(config);
  presenter->SetEmbeddedFpsOverlay((flags & 4u) != 0);
  presenter->RequestUIPaintFromUIThread();
  return true;
}

bool EmbeddedXeniaRuntime::SetFrameLimit(uint32_t fps) {
  if (!context_.IsInUIThread() || used_ || released_ ||
      (fps != 0 && fps != 30 && fps != 60)) return false;
  auto* setting = FrameLimitCvar();
  if (!setting) return false;
  if (fps == 0) {
    if (frame_limit_overridden_) setting->ClearCommandLineValue();
    frame_limit_overridden_ = false;
  } else {
    // The frame limiter captures this value during graphics initialization.
    // Command-line precedence prevents a later title config from changing it.
    setting->SetCommandLineValue(fps);
    frame_limit_overridden_ = true;
  }
  return true;
}

bool EmbeddedXeniaRuntime::SetProfile(uint64_t xuid, std::string gamertag) {
  // Offline accounts only: the top nibble of a local XUID is E.
  if (!context_.IsInUIThread() || used_ || released_ || (xuid >> 60) != 0xE ||
      gamertag.empty() || gamertag.size() > 15) return false;
  profile_xuid_ = xuid;
  profile_name_ = std::move(gamertag);
  return true;
}

bool EmbeddedXeniaRuntime::SetAchievementSink(
    kernel::xam::arara_achievement::Sink sink, void* context) {
  return context_.IsInUIThread() && !used_ && !released_ &&
         kernel::xam::arara_achievement::Bind(this, sink, context);
}

LaunchResult EmbeddedXeniaRuntime::Launch(const LaunchRequest& request) {
  if (request.mode != ExecutionMode::kEmulated ||
      request.target_id != kXeniaEmulatorId || !request.path.is_absolute())
    return {false, "Invalid Xenia launch request."};
  std::string reason;
  if (!IsAvailable(&reason)) return {false, reason};
  used_ = true;
  try {
    const auto content = storage_root_ / "content";
    const auto cache = storage_root_ / "cache";
    std::filesystem::create_directories(content);
    std::filesystem::create_directories(cache);
    config::ClearEmbeddedGameConfig();
    logging_owned_ = InitializeEmbeddedLogging(storage_root_ / "log" / "xenia.log");
    if (!logging_owned_) return {false, "Cannot initialize Xenia session log."};
    if (!window_.Open()) return {false, "Cannot open borrowed CoreWindow."};
    // InputSystem::Setup does not initialize individual drivers. Prepare the
    // real driver before creating the guest and fail instead of using nop HID.
    auto driver = std::make_unique<hid::xinput::XInputInputDriver>(&window_, 0);
    if (!driver || driver->Setup() != X_STATUS_SUCCESS) {
      Shutdown();
      return {false, "XInput initialization failed."};
    }
    driver->SetEmbeddedControls(control_flags_, deadzone_, sensitivity_, rumble_);
    input_driver_ = driver.get();
    emulator_ = std::make_unique<Emulator>(
        std::filesystem::path{}, storage_root_, content, cache, true);
    const X_STATUS status = RunWithUIPump(context_, [&]() {
      return emulator_->Setup(
        &window_, nullptr, true, true,
        [](cpu::Processor* processor) {
          return apu::xaudio2::XAudio2AudioSystem::Create(processor);
        },
        [] { return std::make_unique<gpu::d3d12::D3D12GraphicsSystem>(); },
        [&driver](ui::Window*) {
          std::vector<std::unique_ptr<hid::InputDriver>> drivers;
          drivers.emplace_back(std::move(driver));
          return drivers;
        });
    });
    if (status != X_STATUS_SUCCESS || !emulator_->graphics_system() ||
        !emulator_->graphics_system()->presenter()) {
      Shutdown();
      return {false, "Xenia setup/presenter failed: " +
                     std::to_string(static_cast<uint32_t>(status))};
    }
    if (profile_xuid_) {
      auto* xam = emulator_->kernel_state() ? emulator_->kernel_state()->xam_state()
                                            : nullptr;
      profile_ready_ = xam && xam->profile_manager() &&
          xam->profile_manager()->SignInOnly(profile_xuid_, profile_name_);
      if (!profile_ready_) XELOGE("Xenia: the host's profile cannot sign in");
    }
    if (!emulator_->processor() || !emulator_->processor()->stack_walker()) {
      Shutdown();
      return {false, "Native stack walker unavailable; safe shutdown not guaranteed."};
    }
    if (!window_.AttachPresenter(emulator_->graphics_system()->presenter())) {
      Shutdown();
      return {false, "Xenia presenter cannot attach to the host CoreWindow."};
    }
    if (!SetDisplay(display_effect_, display_sharpness_, display_flags_)) {
      Shutdown();
      return {false, "Xenia display configuration rejected."};
    }
    backend_ = std::make_unique<XeniaBackend>(emulator_.get());
    // Mount and inspect the title on a worker. CompleteLaunch explicitly
    // dispatches its UI-affine portion back through the app context.
    auto result = RunWithUIPump(context_, [&]() {
      return backend_->Launch(request);
    });
    if (!result.started) {
      Shutdown();
      return result;
    }
    // Title config callbacks may change the presenter policy during launch.
    if (!SetDisplay(display_effect_, display_sharpness_, display_flags_)) {
      Shutdown();
      return {false, "Xenia title display policy rejected."};
    }
    return result;
  } catch (const std::exception& error) {
    Shutdown();
    return {false, error.what()};
  }
}

XeniaBackend::SessionState EmbeddedXeniaRuntime::Tick(
    uint32_t width, uint32_t height, bool focused) {
  if (!context_.IsInUIThread()) return XeniaBackend::SessionState::kFailed;
  context_.Pump();
  if (!backend_) return XeniaBackend::SessionState::kIdle;
  if (emulator_ && emulator_->graphics_system() &&
      emulator_->graphics_system()->embedded_gpu_lost())
    return XeniaBackend::SessionState::kGpuLost;
  window_.Tick(width, height, focused);
  if (emulator_ && emulator_->graphics_system() &&
      emulator_->graphics_system()->embedded_gpu_lost())
    return XeniaBackend::SessionState::kGpuLost;
  if (emulator_ && emulator_->kernel_state() &&
      emulator_->kernel_state()->embedded_exit_requested())
    return XeniaBackend::SessionState::kStopped;
  // Report natural exit without terminating remaining guest threads on the UI.
  // The ABI release call owns that cleanup and must precede host restoration.
  return backend_->PollSession(false);
}

bool EmbeddedXeniaRuntime::SetControls(uint32_t flags, uint32_t deadzone,
                                       uint32_t sensitivity, uint32_t rumble) {
  if (!context_.IsInUIThread() || released_ || flags > 7 || deadzone > 30 ||
      sensitivity < 50 || sensitivity > 200 || rumble > 200) return false;
  control_flags_ = flags; deadzone_ = deadzone;
  sensitivity_ = sensitivity; rumble_ = rumble;
  if (used_ && input_driver_ && backend_)
    input_driver_->SetEmbeddedControls(flags, deadzone, sensitivity, rumble);
  return true;
}

bool EmbeddedXeniaRuntime::SetHostPaused(bool paused) {
  if (!context_.IsInUIThread() || released_ || !backend_ || !emulator_)
    return false;
  if (backend_->PollSession(false) != XeniaBackend::SessionState::kRunning)
    return false;
  if (paused) {
    if (input_driver_) input_driver_->SetEmbeddedInputBlocked(true);
    if (host_paused_ || emulator_->is_paused()) return true;
    // Pause waits for graphics/audio/guest threads. Service UI work while
    // they quiesce, as in setup and termination.
    return RunWithUIPump(context_, [this]() {
      emulator_->Pause();
      host_paused_ = emulator_->is_paused();
      return host_paused_;
    });
  }
  if (!host_paused_) {
    if (input_driver_) input_driver_->SetEmbeddedInputBlocked(false);
    return true;
  }
  const bool resumed = RunWithUIPump(context_, [this]() {
    emulator_->Resume();
    host_paused_ = emulator_->is_paused();
    return !host_paused_;
  });
  if (resumed && input_driver_) input_driver_->SetEmbeddedInputBlocked(false);
  return resumed;
}

bool EmbeddedXeniaRuntime::SetMenuImage(const uint8_t* rgba, uint32_t width,
                                         uint32_t height) {
  if (!context_.IsInUIThread() || released_) return false;
  if (!rgba && !width && !height) {
    menu_overlay_.reset();
    menu_backdrop_ = {};
    return true;
  }
  if (!rgba || !width || !height || width > 4096 || height > 4096 ||
      !emulator_ || !emulator_->is_paused() || !emulator_->graphics_system())
    return false;
  auto* graphics = emulator_->graphics_system();
  if (!graphics->presenter() || !graphics->provider()) return false;
  if (!menu_overlay_) menu_overlay_ = std::make_unique<EmbeddedMenuOverlay>(
      *graphics->presenter(), *graphics->provider());
  return menu_overlay_->Set(rgba, width, height);
}

bool EmbeddedXeniaRuntime::SetNoticeImage(const uint8_t* rgba, uint32_t width,
                                           uint32_t height, float left,
                                           float top, float right,
                                           float bottom) {
  if (!context_.IsInUIThread() || released_) return false;
  if (!rgba && !width && !height) {
    notice_overlay_.reset();
    return true;
  }
  if (!rgba || !width || !height || width > 1024 || height > 1024 ||
      !(left >= 0 && left < right && right <= 1 && top >= 0 && top < bottom &&
        bottom <= 1) ||
      !backend_ || !emulator_ || !emulator_->graphics_system())
    return false;
  auto* graphics = emulator_->graphics_system();
  if (!graphics->presenter() || !graphics->provider()) return false;
  if (!notice_overlay_) notice_overlay_ = std::make_unique<EmbeddedMenuOverlay>(
      *graphics->presenter(), *graphics->provider(), 900);
  notice_overlay_->Place(left, top, right, bottom);
  return notice_overlay_->Set(rgba, width, height);
}

bool EmbeddedXeniaRuntime::CaptureMenuBackdrop(uint8_t* rgba, size_t capacity,
                                               uint32_t* width, uint32_t* height) {
  if (!context_.IsInUIThread() || released_ || !width || !height ||
      !emulator_ || !emulator_->is_paused() || !emulator_->graphics_system())
    return false;
  auto* presenter = emulator_->graphics_system()->presenter();
  if (!presenter) return false;
  if (!rgba) {
    menu_backdrop_ = {};
    if (!presenter->CaptureGuestOutput(menu_backdrop_)) return false;
  }
  const auto& image = menu_backdrop_;
  *width = image.width;
  *height = image.height;
  if (!image.width || !image.height || image.width > 4096 || image.height > 4096)
    return false;
  const size_t row = size_t(image.width) * 4;
  if (image.stride < row || image.data.size() < image.stride * (image.height - 1) + row)
    return false;
  if (!rgba) return true;
  if (capacity < row * image.height) return false;
  for (uint32_t y = 0; y < image.height; ++y)
    std::memcpy(rgba + row * y, image.data.data() + image.stride * y, row);
  return true;
}

bool EmbeddedXeniaRuntime::Shutdown() {
  if (!context_.IsInUIThread()) return false;
  // The C ABI calls Shutdown before delete; the destructor must not drain
  // callbacks a second time after the guest and its window were released.
  if (released_) return true;
  // Keep menu GPU resources alive until the command worker and queue are idle.
  if (emulator_) {
    // Stop physical vibration before waking a paused title for termination.
    // The input driver remains blocked until its destructor.
    if (input_driver_ && backend_) input_driver_->SetEmbeddedInputBlocked(true);
    // GPU/audio workers must be awake before kernel safe-point processing
    // and destructor joins. A host-owned pause is ours to balance.
    if (host_paused_ || emulator_->is_paused()) {
      RunWithUIPump(context_, [this]() {
        emulator_->Resume();
        host_paused_ = false;
        return true;
      }, false);
    }
    if (emulator_->is_title_open()) {
      // Kernel termination may wait for guest threads that have queued
      // synchronous UI work. Keep the UI thread pumping those callbacks
      // while a joined worker performs termination. No other emulator
      // operation may run until the worker completes. A callback exception
      // must not mask a successful termination; the thread-state check below
      // still gates release. Worker exceptions continue to propagate.
      if (RunWithUIPump(context_, [this]() {
            return emulator_->TerminateTitle();
          }, false) != X_STATUS_SUCCESS) {
        return false;
      }
    }
    const auto state = emulator_->PollTitleThread();
    if (state == Emulator::TitleThreadState::kRunning ||
        state == Emulator::TitleThreadState::kWaitFailed)
      return false;
    if (auto* audio = emulator_->audio_system()) {
      if (!RunWithUIPump(context_, [audio]() {
            return audio->QuiesceEmbeddedWorkers();
          }, false)) return false;
    }
    if (auto* graphics = emulator_->graphics_system()) {
      // Also cover a partial boot that initialized graphics before title_id.
      if (!RunWithUIPump(context_, [graphics]() {
            return graphics->QuiesceEmbeddedWorkers();
          }, false)) return false;
      // A failed deferred callback must not skip the queue-idle gate. Later
      // cleanup callbacks must run while the guest graphics objects are alive.
      if (!DrainEmbeddedUIForShutdown(context_)) {
        XELOGW("Xenia: deferred UI callback failed before GPU idle check");
      }
      if (auto* provider = graphics->provider()) {
        // This runtime creates only the D3D12 graphics provider.
        auto* d3d12 = static_cast<ui::d3d12::D3D12Provider*>(provider);
        // A confirmed removed device has abandoned its submissions. It is
        // not a successful fence completion, but no longer executes work.
        // A live device with a timeout must still retain ownership.
        if (SUCCEEDED(d3d12->GetDevice()->GetDeviceRemovedReason()) &&
            !ui::d3d12::D3D12GPUCompletionTimeline::AwaitQueueIdleFor(
                d3d12->GetDevice(), d3d12->GetDirectQueue(),
                std::chrono::milliseconds(2000)) &&
            SUCCEEDED(d3d12->GetDevice()->GetDeviceRemovedReason())) return false;
      }
    }
  }
  kernel::xam::arara_achievement::Clear(this);
  notice_overlay_.reset();
  menu_overlay_.reset();
  menu_backdrop_ = {};
  ReleaseRuntime();
  released_ = true;
  return true;
}

void EmbeddedXeniaRuntime::ReleaseRuntime() {
  const auto drain = [this]() {
    if (!DrainEmbeddedUIForShutdown(context_)) {
      XELOGW("Xenia: deferred UI callback failed during release");
    }
  };
  drain();
  window_.SetPresenter(nullptr);
  // Close the borrowed wrapper while its listeners are still alive. This
  // only closes the Xenia wrapper, not the host CoreWindow.
  window_.RequestClose();
  drain();
  backend_.reset();
  input_driver_ = nullptr;
  // Some subsystem shutdown paths synchronously marshal presenter cleanup
  // back to the UI thread. Join the destructor while servicing that queue.
  if (emulator_) RunWithUIPump(context_, [this]() {
    emulator_.reset();
    return true;
  }, false);
  host_paused_ = false;
  if (boot_graphics_overridden_) {
    if (auto* c = EmbeddedGraphicsCvar<bool>("vsync")) c->ClearCommandLineValue();
    if (auto* c = EmbeddedGraphicsCvar<bool>("async_shader_compilation")) c->ClearCommandLineValue();
    if (auto* c = EmbeddedGraphicsCvar<int32_t>("anisotropic_override")) c->ClearCommandLineValue();
    boot_graphics_overridden_ = false;
  }
  if (frame_limit_overridden_) {
    if (auto* setting = FrameLimitCvar()) setting->ClearCommandLineValue();
    frame_limit_overridden_ = false;
  }
  drain();
  config::ClearEmbeddedGameConfig();
  if (logging_owned_) {
    ShutdownLogging();
    logging_owned_ = false;
  }
}

}  // namespace xe::launcher

// C ABI for a single-package UWP host. No STL objects or allocations cross
// the module boundary. The host must invoke every operation on its UI thread,
// keep the module loaded and relinquish its swap chain before launching.
// A failed release leaves the handle alive; never resume host presentation.
namespace {
// Global guest subsystems are process-wide. Hold the lease even after a
// failed release; a second session must never overwrite a live kernel.
std::atomic<bool> embedded_session_live{false};
}
extern "C" {
__declspec(dllexport) uint32_t uaibrain_xenia_core_abi_v1() noexcept {
  return 1;
}

__declspec(dllexport) void* uaibrain_xenia_core_create_v1(
    IUnknown* core_window, uint32_t width, uint32_t height,
    const wchar_t* storage_root) noexcept {
  if (!core_window || !width || !height || !storage_root || !*storage_root)
    return nullptr;
  bool expected = false;
  if (!embedded_session_live.compare_exchange_strong(expected, true)) return nullptr;
  try {
    return new xe::launcher::EmbeddedXeniaRuntime(
        core_window, width, height, std::filesystem::path(storage_root));
  } catch (...) {
    embedded_session_live.store(false);
    return nullptr;
  }
}

// Optional additive ABI extension, no change to the five original exports.
__declspec(dllexport) int uaibrain_xenia_core_set_frame_limit_v1(
    void* handle, uint32_t fps) noexcept {
  if (!handle) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
                   ->SetFrameLimit(fps) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

__declspec(dllexport) int uaibrain_xenia_core_boot_v1(
    void* handle, const wchar_t* game_path) noexcept {
  if (!handle || !game_path || !*game_path) return 0;
  try {
    auto* runtime = static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle);
    xe::launcher::LaunchRequest request;
    request.mode = xe::launcher::ExecutionMode::kEmulated;
    request.target_id = xe::launcher::kXeniaEmulatorId;
    request.path = std::filesystem::path(game_path);
    return runtime->Launch(request).started ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

// Additive ABI extensions, optional for the host and valid before boot only.
// The account is created on first use; `gamertag` is UTF-8, 1 to 15 bytes.
__declspec(dllexport) int uaibrain_xenia_core_set_profile_v1(
    void* handle, uint64_t xuid, const char* gamertag) noexcept {
  if (!handle || !gamertag) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
        ->SetProfile(xuid, gamertag) ? 1 : 0;
  } catch (...) { return 0; }
}
__declspec(dllexport) int uaibrain_xenia_core_profile_ready_v1(
    void* handle) noexcept {
  return handle && static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
                       ->ProfileReady() ? 1 : 0;
}
// `context` must outlive a successful release. Calls come from engine threads.
__declspec(dllexport) int uaibrain_xenia_core_set_achievement_sink_v1(
    void* handle, xe::kernel::xam::arara_achievement::Sink sink,
    void* context) noexcept {
  if (!handle || !sink) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
        ->SetAchievementSink(sink, context) ? 1 : 0;
  } catch (...) { return 0; }
}

// Additive ABI extension: pause/resume the actual guest, not just presentation.
__declspec(dllexport) int uaibrain_xenia_core_set_paused_v1(
    void* handle, int paused) noexcept {
  if (!handle || (paused != 0 && paused != 1)) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
                   ->SetHostPaused(paused != 0) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

__declspec(dllexport) int uaibrain_xenia_core_set_display_v1(
    void* handle, uint32_t effect, uint32_t sharpness, uint32_t flags) noexcept {
  if (!handle) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
        ->SetDisplay(effect, sharpness, flags) ? 1 : 0;
  } catch (...) { return 0; }
}

__declspec(dllexport) int uaibrain_xenia_core_set_boot_graphics_v1(
    void* handle, uint32_t flags, int32_t anisotropy) noexcept {
  if (!handle) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
        ->SetBootGraphics(flags, anisotropy) ? 1 : 0;
  } catch (...) { return 0; }
}

__declspec(dllexport) int uaibrain_xenia_core_set_controls_v1(
    void* handle, uint32_t flags, uint32_t deadzone,
    uint32_t sensitivity, uint32_t rumble) noexcept {
  if (!handle) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
        ->SetControls(flags, deadzone, sensitivity, rumble) ? 1 : 0;
  } catch (...) { return 0; }
}

// Host pixels are copied into an upload buffer before return. Null + zero
// dimensions removes the menu without releasing the guest's swap chain.
__declspec(dllexport) int uaibrain_xenia_core_set_menu_image_v1(
    void* handle, const uint8_t* rgba, uint32_t width, uint32_t height) noexcept {
  if (!handle) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
        ->SetMenuImage(rgba, width, height) ? 1 : 0;
  } catch (...) { return 0; }
}

// Additive: a notice over the running title. Fractions of the surface, 0 to 1.
__declspec(dllexport) int uaibrain_xenia_core_set_notice_image_v1(
    void* handle, const uint8_t* rgba, uint32_t width, uint32_t height,
    float left, float top, float right, float bottom) noexcept {
  if (!handle) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
        ->SetNoticeImage(rgba, width, height, left, top, right, bottom) ? 1 : 0;
  } catch (...) { return 0; }
}

__declspec(dllexport) int uaibrain_xenia_core_capture_menu_backdrop_v1(
    void* handle, uint8_t* rgba, size_t capacity,
    uint32_t* width, uint32_t* height) noexcept {
  if (!handle) return 0;
  try {
    return static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle)
        ->CaptureMenuBackdrop(rgba, capacity, width, height) ? 1 : 0;
  } catch (...) { return 0; }
}

// Stable C ABI values: 0 idle, 1 running, 2 stopped, -1 failed.
// Additive -2: graphics device lost (release still mandatory).
// Stopped is NOT permission to recreate the host presenter: release first.
__declspec(dllexport) int uaibrain_xenia_core_tick_v1(
    void* handle, uint32_t width, uint32_t height, int focused) noexcept {
  if (!handle) return -1;
  try {
    auto* runtime = static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle);
    using State = xe::launcher::XeniaBackend::SessionState;
    switch (runtime->Tick(width, height, focused != 0)) {
      case State::kIdle: return 0;
      case State::kRunning: return 1;
      case State::kStopped: return 2;
      case State::kFailed: return -1;
      case State::kGpuLost: return -2;
    }
  } catch (...) {
    return -1;
  }
  return -1;
}

__declspec(dllexport) int uaibrain_xenia_core_release_v1(
    void* handle) noexcept {
  if (!handle) return 1;
  try {
    auto* runtime = static_cast<xe::launcher::EmbeddedXeniaRuntime*>(handle);
    if (!runtime->Shutdown()) return 0;
    delete runtime;
    embedded_session_live.store(false);
    return 1;
  } catch (...) {
    return 0;
  }
}
}  // extern "C"
