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
#include <utility>
#include <vector>

#include "fintan/schema/document.h"
#include "fintan/schema/schema.h"

// A segment, read. Format 3 (kFileFormat), little-endian:
//
//   header     "FNTS", u16 format (3), u32 the schema version written under
//   sections   their bodies, one after another, each kind at most once
//   directory  varint count, then per section: u8 kind, varint offset, varint length
//   footer     u64 the directory's offset, u32 the CRC-32C of every byte before it, "FNTS"
//
// Sections:
//   1 fields     varint count; per field: bytes name, u8 type, u8 flags (1 stored, 2 keyword folded, 4 text folded,
//                8 a token length), u8 stemming, u8 edge n-grams (0 none, 1 some), then for some varint min, varint max,
//                then for a token length varint it (not the default)
//   2 documents  varint count; per document in id order (bytewise): varint bytes shared with the last id, bytes the
//                rest, varint version
//   3 norms      per text and keyword field, in field order: per document, for a text field varint its values (a
//                value can hold no term), then varint its length (the number of positions holding a term; a
//                keyword's, its values)
//   4 columns    per number, whole (long, unsigned long, time) and keyword field, in field order: u8 its encoding
//                (ColumnEncoding), then its rows: every document for all and dense; for sparse u32 a count, then
//                the u32 numbers, ascending, of the documents with a value. Unless all (each row one value): per
//                block of kColumnBlock rows u64 the block's base, then per row u32 where its values begin less the
//                base (the first row's 0); then u64 the count of values. A row's values end where the next row's
//                begin, the last's at the count; a dense row with none has equal starts, a sparse row none empty.
//                Then the values, fixed width, ascending within each row: number f64 (finite); long and time i64;
//                unsigned long u64; keyword u32 its distinct ordinals in the field's term order. Then per block of
//                rows its least value and its greatest, fixed width, or for a block with none the type's greatest
//                and then its least
//   5 stored     per document: varint count, then per value: varint field number, then the value (text and keyword:
//                bytes; number: f64; time: zigzag)
//   6 terms      per text and keyword field, in field order: varint term count, then its terms in byte order in
//                blocks of kBlockTerms (the last may hold fewer), each block: varint its byte length, then per term:
//                varint bytes shared with the block's last term (0 for its first), bytes the rest, varint document
//                frequency, varint its postings' byte length
//   7 postings   per term, in the order of section 6: per document holding it, ascending: varint the document number
//                (the first) or the difference from the last (at least 1), varint frequency (at least 1); a text
//                field's then gives that many positions, ascending, varint the first and each difference, and a
//                stored text field's then per position varint value number, varint begin, varint end - begin
//
// Documents are numbered from 0 in id order, so number order is id order. Positions are the reference index's: each
// value of a field starts 100 past the last position of the one before. The sparse index of each block's first term
// is built at open, which walks every byte once to check it; terms and postings are then read in place.

namespace fintan::segment {

// Terms hold to analysis::kMaxTermBytes. Fintan 0.1.0 wrote formats 1 and 2, which are refused by name (check_format).
inline constexpr std::string_view kMagic = "FNTS";

// The sections' kinds, as the directory names them; every one is present, in this order.
enum class Section : std::uint8_t { kFields = 1, kDocuments = 2, kNorms = 3, kColumns = 4, kStored = 5, kTerms = 6, kPostings = 7 };
inline constexpr std::uint8_t kSections = 7;

// The terms in a dictionary block.
inline constexpr std::size_t kBlockTerms = 32;

// How a column holds its rows (format 3's A1): all when every document has exactly one value, else dense or sparse,
// whichever is smaller (dense on a tie). The rows of a column's starts and bounds blocks.
enum class ColumnEncoding : std::uint8_t { kAll = 0, kDense = 1, kSparse = 2 };
inline constexpr std::size_t kColumnBlock = 128;

// The gap between the positions of one field's values, so no phrase spans two (Elasticsearch's
// position_increment_gap).
inline constexpr std::uint32_t kValueGap = 100;

// Where a term was found: in which of the document's values of the field (from 0), at which bytes of it.
struct Offset {
  std::uint32_t value = 0;
  std::uint32_t begin = 0;
  std::uint32_t end = 0;

  bool operator==(const Offset&) const = default;
};

// A document holding a term: how often, at which positions (a text field's), and where (a stored text field's).
struct Posting {
  std::uint32_t document = 0;
  std::uint32_t frequency = 0;
  std::vector<std::uint32_t> positions;
  std::vector<Offset> offsets;

  bool operator==(const Posting&) const = default;
};

// A text or keyword field's statistics: the documents holding a term in it, and their lengths summed.
struct FieldStatistics {
  std::size_t documents = 0;
  std::uint64_t total_length = 0;

  bool operator==(const FieldStatistics&) const = default;
};

class Segment {
 public:
  // Reads and checks the whole of bytes before answering anything. Throws FormatError for bytes that are not a
  // well-formed segment of a format it reads (1 or 2).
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

  // Whether a document gives the field any value (Elasticsearch's exists). Throws std::invalid_argument for a field
  // or document out of range.
  bool holds(std::size_t field, std::uint32_t document) const;

  // A number field's values in a document, ascending. Throws std::invalid_argument for another field's number or one
  // out of range.
  const std::vector<double>& values(std::size_t field, std::uint32_t document) const;

  // A whole field's values in a document, ascending, as schema::sortable gives them: a time's milliseconds, a long, an
  // unsigned long shifted by 2^63. Throws as values does.
  const std::vector<std::int64_t>& integers(std::size_t field, std::uint32_t document) const;

  // Exactly as written, for a merge: a text field's values in a document (a value holding no term counted). Throws
  // std::invalid_argument for another field's number or one out of range.
  std::uint32_t value_count(std::size_t field, std::uint32_t document) const;

  // A document's stored values, in the order it gave them.
  std::vector<std::pair<std::string, schema::Value>> stored(std::uint32_t document) const;
  // The same by field number, as the segment holds them: nothing is copied.
  const std::vector<std::pair<std::size_t, schema::Value>>& stored_of(std::uint32_t document) const { return _stored.at(document); }

  // A text or keyword field's terms. Each throws std::invalid_argument for another field's number or one out of
  // range. A term's ordinal is its place in the field's byte order, from 0.
  std::size_t term_count(std::size_t field) const;
  std::uint32_t document_frequency(std::size_t field, std::string_view term) const;  // 0 for a term not held
  std::vector<Posting> postings(std::size_t field, std::string_view term) const;     // ascending; none if not held
  // The same postings without positions or offsets, for a query that needs only the documents and frequencies: no
  // allocation per document.
  std::vector<Posting> documents(std::size_t field, std::string_view term) const;
  std::string term(std::size_t field, std::uint32_t ordinal) const;  // throws std::invalid_argument past term_count

  // The field's terms starting with prefix (every term, for an empty one), in byte order, each with its document
  // frequency, until visit answers false.
  void walk(std::size_t field, std::string_view prefix, const std::function<bool(std::string_view term, std::uint32_t document_frequency)>& visit) const;

  // A keyword field's distinct ordinals in a document, ascending. Throws std::invalid_argument for another field's
  // number or one out of range.
  const std::vector<std::uint32_t>& ordinals(std::size_t field, std::uint32_t document) const;

 private:
  Segment() = default;

  std::string _bytes;
  std::uint32_t _schema_version = 0;
  std::vector<schema::Field> _fields;
  std::vector<std::string> _ids;
  std::vector<std::uint64_t> _versions;
  std::vector<std::vector<std::uint32_t>> _lengths;                         // by field number; empty for other types
  std::vector<FieldStatistics> _statistics;                                 // by field number
  std::vector<std::vector<bool>> _held;                                     // by field number, then document
  std::vector<std::vector<std::uint32_t>> _counts;                          // by field number; empty but for text
  std::vector<std::vector<std::vector<std::int64_t>>> _integers;            // by field number, then document
  std::vector<std::vector<std::vector<double>>> _values;                    // by field number, then document
  std::vector<std::vector<std::pair<std::size_t, schema::Value>>> _stored;  // by document: field number, value

  // A dictionary block: its first term, the ordinal of that term, where its bytes are in _bytes, and where its first
  // term's postings start.
  struct Block {
    std::string first;
    std::uint32_t ordinal = 0;
    std::size_t begin = 0;
    std::size_t length = 0;
    std::size_t postings = 0;
  };
  // A term read from a block: itself, its document frequency, and its postings' place in _bytes.
  struct TermEntry {
    std::string term;
    std::uint32_t document_frequency = 0;
    std::size_t postings = 0;
    std::size_t postings_length = 0;
  };
  std::vector<std::vector<Block>> _blocks;                         // by field number; empty for other types
  std::vector<std::size_t> _term_counts;                           // by field number
  std::vector<std::vector<std::vector<std::uint32_t>>> _ordinals;  // by field number, then document

  const std::vector<Block>& blocks(std::size_t field) const;
  // Calls visit with each term of a block in order, until it answers false.
  void read_block(const Block& block, const std::function<bool(const TermEntry&)>& visit) const;
  std::optional<TermEntry> lookup(std::size_t field, std::string_view term) const;
};

}  // namespace fintan::segment
