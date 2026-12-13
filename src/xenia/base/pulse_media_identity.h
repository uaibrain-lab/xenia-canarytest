#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace xe::launcher {
#if defined(_WIN32)
// Hash a single immutable file, denying writes/deletes during the read.
// Not a complete identity for extracted games, multi-file packages or DLC.
// The caller must account for all mounted content and revalidate before restore.
std::optional<std::array<uint8_t, 32>> HashPulseMediaFile(
    const std::filesystem::path& path);
#endif
}  // namespace xe::launcher
