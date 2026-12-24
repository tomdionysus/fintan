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
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "dannan/json/json.h"
#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"

// Elasticsearch's mappings and documents as fintand reads them (design 9): a mapping in Elasticsearch's own words, from
// which the library's schema is derived, and a document's `_source`, from which the library's document is. Objects are
// flattened into dotted paths; a multi-field (`fields`) is its parent's path, a dot and its own name, and takes its
// parent's values. Nothing here is stored: the caller keeps the mapping, and the library the schema derived from it.
//
// Taken: the types text and match_only_text (the library's text), keyword and boolean (its keyword; a boolean's terms
// are "true" and "false"), long, integer, short, byte, double, float, half_float and unsigned_long (its number, a
// double), and date and date_nanos (its time, in milliseconds); object properties; the analysers standard, simple and
// english (folded, English stemmed) and whitespace (not folded); the normaliser lowercase; store, ignore_above, and
// fields. Refused, so that nothing given is silently lost: any other type, parameter or analyser, a parameter set to
// what the library cannot do (index or doc_values false), and a date format other than the default ones.

namespace fintan::server {

// An error Elasticsearch names: `type` is its error body's "type" (mapper_parsing_exception,
// document_parsing_exception, strict_dynamic_mapping_exception, illegal_argument_exception), what() its "reason".
class EsError : public std::invalid_argument {
 public:
  EsError(std::string type, const std::string& reason) : std::invalid_argument(reason), _type(std::move(type)) {}
  const std::string& type() const { return _type; }

 private:
  std::string _type;
};

// A mapping's "dynamic": unmapped fields are added (true), left out of the index (false), or refuse the document.
enum class Dynamic { kTrue, kFalse, kStrict };

// One field as Elasticsearch names it.
struct MappedField {
  std::string name;                           // the whole dotted path
  std::string type;                           // Elasticsearch's: text, keyword, long, date, boolean...
  std::string parent;                         // a multi-field's parent's path; empty for any other field
  std::string analyzer;                       // a text field's; empty for standard
  std::string normalizer;                     // a keyword field's; empty for none
  std::optional<std::uint64_t> ignore_above;  // a keyword field's: longer values, in code points, are not indexed
  bool store = false;

  bool operator==(const MappedField&) const = default;
};

// The deepest object nesting a mapping or a document holds (Elasticsearch's index.mapping.depth.limit).
inline constexpr std::size_t kMaxDepth = 20;

struct Mapping {
  std::optional<Dynamic> dynamic;   // none: as given before, or true
  std::vector<MappedField> fields;  // in the schema's order; a multi-field after its parent

  bool operator==(const Mapping&) const = default;
};

// The library's field for one Elasticsearch field.
schema::Field field_of(const MappedField& field);

// The library's fields for the mapping, in its order.
std::vector<schema::Field> fields_of(const Mapping& mapping);

// A mappings body, `{"dynamic": ..., "properties": {...}}`, its fields in the body's order. Throws EsError
// (mapper_parsing_exception) for what it cannot take (above), past kMaxDepth or schema::kMaxFields, or for a field name
// the schema refuses.
Mapping parse_mapping(const dannan::json::value& body);

// The mapping as GET _mapping gives it: properties nested by object and sorted by name, multi-fields under their
// parent's "fields", "dynamic" when set.
dannan::json::object to_json(const Mapping& mapping);

// The mapping after an update (PUT _mapping, or the fields a document adds): the standing fields, then the update's new
// ones in its order; its "dynamic" if it gives one. Throws EsError (illegal_argument_exception) for a field given again
// otherwise than it stands, or an object where a field stands or a field where an object does.
Mapping merge(const Mapping& standing, const Mapping& update);

// The mapping kept in its own order, for the caller's store, and read back. decode_mapping throws EsError as
// parse_mapping does for bytes encode_mapping did not give.
std::string encode_mapping(const Mapping& mapping);
Mapping decode_mapping(std::string_view bytes);

// A source written: its values under the mapping, and the fields dynamic mapping adds for it (each string a text field
// with a keyword multi-field "keyword" ignoring values above 256, or a date field when it reads as
// strict_date_optional_time with at least a whole date; an integer a
// long, any other number a float, true or false a boolean), in the order met. The document's id and version are left
// for the caller. Throws EsError: document_parsing_exception for a source that is not an object, a metadata field
// (starting with '_') at its root, a value its field's type cannot read, or past kMaxDepth;
// strict_dynamic_mapping_exception for an unmapped field under dynamic strict; document_parsing_exception, as
// Elasticsearch's immense term, for a keyword whose term is past analysis::kMaxTermBytes. A keyword value past
// ignore_above (in code points, checked first) is kept in the source and left out of the index, as Elasticsearch's
// ignore_above leaves it.
struct Decoded {
  schema::Document document;
  std::vector<MappedField> added;
};
Decoded decode_source(const dannan::json::value& source, const Mapping& mapping);

// A stored source as the index reads it, under the mapping as it stands now: what decode_source would give, less any
// value or field it would refuse or add, so a document taken once is always read. Text that is not JSON gives no values.
schema::Document read_source(std::string_view source, const Mapping& mapping);

// Milliseconds since the Unix epoch for a date in Elasticsearch's strict_date_optional_time (yyyy, yyyy-MM,
// yyyy-MM-dd, then optionally 'T' and HH, HH:mm, HH:mm:ss or HH:mm:ss with 1 to 9 fraction digits, then optionally Z,
// +HH, +HHmm or +HH:mm), fractions past milliseconds dropped; none for anything else. Rounded up, as Elasticsearch reads
// an inclusive upper bound or an exclusive lower one, a missing month or day is still 1 but a missing hour, minute,
// second or fraction is 23, 59, 59 or 999.
std::optional<std::int64_t> parse_date(std::string_view text, bool round_up = false);

}  // namespace fintan::server
