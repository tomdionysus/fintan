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
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "fintan/analysis/analyser.h"
#include "fintan/query/query.h"
#include "fintan/query/search.h"
#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"

namespace fintan::reference {

enum class PutOutcome { kAdded, kReplaced, kStale };
enum class RemoveOutcome { kRemoved, kAbsent, kStale };

// The results, as every index gives them (fintan/query/search.h).
using query::AggregationResult;
using query::Bucket;
using query::Hit;
using query::kBm25B;
using query::kBm25K1;
using query::Results;
using query::Stats;

// The index every later format is tested against: everything in memory, plain and exact, no bound on size. Not for
// production; the segments, merges and shards of later steps must answer as it does.
class ReferenceIndex {
 public:
  explicit ReferenceIndex(schema::Schema schema);

  const schema::Schema& schema() const { return _schema; }

  // Adds or replaces the document. Throws as schema::validate does. A version below the one held for the id, a removed
  // one's included, changes nothing and is reported kStale; an equal one replaces (a replay).
  PutOutcome put(const schema::Document& document);

  // Removes the document if `version` is at least the one held, and remembers the version so an older put stays out.
  RemoveOutcome remove(std::string_view id, std::uint64_t version);

  std::size_t size() const;
  std::optional<schema::Document> get(std::string_view id) const;

  // The documents matching, best first (score down, then id up), [from, from + size) of them. Throws
  // std::invalid_argument for a query of the wrong type for its field (a term on a number, a range on text), a
  // malformed regexp, a fuzzy query past kMaxEdits, or a phrase prefix past kMaxExpansions.
  Results search(const query::Query& query, std::size_t from, std::size_t size) const;

  // The request's hits in its order, its window or the page after its cursor. Throws std::invalid_argument as the
  // query does, for a window past query::kMaxResultWindow, a cursor with a from or not one value per sort key, a
  // sort on a text field, or an aggregation of the wrong type for its field, with a bad interval, or past
  // query::kMaxBuckets.
  Results search(const query::Request& request) const;

 private:
  // A field of one document as analysed: each term's positions, and its length (the positions holding a term).
  struct IndexedField {
    std::map<std::string, std::vector<std::uint32_t>, std::less<>> positions;
    std::size_t length = 0;
  };
  struct Entry {
    schema::Document document;
    std::map<std::string, IndexedField, std::less<>> fields;
  };
  using Scores = std::map<std::string, double, std::less<>>;
  // A field's statistics over the documents holding it.
  struct Statistics {
    double documents = 0;
    double average_length = 0;
  };

  Entry index(const schema::Document& document) const;
  Scores evaluate(const query::Query& query) const;
  Scores evaluate_bool(const query::Bool& node) const;
  AggregationResult aggregate(const query::Aggregation& aggregation, const Scores& matched) const;

  // The field a query names, or null if the schema lacks it; throws if its type is not one the query takes.
  const schema::Field* text_or_keyword(std::string_view name, const char* query) const;
  const schema::Field* number_or_time(std::string_view name, const char* query) const;

  Statistics statistics(const schema::Field& field) const;
  double idf(const schema::Field& field, std::string_view term, const Statistics& statistics) const;
  double saturation(const schema::Field& field, double frequency, std::size_t length, const Statistics& statistics) const;
  Scores score_terms(const schema::Field& field, const std::vector<std::string>& terms) const;
  // A phrase: each word's position in the query, and the terms that may stand for it.
  Scores score_phrase(const schema::Field& field, const std::vector<std::uint32_t>& positions, const std::vector<std::vector<std::string>>& terms) const;
  Scores matching_terms(const schema::Field& field, const std::function<bool(std::string_view)>& matches) const;

  schema::Schema _schema;
  std::map<std::string, Entry, std::less<>> _entries;
  std::map<std::string, std::uint64_t, std::less<>> _versions;
};

}  // namespace fintan::reference
