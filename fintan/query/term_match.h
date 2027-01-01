//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/query/trigram.h"

// Matching one term against a pattern, on code points: what prefix, wildcard, regexp and fuzzy queries ask of each term
// in a dictionary. Every matcher runs in time bounded by the pattern's and the term's lengths, whatever the pattern.

namespace fintan::query {

// The longest wildcard or regexp pattern, in bytes (Elasticsearch's index.max_regex_length).
inline constexpr std::size_t kMaxPatternBytes = 1000;

// The most states a regexp may compile to (Lucene's default for determinized states), and the largest count a
// repetition may give.
inline constexpr std::size_t kMaxRegexpStates = 10000;
inline constexpr std::size_t kMaxRepetition = 1000;

// The most edits a fuzzy query may allow (Lucene's bound).
inline constexpr unsigned kMaxEdits = 2;

// Lucene's wildcard: `*` any run of code points, the empty one included, `?` exactly one, and `\` takes the next code
// point literally. The whole term must match; case_insensitive folds ASCII letters, as Lucene 9 does. Throws
// std::invalid_argument past kMaxPatternBytes.
bool wildcard_matches(std::string_view pattern, std::string_view term, bool case_insensitive = false);

// The same pattern read once, for matching many terms. A pattern of ASCII bytes and stars alone, which is what a search
// for a run of text is, is matched on the term's bytes: its ends compared and the runs between found in order, with no
// decoding. That is exact because the decoder never takes an ASCII byte into an ill-formed sequence. Any other pattern
// is matched on code points.
class WildcardPattern {
 public:
  // Throws std::invalid_argument past kMaxPatternBytes.
  explicit WildcardPattern(std::string_view pattern, bool case_insensitive = false);

  bool matches(std::string_view term) const;

 private:
  struct Unit {
    char32_t code_point;
    bool literal;
  };

  bool plain_matches(std::string_view term) const;

  bool _fold;
  bool _plain = true;
  std::vector<std::string> _runs;  // plain: the literal runs the stars part, folded when folding; one run is no star
  std::vector<Unit> _units;        // otherwise: the pattern as code points, each literal or wild, folded when folding
};

// A regular expression in a subset of Lucene's syntax, matched against the whole term: literals; `.`; classes `[...]`
// with ranges and a leading `^` to negate; groups; `|`; `*`, `+`, `?`, `{n}`, `{n,}` and `{n,m}`; `\` takes the next
// code point literally. Lucene's optional operators (`~ & @ < > #`) and quoted strings are refused rather than read as
// literals, so no pattern means something else here than there.
class CompiledRegexp {
 public:
  // Throws std::invalid_argument for a malformed or unsupported pattern, one past kMaxPatternBytes, a repetition past
  // kMaxRepetition, or one compiling past kMaxRegexpStates.
  // case_insensitive folds ASCII letters, as Lucene 9 does: every single character, in a class or out, takes
  // its other case, before any negation; a range does not (Lucene 9's ASCII_CASE_INSENSITIVE).
  explicit CompiledRegexp(std::string_view pattern, bool case_insensitive = false);

  bool matches(std::string_view term) const;

  // The trigrams every value this matches holds (see trigram.h).
  const TrigramQuery& plan() const { return _plan; }

 private:
  // A state consumes one code point in its ranges (or outside them, negated) and goes to `next`, or, with no ranges and
  // not negated, moves without consuming to each of `targets`.
  struct State {
    std::vector<std::pair<char32_t, char32_t>> ranges;
    bool negated = false;
    bool consumes = false;
    int next = -1;
    std::vector<int> targets;
  };

  std::vector<State> _states;
  int _start = -1;
  int _accept = -1;
  TrigramQuery _plan;

  friend class RegexpCompiler;
};

// Whether a and b are within max_edits of each other: insertions, deletions and substitutions of code points, and, with
// transpositions, a swap of two adjacent code points as one edit (the optimal string alignment distance, as Lucene's
// automata count). Throws std::invalid_argument past kMaxEdits.
bool within_edits(std::string_view a, std::string_view b, unsigned max_edits, bool transpositions = true);

}  // namespace fintan::query
