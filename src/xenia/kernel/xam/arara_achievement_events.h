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
inline std::mutex mutex;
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
inline void Clear(const void* candidate) {
  std::lock_guard lock(mutex);
  if (owner == candidate) {
    sink = nullptr;
    context = nullptr;
    owner = nullptr;
  }
}
inline bool Emit(SpaInfo* spa, const AchievementTableEntry* entry,
                 uint32_t kind, uint64_t xuid) noexcept {
  try {
    std::lock_guard lock(mutex);
    if (!sink || !spa || !entry || !spa->title_id()) return false;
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
