//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "server/plain_highlighter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <set>
#include <string_view>
#include <utility>

#include "fintan/analysis/analyser.h"

namespace fintan::server {

namespace {

// One word of a value: its terms (the whole one first, then its edge n-grams), where it stands, and what is marked.
struct Word {
  std::uint32_t position = 0;
  std::size_t begin = 0;
  std::size_t end = 0;
  std::vector<std::string> terms;
  bool in_phrase = false;
  std::uint32_t phrase_end = 0;  // the last position of the longest marked phrase this word begins; else its own
};

struct Fragment {
  std::string text;
  std::set<std::string, std::less<>> marked;  // the different terms marked in it
};

std::vector<Word> words_of(const std::string& value, const schema::Field& field) {
  std::vector<Word> out;
  if (field.type == schema::FieldType::kKeyword) {
    if (!value.empty()) out.push_back(Word{.position = 0, .begin = 0, .end = value.size(), .terms = {analysis::analyse_keyword(value, field.fold_keyword)}});
    return out;
  }
  for (auto& token : analysis::analyse(value, field.analyser)) {
    if (out.empty() || out.back().position != token.position)
      out.push_back(Word{.position = token.position, .begin = token.begin, .end = token.end, .terms = {}, .phrase_end = token.position});
    out.back().terms.push_back(std::move(token.term));
  }
  return out;
}

// The word at a position, at or after `from`; the words are in the order of their positions.
std::size_t word_at(const std::vector<Word>& words, std::size_t from, std::uint32_t position) {
  while (from < words.size() && words[from].position < position) ++from;
  return from < words.size() && words[from].position == position ? from : words.size();
}

void mark_phrases(std::vector<Word>& words, const std::vector<MarkedPhrase>& phrases) {
  for (const auto& phrase : phrases) {
    for (std::size_t start = 0; start < words.size(); ++start) {
      std::vector<std::size_t> found;
      auto at = start;
      for (std::size_t n = 0; n < phrase.words.size(); ++n) {
        at = word_at(words, at, words[start].position + phrase.positions[n]);
        if (at == words.size()) break;
        const auto& term = words[at].terms.front();
        const auto open = phrase.prefix && n + 1 == phrase.words.size();
        if (open ? !term.starts_with(phrase.words[n]) : term != phrase.words[n]) break;
        found.push_back(at);
      }
      if (found.size() != phrase.words.size()) continue;
      for (const auto word : found) words[word].in_phrase = true;
      words[start].phrase_end = std::max(words[start].phrase_end, words[found.back()].position);
    }
  }
}

bool marks(const HighlightMarks& marks, const std::string& term) {
  return marks.terms.contains(term) || std::any_of(marks.patterns.begin(), marks.patterns.end(), [&](const auto& pattern) { return pattern(term); });
}

// The text as Lucene's SimpleHTMLEncoder escapes it, or as it is.
std::string encoded(std::string_view text, bool html) {
  if (!html) return std::string(text);
  std::string out;
  for (const char c : text) {
    switch (c) {
      case '"':
        out += "&quot;";
        break;
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '\'':
        out += "&#x27;";
        break;
      case '/':
        out += "&#x2F;";
        break;
      default:
        out += c;
    }
  }
  return out;
}

// A value's fragments, in its order, the text between them lost to none.
std::vector<Fragment> cut(const std::string& value, const HighlightField& field) {
  const auto& options = field.options;
  auto words = words_of(value, field.field);
  mark_phrases(words, field.marks.phrases);

  const auto whole = options.number_of_fragments == 0;
  const auto span = options.fragmenter == Fragmenter::kSpan;
  const auto length = utf16_length(value);
  std::vector<Fragment> out(1);
  std::size_t written = 0;  // the bytes of the value given to a fragment
  std::size_t units = 0;    // the UTF-16 units before `written`
  std::uint32_t held = 0;   // the last position no cut may fall at or before, of a phrase begun
  auto holding = false;
  for (std::size_t n = 0; n < words.size(); ++n) {
    const auto& word = words[n];
    const auto text = std::string_view(value);
    const auto end = units + utf16_length(text.substr(written, word.end - written));
    if (holding && word.position > held) holding = false;
    if (n > 0 && !whole && !(span && holding) && end >= options.fragment_size * out.size() && (!span || length - end >= options.fragment_size / 2))
      out.emplace_back();
    if (word.phrase_end > word.position) {
      held = holding ? std::max(held, word.phrase_end) : word.phrase_end;
      holding = true;
    }
    auto& fragment = out.back();
    auto marked = word.in_phrase;
    if (word.in_phrase) fragment.marked.insert(word.terms.front());
    for (const auto& term : word.terms) {
      if (!marks(field.marks, term)) continue;
      marked = true;
      fragment.marked.insert(term);
    }
    fragment.text += encoded(text.substr(written, word.begin - written), options.html);
    const auto shown = encoded(text.substr(word.begin, word.end - word.begin), options.html);
    fragment.text += marked ? options.pre_tag + shown + options.post_tag : shown;
    written = word.end;
    units = end;
  }
  out.back().text += encoded(std::string_view(value).substr(written), options.html);
  return out;
}

// The first value up to the last word ending within no_match_size, unescaped, as Elasticsearch gives it.
std::string unmatched(const std::string& value, const HighlightField& field) {
  std::size_t end = 0;
  for (const auto& word : words_of(value, field.field)) {
    if (utf16_length(std::string_view(value).substr(0, word.end)) > field.options.no_match_size) break;
    end = word.end;
  }
  return value.substr(0, end);
}

}  // namespace

std::vector<std::string> PlainHighlighter::fragments(const std::vector<std::string>& values, const HighlightField& field) const {
  const auto& options = field.options;
  const auto better = [](const Fragment& a, const Fragment& b) { return a.marked.size() > b.marked.size(); };
  std::vector<Fragment> kept;
  for (const auto& value : values) {
    auto found = cut(value, field);
    std::erase_if(found, [](const Fragment& fragment) { return fragment.marked.empty(); });
    std::stable_sort(found.begin(), found.end(), better);
    std::move(found.begin(), found.end(), std::back_inserter(kept));
  }
  if (options.by_score) std::stable_sort(kept.begin(), kept.end(), better);
  if (options.number_of_fragments != 0 && kept.size() > options.number_of_fragments) kept.resize(options.number_of_fragments);

  std::vector<std::string> out;
  for (auto& fragment : kept) out.push_back(std::move(fragment.text));
  if (out.empty() && options.no_match_size > 0 && !values.empty())
    if (auto text = unmatched(values.front(), field); !text.empty()) out.push_back(std::move(text));
  return out;
}

}  // namespace fintan::server
