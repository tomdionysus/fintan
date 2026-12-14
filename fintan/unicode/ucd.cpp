//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/unicode/ucd.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace fintan::unicode {
namespace {

struct Range {
  char32_t lo, hi;
};
struct WordBreakRange {
  char32_t lo, hi;
  WordBreak value;
};
struct ClassRange {
  char32_t lo, hi;
  std::uint8_t value;
};
struct Mapping {
  char32_t c;
  std::uint32_t offset;
  std::uint8_t length;
};
struct RangeMapping {
  char32_t lo, hi;
  std::uint32_t offset;
  std::uint8_t length;
};
struct Composition {
  char32_t first, second, composite;
};

// Written by tools/ucd_gen.cpp at build time.
#include "fintan/unicode/ucd_tables.inc"

// The range of a sorted, disjoint table holding c, or none.
template <class T, std::size_t N>
const T* holding(const T (&table)[N], char32_t c) {
  const T* after = std::upper_bound(std::begin(table), std::end(table), c, [](char32_t x, const T& r) { return x < r.lo; });
  if (after == std::begin(table)) return nullptr;
  const T* at = after - 1;
  return c <= at->hi ? at : nullptr;
}

template <std::size_t N>
std::u32string_view decomposition(const Mapping (&table)[N], char32_t c) {
  const Mapping* at = std::lower_bound(std::begin(table), std::end(table), c, [](const Mapping& m, char32_t x) { return m.c < x; });
  if (at == std::end(table) || at->c != c) return {};
  return {kPool + at->offset, at->length};
}

}  // namespace

std::string_view ucd_version() { return kUcdVersion; }

WordBreak word_break(char32_t c) {
  const auto* at = holding(kWordBreak, c);
  return at ? at->value : WordBreak::Other;
}

bool extended_pictographic(char32_t c) { return holding(kPictographic, c) != nullptr; }

bool letter_or_number(char32_t c) { return holding(kLetterOrNumber, c) != nullptr; }

std::uint8_t combining_class(char32_t c) {
  const auto* at = holding(kCombiningClass, c);
  return at ? at->value : std::uint8_t{0};
}

std::u32string_view canonical_decomposition(char32_t c) { return decomposition(kCanonical, c); }

std::u32string_view compatibility_decomposition(char32_t c) { return decomposition(kCompatibility, c); }

char32_t primary_composite(char32_t first, char32_t second) {
  const auto before = [](const Composition& p, std::pair<char32_t, char32_t> key) {
    return p.first < key.first || (p.first == key.first && p.second < key.second);
  };
  const Composition* at = std::lower_bound(std::begin(kCompositions), std::end(kCompositions), std::pair{first, second}, before);
  if (at == std::end(kCompositions) || at->first != first || at->second != second) return 0;
  return at->composite;
}

bool nfkc_casefold_mapping(char32_t c, std::u32string_view& mapping) {
  const auto* at = holding(kCaseFold, c);
  if (!at) return false;
  mapping = {kPool + at->offset, at->length};
  return true;
}

}  // namespace fintan::unicode
