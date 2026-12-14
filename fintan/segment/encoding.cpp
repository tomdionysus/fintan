//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/segment/encoding.h"

#include <array>
#include <bit>
#include <string>

namespace fintan::segment {
namespace {

// The reflected Castagnoli polynomial.
constexpr std::uint32_t kCastagnoli = 0x82F63B78u;

constexpr std::array<std::uint32_t, 256> crc_table() {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) crc = (crc & 1) ? (crc >> 1) ^ kCastagnoli : crc >> 1;
    table[i] = crc;
  }
  return table;
}

constexpr std::array<std::uint32_t, 256> kCrcTable = crc_table();

}  // namespace

std::uint32_t crc32c(std::string_view bytes, std::uint32_t crc) {
  crc = ~crc;
  for (const char byte : bytes) crc = kCrcTable[(crc ^ static_cast<std::uint8_t>(byte)) & 0xff] ^ (crc >> 8);
  return ~crc;
}

void ByteWriter::u8(std::uint8_t value) { _out.push_back(static_cast<char>(value)); }

void ByteWriter::u16(std::uint16_t value) {
  for (int i = 0; i < 2; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i)));
}

void ByteWriter::u32(std::uint32_t value) {
  for (int i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i)));
}

void ByteWriter::u64(std::uint64_t value) {
  for (int i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(value >> (8 * i)));
}

void ByteWriter::f64(double value) { u64(std::bit_cast<std::uint64_t>(value)); }

void ByteWriter::varint(std::uint64_t value) {
  while (value >= 0x80) {
    u8(static_cast<std::uint8_t>(value | 0x80));
    value >>= 7;
  }
  u8(static_cast<std::uint8_t>(value));
}

void ByteWriter::zigzag(std::int64_t value) { varint((static_cast<std::uint64_t>(value) << 1) ^ static_cast<std::uint64_t>(value >> 63)); }

void ByteWriter::bytes(std::string_view value) {
  varint(value.size());
  raw(value);
}

void ByteWriter::raw(std::string_view value) { _out.append(value); }

std::string_view ByteReader::raw(std::size_t length) {
  if (length > remaining()) throw FormatError("segment: " + std::to_string(length) + " bytes wanted, " + std::to_string(remaining()) + " left");
  const std::string_view out = _bytes.substr(_at, length);
  _at += length;
  return out;
}

std::uint8_t ByteReader::u8() { return static_cast<std::uint8_t>(raw(1)[0]); }

std::uint16_t ByteReader::u16() {
  const auto bytes = raw(2);
  return static_cast<std::uint16_t>(static_cast<std::uint8_t>(bytes[0]) | (static_cast<std::uint8_t>(bytes[1]) << 8));
}

std::uint32_t ByteReader::u32() {
  const auto bytes = raw(4);
  std::uint32_t out = 0;
  for (int i = 3; i >= 0; --i) out = (out << 8) | static_cast<std::uint8_t>(bytes[static_cast<std::size_t>(i)]);
  return out;
}

std::uint64_t ByteReader::u64() {
  const auto bytes = raw(8);
  std::uint64_t out = 0;
  for (int i = 7; i >= 0; --i) out = (out << 8) | static_cast<std::uint8_t>(bytes[static_cast<std::size_t>(i)]);
  return out;
}

double ByteReader::f64() { return std::bit_cast<double>(u64()); }

std::uint64_t ByteReader::varint() {
  std::uint64_t out = 0;
  for (int i = 0; i < 10; ++i) {
    const std::uint8_t byte = u8();
    if (i == 9 && byte > 1) throw FormatError("segment: a varint past 64 bits");
    out |= static_cast<std::uint64_t>(byte & 0x7f) << (7 * i);
    if ((byte & 0x80) == 0) return out;
  }
  throw FormatError("segment: a varint past 10 bytes");
}

std::int64_t ByteReader::zigzag() {
  const std::uint64_t value = varint();
  return static_cast<std::int64_t>((value >> 1) ^ (~(value & 1) + 1));
}

std::uint64_t ByteReader::count(std::uint64_t max) {
  const std::uint64_t value = varint();
  if (value > max) throw FormatError("segment: " + std::to_string(value) + " is past its bound of " + std::to_string(max));
  return value;
}

std::string_view ByteReader::bytes(std::size_t max) { return raw(static_cast<std::size_t>(count(max))); }

void ByteReader::expect_done() const {
  if (!done()) throw FormatError("segment: " + std::to_string(remaining()) + " bytes left over");
}

}  // namespace fintan::segment
