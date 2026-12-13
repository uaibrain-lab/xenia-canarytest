#if defined(_WIN32)
#include <chrono>
#include <filesystem>
#include <fstream>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/pulse_media_identity.h"

namespace xe::base::test {
TEST_CASE("Pulse single-file media SHA256", "[pulse]") {
  const auto root = std::filesystem::temp_directory_path() /
      ("xenia-pulse-media-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  REQUIRE(std::filesystem::create_directory(root));
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
  } cleanup{root};
  const auto path = root / "game.iso";
  { std::ofstream file(path, std::ios::binary); file << "abc"; }
  const auto hash = launcher::HashPulseMediaFile(path);
  REQUIRE(hash.has_value());
  const std::array<uint8_t, 32> expected{
      0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
      0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad};
  REQUIRE(*hash == expected);
  { std::ofstream file(path, std::ios::binary | std::ios::trunc); file << "abd"; }
  REQUIRE(launcher::HashPulseMediaFile(path) != hash);
  REQUIRE_FALSE(launcher::HashPulseMediaFile(root / "missing.iso").has_value());
}
}  // namespace xe::base::test
#endif
