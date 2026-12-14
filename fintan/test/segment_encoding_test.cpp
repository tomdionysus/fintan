//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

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
