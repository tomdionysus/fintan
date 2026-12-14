//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/unicode/ucd.h"

#include <gtest/gtest.h>

#include <cstdint>

// The generated tables, at the edges the conformance files do not reach: the version they were made from, and the
// ranges UnicodeData.txt gives as a First and a Last line rather than one line each.

using namespace fintan::unicode;

TEST(Ucd, TheTablesAreUnicode17) { EXPECT_EQ(ucd_version(), "17.0.0"); }

TEST(Ucd, RangesGivenByTheirEndsCoverEveryCodePointBetween) {
  for (const char32_t c : {0x3400, 0x4E00, 0x4E2D, 0x9FFF, 0xAC00, 0xAC01, 0xD7A3, 0x17000, 0x20000, 0x2A6DF})
    EXPECT_TRUE(letter_or_number(c)) << std::hex << static_cast<std::uint32_t>(c);
  // Private use and surrogates are ranges too, and neither letters nor numbers.
  for (const char32_t c : {0xE000, 0xE123, 0xD800, 0xF0000}) EXPECT_FALSE(letter_or_number(c)) << std::hex << static_cast<std::uint32_t>(c);
}

TEST(Ucd, PropertiesOfOrdinaryCodePoints) {
  EXPECT_TRUE(letter_or_number(U'a'));
  EXPECT_TRUE(letter_or_number(U'7'));
  EXPECT_FALSE(letter_or_number(U' '));
  EXPECT_FALSE(letter_or_number(U'.'));
  EXPECT_EQ(word_break(U'a'), WordBreak::ALetter);
  EXPECT_EQ(word_break(U'.'), WordBreak::MidNumLet);
  EXPECT_EQ(word_break(U'\r'), WordBreak::CR);
  EXPECT_EQ(word_break(0x4E2D), WordBreak::Other);
  EXPECT_TRUE(extended_pictographic(0x1F600));
  EXPECT_FALSE(extended_pictographic(U'a'));
  EXPECT_EQ(combining_class(0x0301), 230);
  EXPECT_EQ(combining_class(U'a'), 0);
  EXPECT_EQ(primary_composite(U'e', 0x0301), char32_t{0x00E9});
  EXPECT_EQ(primary_composite(U'e', U'e'), char32_t{0});
  EXPECT_EQ(canonical_decomposition(0x00E9), U"e\U00000301");
  EXPECT_TRUE(canonical_decomposition(U'e').empty());
  EXPECT_EQ(compatibility_decomposition(0xFB01), U"fi");
}
