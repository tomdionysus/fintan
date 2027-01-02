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

#include "fintan/query/query.h"

// A search as a plain value: a query, the order of its hits, and the window or cursor taken from them.

namespace fintan::query {

// The furthest a window may reach, from + size (Elasticsearch's index.max_result_window); a cursor has no from, and
// its size is bounded the same.
inline constexpr std::size_t kMaxResultWindow = 10000;

// One key of the order. With no field, the score. A number or time field sorts by value (time in milliseconds), a
// keyword field by its term, as indexed (folded if the field folds); a text field cannot be sorted. A document with
// several values sorts by its least ascending and its greatest descending, and one with none sorts last, or first if
// asked, whichever the direction (Elasticsearch's defaults).
struct SortKey {
  std::string field;
  bool ascending = true;
  bool missing_first = false;
};

// A hit's value for one key: none (the field missing), a number or a term. A whole field's number is exact: an
// std::int64_t for a long or a time (its milliseconds), an std::uint64_t for an unsigned long.
using SortValue = std::variant<std::monostate, double, std::string, std::int64_t, std::uint64_t>;

// The order of two sort values of one key: numbers by compare(Number, Number), terms by their bytes; none first, then
// the numbers, then the terms. -1, 0 or 1.
int compare(const SortValue& a, const SortValue& b);

// Where the last page ended: the last hit's sort values and id. The next page holds the hits after it in the order.
struct Cursor {
  std::vector<SortValue> values;
  std::string id;
};

// The most buckets one aggregation may give (Elasticsearch's search.max_buckets).
inline constexpr std::size_t kMaxBuckets = 65536;

// Aggregations run over every document the query matches, not only the window. A document counts once in a bucket
// however many of its values fall there; stats take every value.

// The `size` values held by the most documents, most first, then by value; a keyword's value is its indexed term.
struct TermsAggregation {
  std::string field;
  std::size_t size = 10;
};

// Buckets of `interval` (positive): a value v falls in the one keyed floor(v / interval) * interval. Buckets are
// given in key order from the least to the greatest held, empty ones between included, as Elasticsearch's
// min_doc_count 0.
struct HistogramAggregation {
  std::string field;
  double interval = 1;
};

// A histogram of a time field at a fixed interval in milliseconds.
struct DateHistogramAggregation {
  std::string field;
  std::int64_t interval_milliseconds = 86400000;
};

// Count, least, greatest, sum and mean of every value the matching documents give, summed in id order and each
// document's values ascending (Lucene's doc values order), so every index gives the same sum to the bit.
struct StatsAggregation {
  std::string field;
};

struct Aggregation {
  std::string name;
  std::variant<TermsAggregation, HistogramAggregation, DateHistogramAggregation, StatsAggregation> kind;
};

// With no sort keys, best score first. Every order ends with the id, ascending, so it is total and a cursor is exact.
// A request with a cursor takes no from.
struct Request {
  Query query;
  std::vector<SortKey> sort;
  std::size_t from = 0;
  std::size_t size = 10;
  std::optional<Cursor> search_after;
  std::vector<Aggregation> aggregations;
  // Fields whose values each hit carries, from the index's columns (Elasticsearch's docvalue_fields): a keyword, number
  // or time field. Read for the window's hits (from + size), never for every match.
  std::vector<std::string> fields = {};
};

// Throws std::invalid_argument for a request holding a NaN, which no number is: a range's bound anywhere in its query, or
// a value of its cursor. Every search checks its request so before anything else, and a gathering its query.
void check_numbers(const Request& request);
void check_numbers(const Query& query);

struct Hit {
  std::string id;
  double score = 0;
  std::vector<SortValue> sort;  // the hit's value for each sort key, for a cursor
  // For each of the request's fields, in its order, the document's values: a keyword's distinct terms ascending, a
  // number's or time's values ascending (time in milliseconds); empty when it has none.
  std::vector<std::vector<SortValue>> fields = {};
};

// A bucket's key is a number (a histogram's lower bound, a number or time term) or a keyword's term.
struct Bucket {
  SortValue key;
  std::size_t count = 0;
};

// An exact sum of whole numbers, a 128-bit two's complement integer in two words: the same whatever the order of
// its terms, so a whole field's sum does not rest on how its documents fall into segments, shards or nodes.
struct WholeSum {
  std::uint64_t low = 0;
  std::int64_t high = 0;

  void add(const Number& whole);  // a long or an unsigned long; a double is refused with std::invalid_argument
  void add(const WholeSum& more);
  double value() const;  // the nearest double

  bool operator==(const WholeSum&) const = default;
};

// With count 0, the rest are 0. A whole field's sum is its exact sum, rounded once.
struct Stats {
  std::size_t count = 0;
  double min = 0;
  double max = 0;
  double sum = 0;
  double avg = 0;
};

struct AggregationResult {
  std::string name;
  std::variant<std::vector<Bucket>, Stats> value;
};

struct Results {
  std::size_t total = 0;  // every document that matched, not just those in the window
  std::vector<Hit> hits;
  std::vector<AggregationResult> aggregations;  // in the request's order
};

// BM25 as Lucene computes it (k1 1.2, b 0.75, the (k1 + 1) factor dropped), over exact statistics: N the documents
// holding the field, n those holding the term, a field's length its count of positions. A keyword field has no length
// normalisation.
inline constexpr double kBm25K1 = 1.2;
inline constexpr double kBm25B = 0.75;

}  // namespace fintan::query
