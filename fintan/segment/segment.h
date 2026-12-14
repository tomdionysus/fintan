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
#include <string_view>
#include <utility>
#include <vector>

#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"

// A segment, read. Format 1, little-endian:
//
//   header     "FNTS", u16 format (1), u32 the schema version written under
//   sections   their bodies, one after another, each kind at most once
//   directory  varint count, then per section: u8 kind, varint offset, varint length
//   footer     u64 the directory's offset, u32 the CRC-32C of every byte before it, "FNTS"
//
// Sections:
//   1 fields     varint count; per field: bytes name, u8 type, u8 flags (1 stored, 2 keyword folded, 4 text folded),
//                u8 stemming, u8 edge n-grams (0 none, 1 some), then for some varint min, varint max
//   2 documents  varint count; per document in id order (bytewise): varint bytes shared with the last id, bytes the
//                rest, varint version
//   3 norms      per text and keyword field, in field order: per document a varint length (the number of positions
//                holding a term; a keyword's, its values)
//   4 columns    per number and time field, in field order: per document a varint count, then the values
//                ascending (number: f64 each; time: zigzag the first, varint each difference)
//   5 stored     per document: varint count, then per value: varint field number, then the value (text and keyword:
//                bytes; number: f64; time: zigzag)
//
// Documents are numbered from 0 in id order, so number order is id order.

namespace fintan::segment {

inline constexpr std::uint16_t kFormat = 1;
inline constexpr std::string_view kMagic = "FNTS";

// The sections' kinds, as the directory names them; every one is present, in this order.
enum class Section : std::uint8_t { kFields = 1, kDocuments = 2, kNorms = 3, kColumns = 4, kStored = 5 };
inline constexpr std::uint8_t kSections = 5;

// A text or keyword field's statistics: the documents holding a term in it, and their lengths summed.
struct FieldStatistics {
  std::size_t documents = 0;
  std::uint64_t total_length = 0;

  bool operator==(const FieldStatistics&) const = default;
};

class Segment {
 public:
  // Reads and checks the whole of bytes before answering anything. Throws FormatError for bytes that are not a
  // well-formed segment of format 1.
  static Segment open(std::string bytes);

  std::uint32_t schema_version() const { return _schema_version; }
  const std::vector<schema::Field>& fields() const { return _fields; }
  std::optional<std::size_t> field_number(std::string_view name) const;

  std::size_t size() const { return _ids.size(); }
  const std::string& id(std::uint32_t document) const { return _ids.at(document); }
  std::uint64_t version(std::uint32_t document) const { return _versions.at(document); }
  std::optional<std::uint32_t> find(std::string_view id) const;

  // A text or keyword field's length in a document, and its statistics. Throws std::invalid_argument for another
  // field's number or one out of range.
  std::uint32_t length(std::size_t field, std::uint32_t document) const;
  FieldStatistics statistics(std::size_t field) const;

  // A number or time field's values in a document, ascending (time in milliseconds). Throws std::invalid_argument
  // for another field's number or one out of range.
  const std::vector<double>& values(std::size_t field, std::uint32_t document) const;

  // A document's stored values, in the order it gave them.
  std::vector<std::pair<std::string, schema::Value>> stored(std::uint32_t document) const;

 private:
  Segment() = default;

  std::string _bytes;
  std::uint32_t _schema_version = 0;
  std::vector<schema::Field> _fields;
  std::vector<std::string> _ids;
  std::vector<std::uint64_t> _versions;
  std::vector<std::vector<std::uint32_t>> _lengths;                         // by field number; empty for other types
  std::vector<FieldStatistics> _statistics;                                 // by field number
  std::vector<std::vector<std::vector<double>>> _values;                    // by field number, then document
  std::vector<std::vector<std::pair<std::size_t, schema::Value>>> _stored;  // by document: field number, value
};

}  // namespace fintan::segment
