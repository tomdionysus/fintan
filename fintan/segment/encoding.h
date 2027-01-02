//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

// The segment format's bytes: fixed little-endian integers, LEB128 varints, zigzag, length-prefixed bytes and
// CRC-32C. Bytes read from a store are untrusted: every read is bounded by what is there and by what the format
// allows, and a breach throws FormatError.

namespace fintan::segment {

// Bytes that are not a segment of this format: truncated, corrupt, or out of the format's bounds.
class FormatError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// The one format of every file Fintan writes with a format number: the segment, a segment's deleted documents, the
// manifest, the index record and the schema (the format 3 design, section 6).
inline constexpr std::uint16_t kFileFormat = 3;

// Throws FormatError unless `format` is kFileFormat. A format Fintan 0.1.0 wrote for this kind of file, one of `old`, is
// refused by name, with the kind, the format, the release and what to do; any other format as not known.
void check_format(std::string_view kind, std::uint16_t format, std::initializer_list<std::uint16_t> old = {1});

// CRC-32C (Castagnoli, reflected, as iSCSI and ext4), continuing from crc; crc32c("123456789") is 0xE3069283.
std::uint32_t crc32c(std::string_view bytes, std::uint32_t crc = 0);

// The order of a column block's bounds: the values', with -0.0 before 0.0, so a block holding both always gives the
// same bytes (-0.0 its least, 0.0 its greatest).
template <typename T>
inline bool bound_before(T a, T b) {
  if constexpr (std::is_same_v<T, double>)
    return a < b || (a == b && std::signbit(a) && !std::signbit(b));
  else
    return a < b;
}

class ByteWriter {
 public:
  void u8(std::uint8_t value);
  void u16(std::uint16_t value);
  void u32(std::uint32_t value);
  void u64(std::uint64_t value);
  void f64(double value);  // its IEEE 754 bits, as u64
  void varint(std::uint64_t value);
  void zigzag(std::int64_t value);
  void bytes(std::string_view value);  // its length as a varint, then it
  void raw(std::string_view value);

  std::size_t size() const { return _out.size(); }
  const std::string& out() const { return _out; }
  std::string take() { return std::move(_out); }

 private:
  std::string _out;
};

class ByteReader {
 public:
  explicit ByteReader(std::string_view bytes) : _bytes(bytes) {}

  std::uint8_t u8();
  std::uint16_t u16();
  std::uint32_t u32();
  std::uint64_t u64();
  double f64();
  std::uint64_t varint();  // at most 10 bytes, the tenth at most 1
  std::int64_t zigzag();
  std::uint64_t count(std::uint64_t max);   // a varint, at most max
  std::string_view bytes(std::size_t max);  // a length at most max, then that many bytes
  std::string_view raw(std::size_t length);

  std::size_t position() const { return _at; }
  std::size_t remaining() const { return _bytes.size() - _at; }
  bool done() const { return _at == _bytes.size(); }
  void expect_done() const;  // throws FormatError unless every byte was read

 private:
  std::string_view _bytes;
  std::size_t _at = 0;
};

}  // namespace fintan::segment
