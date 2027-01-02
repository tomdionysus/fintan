//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fintan/analysis/analyser.h"

namespace fintan::schema {

enum class FieldType {
  kText,          // analysed into terms, with positions for phrases
  kKeyword,       // one term, the whole value, exact or case-folded
  kNumber,        // a double, ordered, for ranges, sorting and aggregations
  kTime,          // milliseconds since the Unix epoch, ordered likewise
  kWildcard,      // the whole value, any length, found by its trigrams then checked: always stored
  kLong,          // a signed 64-bit whole number, exact, ordered as kNumber is
  kUnsignedLong,  // an unsigned 64-bit whole number, exact, ordered likewise
};

struct Field {
  std::string name;
  FieldType type = FieldType::kText;
  bool stored = false;                 // kept whole, for display
  analysis::AnalyserOptions analyser;  // a text field's; any other field leaves it as it is
  bool fold_keyword = false;           // a keyword field's: case-folded, or exact as given

  bool operator==(const Field&) const = default;
};

// A field name: 1 to kMaxFieldName bytes of well-formed UTF-8, not starting with '_' (Elasticsearch's metadata).
inline constexpr std::size_t kMaxFieldName = 255;

// The most fields an index has (Elasticsearch's default bound).
inline constexpr std::size_t kMaxFields = 1000;

// An index's fields, at a version. Adding a field makes the next version, with no rebuild: segments written before
// simply lack it. A field is never changed or removed; that is a new index.
class Schema {
 public:
  // Version 1, with these fields. Throws std::invalid_argument for a field no schema can hold, a repeated name, or past
  // kMaxFields.
  explicit Schema(std::vector<Field> fields);

  // These fields at that version, as a schema's bytes give them back (fintan/schema/codec.h). Throws as the constructor
  // above does, and for version 0.
  Schema(std::vector<Field> fields, std::uint32_t version);

  std::uint32_t version() const { return _version; }
  const std::vector<Field>& fields() const { return _fields; }

  // The field of that name, or null.
  const Field* find(std::string_view name) const;

  // The schema that follows this one, given its whole field list (as an Elasticsearch mapping update gives it): this
  // one if nothing is new, else the next version, this schema's fields in their order then the new ones in theirs.
  // Throws std::invalid_argument if a field is changed or missing, or as the constructor does.
  Schema evolve(const std::vector<Field>& fields) const;

  bool operator==(const Schema&) const = default;

 private:
  std::vector<Field> _fields;
  std::uint32_t _version = 1;
};

}  // namespace fintan::schema
