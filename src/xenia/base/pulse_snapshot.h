#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

#include "xenia/base/mapped_memory.h"

namespace xe::launcher {

// The caller must derive media_digest from the actual launch content, not
// its filename. The revision identifies the exact compatible engine build.
struct PulseIdentity {
  uint32_t title_id = 0;
  std::array<uint8_t, 32> media_digest{};
  std::string engine_revision;
};

inline constexpr size_t kPulseHeaderSize = 128;
inline constexpr uint64_t kPulseMaxPayloadSize = uint64_t{2} * 1024 * 1024 * 1024;

struct VerifiedPulseSnapshot {
  std::unique_ptr<MappedMemory> mapping;
  std::span<const uint8_t> payload() const {
    if (!mapping) return {};
    return {mapping->data() + kPulseHeaderSize,
            mapping->size() - kPulseHeaderSize};
  }
};

// Publish a fully serialized payload, not a partially captured guest.
// Destination is replaced only after the temporary file is flushed and closed.
// The checksum detects accidental corruption, not malicious modifications.
bool PublishPulseSnapshot(const std::filesystem::path& destination,
                          const PulseIdentity& identity,
                          std::span<const uint8_t> payload);

// Validate without mutating the emulator. Keep the read-only mapping alive
// while consuming the payload; never reopen by path after validation.
VerifiedPulseSnapshot OpenVerifiedPulseSnapshot(
    const std::filesystem::path& path, const PulseIdentity& expected);

}  // namespace xe::launcher
