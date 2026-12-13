#include "xenia/base/pulse_snapshot.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <system_error>

#include "xenia/base/filesystem.h"
#include "xenia/base/xxhash.h"

namespace xe::launcher {
namespace {
using Header = std::array<uint8_t, kPulseHeaderSize>;
constexpr std::array<uint8_t, 8> kMagic = {'A','R','A','P','U','L','S','E'};
constexpr uint32_t kVersion = 1;
constexpr size_t kChunkSize = 1024 * 1024;

bool ValidIdentity(const PulseIdentity& id) {
  return id.title_id != 0 &&
         std::any_of(id.media_digest.begin(), id.media_digest.end(),
                     [](uint8_t byte) { return byte != 0; }) &&
         (id.engine_revision.size() == 40 || id.engine_revision.size() == 64) &&
         std::all_of(id.engine_revision.begin(), id.engine_revision.end(),
                     [](char c) { return (c >= '0' && c <= '9') ||
                                        (c >= 'a' && c <= 'f'); });
}

void PutLE(Header& h, size_t offset, uint64_t value, size_t width) {
  for (size_t i = 0; i < width; ++i)
    h[offset + i] = static_cast<uint8_t>(value >> (i * 8));
}
uint64_t GetLE(std::span<const uint8_t> h, size_t offset, size_t width) {
  uint64_t value = 0;
  for (size_t i = 0; i < width; ++i)
    value |= uint64_t{h[offset + i]} << (i * 8);
  return value;
}
Header MakeHeader(const PulseIdentity& identity, std::span<const uint8_t> payload) {
  Header h{};
  std::copy(kMagic.begin(), kMagic.end(), h.begin());
  PutLE(h, 8, kVersion, 4);
  PutLE(h, 12, identity.title_id, 4);
  PutLE(h, 16, payload.size(), 8);
  PutLE(h, 24, XXH3_64bits(payload.data(), payload.size()), 8);
  std::copy(identity.media_digest.begin(), identity.media_digest.end(), h.begin() + 32);
  std::copy(identity.engine_revision.begin(), identity.engine_revision.end(), h.begin() + 64);
  return h;
}

// A unique, exclusively created directory beside the destination keeps
// staging on the same filesystem and never truncates an existing snapshot.
struct Staging {
  std::filesystem::path dir;
  ~Staging() {
    if (dir.empty()) return;
    std::error_code ec;
    std::filesystem::remove(dir / "snapshot.tmp", ec);
    std::filesystem::remove(dir, ec);
  }
};
bool CreateStage(const std::filesystem::path& parent, Staging& stage) {
  static std::atomic<uint64_t> serial{0};
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  for (int attempt = 0; attempt < 32; ++attempt) {
    auto candidate = parent / (".pulse-" + std::to_string(stamp) + "-" +
                                std::to_string(serial.fetch_add(1)));
    std::error_code ec;
    if (std::filesystem::create_directory(candidate, ec)) {
      stage.dir = std::move(candidate);
      return true;
    }
    if (ec && ec != std::errc::file_exists) return false;
  }
  return false;
}
bool WriteAll(filesystem::FileHandle& file, size_t offset,
              std::span<const uint8_t> bytes) {
  while (!bytes.empty()) {
    const size_t n = std::min(bytes.size(), kChunkSize);
    size_t written = 0;
    if (!file.Write(offset, bytes.data(), n, &written) || written != n)
      return false;
    offset += n;
    bytes = bytes.subspan(n);
  }
  return true;
}
}  // namespace

bool PublishPulseSnapshot(const std::filesystem::path& destination,
                          const PulseIdentity& identity,
                          std::span<const uint8_t> payload) {
  if (!destination.is_absolute() || !destination.has_filename() ||
      !ValidIdentity(identity) || payload.empty() ||
      payload.size() > kPulseMaxPayloadSize) return false;
  try {
    if (!filesystem::CreateParentFolder(destination)) return false;
    Staging stage;
    if (!CreateStage(destination.parent_path(), stage)) return false;
    const auto temporary = stage.dir / "snapshot.tmp";
    if (!filesystem::CreateEmptyFile(temporary)) return false;
    auto file = filesystem::FileHandle::OpenExisting(
        temporary, filesystem::FileAccess::kGenericWrite);
    if (!file) return false;
    const auto header = MakeHeader(identity, payload);
    if (!WriteAll(*file, 0, header) ||
        !WriteAll(*file, header.size(), payload) ||
        !file->FlushChecked()) return false;
    file.reset();
    // Never remove the old destination as a fallback. A rename failure
    // leaves its contents intact. Filesystem crash semantics are platform dependent.
    std::error_code ec;
    std::filesystem::rename(temporary, destination, ec);
    return !ec;
  } catch (...) {
    return false;
  }
}

VerifiedPulseSnapshot OpenVerifiedPulseSnapshot(
    const std::filesystem::path& path, const PulseIdentity& expected) {
  if (!ValidIdentity(expected) || !path.is_absolute()) return {};
  try {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size <= kPulseHeaderSize ||
        size - kPulseHeaderSize > kPulseMaxPayloadSize) return {};
    auto map = MappedMemory::Open(path, MappedMemory::Mode::kRead);
    if (!map || map->size() != size) return {};
    const std::span<const uint8_t> header(map->data(), kPulseHeaderSize);
    if (!std::equal(kMagic.begin(), kMagic.end(), header.begin()) ||
        GetLE(header, 8, 4) != kVersion ||
        GetLE(header, 12, 4) != expected.title_id ||
        GetLE(header, 16, 8) != size - kPulseHeaderSize) return {};
    const std::span<const uint8_t> payload(map->data() + kPulseHeaderSize,
                                          map->size() - kPulseHeaderSize);
    // Recreate the entire canonical header; rejects mismatched revision,
    // media digest, corruption, unknown versions and trailing data.
    const auto canonical = MakeHeader(expected, payload);
    if (!std::equal(canonical.begin(), canonical.end(), header.begin())) return {};
    return {std::move(map)};
  } catch (...) {
    return {};
  }
}
}  // namespace xe::launcher
