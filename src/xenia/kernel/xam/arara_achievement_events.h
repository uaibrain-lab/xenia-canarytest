// Released under the BSD license - see LICENSE in the root.
#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include "xenia/kernel/xam/xdbf/spa_info.h"
#include "xenia/kernel/xam/xdbf/gpd_info.h"

namespace xe::kernel::xam::arara_achievement {
// Additive ABI. All pointers are borrowed for the callback only. The host must
// copy on this call, enqueue on its own worker, and never reenter the engine.
// kind: 1=definition, 2=observed native earn request confirmed by GPD.
using Sink = int (*)(void*, uint32_t kind, uint64_t xuid, uint32_t title_id,
                     uint32_t id, uint32_t points, uint32_t secret,
                     const char* game_title, const char* label,
                     const char* description, const uint8_t* icon,
                     uint32_t icon_size);
// v2 supplies the actual loaded title as well as the unique signed-in XUID.
using TitleAdmission = int (*)(void*, uint64_t, uint32_t);
inline std::mutex mutex;
inline TitleAdmission title_admission = nullptr;
inline void* title_admission_context = nullptr;
inline uint32_t admitted_title = 0;
inline uint64_t admitted_xuid = 0;
inline bool admission_attempted = false;
inline const void* owner = nullptr;
inline Sink sink = nullptr;
inline void* context = nullptr;
inline bool Bind(const void* candidate, Sink callback, void* ctx) {
  std::lock_guard lock(mutex);
  if (!candidate || !callback || (owner && owner != candidate)) return false;
  owner = candidate;
  sink = callback;
  context = ctx;
  return true;
}
inline bool BindTitleAdmission(const void* candidate, TitleAdmission callback, void* ctx) {
  std::lock_guard lock(mutex);
  if (!candidate || !callback || (owner && owner != candidate)) return false;
  owner = candidate;
  title_admission = callback;
  title_admission_context = ctx;
  admitted_title = 0;
  admitted_xuid = 0;
  admission_attempted = false;
  return true;
}
// Called once on the joined launch worker, before SPA definitions and guest
// execution. No engine reentry or registration changes from this callback.
inline void AdmitTitle(uint64_t xuid, uint32_t title) noexcept {
  try {
    std::lock_guard lock(mutex);
    if (!title_admission) return;
    if (admitted_title == title && admitted_xuid == xuid && title && xuid) return;
    // A second distinct title must not open another session on this lease.
    const bool first = !admission_attempted;
    admission_attempted = true;
    admitted_title = 0;
    admitted_xuid = 0;
    auto callback = title_admission;
    // Consume the callback even when refused, but retain the gate.
    // A verified title with unknown/ambiguous XUID may notify a time-only
    // host, but can never authorize an engine trophy sink.
    if (!first || !callback || !title) return;
    if (callback(title_admission_context, xuid, title) == 1 && xuid) {
      admitted_title = title;
      admitted_xuid = xuid;
    }
  } catch (...) {}
}
inline void Clear(const void* candidate) {
  std::lock_guard lock(mutex);
  if (owner == candidate) {
    sink = nullptr;
    context = nullptr;
    owner = nullptr;
    title_admission = nullptr;
    title_admission_context = nullptr;
    admitted_title = 0;
    admitted_xuid = 0;
    admission_attempted = false;
  }
}
inline bool Emit(SpaInfo* spa, const AchievementTableEntry* entry,
                 uint32_t kind, uint64_t xuid) noexcept {
  try {
    std::lock_guard lock(mutex);
    if (!sink || !spa || !entry || !spa->title_id()) return false;
    if (title_admission && (!admitted_title || spa->title_id() != admitted_title ||
        (kind == 2 && xuid != admitted_xuid))) return false;
    const auto language = spa->default_language();
    auto title = spa->title_name();
    auto label = spa->GetStringTableEntry(language, entry->label_id);
    auto desc = spa->GetStringTableEntry(language, entry->description_id);
    auto icon = spa->GetIcon(entry->image_id);
    if (icon.size() > 4 * 1024 * 1024) icon = {};
    const auto flags = static_cast<uint32_t>(entry->flags);
    const uint32_t secret =
        !(flags & static_cast<uint32_t>(AchievementFlags::kShowUnachieved));
    return sink(context, kind, xuid, spa->title_id(), entry->id,
                entry->gamerscore, secret, title.c_str(), label.c_str(),
                desc.c_str(), icon.data(), static_cast<uint32_t>(icon.size())) == 1;
  } catch (...) {
    return false;
  }
}
}
