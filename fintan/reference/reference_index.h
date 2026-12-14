//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/query/query.h"
#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"

namespace fintan::reference {

enum class PutOutcome { kAdded, kReplaced, kStale };
enum class RemoveOutcome { kRemoved, kAbsent, kStale };

struct Hit {
  std::string id;
  double score = 0;
};

struct Results {
  std::size_t total = 0;  // every document that matched, not just those in the window
  std::vector<Hit> hits;
};

// BM25 as Lucene computes it (k1 1.2, b 0.75, the (k1 + 1) factor dropped), over exact statistics: N the documents
// holding the field, n those holding the term, a field's length its count of positions. A keyword field has no length
// normalisation.
inline constexpr double kBm25K1 = 1.2;
inline constexpr double kBm25B = 0.75;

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
  // std::invalid_argument for a term or match on a number or time field.
  Results search(const query::Query& query, std::size_t from, std::size_t size) const;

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

  Entry index(const schema::Document& document) const;
  Scores evaluate(const query::Query& query) const;
  Scores score_terms(const schema::Field& field, const std::vector<std::string>& terms) const;

  schema::Schema _schema;
  std::map<std::string, Entry, std::less<>> _entries;
  std::map<std::string, std::uint64_t, std::less<>> _versions;
};

}  // namespace fintan::reference
