//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/unicode/normalize.h"

#include <cstddef>
#include <cstdint>

#include "fintan/unicode/ucd.h"

namespace fintan::unicode {
namespace {

// Hangul syllables, by the algorithm of Unicode chapter 3.12.
constexpr char32_t kSBase = 0xAC00, kLBase = 0x1100, kVBase = 0x1161, kTBase = 0x11A7;
constexpr char32_t kLCount = 19, kVCount = 21, kTCount = 28, kNCount = kVCount * kTCount, kSCount = kLCount * kNCount;

void decompose_one(char32_t c, bool compatibility, std::u32string& out) {
  if (c >= kSBase && c < kSBase + kSCount) {
    const char32_t s = c - kSBase;
    out.push_back(kLBase + s / kNCount);
    out.push_back(kVBase + (s % kNCount) / kTCount);
    if (s % kTCount != 0) out.push_back(kTBase + s % kTCount);
    return;
  }
  const auto full = compatibility ? compatibility_decomposition(c) : canonical_decomposition(c);
  if (full.empty())
    out.push_back(c);
  else
    out.append(full);
}

// The canonical ordering algorithm (chapter 3.11): each run of non-starters sorted, stably, by combining class.
void reorder(std::u32string& text) {
  for (std::size_t i = 1; i < text.size(); ++i) {
    const char32_t c = text[i];
    const auto cc = combining_class(c);
    if (cc == 0) continue;
    std::size_t j = i;
    while (j > 0) {
      const auto before = combining_class(text[j - 1]);
      if (before == 0 || before <= cc) break;
      text[j] = text[j - 1];
      --j;
    }
    text[j] = c;
  }
}

std::u32string decompose(std::u32string_view text, bool compatibility) {
  std::u32string out;
  out.reserve(text.size());
  for (const char32_t c : text) decompose_one(c, compatibility, out);
  reorder(out);
  return out;
}

char32_t compose_pair(char32_t first, char32_t second) {
  if (first >= kLBase && first < kLBase + kLCount && second >= kVBase && second < kVBase + kVCount)
    return kSBase + ((first - kLBase) * kVCount + (second - kVBase)) * kTCount;
  if (first >= kSBase && first < kSBase + kSCount && (first - kSBase) % kTCount == 0 && second > kTBase && second < kTBase + kTCount)
    return first + (second - kTBase);
  return primary_composite(first, second);
}

// The canonical composition algorithm (chapter 3.11), in place, on a decomposed and reordered text.
void compose(std::u32string& text) {
  if (text.empty()) return;
  // A text that opens with a non-starter has no starter to compose with until one comes.
  bool have_starter = combining_class(text[0]) == 0;
  std::size_t starter = 0;
  int last_class = 0;
  std::size_t kept = 1;
  for (std::size_t i = 1; i < text.size(); ++i) {
    const char32_t c = text[i];
    const int cc = combining_class(c);
    // Not blocked: nothing between the starter and c, or what is between has a lower class than c.
    if (have_starter && (last_class < cc || last_class == 0)) {
      const char32_t composite = compose_pair(text[starter], c);
      if (composite != 0) {
        text[starter] = composite;
        continue;
      }
    }
    if (cc == 0) {
      starter = kept;
      have_starter = true;
    }
    last_class = cc;
    text[kept++] = c;
  }
  text.resize(kept);
}

}  // namespace

std::u32string nfd(std::u32string_view text) { return decompose(text, false); }

std::u32string nfkd(std::u32string_view text) { return decompose(text, true); }

std::u32string nfc(std::u32string_view text) {
  auto out = decompose(text, false);
  compose(out);
  return out;
}

std::u32string nfkc(std::u32string_view text) {
  auto out = decompose(text, true);
  compose(out);
  return out;
}

std::u32string nfkc_casefold(std::u32string_view text) {
  std::u32string mapped;
  mapped.reserve(text.size());
  std::u32string_view mapping;
  for (const char32_t c : nfd(text)) {
    if (nfkc_casefold_mapping(c, mapping))
      mapped.append(mapping);
    else
      mapped.push_back(c);
  }
  return nfc(mapped);
}

}  // namespace fintan::unicode
