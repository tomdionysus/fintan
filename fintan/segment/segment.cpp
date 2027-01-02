//
// Fintan - The Full-Text Index
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include "fintan/segment/segment.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include "fintan/analysis/analyser.h"
#include "fintan/segment/encoding.h"
#include "fintan/segment/writer.h"

namespace fintan::segment {
namespace {

using schema::FieldType;

constexpr std::size_t kHeader = 10;  // magic, format, schema version
constexpr std::size_t kFooter = 16;  // directory offset, CRC, magic

bool scored(const schema::Field& field) { return field.type == FieldType::kText || field.type == FieldType::kKeyword; }
bool indexed(const schema::Field& field) { return scored(field) || field.type == FieldType::kWildcard; }

// The same value, bit for bit: a bound is its block's own least or greatest, so -0.0 is not 0.0.
template <typename T>
bool identical(T a, T b) {
  if constexpr (std::is_same_v<T, double>)
    return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
  else
    return a == b;
}

// A column (segment.h, section 4), each document's values; get reads one value fixed width. Every count and start is
// checked against the bytes left before anything is made from it; a number must be finite. strictly: each document's
// values distinct.
template <typename T, typename Get>
std::vector<std::vector<T>> read_column(ByteReader& in, std::size_t documents, T least, T greatest, Get get, bool strictly) {
  constexpr std::size_t kWidth = sizeof(T);
  const std::uint8_t encoding = in.u8();
  if (encoding > static_cast<std::uint8_t>(ColumnEncoding::kSparse)) throw FormatError("segment: a column of an unknown encoding");
  const bool all = encoding == static_cast<std::uint8_t>(ColumnEncoding::kAll);
  const bool sparse = encoding == static_cast<std::uint8_t>(ColumnEncoding::kSparse);
  std::vector<std::uint32_t> rows;
  std::size_t count = documents;
  if (sparse) {
    count = in.u32();
    if (count > documents || count > in.remaining() / 4) throw FormatError("segment: a column lists more documents than it holds");
    rows.reserve(count);
    for (std::size_t r = 0; r < count; ++r) {
      const std::uint32_t d = in.u32();
      if (d >= documents || (!rows.empty() && d <= rows.back())) throw FormatError("segment: a column's documents out of order");
      rows.push_back(d);
    }
  }
  const std::size_t blocks = (count + kColumnBlock - 1) / kColumnBlock;
  // The starts and the count of values, or under all the values themselves, must fit in what is left.
  if (all ? count > in.remaining() / kWidth : count > (in.remaining() - std::min<std::size_t>(in.remaining(), 8 + blocks * 8)) / 4)
    throw FormatError("segment: a column holds more rows than its bytes");
  std::vector<std::uint64_t> starts(count + 1);
  if (all) {
    for (std::size_t r = 0; r <= count; ++r) starts[r] = r;
  } else {
    std::uint64_t base = 0;
    for (std::size_t r = 0; r < count; ++r) {
      if (r % kColumnBlock == 0) {
        base = in.u64();
        if (r > 0 && base < starts[r - 1]) throw FormatError("segment: a column's starts fall");
      }
      const std::uint32_t at = in.u32();
      if (r % kColumnBlock == 0 && at != 0) throw FormatError("segment: a column block's first start is not its base");
      if (base > std::numeric_limits<std::uint64_t>::max() - at) throw FormatError("segment: a column's start past its width");
      starts[r] = base + at;
      if ((r == 0 && starts[r] != 0) || (r > 0 && starts[r] < starts[r - 1])) throw FormatError("segment: a column's starts fall");
    }
    starts[count] = in.u64();
    if (count > 0 && starts[count] < starts[count - 1]) throw FormatError("segment: a column's starts fall");
    if (count == 0 && starts[0] != 0) throw FormatError("segment: a column with no rows holds values");
    if (sparse)
      for (std::size_t r = 0; r < count; ++r)
        if (starts[r + 1] == starts[r]) throw FormatError("segment: a sparse column lists a document with no value");
  }
  const std::uint64_t total = starts[count];
  if (total > in.remaining() / kWidth) throw FormatError("segment: a column holds more values than its bytes");
  std::vector<std::vector<T>> out(documents);
  for (std::size_t r = 0; r < count; ++r) {
    auto& values = out[sparse ? rows[r] : r];
    values.reserve(starts[r + 1] - starts[r]);
    for (std::uint64_t i = starts[r]; i < starts[r + 1]; ++i) {
      const T value = get();
      if constexpr (std::is_same_v<T, double>)
        if (!std::isfinite(value)) throw FormatError("segment: a number that is not finite");
      if (!values.empty() && (strictly ? !bound_before(values.back(), value) : bound_before(value, values.back())))
        throw FormatError("segment: a column out of order");
      values.push_back(value);
    }
  }
  for (std::size_t first = 0; first < count; first += kColumnBlock) {
    std::optional<std::pair<T, T>> bounds;
    for (std::size_t r = first; r < std::min(first + kColumnBlock, count); ++r)
      for (const T& value : out[sparse ? rows[r] : r]) {
        if (!bounds) bounds = std::pair{value, value};
        if (bound_before(value, bounds->first)) bounds->first = value;
        if (bound_before(bounds->second, value)) bounds->second = value;
      }
    const T low = get();
    const T high = get();
    if (!identical(low, bounds ? bounds->first : greatest) || !identical(high, bounds ? bounds->second : least))
      throw FormatError("segment: a column block's bounds are not its values'");
  }
  return out;
}

double finite(double value) {
  if (!std::isfinite(value)) throw FormatError("segment: a number that is not finite");
  return value;
}

schema::Value read_value(ByteReader& in, const schema::Field& field) {
  switch (field.type) {
    case FieldType::kText:
    case FieldType::kKeyword:
    case FieldType::kWildcard:
      return std::string(in.bytes(in.remaining()));
    case FieldType::kNumber:
      return finite(in.f64());
    case FieldType::kTime:
      return schema::Time{in.zigzag()};
    case FieldType::kLong:
      return in.zigzag();
    case FieldType::kUnsignedLong:
      return in.varint();
  }
  throw FormatError("segment: a field of no known type");
}

// Decodes one term's postings: frequency documents ascending, each with its positions and offsets unless positions is
// false, when they are read and checked but not kept.
std::vector<Posting> decode_postings(ByteReader in, const schema::Field& field, std::size_t frequency, std::size_t documents, bool positions) {
  std::vector<Posting> out;
  out.reserve(std::min(frequency, documents));  // a well-formed list holds each document at most once
  const bool text = field.type == FieldType::kText;
  for (std::size_t i = 0; i < frequency; ++i) {
    Posting posting;
    const std::uint64_t step = in.count(documents);
    if (i > 0 && step == 0) throw FormatError("segment: postings out of order");
    const std::uint64_t document = i == 0 ? step : std::uint64_t{out.back().document} + step;
    if (document >= documents) throw FormatError("segment: a posting past its documents");
    posting.document = static_cast<std::uint32_t>(document);
    posting.frequency = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
    if (posting.frequency == 0) throw FormatError("segment: a posting of no occurrence");
    if (text) {
      if (posting.frequency > in.remaining()) throw FormatError("segment: more positions than bytes");
      std::uint64_t position = 0;
      for (std::uint32_t p = 0; p < posting.frequency; ++p) {
        position += in.count(std::numeric_limits<std::uint32_t>::max());
        if (position > std::numeric_limits<std::uint32_t>::max()) throw FormatError("segment: a position past 32 bits");
        if (positions) posting.positions.push_back(static_cast<std::uint32_t>(position));
      }
      if (field.stored) {
        for (std::uint32_t p = 0; p < posting.frequency; ++p) {
          Offset offset;
          offset.value = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
          offset.begin = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
          offset.end = static_cast<std::uint32_t>(offset.begin + in.count(std::numeric_limits<std::uint32_t>::max() - offset.begin));
          if (positions) posting.offsets.push_back(offset);
        }
      }
    }
    out.push_back(std::move(posting));
  }
  in.expect_done();
  return out;
}

void check_postings(ByteReader in, const schema::Field& field, std::size_t frequency, std::size_t documents) {
  decode_postings(in, field, frequency, documents, true);
}

}  // namespace

Segment Segment::open(std::string bytes) {
  Segment out;
  out._bytes = std::move(bytes);
  const std::string_view all = out._bytes;
  if (all.size() < kHeader + kFooter || all.substr(0, 4) != kMagic || all.substr(all.size() - 4) != kMagic)
    throw FormatError("segment: not a segment (its magic is missing)");
  ByteReader footer(all.substr(all.size() - kFooter, 12));
  const std::uint64_t directory = footer.u64();
  if (footer.u32() != crc32c(all.substr(0, all.size() - 8))) throw FormatError("segment: its checksum does not match");
  if (directory < kHeader || directory > all.size() - kFooter) throw FormatError("segment: its directory is out of place");

  ByteReader header(all.substr(4, kHeader - 4));
  const auto format = header.u16();
  check_format("segment", format, {1, 2});
  out._schema_version = header.u32();

  // The sections tile the bytes between the header and the directory, in kind order.
  ByteReader listing(all.substr(directory, all.size() - kFooter - directory));
  if (listing.count(kSections) != kSections) throw FormatError("segment: a section is missing");
  std::vector<std::string_view> sections;
  std::size_t next = kHeader;
  for (std::uint8_t kind = 1; kind <= kSections; ++kind) {
    if (listing.u8() != kind) throw FormatError("segment: its sections are out of order");
    const std::uint64_t offset = listing.varint(), length = listing.varint();
    if (offset != next || length > directory - offset) throw FormatError("segment: a section is out of place");
    sections.push_back(all.substr(offset, length));
    next = offset + length;
  }
  listing.expect_done();
  if (next != directory) throw FormatError("segment: bytes between its sections and its directory");

  ByteReader in(sections[0]);
  const std::size_t field_count = in.count(schema::kMaxFields);
  for (std::size_t f = 0; f < field_count; ++f) {
    schema::Field field;
    field.name = std::string(in.bytes(schema::kMaxFieldName));
    const std::uint8_t type = in.u8(), flags = in.u8(), stemming = in.u8(), ngrams = in.u8();
    if (type > static_cast<std::uint8_t>(FieldType::kUnsignedLong) || flags > 15 || stemming > static_cast<std::uint8_t>(analysis::Stemming::kEnglish) ||
        ngrams > 1)
      throw FormatError("segment: field " + field.name + " is not well formed");
    field.type = static_cast<FieldType>(type);
    field.stored = flags & 1;
    field.fold_keyword = flags & 2;
    field.analyser.fold = flags & 4;
    field.analyser.stemming = static_cast<analysis::Stemming>(stemming);
    if (ngrams) {
      const std::size_t min = in.count(analysis::kMaxEdgeNgram), max = in.count(analysis::kMaxEdgeNgram);
      field.analyser.edge_ngrams = analysis::EdgeNgrams{min, max};
    }
    if (flags & 8) {
      field.analyser.max_token_length = in.count(analysis::kMaxTokenLength);
      if (field.analyser.max_token_length == 0 || field.analyser.max_token_length == analysis::kDefaultTokenLength)
        throw FormatError("segment: field " + field.name + " is not well formed");
    }
    out._fields.push_back(std::move(field));
  }
  in.expect_done();
  try {
    schema::Schema check(out._fields);
  } catch (const std::invalid_argument& error) {
    throw FormatError(std::string("segment: its fields are not a schema: ") + error.what());
  }

  in = ByteReader(sections[1]);
  const std::size_t documents = in.count(std::min<std::uint64_t>(kMaxSegmentDocuments, in.remaining()));
  for (std::size_t d = 0; d < documents; ++d) {
    const std::string_view last = d == 0 ? std::string_view() : std::string_view(out._ids.back());
    const std::size_t shared = in.count(last.size());
    std::string id = std::string(last.substr(0, shared)) + std::string(in.bytes(schema::kMaxDocumentId));
    if (id.empty() || id.size() > schema::kMaxDocumentId || (d > 0 && !(last < id))) throw FormatError("segment: its ids are not in order");
    out._ids.push_back(std::move(id));
    out._versions.push_back(in.varint());
  }
  in.expect_done();

  in = ByteReader(sections[2]);
  out._lengths.resize(field_count);
  out._statistics.resize(field_count);
  out._held.assign(field_count, std::vector<bool>(documents, false));
  out._counts.resize(field_count);
  for (std::size_t f = 0; f < field_count; ++f) {
    if (!scored(out._fields[f])) continue;
    const bool text = out._fields[f].type == FieldType::kText;
    for (std::size_t d = 0; d < documents; ++d) {
      const std::size_t count = text ? in.count(std::numeric_limits<std::uint32_t>::max()) : 0;
      const auto length = static_cast<std::uint32_t>(in.count(std::numeric_limits<std::uint32_t>::max()));
      if (text && count == 0 && length > 0) throw FormatError("segment: a length without a value");
      out._held[f][d] = text ? count > 0 : length > 0;
      if (text) out._counts[f].push_back(static_cast<std::uint32_t>(count));
      out._lengths[f].push_back(length);
      if (length > 0) {
        out._statistics[f].documents += 1;
        out._statistics[f].total_length += length;
      }
    }
  }
  in.expect_done();

  in = ByteReader(sections[3]);
  out._values.resize(field_count);
  out._ordinals.resize(field_count);
  out._integers.resize(field_count);
  for (std::size_t f = 0; f < field_count; ++f) {
    const auto type = out._fields[f].type;
    if (type == FieldType::kKeyword) {
      out._ordinals[f] = read_column<std::uint32_t>(in, documents, 0, std::numeric_limits<std::uint32_t>::max(), [&] { return in.u32(); }, true);
      for (std::size_t d = 0; d < documents; ++d)
        if (out._ordinals[f][d].empty() == out._held[f][d]) throw FormatError("segment: keyword ordinals disagree with the norms");
      continue;
    }
    if (type == FieldType::kNumber) {
      constexpr double kInfinity = std::numeric_limits<double>::infinity();
      out._values[f] = read_column<double>(in, documents, -kInfinity, kInfinity, [&] { return in.f64(); }, false);
      for (std::size_t d = 0; d < documents; ++d) out._held[f][d] = !out._values[f][d].empty();
    } else if (schema::whole(type)) {
      // Held schema::sortable, whose order is the values': an unsigned long is written unshifted.
      const bool unsigned_long = type == FieldType::kUnsignedLong;
      out._integers[f] = read_column<std::int64_t>(
          in, documents, std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::max(),
          [&] {
            const std::uint64_t raw = in.u64();
            return unsigned_long ? schema::sortable(raw) : static_cast<std::int64_t>(raw);
          },
          false);
      for (std::size_t d = 0; d < documents; ++d) out._held[f][d] = !out._integers[f][d].empty();
    }
  }
  in.expect_done();

  in = ByteReader(sections[4]);
  out._stored.resize(documents);
  for (std::size_t d = 0; d < documents; ++d) {
    const std::size_t count = in.count(in.remaining());
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t f = in.count(field_count == 0 ? 0 : field_count - 1);
      if (field_count == 0 || !out._fields[f].stored) throw FormatError("segment: a stored value of a field not stored");
      out._stored[d].emplace_back(f, read_value(in, out._fields[f]));
      if (out._fields[f].type == FieldType::kWildcard) out._held[f][d] = true;  // a wildcard field's values are all stored
    }
  }
  in.expect_done();

  // The dictionary: each block's place and first term, every term in order, and every posting checked.
  const std::size_t terms_at = static_cast<std::size_t>(sections[5].data() - all.data());
  const std::size_t postings_at = static_cast<std::size_t>(sections[6].data() - all.data());
  const std::size_t postings_end = postings_at + sections[6].size();
  std::size_t postings = postings_at;
  in = ByteReader(sections[5]);
  out._blocks.resize(field_count);
  out._term_counts.resize(field_count);
  for (std::size_t f = 0; f < field_count; ++f) {
    const auto& field = out._fields[f];
    if (!indexed(field)) continue;
    const std::size_t count = in.count(in.remaining());
    out._term_counts[f] = count;
    std::string last;
    for (std::size_t ordinal = 0; ordinal < count; ordinal += kBlockTerms) {
      const std::string_view block_bytes = in.bytes(in.remaining());
      Block block{{}, static_cast<std::uint32_t>(ordinal), terms_at + in.position() - block_bytes.size(), block_bytes.size(), postings};
      ByteReader entries(block_bytes);
      std::string term;
      for (std::size_t i = 0; i < std::min(kBlockTerms, count - ordinal); ++i) {
        const std::size_t shared = entries.count(i == 0 ? 0 : term.size());
        term = term.substr(0, shared) + std::string(entries.bytes(analysis::kMaxTermBytes));
        if (ordinal + i > 0 && !(last < term)) throw FormatError("segment: terms out of order");
        if (i == 0) block.first = term;
        const std::size_t frequency = entries.count(documents);
        const std::size_t length = entries.count(postings_end - postings);
        if (frequency == 0) throw FormatError("segment: a term no document holds");
        check_postings(ByteReader(all.substr(postings, length)), field, frequency, documents);
        postings += length;
        last = term;
      }
      entries.expect_done();
      out._blocks[f].push_back(std::move(block));
    }
    for (const auto& ordinals : out._ordinals[f])
      if (!ordinals.empty() && ordinals.back() >= count) throw FormatError("segment: a keyword ordinal past its terms");
  }
  in.expect_done();
  if (postings != postings_end) throw FormatError("segment: postings no term names");
  return out;
}

std::optional<std::size_t> Segment::field_number(std::string_view name) const {
  for (std::size_t f = 0; f < _fields.size(); ++f)
    if (_fields[f].name == name) return f;
  return std::nullopt;
}

std::optional<std::uint32_t> Segment::find(std::string_view id) const {
  const auto found = std::lower_bound(_ids.begin(), _ids.end(), id);
  if (found == _ids.end() || *found != id) return std::nullopt;
  return static_cast<std::uint32_t>(found - _ids.begin());
}

bool Segment::holds(std::size_t field, std::uint32_t document) const {
  if (field >= _fields.size() || document >= _ids.size())
    throw std::invalid_argument("segment: no field " + std::to_string(field) + " of document " + std::to_string(document));
  return _held[field][document];
}

std::uint32_t Segment::length(std::size_t field, std::uint32_t document) const {
  if (field >= _fields.size() || !scored(_fields[field]) || document >= _ids.size())
    throw std::invalid_argument("segment: no length for field " + std::to_string(field) + " of document " + std::to_string(document));
  return _lengths[field][document];
}

FieldStatistics Segment::statistics(std::size_t field) const {
  if (field >= _fields.size() || !scored(_fields[field])) throw std::invalid_argument("segment: no statistics for field " + std::to_string(field));
  return _statistics[field];
}

const std::vector<double>& Segment::values(std::size_t field, std::uint32_t document) const {
  if (field >= _fields.size() || _fields[field].type != FieldType::kNumber || document >= _ids.size())
    throw std::invalid_argument("segment: no values for field " + std::to_string(field) + " of document " + std::to_string(document));
  return _values[field][document];
}

std::uint32_t Segment::value_count(std::size_t field, std::uint32_t document) const {
  if (field >= _fields.size() || _fields[field].type != FieldType::kText || document >= _ids.size())
    throw std::invalid_argument("segment: no value count for field " + std::to_string(field) + " of document " + std::to_string(document));
  return _counts[field][document];
}

const std::vector<std::int64_t>& Segment::integers(std::size_t field, std::uint32_t document) const {
  if (field >= _fields.size() || !schema::whole(_fields[field].type) || document >= _ids.size())
    throw std::invalid_argument("segment: no integers for field " + std::to_string(field) + " of document " + std::to_string(document));
  return _integers[field][document];
}

std::vector<std::pair<std::string, schema::Value>> Segment::stored(std::uint32_t document) const {
  std::vector<std::pair<std::string, schema::Value>> out;
  for (const auto& [field, value] : _stored.at(document)) out.emplace_back(_fields[field].name, value);
  return out;
}

const std::vector<Segment::Block>& Segment::blocks(std::size_t field) const {
  if (field >= _fields.size() || !indexed(_fields[field])) throw std::invalid_argument("segment: field " + std::to_string(field) + " has no terms");
  return _blocks[field];
}

void Segment::read_block(const Block& block, const std::function<bool(const TermEntry&)>& visit) const {
  ByteReader in(std::string_view(_bytes).substr(block.begin, block.length));
  TermEntry entry;
  entry.postings = block.postings;
  while (!in.done()) {
    const std::size_t shared = in.varint();
    entry.term = entry.term.substr(0, shared) + std::string(in.bytes(in.remaining()));
    entry.document_frequency = static_cast<std::uint32_t>(in.varint());
    entry.postings += entry.postings_length;
    entry.postings_length = in.varint();
    if (!visit(entry)) return;
  }
}

std::optional<Segment::TermEntry> Segment::lookup(std::size_t field, std::string_view term) const {
  const auto& all = blocks(field);
  auto block = std::upper_bound(all.begin(), all.end(), term, [](std::string_view t, const Block& b) { return t < b.first; });
  if (block == all.begin()) return std::nullopt;
  std::optional<TermEntry> found;
  read_block(*std::prev(block), [&](const TermEntry& entry) {
    if (entry.term == term) found = entry;
    return entry.term < term;
  });
  return found;
}

std::size_t Segment::term_count(std::size_t field) const {
  blocks(field);
  return _term_counts[field];
}

std::uint32_t Segment::document_frequency(std::size_t field, std::string_view term) const {
  const auto entry = lookup(field, term);
  return entry ? entry->document_frequency : 0;
}

std::vector<Posting> Segment::postings(std::size_t field, std::string_view term) const {
  const auto entry = lookup(field, term);
  if (!entry) return {};
  return decode_postings(ByteReader(std::string_view(_bytes).substr(entry->postings, entry->postings_length)), _fields[field], entry->document_frequency,
                         _ids.size(), true);
}

std::vector<Posting> Segment::documents(std::size_t field, std::string_view term) const {
  const auto entry = lookup(field, term);
  if (!entry) return {};
  return decode_postings(ByteReader(std::string_view(_bytes).substr(entry->postings, entry->postings_length)), _fields[field], entry->document_frequency,
                         _ids.size(), false);
}

std::string Segment::term(std::size_t field, std::uint32_t ordinal) const {
  const auto& all = blocks(field);
  if (ordinal >= _term_counts[field]) throw std::invalid_argument("segment: field " + std::to_string(field) + " has no term " + std::to_string(ordinal));
  std::string out;
  std::size_t at = all[ordinal / kBlockTerms].ordinal;
  read_block(all[ordinal / kBlockTerms], [&](const TermEntry& entry) {
    if (at++ < ordinal) return true;
    out = entry.term;
    return false;
  });
  return out;
}

void Segment::walk(std::size_t field, std::string_view prefix, const std::function<bool(std::string_view, std::uint32_t)>& visit) const {
  const auto& all = blocks(field);
  auto block = std::upper_bound(all.begin(), all.end(), prefix, [](std::string_view t, const Block& b) { return t < b.first; });
  if (block != all.begin()) --block;
  bool going = true;
  for (; going && block != all.end(); ++block) {
    read_block(*block, [&](const TermEntry& entry) {
      if (entry.term < prefix) return true;
      going = entry.term.starts_with(prefix) && visit(entry.term, entry.document_frequency);
      return going;
    });
  }
}

const std::vector<std::uint32_t>& Segment::ordinals(std::size_t field, std::uint32_t document) const {
  if (field >= _fields.size() || _fields[field].type != FieldType::kKeyword || document >= _ids.size())
    throw std::invalid_argument("segment: no ordinals for field " + std::to_string(field) + " of document " + std::to_string(document));
  return _ordinals[field][document];
}

}  // namespace fintan::segment
