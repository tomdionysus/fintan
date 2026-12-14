//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/unicode/utf8.h"

#include <cstddef>
#include <cstdint>

namespace fintan::unicode {
namespace {

constexpr char32_t kReplacement = 0xFFFD;

bool continuation(std::uint8_t b) { return (b & 0xC0) == 0x80; }

std::u32string decode(std::string_view bytes, std::vector<std::size_t>* starts) {
  std::u32string out;
  out.reserve(bytes.size());
  const std::size_t n = bytes.size();
  std::size_t i = 0;
  while (i < n) {
    if (starts) starts->push_back(i);
    const auto b0 = static_cast<std::uint8_t>(bytes[i]);
    if (b0 < 0x80) {
      out.push_back(b0);
      ++i;
      continue;
    }
    // Table 3-7: the length a lead byte starts, and the range its second byte must fall in.
    std::size_t length = 0;
    std::uint8_t low = 0x80, high = 0xBF;
    if (b0 >= 0xC2 && b0 <= 0xDF) {
      length = 2;
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
      length = 3;
      if (b0 == 0xE0) low = 0xA0;
      if (b0 == 0xED) high = 0x9F;
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
      length = 4;
      if (b0 == 0xF0) low = 0x90;
      if (b0 == 0xF4) high = 0x8F;
    } else {
      out.push_back(kReplacement);
      ++i;
      continue;
    }
    char32_t c = b0 & (0xFF >> (length + 1));
    std::size_t used = 1;
    for (; used < length && i + used < n; ++used) {
      const auto b = static_cast<std::uint8_t>(bytes[i + used]);
      const bool fits = used == 1 ? (b >= low && b <= high) : continuation(b);
      if (!fits) break;
      c = (c << 6) | (b & 0x3F);
    }
    // A well-formed sequence, or the maximal subpart before the first byte that does not fit, as one U+FFFD.
    out.push_back(used == length ? c : kReplacement);
    i += used;
  }
  if (starts) starts->push_back(n);
  return out;
}

}  // namespace

std::u32string decode_utf8(std::string_view bytes) { return decode(bytes, nullptr); }

std::u32string decode_utf8(std::string_view bytes, std::vector<std::size_t>& starts) {
  starts.clear();
  return decode(bytes, &starts);
}

std::string encode_utf8(std::u32string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char32_t c : text) {
    if ((c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) c = kReplacement;
    if (c < 0x80) {
      out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (c >> 6)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (c >> 12)));
      out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (c >> 18)));
      out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
  }
  return out;
}

}  // namespace fintan::unicode
