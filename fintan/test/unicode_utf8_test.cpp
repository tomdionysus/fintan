//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

#include "fintan/unicode/utf8.h"

// UTF-8 as the Unicode Standard defines it (chapter 3, D92 and table 3-7), with each maximal subpart of an ill-formed
// sequence replaced by one U+FFFD (section 3.9, "U+FFFD Substitution of Maximal Subparts").

using fintan::unicode::decode_utf8;
using fintan::unicode::encode_utf8;

namespace {

std::string bytes(std::initializer_list<int> values) {
  std::string out;
  for (const int value : values) out.push_back(static_cast<char>(value));
  return out;
}

}  // namespace

TEST(Utf8, RoundTripsEveryLength) {
  const std::u32string text = U"a\u00e9\u4e2d\U0001F600";
  const std::string encoded = encode_utf8(text);
  EXPECT_EQ(encoded, bytes({0x61, 0xC3, 0xA9, 0xE4, 0xB8, 0xAD, 0xF0, 0x9F, 0x98, 0x80}));
  EXPECT_EQ(decode_utf8(encoded), text);
  EXPECT_EQ(decode_utf8(""), U"");
}

TEST(Utf8, TheStandardsOwnExampleOfMaximalSubparts) {
  // Table 3-8 of the Unicode Standard.
  EXPECT_EQ(decode_utf8(bytes({0x61, 0xF1, 0x80, 0x80, 0xE1, 0x80, 0xC2, 0x62, 0x80, 0x63, 0x80, 0xBF, 0x64})), U"a\ufffd\ufffd\ufffdb\ufffdc\ufffd\ufffdd");
}

TEST(Utf8, IllFormedSequencesAreReplacedOneSubpartAtATime) {
  // Overlong forms, surrogates and code points past U+10FFFF have no well-formed prefix longer than one byte.
  EXPECT_EQ(decode_utf8(bytes({0xC0, 0xAF})), U"\ufffd\ufffd");
  EXPECT_EQ(decode_utf8(bytes({0xE0, 0x80, 0xAF})), U"\ufffd\ufffd\ufffd");
  EXPECT_EQ(decode_utf8(bytes({0xED, 0xA0, 0x80})), U"\ufffd\ufffd\ufffd");
  EXPECT_EQ(decode_utf8(bytes({0xF4, 0x90, 0x80, 0x80})), U"\ufffd\ufffd\ufffd\ufffd");
  EXPECT_EQ(decode_utf8(bytes({0xF5, 0x41})), U"\ufffdA");
  EXPECT_EQ(decode_utf8(bytes({0xFF})), U"\ufffd");
  // A truncated sequence is one subpart, wherever it ends.
  EXPECT_EQ(decode_utf8(bytes({0xE2, 0x82})), U"\ufffd");
  EXPECT_EQ(decode_utf8(bytes({0xF0, 0x9F, 0x98, 0x41})), U"\ufffdA");
  // The edges of the ranges are well formed.
  EXPECT_EQ(decode_utf8(bytes({0xED, 0x9F, 0xBF})), U"\ud7ff");
  EXPECT_EQ(decode_utf8(bytes({0xEE, 0x80, 0x80})), U"\ue000");
  EXPECT_EQ(decode_utf8(bytes({0xF4, 0x8F, 0xBF, 0xBF})), U"\U0010FFFF");
}

TEST(Utf8, WhatIsNotAScalarValueIsEncodedAsTheReplacement) {
  EXPECT_EQ(encode_utf8(std::u32string(1, char32_t{0xD800})), bytes({0xEF, 0xBF, 0xBD}));
  EXPECT_EQ(encode_utf8(std::u32string(1, char32_t{0x110000})), bytes({0xEF, 0xBF, 0xBD}));
}

TEST(Utf8, DecodingReportsTheByteEachCodePointStartsAt) {
  std::vector<std::size_t> starts;
  // "a", e acute (2 bytes), a lone continuation byte, a truncated 3-byte sequence (2 bytes), a 4-byte code point.
  const auto text = decode_utf8(bytes({0x61, 0xC3, 0xA9, 0x80, 0xE2, 0x82, 0xF0, 0x9F, 0x98, 0x80}), starts);
  EXPECT_EQ(text, (std::u32string{U'a', 0xE9, 0xFFFD, 0xFFFD, 0x1F600}));
  EXPECT_EQ(starts, (std::vector<std::size_t>{0, 1, 3, 4, 6, 10}));
  decode_utf8("", starts);
  EXPECT_EQ(starts, std::vector<std::size_t>{0});
}
