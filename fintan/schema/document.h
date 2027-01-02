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
#include <utility>
#include <variant>
#include <vector>

#include "fintan/schema/schema.h"

namespace fintan::schema {

// A time field's value: milliseconds since the Unix epoch.
struct Time {
  std::int64_t milliseconds = 0;

  bool operator==(const Time&) const = default;
};

// A text or keyword field's value is a string, a number field's a double, a time field's a Time, a long field's an
// std::int64_t and an unsigned long field's an std::uint64_t.
using Value = std::variant<std::string, double, Time, std::int64_t, std::uint64_t>;

// Whether a field's values are whole numbers held as integers: a time, a long or an unsigned long field.
inline bool whole(FieldType type) { return type == FieldType::kTime || type == FieldType::kLong || type == FieldType::kUnsignedLong; }

// An unsigned long shifted by 2^63, as Elasticsearch holds one, so the values of every whole field order as signed
// integers do; and back.
inline std::int64_t sortable(std::uint64_t value) { return static_cast<std::int64_t>(value ^ (std::uint64_t{1} << 63)); }
inline std::uint64_t unsortable(std::int64_t value) { return static_cast<std::uint64_t>(value) ^ (std::uint64_t{1} << 63); }

// A whole field's value as such an integer: a time's milliseconds, a long, or an unsigned long shifted. Throws
// std::bad_variant_access for another value.
inline std::int64_t sortable(const Value& value) {
  if (const auto* time = std::get_if<Time>(&value)) return time->milliseconds;
  if (const auto* unsigned_long = std::get_if<std::uint64_t>(&value)) return sortable(*unsigned_long);
  return std::get<std::int64_t>(value);
}

// The longest host id, in bytes; any bytes.
inline constexpr std::size_t kMaxDocumentId = 256;

struct Document {
  std::string id;
  std::uint64_t version = 0;                          // the host's: a lower one never overwrites a higher
  std::vector<std::pair<std::string, Value>> values;  // a name given more than once is a field with several values
};

// Throws std::invalid_argument if the document cannot be indexed under the schema: an id empty or past
// kMaxDocumentId, a field the schema lacks, a value of the wrong kind for its field, or a number that is not finite;
// throws analysis::ImmenseTerm for a keyword, or a piece of text, whose term is past analysis::kMaxTermBytes.
void validate(const Document& document, const Schema& schema);

}  // namespace fintan::schema
