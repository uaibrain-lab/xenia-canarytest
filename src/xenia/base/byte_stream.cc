/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/byte_stream.h"

#include <cstring>
#include <stdexcept>
#include <limits>

#include "xenia/base/assert.h"

namespace xe {

ByteStream::ByteStream(uint8_t* data, size_t data_length, size_t offset)
    : data_(data), data_length_(data_length), offset_(0) {
  if (!data && data_length) throw std::invalid_argument("null byte stream");
  set_offset(offset);
}

ByteStream::~ByteStream() = default;

void ByteStream::Require(size_t length) const {
  if (length > remaining()) throw std::out_of_range("byte stream bounds");
}

void ByteStream::set_offset(size_t offset) {
  if (offset > data_length_) throw std::out_of_range("byte stream offset");
  offset_ = offset;
}

void ByteStream::Advance(size_t num_bytes) {
  Require(num_bytes);
  offset_ += num_bytes;
}

void ByteStream::Read(uint8_t* buf, size_t len) {
  Require(len);
  if (!len) return;
  if (!buf) throw std::invalid_argument("null byte stream destination");
  std::memcpy(buf, data_ + offset_, len);
  Advance(len);
}

void ByteStream::Write(const uint8_t* buf, size_t len) {
  Require(len);
  if (!len) return;
  if (!buf) throw std::invalid_argument("null byte stream source");
  std::memcpy(data_ + offset_, buf, len);
  Advance(len);
}

template <>
std::string ByteStream::Read() {
  std::string str;
  uint32_t len = Read<uint32_t>();
  Require(len);
  str.resize(len);
  Read(reinterpret_cast<uint8_t*>(&str[0]), len);
  return str;
}

template <>
std::u16string ByteStream::Read() {
  std::u16string str;
  size_t len = Read<uint32_t>();
  if (len > remaining() / sizeof(char16_t))
    throw std::out_of_range("byte stream UTF-16 length");
  str.resize(len);
  Read(reinterpret_cast<uint8_t*>(str.data()), len * sizeof(char16_t));
  return str;
}

}  // namespace xe
