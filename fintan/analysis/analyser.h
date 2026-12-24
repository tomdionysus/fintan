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
#include <stdexcept>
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

// The longest word, in UTF-16 code units as Lucene counts them, before it is cut into pieces: the default, and the most
// an analyser may be given (Elasticsearch's standard tokenizer's max_token_length and its bound).
inline constexpr std::size_t kDefaultTokenLength = 255;
inline constexpr std::size_t kMaxTokenLength = 1048576;

// The longest term, in bytes of UTF-8, for text and keyword alike: Lucene's bound. A document holding a longer term is
// refused (ImmenseTerm); no term is ever cut short.
inline constexpr std::size_t kMaxTermBytes = 32766;

// The most bytes one UTF-16 code unit of a word may give once folded (U+FDFA's 18 bytes of NFKC_Casefold, written as
// NFKD, from one unit of 3 bytes). A piece of the default length therefore always fits the term bound.
inline constexpr std::size_t kMaxBytesPerUnit = 33;

// A term past kMaxTermBytes: its document cannot be indexed.
struct ImmenseTerm : std::invalid_argument {
  using std::invalid_argument::invalid_argument;
};

// A text field's analyser, chosen by the host. Every word is a UAX #29 word holding a letter or a number, cut into
// pieces of at most max_token_length UTF-16 code units, each ending between code points and each a word at its own
// position; then folded (toNFKC_Casefold) or, unfolded, put in NFC; then stemmed; then, with edge n-grams, its grams
// added.
struct AnalyserOptions {
  bool fold = true;
  Stemming stemming = Stemming::kNone;
  std::optional<EdgeNgrams> edge_ngrams;
  std::size_t max_token_length = kDefaultTokenLength;

  bool operator==(const AnalyserOptions&) const = default;
};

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
// kMaxEdgeNgram; a max_token_length of 0 or past kMaxTokenLength.
void validate(const AnalyserOptions& options);

// The tokens of a text, in order; a word's n-grams follow its whole term, at its position. Any bytes are accepted:
// ill-formed UTF-8 reads as U+FFFD, which is no word. Throws as validate does, and ImmenseTerm for a piece whose term
// passes kMaxTermBytes.
std::vector<Token> analyse(std::string_view text, const AnalyserOptions& options);

// A keyword field's one term: the whole value, folded (toNFKC_Casefold) or exactly as given.
std::string analyse_keyword(std::string_view value, bool fold);

}  // namespace fintan::analysis
