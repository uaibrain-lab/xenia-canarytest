#include <array>
#include <limits>
#include <stdexcept>

#include "third_party/catch/include/catch.hpp"
#include "xenia/base/byte_stream.h"

namespace xe::base::test {
TEST_CASE("ByteStream rejects invalid ranges in release builds", "[byte_stream]") {
  std::array<uint8_t, 8> data{};
  ByteStream stream(data.data(), data.size());
  stream.Write<uint32_t>(0x12345678u);
  REQUIRE(stream.remaining() == 4);
  REQUIRE_THROWS_AS(stream.Advance(std::numeric_limits<size_t>::max()), std::out_of_range);
  REQUIRE_THROWS_AS(stream.Write<uint64_t>(0), std::out_of_range);
  REQUIRE(stream.offset() == 4);
  REQUIRE_THROWS_AS(stream.set_offset(9), std::out_of_range);
  stream.set_offset(0);
  REQUIRE(stream.Read<uint32_t>() == 0x12345678u);
  stream.set_offset(8);
  REQUIRE_THROWS_AS(stream.Read<uint8_t>(), std::out_of_range);
}
TEST_CASE("ByteStream validates string length before allocating", "[byte_stream]") {
  std::array<uint8_t, 8> data{};
  ByteStream stream(data.data(), data.size());
  stream.Write<uint32_t>(UINT32_MAX);
  stream.set_offset(0);
  REQUIRE_THROWS_AS(stream.Read<std::string>(), std::out_of_range);
  stream.set_offset(0);
  REQUIRE_THROWS_AS(stream.Read<std::u16string>(), std::out_of_range);
}
}  // namespace xe::base::test
