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
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dannan/json/json.h"
#include "fintan/query/query.h"
#include "fintan/query/search.h"
#include "server/document_store.h"
#include "server/highlight.h"
#include "server/mapping.h"

// A search body in Elasticsearch's words (design 9, step 10), read under the index's mapping into the library's
// request, with what the answer's shape needs beside it. Pure: nothing is searched or fetched here.
//
// The Query DSL taken: match_all, match_none, bool, term, terms, match, match_phrase, match_phrase_prefix, multi_match
// (best_fields over fields without boosts, or phrase), prefix, wildcard, regexp, fuzzy, range, exists, ids,
// constant_score, and query_string and simple_query_string, read as Lucene's classic and simple parsers read them
// (several fields as any of them, summed as multi_match; a syntax error is query_shard_exception). A field's
// type, from the mapping, decides the library's query: on a number or date field, term and match are an equality
// range and a date's value is read as strict_date_optional_time or milliseconds, a partial date rounded up as
// Elasticsearch rounds it where it is an inclusive upper bound or an exclusive lower one (an equality is both); on a
// boolean field a term is "true" or "false". A field the mapping lacks passes as written, and the library matches nothing on it.
//
// Scores, where they differ from Elasticsearch's: constant_score scores 0, not 1; terms is a filter and
// scores 0; multi_match sums its fields' scores rather than taking the best.
//
// Refused with EsError, so that nothing given is silently ignored: parsing_exception for a body or query not shaped as
// Elasticsearch's (an unknown query or key, two queries in one object); illegal_argument_exception for what fintand
// cannot answer exactly yet: a boost other than 1, match's operator and, minimum_should_match as a percentage, date
// math (now), a range's format or time_zone, a query string's slop, field patterns, analyzer and ranges over text or
// keyword fields, sorting by _doc, sub-aggregations, calendar intervals past a day, and anything past the library's
// bounds (the result window, kMaxBuckets).
//
// "highlight" is read into the fields to highlight, each with its own options over the body's: pre_tags and post_tags
// (the first of each), fragment_size, number_of_fragments, no_match_size, order, encoder, fragmenter, type and
// require_field_match. A field named with * stands for the text and keyword fields it matches; a field the mapping
// lacks gives nothing. The default type is the one the root chose, not Elasticsearch's unified. Refused:
// highlight_query, matched_fields, tags_schema, phrase_limit, fragment_offset, force_source, max_analyzed_offset and
// the boundary options.

namespace fintan::server {

// How an aggregation's answer is shaped: the library's four kinds, and stats' single values.
enum class AggregationKind { kTerms, kHistogram, kDateHistogram, kStats, kMin, kMax, kSum, kAvg, kValueCount };

struct AggregationShape {
  AggregationKind kind = AggregationKind::kTerms;
  std::string field_type;  // the field's Elasticsearch type: a date's or a boolean's keys are also given as strings
  std::size_t size = 0;    // a terms aggregation's buckets as asked; the library is asked for every bucket
};

// The body's _source: none (false), or the fields included (all when empty) less those excluded, each a dotted path
// with * matching any run of characters.
struct SourceFilter {
  bool enabled = true;
  std::vector<std::string> includes;
  std::vector<std::string> excludes;
};

// A _source as a search's body or a get gives it: true or false, a pattern or a list of them, or an object of includes and
// excludes. Throws EsError as below.
SourceFilter parse_source(const dannan::json::value& value);

struct Search {
  query::Request request;
  std::vector<std::string> sort_types;   // each sort key's field's Elasticsearch type; empty for the score or an unmapped field
  std::vector<AggregationShape> shapes;  // one for each of request.aggregations, in its order
  std::vector<std::string> field_types;  // each of request.fields' Elasticsearch type; empty for an unmapped field
  SourceFilter source;
  std::vector<HighlightField> highlights;  // the fields each hit highlights
  bool sorted = false;                     // a sort was given: each hit gives its sort values, then its id, for search_after
  bool version = false;                    // each hit gives its _version
  bool seq_no_primary_term = false;        // each hit gives its _seq_no and _primary_term
};

// One query of the Query DSL. Throws EsError as above.
query::Query parse_query(const dannan::json::value& query, const Mapping& mapping);

// A search body; a null body is every document, best first, ten at a time. search_after takes the values a hit's
// "sort" gives: its value for each sort key, then its id. With `member`, this index's name, the search is over a list or
// pattern of indexes: a hit's "sort" then ends with its index and its id, and search_after is made this index's own
// cursor, as the order across indexes is the sort, the index's name, then the id. Throws EsError as above.
Search parse_search(const dannan::json::value& body, const Mapping& mapping, std::optional<std::string_view> member = std::nullopt);

// One index's part in a search: the body read under its mapping, and what it found.
struct SearchedIndex {
  std::string index;
  Search search;
  query::Results results;
};

struct FoundHit {
  std::size_t part = 0;  // which of the searched indexes holds it
  query::Hit hit;
};

// What a search found over all its indexes (server/merge.h makes one).
struct Found {
  std::size_t total = 0;
  std::vector<FoundHit> hits;                          // the window asked for
  std::vector<query::AggregationResult> aggregations;  // in the request's order
  std::vector<AggregationShape> shapes;                // one for each
};

// The stored documents of a page of hits, each (index, id) in the order asked, at once: one call for the page, not one a
// hit. A document is none when it has gone since the search, and its hit is then left out. A search that asks nothing of
// the store (no source, no highlight, no version, no sequence number) fetches nothing: its hits are what the index holds,
// as a near-real-time search gives them.
using Fetch = std::function<std::vector<std::optional<Stored>>(const std::vector<std::pair<std::string, std::string>>& hits)>;

struct ReplyOptions {
  std::size_t shards = 1;             // every index's shards
  dannan::json::array failures = {};  // one for each shard that did not answer, as "_shards" gives it
  bool index_in_sort = false;         // a hit's "sort" ends with its index and id, not its id alone: parse_search's `member`
  bool typed_keys = false;            // each aggregation named "{type}#{name}", as the Java client asks
  bool total_as_int = false;          // hits.total a bare number (rest_total_hits_as_int)
  // Called for each hit given, with its index and the bytes of its source, as stored, and of its highlight: may throw,
  // and the reply is not made. None holds nothing.
  std::function<void(const std::string& index, std::uint64_t bytes)> hold = {};
  // The search's time so far in whole milliseconds, asked once its hits are fetched, so that "took" holds the fetch as
  // Elasticsearch's does; none gives 0.
  std::function<std::int64_t()> took = {};
};

// "_shards": how many shards there are, how many answered, and the failures, when there are any.
dannan::json::object search_shards(std::size_t shards, const dannan::json::array& failures);

// The search's answer in Elasticsearch's shape, took as `options` gives it. Hits are given with
// their _source filtered (none when disabled), their sort values then their id when sorted (their score null unless
// the score is a sort key), and _version, _seq_no and _primary_term when asked. A terms aggregation's buckets are
// cut to the size asked, sum_other_doc_count counting the documents in the rest; a date's keys and values are also
// given as strings (format_date), and a boolean's keys as 1 or 0 with "true" or "false". A hit's "highlight" gives each
// field its engine found fragments for, from the whole source, whatever _source leaves out. Throws EsError
// (illegal_argument_exception) for a highlighter type not among `highlighters`, hits or none, and for a value past
// kMaxAnalyzedOffset. `parts` is never empty: a search that finds no index is given one with no name and no results.
dannan::json::object search_reply(const std::vector<SearchedIndex>& parts, const Found& found, const Fetch& fetch, const Highlighters& highlighters,
                                  const ReplyOptions& options);

// The source less what the filter leaves out: a field is kept when an include pattern matches its dotted path or an
// enclosing object's, and no exclude pattern matches it; an object partly included keeps what its fields keep.
dannan::json::object filter_source(const dannan::json::object& source, const SourceFilter& filter);

// Milliseconds since the Unix epoch as Elasticsearch writes a date: yyyy-MM-ddTHH:mm:ss.SSSZ, in UTC, the year with a
// plus sign past 9999 and a minus sign before 0000 (strict_date_optional_time), over a long's whole range.
std::string format_date(std::int64_t milliseconds);

// An aggregation's value on a date field (an avg, a sum: a double) as a date, made milliseconds as Elasticsearch's
// DocValueFormat.DateTime makes it, by Java's cast: toward zero, the long's bounds past them, NaN as 0.
std::string format_date_value(double milliseconds);

}  // namespace fintan::server
