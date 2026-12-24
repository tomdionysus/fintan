//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/analysis/analyser.h"

#include <stdexcept>

#include "fintan/analysis/porter2.h"
#include "fintan/unicode/normalize.h"
#include "fintan/unicode/utf8.h"
#include "fintan/unicode/word_break.h"

namespace fintan::analysis {

void validate(const AnalyserOptions& options) {
  if (options.max_token_length == 0 || options.max_token_length > kMaxTokenLength)
    throw std::invalid_argument("max_token_length must be from 1 to " + std::to_string(kMaxTokenLength) + ", given " +
                                std::to_string(options.max_token_length));
  if (!options.edge_ngrams) return;
  const auto& grams = *options.edge_ngrams;
  if (grams.min == 0) throw std::invalid_argument("edge n-grams: the minimum length must be at least 1");
  if (grams.max < grams.min) throw std::invalid_argument("edge n-grams: the maximum length is below the minimum");
  if (grams.max > kMaxEdgeNgram) throw std::invalid_argument("edge n-grams: the maximum length is past " + std::to_string(kMaxEdgeNgram));
}

std::vector<Token> analyse(std::string_view text, const AnalyserOptions& options) {
  validate(options);
  std::vector<std::size_t> starts;
  const auto decoded = unicode::decode_utf8(text, starts);
  std::vector<Token> tokens;
  std::uint32_t next_position = 0;
  // A piece of [from, to) code points of the text: its term at the next position, then its grams.
  const auto piece = [&](std::size_t from, std::size_t to) {
    const std::u32string_view span(decoded.data() + from, to - from);
    auto term = unicode::encode_utf8(options.fold ? unicode::nfkc_casefold(span) : unicode::nfc(span));
    if (options.stemming == Stemming::kEnglish) term = stem_english(term);
    const auto position = next_position++;
    if (term.empty()) return;
    if (term.size() > kMaxTermBytes)
      throw ImmenseTerm("a term of " + std::to_string(term.size()) + " bytes is past the bound of " + std::to_string(kMaxTermBytes) + " (an immense term)");
    const auto begin = starts[from];
    const auto end = starts[to];
    tokens.push_back({term, position, begin, end});
    if (!options.edge_ngrams) return;
    const auto code_points = unicode::decode_utf8(term);
    for (auto length = options.edge_ngrams->min; length <= options.edge_ngrams->max && length < code_points.size(); ++length)
      tokens.push_back({unicode::encode_utf8(std::u32string_view(code_points).substr(0, length)), position, begin, end});
  };
  for (const auto& word : unicode::words(decoded)) {
    // Cut into pieces of at most max_token_length UTF-16 units, as Lucene counts, each ending between code points; a
    // piece holds at least one code point.
    std::size_t from = word.begin, units = 0;
    for (std::size_t at = word.begin; at < word.end; ++at) {
      const std::size_t width = decoded[at] >= 0x10000 ? 2 : 1;
      if (at > from && units + width > options.max_token_length) {
        piece(from, at);
        from = at;
        units = 0;
      }
      units += width;
    }
    piece(from, word.end);
  }
  return tokens;
}

std::string analyse_keyword(std::string_view value, bool fold) {
  if (!fold) return std::string(value);
  return unicode::encode_utf8(unicode::nfkc_casefold(unicode::decode_utf8(value)));
}

}  // namespace fintan::analysis
