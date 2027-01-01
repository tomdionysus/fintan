//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Trigrams for a wildcard field, after Russ Cox's account of Google Code Search. A trigram is three consecutive bytes,
// ASCII-folded, packed as (b0 << 16) | (b1 << 8) | b2: bytes, so a value that is not UTF-8 needs no special case, and a
// fold of one byte to one byte, so every trigram of a substring is a trigram of the value. A query's plan is a trigram
// query every value the query matches satisfies; it may admit values that do not match (the check then turns them away)
// but never leaves out one that does. Plans are made on folded trigrams whatever the case flag.

namespace fintan::query {

struct TrigramQuery {
  enum class Op : std::uint8_t { all, all_of, any_of };
  Op op = Op::all;                      // all: every value
  std::vector<std::uint32_t> trigrams;  // all_of and any_of: ascending, each once
  std::vector<TrigramQuery> subs;       // combined with the trigrams by op
  bool operator==(const TrigramQuery&) const = default;
};

std::uint32_t trigram(char a, char b, char c);

// The distinct trigrams of a value, ascending.
std::vector<std::uint32_t> trigrams(std::string_view value);

// Whether a value holding these trigrams (ascending, as trigrams() gives them) satisfies the plan.
bool accepts(const TrigramQuery& plan, const std::vector<std::uint32_t>& trigrams);

// all, a trigram as its bytes ("abc", \xHH for what does not print), and(...), or(...).
std::string describe(const TrigramQuery& plan);

// The replacement character, U+FFFD: what the matcher reads for bytes that are not UTF-8, so never planned as itself.
inline constexpr char32_t kReplacement = 0xFFFD;

// The algebra plans are built with: a value's bytes ASCII-folded; the plan that a value contains these bytes (all when
// they are under three); and the plans both and either hold, simplified.
std::string fold_ascii(std::string_view bytes);
TrigramQuery contains(std::string_view bytes);
TrigramQuery both(TrigramQuery a, TrigramQuery b);
TrigramQuery either(TrigramQuery a, TrigramQuery b);

// The plans of a term query (the whole value), a prefix query and a wildcard pattern (Lucene's: `*`, `?`, `\`). A
// regexp's is CompiledRegexp::plan().
TrigramQuery plan_term(std::string_view value);
TrigramQuery plan_prefix(std::string_view prefix);
TrigramQuery plan_wildcard(std::string_view pattern);

// Whether plan_wildcard's candidates for this pattern are exactly its matches, so that no value need be read: the
// pattern is stars alone, or stars around one run of exactly three ASCII bytes with no `?`. A trigram is folded, so a
// run holding a letter is proven only when the match takes either case.
bool proven_by_trigrams(std::string_view pattern, bool case_insensitive);

}  // namespace fintan::query
