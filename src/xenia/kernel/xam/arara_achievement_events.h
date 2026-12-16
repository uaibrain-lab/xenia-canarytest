// Released under the BSD license - see LICENSE in the root.
#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include "xenia/kernel/xam/xdbf/gpd_info.h"
#include "xenia/kernel/xam/xdbf/spa_info.h"

// Tells the embedding host what the title declares and what the guest earns.
namespace xe::kernel::xam::arara_achievement {
// All pointers are borrowed for the call. The host copies, works elsewhere and
// never reenters the engine. kind: 1 = definition (xuid 0), 2 = a guest earn
// request that the profile's GPD confirms.
using Sink = int (*)(void* context, uint32_t kind, uint64_t xuid,
                     uint32_t title_id, uint32_t id, uint32_t points,
                     uint32_t secret, const char* game_title, const char* label,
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
// After it returns no call is running and none will come.
inline void Clear(const void* candidate) {
  std::lock_guard lock(mutex);
  if (owner != candidate) return;
  owner = nullptr;
  sink = nullptr;
  context = nullptr;
}
inline bool Emit(SpaInfo* spa, const AchievementTableEntry* entry,
                 uint32_t kind, uint64_t xuid) noexcept {
  try {
    std::lock_guard lock(mutex);
    if (!sink || !spa || !entry || !spa->title_id()) return false;
    const auto language = spa->default_language();
    const auto title = spa->title_name();
    const auto label = spa->GetStringTableEntry(language, entry->label_id);
    const auto description =
        spa->GetStringTableEntry(language, entry->description_id);
    auto icon = spa->GetIcon(entry->image_id);
    if (icon.size() > 4 * 1024 * 1024) icon = {};
    const auto flags = static_cast<uint32_t>(entry->flags);
    const uint32_t secret =
        !(flags & static_cast<uint32_t>(AchievementFlags::kShowUnachieved));
    return sink(context, kind, xuid, spa->title_id(), entry->id,
                entry->gamerscore, secret, title.c_str(), label.c_str(),
                description.c_str(), icon.data(),
                static_cast<uint32_t>(icon.size())) == 1;
  } catch (...) {
    return false;
  }
}
}  // namespace xe::kernel::xam::arara_achievement
