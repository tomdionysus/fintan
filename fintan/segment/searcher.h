//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "fintan/query/search.h"
#include "fintan/segment/segment.h"

namespace fintan::segment {

// What a search did beyond reading postings, counted so that a test can hold its cost without a clock.
struct Work {
  std::size_t documents_checked = 0;  // wildcard candidates whose stored values were read to confirm them
  std::size_t fields_read = 0;        // hits whose asked fields were read: the window given, never every match
};

// The request over one segment, its deleted documents left out: the reference index's answer for the same documents
// (fintan/reference/reference_index.h), with its bounds and its errors. BM25 takes its statistics from the segment,
// deleted documents included, as Lucene does. `deleted` is empty (none deleted) or holds one flag per document number;
// any other size throws std::invalid_argument.
query::Results search(const Segment& segment, const std::vector<bool>& deleted, const query::Request& request, Work* work = nullptr);

// One segment of a shard as a search over many takes it, with its deleted flags as above.
struct Part {
  const Segment& segment;
  const std::vector<bool>& deleted;
};

// The request over a shard's segments: the reference index's answer for their live documents together, as above.
// BM25 takes its statistics from every part, summed, deleted documents included. A live document is in at most one part
// (the caller's to keep: a document put again is deleted from the segment that held it).
query::Results search(const std::vector<Part>& parts, const query::Request& request, Work* work = nullptr);

// The same search in steps, for an index whose shards are searched apart, on several nodes (design 9.4): gather each
// group of shards' statistics, add them, take each group's share of the answer by the sums, and merge the shares. The
// answer is the one search over every part together, score for score; only a stats aggregation's sum on a number
// field, added group by group, may differ in its last bits (a whole field's is exact). The search above is these steps
// over one group.

// What BM25 and the phrase prefixes take for one query, from some of an index's parts.
struct Statistics {
  struct Field {
    FieldStatistics totals;
    // Each term's document frequency, deleted documents included: the query's own terms, held or not, and every term
    // held that begins with one of the prefixes, up to the last of its terms below.
    std::map<std::string, std::uint64_t, std::less<>> frequencies;
    // Per prefix, the first terms beginning with it that a live document holds, as many as the query may expand it to.
    // Sums hold more: the first of them are the index's.
    std::map<std::string, std::set<std::string, std::less<>>, std::less<>> prefixes;

    bool operator==(const Field&) const = default;
  };
  std::map<std::pair<std::string, schema::FieldType>, Field> fields;  // those the query scores by

  // Adds other parts' statistics for the same query.
  void add(const Statistics& other);

  bool operator==(const Statistics&) const = default;
};

// The parts' statistics for the query. Refuses no query: the search by them does. Throws std::invalid_argument for a
// deleted set of another size.
Statistics gather(const std::vector<Part>& parts, const query::Query& query);

// An aggregation's counts before they are cut to size and made its result: the one its kind uses.
struct AggregationCounts {
  std::map<query::SortValue, std::size_t> terms;
  std::map<double, std::size_t> histogram;  // by floor(value / interval)
  query::Stats stats;                       // without its mean; a whole field's sum is whole_sum
  query::WholeSum whole_sum;
};

// Some parts' share of an answer.
struct Share {
  std::size_t total = 0;
  std::vector<query::Hit> hits;           // the first from + size past the cursor, in order
  std::vector<AggregationCounts> counts;  // in the request's order
};

// The parts' share of the request's answer, scored by the statistics given: theirs and the index's other parts',
// summed. Throws as search does, and std::invalid_argument for statistics that lack what the query takes from these parts.
Share share(const std::vector<Part>& parts, const Statistics& statistics, const query::Request& request, Work* work = nullptr);

// The answer from the shares of every part, each part in one of them. Throws as search does, and std::invalid_argument
// for a share that does not fit the request.
query::Results merge(std::vector<Share> shares, const query::Request& request);

}  // namespace fintan::segment
