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
#include <variant>
#include <vector>

// A query as a plain value, the nodes of Elasticsearch's query DSL that Fintan answers. A query naming a field the
// schema lacks matches nothing; one asking a field of the wrong type (a term on a number, a range on text) is refused
// with std::invalid_argument when searched.

namespace fintan::query {

// One term of a text or keyword field, not analysed; a keyword field that folds folds it, as the value was. Scored by
// BM25.
struct Term {
  std::string field;
  std::string value;
  bool case_insensitive = false;  // ASCII letters match either case, as Elasticsearch 8's
};

// Text analysed by the field's own analyser (a keyword field's: the whole text, one term); a document matches with any
// of the terms, scored by the sum of their scores.
struct Match {
  std::string field;
  std::string text;
};

// Text analysed as a match is, whose words must stand in the field in the same order with no gap (slop 0); a word's
// edge n-grams play no part. Scored by BM25 with the phrase's frequency and the sum of its terms' idf, as Lucene.
struct Phrase {
  std::string field;
  std::string text;
};

// The most terms a phrase prefix's last word may stand for.
inline constexpr std::size_t kMaxExpansions = 1024;

// A phrase whose last word is a prefix, Elasticsearch's match_phrase_prefix. The words before the last stand as a
// phrase's do; the last stands for any of the first max_expansions terms of the field, in byte order, that begin with
// its term, taken from every segment searched. On a keyword field the whole value, folded as the field folds, is the
// one word. Scored as a phrase is, its idf the sum over the words before the last and every term the last stands for.
// Throws std::invalid_argument for max_expansions past kMaxExpansions.
struct PhrasePrefix {
  std::string field;
  std::string text;
  std::size_t max_expansions = 50;
};

// The multi-term queries match the terms of a text or keyword field, not analysed but folded for a keyword field that
// folds (a regexp is never folded, since folding would change its escapes). Each scores 1, as Elasticsearch's
// constant_score rewrite.
struct Prefix {
  std::string field;
  std::string value;
  bool case_insensitive = false;  // ASCII letters match either case, as Elasticsearch 8's
};

struct Wildcard {
  std::string field;
  std::string pattern;            // as fintan::query::wildcard_matches reads it
  bool case_insensitive = false;  // ASCII letters match either case, as Elasticsearch 8's
};

struct Regexp {
  std::string field;
  std::string pattern;            // as fintan::query::CompiledRegexp reads it
  bool case_insensitive = false;  // ASCII letters match either case, as Elasticsearch 8's
};

// Terms within `edits` (0 to 2) of the value, their first prefix_length code points equal.
struct Fuzzy {
  std::string field;
  std::string value;
  unsigned edits = 2;
  std::size_t prefix_length = 0;
  bool transpositions = true;
};

// A number as a field holds it: a double, or exactly as a long or an unsigned long (a time as its milliseconds).
using Number = std::variant<double, std::int64_t, std::uint64_t>;

// The order of two numbers by their values, exact across the alternatives (never by casting one to another): -1, 0
// or 1. No number is NaN.
int compare(const Number& a, const Number& b);

struct Bound {
  Number value = 0.0;
  bool inclusive = true;
};

// A number or time field (time in milliseconds since the Unix epoch) with any value between the bounds; a bound left
// out is open. Scores 1.
struct Range {
  std::string field;
  std::optional<Bound> lower;
  std::optional<Bound> upper;
};

// Documents giving the field any value. Scores 1.
//
// On a wildcard field, Term, Prefix, Wildcard and Regexp match the whole value (any of a document's values), as
// Elasticsearch's wildcard field does: its trigrams narrow the documents, then each value is checked. Each scores 1.
struct Exists {
  std::string field;
};

// Every document. Scores 1, as Lucene's MatchAllDocsQuery (Elasticsearch's match_all); a Bool requiring nothing also
// matches every document, scoring 0.
struct MatchAll {};

// Documents with any of these ids. Scores 1.
struct Ids {
  std::vector<std::string> values;
};

struct Query;

// Every must and filter clause matches, at least minimum_should_match of the should clauses, and no must_not clause.
// minimum_should_match is by default 1 when there are should clauses and no must or filter clause, else 0; at 0 the
// should clauses only add to the score. The score is the sum of the matching must and should clauses' scores; filter
// clauses do not score. A bool requiring nothing matches every document it does not exclude, scoring 0.
struct Bool {
  std::vector<Query> must;
  std::vector<Query> filter;
  std::vector<Query> should;
  std::vector<Query> must_not;
  std::optional<std::size_t> minimum_should_match;
};

struct Query {
  std::variant<Term, Match, Phrase, PhrasePrefix, Prefix, Wildcard, Regexp, Fuzzy, Range, Exists, MatchAll, Ids, Bool> node;
};

}  // namespace fintan::query
