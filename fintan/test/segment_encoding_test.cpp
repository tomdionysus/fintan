//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <string_view>

#include "fintan/segment/encoding.h"

// The segment format's bytes: varints, zigzag, fixed integers, bounded reads and CRC-32C.

using fintan::segment::ByteReader;
using fintan::segment::ByteWriter;
using fintan::segment::crc32c;
using fintan::segment::FormatError;

TEST(SegmentEncoding, Crc32cIsCastagnoli) {
  EXPECT_EQ(crc32c("123456789"), 0xE3069283u);
  EXPECT_EQ(crc32c(""), 0u);
  EXPECT_EQ(crc32c(std::string(32, '\0')), 0x8A9136AAu);  // RFC 3720's 32 zero bytes
  EXPECT_EQ(crc32c("56789", crc32c("1234")), 0xE3069283u);
}

namespace {

// The reference: CRC-32C a bit at a time, as the polynomial defines it, with no table.
std::uint32_t crc32c_by_bits(std::string_view bytes, std::uint32_t crc = 0) {
  crc = ~crc;
  for (const char byte : bytes) {
    crc ^= static_cast<std::uint8_t>(byte);
    for (int bit = 0; bit < 8; ++bit) crc = (crc & 1) ? (crc >> 1) ^ 0x82F63B78u : crc >> 1;
  }
  return ~crc;
}

// The function format 1 was written with, a byte at a time through one table: the reference for speed.
std::uint32_t crc32c_by_bytes(std::string_view bytes, std::uint32_t crc = 0) {
  static const auto table = [] {
    std::array<std::uint32_t, 256> out{};
    for (std::uint32_t i = 0; i < 256; ++i) out[i] = ~crc32c_by_bits(std::string(1, static_cast<char>(i)), ~0u);
    return out;
  }();
  crc = ~crc;
  for (const char byte : bytes) crc = table[(crc ^ static_cast<std::uint8_t>(byte)) & 0xff] ^ (crc >> 8);
  return ~crc;
}

std::string random_bytes(std::size_t count, std::uint32_t seed) {
  std::mt19937 random(seed);
  std::string out(count, '\0');
  for (auto& byte : out) byte = static_cast<char>(random() & 0xff);
  return out;
}

}  // namespace

TEST(SegmentEncoding, Crc32cMatchesTheReferenceAtEveryLengthAndAlignment) {
  EXPECT_EQ(crc32c_by_bits("123456789"), 0xE3069283u);  // the reference itself is right
  EXPECT_EQ(crc32c_by_bytes("123456789"), 0xE3069283u);
  const std::string bytes = random_bytes(64 + 8, 7);
  for (std::size_t start = 0; start < 8; ++start)
    for (std::size_t length = 0; length <= 64; ++length) {
      const std::string_view piece = std::string_view(bytes).substr(start, length);
      ASSERT_EQ(crc32c(piece), crc32c_by_bits(piece)) << "start " << start << ", length " << length;
      ASSERT_EQ(crc32c(piece), crc32c_by_bytes(piece)) << "start " << start << ", length " << length;
    }
  const std::string large = random_bytes(100003, 11);
  EXPECT_EQ(crc32c(large), crc32c_by_bits(large));
}

TEST(SegmentEncoding, Crc32cContinuesFromASplitAnywhere) {
  const std::string bytes = random_bytes(200, 13);
  const std::uint32_t whole = crc32c_by_bits(bytes);
  for (std::size_t split = 0; split <= bytes.size(); ++split) {
    const std::string_view view(bytes);
    ASSERT_EQ(crc32c(view.substr(split), crc32c(view.substr(0, split))), whole) << "split at " << split;
  }
}

// The checksum's speed against the byte-at-a-time function it replaced, over 64 MiB (docs/measurements.md).
TEST(MeasureCrc32c, DISABLED_Throughput) {
  const std::string bytes = random_bytes(64u << 20, 17);
  const double megabytes = static_cast<double>(bytes.size()) / 1e6;
  const auto rate = [&](auto&& crc, const char* name) {
    std::uint32_t sum = 0;
    double best = 1e9;
    for (int run = 0; run < 5; ++run) {
      const auto start = std::chrono::steady_clock::now();
      sum ^= crc(bytes);
      best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    }
    std::printf("%-14s %8.0f MB/s, %.2f ms a MB (checksum %08x)\n", name, megabytes / best, best * 1e3 / megabytes, sum);
  };
  rate([](std::string_view b) { return crc32c_by_bytes(b); }, "by bytes");
  rate([](std::string_view b) { return crc32c(b); }, "slicing by 8");
}

TEST(SegmentEncoding, VarintsAreLeb128) {
  ByteWriter writer;
  writer.varint(0);
  writer.varint(127);
  writer.varint(128);
  writer.varint(300);
  writer.varint(std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(writer.out(), std::string("\x00\x7f\x80\x01\xac\x02", 6) + std::string(9, '\xff') + "\x01");
  ByteReader reader(writer.out());
  EXPECT_EQ(reader.varint(), 0u);
  EXPECT_EQ(reader.varint(), 127u);
  EXPECT_EQ(reader.varint(), 128u);
  EXPECT_EQ(reader.varint(), 300u);
  EXPECT_EQ(reader.varint(), std::numeric_limits<std::uint64_t>::max());
  EXPECT_TRUE(reader.done());
}

TEST(SegmentEncoding, ABadVarintIsRefused) {
  EXPECT_THROW(ByteReader(std::string("\x80\x80", 2)).varint(), FormatError);                        // unterminated
  EXPECT_THROW(ByteReader(std::string(9, '\xff') + "\x02").varint(), FormatError);                   // past 64 bits
  EXPECT_THROW(ByteReader(std::string(10, '\x80') + std::string("\x00", 1)).varint(), FormatError);  // past 10 bytes
  EXPECT_THROW(ByteReader(std::string("\x05", 1)).count(4), FormatError);
  EXPECT_EQ(ByteReader(std::string("\x04", 1)).count(4), 4u);
}

TEST(SegmentEncoding, ZigzagAndFixedRoundTrip) {
  ByteWriter writer;
  for (const std::int64_t value :
       {std::int64_t{0}, std::int64_t{-1}, std::int64_t{1}, std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::max()})
    writer.zigzag(value);
  writer.u8(0xab);
  writer.u16(0x1234);
  writer.u32(0xdeadbeef);
  writer.u64(0x0102030405060708ull);
  writer.f64(-2.5);
  writer.bytes("hello");
  EXPECT_EQ(writer.out().substr(0, 3), std::string("\x00\x01\x02", 3));
  ByteReader reader(writer.out());
  EXPECT_EQ(reader.zigzag(), 0);
  EXPECT_EQ(reader.zigzag(), -1);
  EXPECT_EQ(reader.zigzag(), 1);
  EXPECT_EQ(reader.zigzag(), std::numeric_limits<std::int64_t>::min());
  EXPECT_EQ(reader.zigzag(), std::numeric_limits<std::int64_t>::max());
  const std::size_t fixed = reader.position();
  EXPECT_EQ(reader.u8(), 0xab);
  EXPECT_EQ(reader.u16(), 0x1234);
  EXPECT_EQ(writer.out().substr(fixed + 1, 2), std::string("\x34\x12", 2));  // little-endian
  EXPECT_EQ(reader.u32(), 0xdeadbeefu);
  EXPECT_EQ(reader.u64(), 0x0102030405060708ull);
  EXPECT_EQ(reader.f64(), -2.5);
  EXPECT_THROW(ByteReader(reader).bytes(4), FormatError);  // longer than allowed
  EXPECT_EQ(reader.bytes(5), "hello");
  EXPECT_NO_THROW(reader.expect_done());
}

TEST(SegmentEncoding, ReadsPastTheEndAreRefused) {
  EXPECT_THROW(ByteReader("abc").u32(), FormatError);
  EXPECT_THROW(ByteReader("").u8(), FormatError);
  EXPECT_THROW(ByteReader("abcdefg").u64(), FormatError);
  EXPECT_THROW(ByteReader("ab").raw(3), FormatError);
  EXPECT_THROW(ByteReader("\x05"
                          "abcd")
                   .bytes(10),
               FormatError);
  ByteReader reader("ab");
  reader.u8();
  EXPECT_THROW(reader.expect_done(), FormatError);
}
