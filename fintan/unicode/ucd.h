//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <string_view>

namespace fintan::unicode {

// The Unicode Character Database properties the analysers use, from tables generated at build time
// (tools/ucd_gen.cpp) from the data files in fintan/unicode/data/. Each lookup is a binary search.

// The Unicode version of the tables.
std::string_view ucd_version();

// Word_Break, from WordBreakProperty.txt. tools/ucd_gen.cpp writes these names, so the two change together.
enum class WordBreak : std::uint8_t {
  Other,
  CR,
  LF,
  Newline,
  Extend,
  ZWJ,
  Regional_Indicator,
  Format,
  Katakana,
  Hebrew_Letter,
  ALetter,
  Single_Quote,
  Double_Quote,
  MidNumLet,
  MidLetter,
  MidNum,
  Numeric,
  ExtendNumLet,
  WSegSpace,
};
WordBreak word_break(char32_t c);

// Extended_Pictographic, from emoji-data.txt.
bool extended_pictographic(char32_t c);

// General category L (letters) or N (numbers), from UnicodeData.txt.
bool letter_or_number(char32_t c);

// Canonical_Combining_Class, from UnicodeData.txt.
std::uint8_t combining_class(char32_t c);

// The full canonical (NFD) or compatibility (NFKD) decomposition of one code point, already recursive; empty when it
// has none. Hangul syllables are not here: they decompose by the algorithm of chapter 3.12.
std::u32string_view canonical_decomposition(char32_t c);
std::u32string_view compatibility_decomposition(char32_t c);

// The primary composite of two code points, or 0 when there is none (Full_Composition_Exclusion applied). Not Hangul.
char32_t primary_composite(char32_t first, char32_t second);

// NFKC_Casefold of one code point, from DerivedNormalizationProps.txt. Returns false when it maps to itself; otherwise
// sets the mapping, which may be empty.
bool nfkc_casefold_mapping(char32_t c, std::u32string_view& mapping);

}  // namespace fintan::unicode
