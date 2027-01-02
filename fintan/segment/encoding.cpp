//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/segment/encoding.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>

namespace fintan::segment {
namespace {

// The reflected Castagnoli polynomial.
constexpr std::uint32_t kCastagnoli = 0x82F63B78u;

// Slicing by eight: table 0 is the byte-at-a-time table, and table k is a byte's remainder followed by k zero bytes,
// so eight bytes are folded in with eight lookups instead of eight dependent steps.
using CrcTables = std::array<std::array<std::uint32_t, 256>, 8>;

constexpr CrcTables crc_tables() {
  CrcTables tables{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) crc = (crc & 1) ? (crc >> 1) ^ kCastagnoli : crc >> 1;
    tables[0][i] = crc;
  }
  for (std::size_t k = 1; k < 8; ++k)
    for (std::size_t i = 0; i < 256; ++i) tables[k][i] = (tables[k - 1][i] >> 8) ^ tables[0][tables[k - 1][i] & 0xff];
  return tables;
}

constexpr CrcTables kCrcTables = crc_tables();

std::uint32_t byte_at(const char* at, int i) { return static_cast<std::uint8_t>(at[i]); }

}  // namespace

void check_format(std::string_view kind, std::uint16_t format, std::initializer_list<std::uint16_t> old) {
  if (format == kFileFormat) return;
  const std::string name(kind);
  for (const auto written : old)
    if (format == written)
      throw FormatError(name + " of format " + std::to_string(format) +
                        ", written by Fintan 0.1.0, is not read by this release; rebuild the index from its source");
  throw FormatError(name + ": format " + std::to_string(format) + " is not known");
}

std::uint32_t crc32c(std::string_view bytes, std::uint32_t crc) {
  const auto& t = kCrcTables;
  crc = ~crc;
  const char* at = bytes.data();
  std::size_t left = bytes.size();
  for (; left >= 8; left -= 8, at += 8) {
    // The bytes are read one at a time, so the order is the format's on any machine and no read is unaligned.
    const std::uint32_t low = crc ^ (byte_at(at, 0) | byte_at(at, 1) << 8 | byte_at(at, 2) << 16 | byte_at(at, 3) << 24);
    crc = t[7][low & 0xff] ^ t[6][(low >> 8) & 0xff] ^ t[5][(low >> 16) & 0xff] ^ t[4][low >> 24] ^ t[3][byte_at(at, 4)] ^ t[2][byte_at(at, 5)] ^
          t[1][byte_at(at, 6)] ^ t[0][byte_at(at, 7)];
  }
  for (; left > 0; --left, ++at) crc = t[0][(crc ^ byte_at(at, 0)) & 0xff] ^ (crc >> 8);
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
