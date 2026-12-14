//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fintan::analysis {

enum class Stemming { kNone, kEnglish };

// Edge n-grams, for fields searched by prefix as they are typed: the leading min to max code points of each term.
struct EdgeNgrams {
  std::size_t min = 1;
  std::size_t max = 1;

  bool operator==(const EdgeNgrams&) const = default;
};

// A text field's analyser, chosen by the host. Every word is a UAX #29 word holding a letter or a number; then folded
// (toNFKC_Casefold) or, unfolded, put in NFC; then stemmed; then, with edge n-grams, its grams added.
struct AnalyserOptions {
  bool fold = true;
  Stemming stemming = Stemming::kNone;
  std::optional<EdgeNgrams> edge_ngrams;

  bool operator==(const AnalyserOptions&) const = default;
};

// The longest term kept, in bytes. A longer word gives no term but keeps its position, so a phrase never matches
// across it.
inline constexpr std::size_t kMaxTermBytes = 255;

// The most code points an edge n-gram may hold.
inline constexpr std::size_t kMaxEdgeNgram = 64;

// A term at a position (the word's number in the text, from 0), from the word at bytes [begin, end) of the text.
struct Token {
  std::string term;
  std::uint32_t position = 0;
  std::size_t begin = 0;
  std::size_t end = 0;
};

// Throws std::invalid_argument for options no analyser can have: edge n-grams with min 0, max below min, or max past
// kMaxEdgeNgram.
void validate(const AnalyserOptions& options);

// The tokens of a text, in order; a word's n-grams follow its whole term, at its position. Any bytes are accepted:
// ill-formed UTF-8 reads as U+FFFD, which is no word. Throws as validate does.
std::vector<Token> analyse(std::string_view text, const AnalyserOptions& options);

// A keyword field's one term: the whole value, folded (toNFKC_Casefold) or exactly as given.
std::string analyse_keyword(std::string_view value, bool fold);

}  // namespace fintan::analysis
