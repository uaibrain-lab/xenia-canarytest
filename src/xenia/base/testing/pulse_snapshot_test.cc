#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/pulse_snapshot.h"

namespace xe::base::test {
namespace {
struct PulseTestDir {
  std::filesystem::path path;
  PulseTestDir() {
    auto root = std::filesystem::temp_directory_path();
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int i = 0; i < 32; ++i) {
      auto candidate = root / ("xenia-pulse-test-" + std::to_string(stamp) + "-" + std::to_string(i));
      if (std::filesystem::create_directory(candidate)) {
        path = std::move(candidate);
        break;
      }
    }
    REQUIRE_FALSE(path.empty());
  }
  ~PulseTestDir() {
    if (!path.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    }
  }
};
}
TEST_CASE("Pulse snapshot publication and identity validation", "[pulse]") {
  using namespace xe::launcher;
  PulseTestDir directory;
  auto path = directory.path / "session.pulse";
  PulseIdentity identity{0x12345678u, {}, std::string(40, 'a')};
  identity.media_digest[0] = 1;
  const std::array<uint8_t, 4> first{1,2,3,4};
  const std::array<uint8_t, 3> second{5,6,7};
  REQUIRE(PublishPulseSnapshot(path, identity, first));
  {
    auto snapshot = OpenVerifiedPulseSnapshot(path, identity);
    REQUIRE(snapshot.mapping);
    REQUIRE(std::equal(first.begin(), first.end(), snapshot.payload().begin(), snapshot.payload().end()));
  }
  auto wrong = identity;
  wrong.media_digest[0] = 2;
  REQUIRE_FALSE(OpenVerifiedPulseSnapshot(path, wrong).mapping);
  wrong = identity;
  wrong.engine_revision[0] = 'b';
  REQUIRE_FALSE(OpenVerifiedPulseSnapshot(path, wrong).mapping);
  REQUIRE_FALSE(PublishPulseSnapshot(path, identity, {}));
  REQUIRE(OpenVerifiedPulseSnapshot(path, identity).mapping);
  REQUIRE(PublishPulseSnapshot(path, identity, second));
  {
    auto snapshot = OpenVerifiedPulseSnapshot(path, identity);
    REQUIRE(snapshot.mapping);
    REQUIRE(snapshot.payload().size() == second.size());
    REQUIRE(std::equal(second.begin(), second.end(), snapshot.payload().begin()));
  }
  {
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    REQUIRE(file);
    file.seekp(static_cast<std::streamoff>(kPulseHeaderSize));
    file.put('X');
    REQUIRE(file);
  }
  REQUIRE_FALSE(OpenVerifiedPulseSnapshot(path, identity).mapping);
  REQUIRE(PublishPulseSnapshot(path, identity, first));
  std::filesystem::resize_file(path, kPulseHeaderSize + 1);
  REQUIRE_FALSE(OpenVerifiedPulseSnapshot(path, identity).mapping);
}
}  // namespace xe::base::test
